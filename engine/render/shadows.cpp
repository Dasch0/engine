#include "render/shadows.h"
#include "render/volumes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace rts {

using namespace Diligent;

namespace {

struct ShadowCB {
    float4x4 light_vp;
    float4   shadow_params;
};

struct VsmAllocCB {
    uint32_t vsm_cfg[4];
    uint32_t vsm_lim[4];
};

struct VsmMarkCB {
    float4x4 inv_vp;
    float4x4 light_vp;
    uint32_t screen_vsm[4];
    float4   caster_uv;
};

struct VsmRenderCB {
    float4 vsm_params; // x = virtual_pages, y = phys_per_side, z = alpha_cutoff, w = batch_idx
};

struct VsmCasterGPU {
    float4x4 mvp_light;
    uint32_t page_rect[4];
};

struct VsmBatchDescGPU {
    uint32_t index_count;
    uint32_t first_index;
    uint32_t caster_start;
    uint32_t caster_count;
};

struct VsmBatchHost {
    uint32_t trimsheet_id;
    uint32_t mesh_id;
    uint32_t index_count;
    uint32_t first_index;
    uint32_t caster_start;
    uint32_t caster_count;
};

struct VsmSortItem {
    uint32_t trimsheet_id;
    uint32_t mesh_id;
    uint32_t first_index;
    uint32_t index_count;
    float4x4 mvp_light;
    uint32_t rect[4];
};

struct ClassicSortItem {
    uint32_t trimsheet_id;
    uint32_t mesh_id;
    uint32_t first_index;
    uint32_t index_count;
    uint32_t model_idx;
};

struct VolShadowCB {
    float4x4 light_ndc_to_cone;
    float4   vol_params;
};

IShaderResourceBinding* get_classic_srb(ShadowSystem* s, const AssetStore* assets, uint32_t trim_id) {
    auto it = s->classic_srbs.find(trim_id);
    if (it != s->classic_srbs.end()) return it->second;
    RefCntAutoPtr<IShaderResourceBinding> srb;
    s->shadow_pso->CreateShaderResourceBinding(&srb, true);
    ITexture* tex = (trim_id < assets->trimsheets.size()) ? assets->trimsheets[trim_id].albedo_alpha.RawPtr() : nullptr;
    if (tex) srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_albedo_alpha")->Set(tex->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    auto* raw = srb.RawPtr();
    s->classic_srbs[trim_id] = std::move(srb);
    return raw;
}

IShaderResourceBinding* get_vsm_srb(ShadowSystem* s, const AssetStore* assets, uint32_t trim_id) {
    auto it = s->vsm_srbs.find(trim_id);
    if (it != s->vsm_srbs.end()) return it->second;
    RefCntAutoPtr<IShaderResourceBinding> srb;
    s->vsm_render_pso->CreateShaderResourceBinding(&srb, true);
    srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_active_pages")->Set(s->vsm_active_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
    srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_casters")->Set(s->vsm_casters_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
    srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_vsm_pairs")->Set(s->vsm_pairs_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
    srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_batch_bases")->Set(s->vsm_batch_bases_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
    ITexture* tex = (trim_id < assets->trimsheets.size()) ? assets->trimsheets[trim_id].albedo_alpha.RawPtr() : nullptr;
    if (tex) srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_albedo_alpha")->Set(tex->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    auto* raw = srb.RawPtr();
    s->vsm_srbs[trim_id] = std::move(srb);
    return raw;
}

bool caster_below_screen_px(const MeshHeader& h, const float4x4& model_rel, float px_per_rad, float min_screen_px) {
    if (px_per_rad <= 0.0f || min_screen_px <= 0.0f) return false;
    float3 bcenter{
        0.5f * (h.bounds_min[0] + h.bounds_max[0]),
        0.5f * (h.bounds_min[1] + h.bounds_max[1]),
        0.5f * (h.bounds_min[2] + h.bounds_max[2])
    };
    float3 bext{
        0.5f * (h.bounds_max[0] - h.bounds_min[0]),
        0.5f * (h.bounds_max[1] - h.bounds_min[1]),
        0.5f * (h.bounds_max[2] - h.bounds_min[2])
    };
    float  sx      = length(float3{model_rel.m00, model_rel.m01, model_rel.m02});
    float  sy      = length(float3{model_rel.m10, model_rel.m11, model_rel.m12});
    float  sz      = length(float3{model_rel.m20, model_rel.m21, model_rel.m22});
    float  vis_rad = std::max({bext.x, bext.y, bext.z}) * std::max({sx, sy, sz, 1e-4f});
    float4 wc      = float4{bcenter.x, bcenter.y, bcenter.z, 1.0f} * model_rel;
    float  dist    = std::max(length(float3{wc.x, wc.y, wc.z}), 1e-3f);
    return (vis_rad / dist) * px_per_rad < min_screen_px;
}

} // namespace

bool shadows_init(ShadowSystem* s, GpuContext* gpu) {
    GpuSamplers samp = gpu_default_samplers();

    s->shadow_map     = gpu_create_texture_2d(gpu, "Classic Shadow Map", kShadowMapSize, kShadowMapSize, TEX_FORMAT_D32_FLOAT, BIND_DEPTH_STENCIL | BIND_SHADER_RESOURCE);
    s->vsm_pool       = gpu_create_texture_2d(gpu, "VSM Physical Pool", kVsmPoolSize, kVsmPoolSize, TEX_FORMAT_D32_FLOAT, BIND_DEPTH_STENCIL | BIND_SHADER_RESOURCE);
    s->vol_shadow_map = gpu_create_texture_2d(gpu, "Volumetric Shadow Map", kVolShadowSize, kVolShadowSize, TEX_FORMAT_RGBA16_FLOAT, BIND_RENDER_TARGET | BIND_SHADER_RESOURCE);

    {
        BufferDesc bd;
        bd.Name      = "Classic Shadow Instances";
        bd.Size      = static_cast<Uint64>(kVsmMaxCasters) * sizeof(float4x4);
        bd.Usage     = USAGE_DEFAULT;
        bd.BindFlags = BIND_VERTEX_BUFFER;
        gpu->device->CreateBuffer(bd, nullptr, &s->classic_inst_vb);
    }
    s->vsm_req_buf         = gpu_create_structured_buffer(gpu, "VSM Page Requests", kVsmMaxVirtPages, sizeof(uint32_t), BIND_UNORDERED_ACCESS | BIND_SHADER_RESOURCE);
    s->vsm_table_buf       = gpu_create_structured_buffer(gpu, "VSM Page Table",    kVsmMaxVirtPages, sizeof(uint32_t), BIND_UNORDERED_ACCESS | BIND_SHADER_RESOURCE);
    s->vsm_active_buf      = gpu_create_structured_buffer(gpu, "VSM Active Pages",  kVsmMaxPhysPages, sizeof(uint32_t) * 4, BIND_UNORDERED_ACCESS | BIND_SHADER_RESOURCE);
    s->vsm_counter_buf     = gpu_create_structured_buffer(gpu, "VSM Alloc Counter", 2, sizeof(uint32_t), BIND_UNORDERED_ACCESS);
    s->vsm_indirect_buf    = gpu_create_structured_buffer(gpu, "VSM Indirect Args", kVsmMaxBatches * 5, sizeof(uint32_t), BIND_UNORDERED_ACCESS | BIND_INDIRECT_DRAW_ARGS);
    s->vsm_caster_mask_buf = gpu_create_structured_buffer(gpu, "VSM Caster Mask",   kVsmCasterMaskWords, sizeof(uint32_t), BIND_SHADER_RESOURCE);
    s->vsm_casters_buf     = gpu_create_structured_buffer(gpu, "VSM Casters",       kVsmMaxCasters, sizeof(VsmCasterGPU), BIND_SHADER_RESOURCE);
    s->vsm_batches_buf     = gpu_create_structured_buffer(gpu, "VSM Batches",       kVsmMaxBatches, sizeof(VsmBatchDescGPU), BIND_SHADER_RESOURCE);
    s->vsm_pairs_buf       = gpu_create_structured_buffer(gpu, "VSM Pairs",         kVsmMaxPairs, sizeof(uint32_t) * 2, BIND_UNORDERED_ACCESS | BIND_SHADER_RESOURCE);
    s->vsm_batch_bases_buf = gpu_create_structured_buffer(gpu, "VSM Batch Bases",   kVsmMaxBatches, sizeof(uint32_t), BIND_UNORDERED_ACCESS | BIND_SHADER_RESOURCE);

    s->shadow_cb     = gpu_create_dynamic_buffer(gpu, "Shadow CB",     sizeof(ShadowCB),    BIND_UNIFORM_BUFFER);
    s->vsm_alloc_cb  = gpu_create_dynamic_buffer(gpu, "VSM Alloc CB",  sizeof(VsmAllocCB),  BIND_UNIFORM_BUFFER);
    s->vsm_mark_cb   = gpu_create_dynamic_buffer(gpu, "VSM Mark CB",   sizeof(VsmMarkCB),   BIND_UNIFORM_BUFFER);
    s->vsm_render_cb = gpu_create_dynamic_buffer(gpu, "VSM Render CB", sizeof(VsmRenderCB), BIND_UNIFORM_BUFFER);
    s->vol_shadow_cb = gpu_create_dynamic_buffer(gpu, "VolShadow CB",  sizeof(VolShadowCB), BIND_UNIFORM_BUFFER);

    LayoutElement mesh_layout[] = {
        {0, 0, 3, VT_FLOAT32, false, offsetof(Vertex, pos),     sizeof(Vertex)},
        {1, 0, 3, VT_FLOAT32, false, offsetof(Vertex, normal),  sizeof(Vertex)},
        {2, 0, 4, VT_FLOAT32, false, offsetof(Vertex, tangent), sizeof(Vertex)},
        {3, 0, 2, VT_FLOAT32, false, offsetof(Vertex, uv),      sizeof(Vertex)},
    };
    LayoutElement classic_inst_layout[] = {
        {0, 0, 3, VT_FLOAT32, false, offsetof(Vertex, pos),     sizeof(Vertex)},
        {1, 0, 3, VT_FLOAT32, false, offsetof(Vertex, normal),  sizeof(Vertex)},
        {2, 0, 4, VT_FLOAT32, false, offsetof(Vertex, tangent), sizeof(Vertex)},
        {3, 0, 2, VT_FLOAT32, false, offsetof(Vertex, uv),      sizeof(Vertex)},
        {4, 1, 4, VT_FLOAT32, false,  0, sizeof(float4x4), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {5, 1, 4, VT_FLOAT32, false, 16, sizeof(float4x4), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {6, 1, 4, VT_FLOAT32, false, 32, sizeof(float4x4), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {7, 1, 4, VT_FLOAT32, false, 48, sizeof(float4x4), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
    };
    ImmutableSamplerDesc mesh_samp[] = {{SHADER_TYPE_PIXEL, "g_sampler", samp.linear_wrap_aniso}};

    {
        auto vs = gpu_load_shader(gpu, "shadow.hlsl", "VSMain", SHADER_TYPE_VERTEX);
        auto ps = gpu_load_shader(gpu, "shadow.hlsl", "PSMain", SHADER_TYPE_PIXEL);
        if (!vs || !ps) return false;
        ShaderResourceVariableDesc vars[] = {{SHADER_TYPE_PIXEL, "g_albedo_alpha", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE}};
        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "Classic Shadow PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.PSODesc.ResourceLayout.Variables = vars;
        ci.PSODesc.ResourceLayout.NumVariables = 1;
        ci.PSODesc.ResourceLayout.ImmutableSamplers = mesh_samp;
        ci.PSODesc.ResourceLayout.NumImmutableSamplers = 1;
        ci.pVS = vs; ci.pPS = ps;
        ci.GraphicsPipeline.NumRenderTargets = 0;
        ci.GraphicsPipeline.DSVFormat = TEX_FORMAT_D32_FLOAT;
        ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_BACK;
        ci.GraphicsPipeline.RasterizerDesc.FrontCounterClockwise = true;
        ci.GraphicsPipeline.RasterizerDesc.DepthBias = 2;
        ci.GraphicsPipeline.RasterizerDesc.SlopeScaledDepthBias = 1.5f;
        ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthWriteEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthFunc = COMPARISON_FUNC_LESS;
        ci.GraphicsPipeline.InputLayout.LayoutElements = classic_inst_layout;
        ci.GraphicsPipeline.InputLayout.NumElements = 8;
        gpu->device->CreateGraphicsPipelineState(ci, &s->shadow_pso);
        if (!s->shadow_pso) return false;
        s->shadow_pso->GetStaticVariableByName(SHADER_TYPE_VERTEX, "ShadowCB")->Set(s->shadow_cb);
        s->shadow_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL,  "ShadowCB")->Set(s->shadow_cb);
    }

    {
        auto cs = gpu_load_shader(gpu, "vsm_clear.hlsl", "CSMain", SHADER_TYPE_COMPUTE);
        if (!cs) return false;
        ComputePipelineStateCreateInfo ci;
        ci.PSODesc.Name = "VSM Clear PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_COMPUTE;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
        ci.pCS = cs;
        gpu->device->CreateComputePipelineState(ci, &s->vsm_clear_pso);
        if (!s->vsm_clear_pso) return false;
        s->vsm_clear_pso->CreateShaderResourceBinding(&s->vsm_clear_srb, true);
        s->vsm_clear_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "VsmAllocCB")->Set(s->vsm_alloc_cb);
        s->vsm_clear_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_page_request")->Set(s->vsm_req_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_clear_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_page_table")->Set(s->vsm_table_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_clear_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_alloc_counter")->Set(s->vsm_counter_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
    }

    {
        auto cs = gpu_load_shader(gpu, "vsm_mark.hlsl", "CSMain", SHADER_TYPE_COMPUTE);
        if (!cs) return false;
        ComputePipelineStateCreateInfo ci;
        ci.PSODesc.Name = "VSM Mark PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_COMPUTE;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
        ci.pCS = cs;
        gpu->device->CreateComputePipelineState(ci, &s->vsm_mark_pso);
        if (!s->vsm_mark_pso) return false;
    }

    {
        auto cs = gpu_load_shader(gpu, "vsm_alloc.hlsl", "CSMain", SHADER_TYPE_COMPUTE);
        if (!cs) return false;
        ComputePipelineStateCreateInfo ci;
        ci.PSODesc.Name = "VSM Alloc PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_COMPUTE;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
        ci.pCS = cs;
        gpu->device->CreateComputePipelineState(ci, &s->vsm_alloc_pso);
        if (!s->vsm_alloc_pso) return false;
        s->vsm_alloc_pso->CreateShaderResourceBinding(&s->vsm_alloc_srb, true);
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "VsmAllocCB")->Set(s->vsm_alloc_cb);
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_page_request")->Set(s->vsm_req_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_casters")->Set(s->vsm_casters_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_batches")->Set(s->vsm_batches_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_page_table")->Set(s->vsm_table_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_active_pages")->Set(s->vsm_active_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_alloc_counter")->Set(s->vsm_counter_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_vsm_pairs")->Set(s->vsm_pairs_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_batch_bases")->Set(s->vsm_batch_bases_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_indirect_args")->Set(s->vsm_indirect_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
    }

    {
        auto vs = gpu_load_shader(gpu, "vsm_render.hlsl", "VSMain", SHADER_TYPE_VERTEX);
        auto ps = gpu_load_shader(gpu, "vsm_render.hlsl", "PSMain", SHADER_TYPE_PIXEL);
        if (!vs || !ps) return false;
        ShaderResourceVariableDesc vars[] = {
            {SHADER_TYPE_VERTEX, "g_active_pages", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_casters",      SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_vsm_pairs",    SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_batch_bases",  SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_albedo_alpha", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
        };
        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "VSM Render PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.PSODesc.ResourceLayout.Variables = vars;
        ci.PSODesc.ResourceLayout.NumVariables = 5;
        ci.PSODesc.ResourceLayout.ImmutableSamplers = mesh_samp;
        ci.PSODesc.ResourceLayout.NumImmutableSamplers = 1;
        ci.pVS = vs; ci.pPS = ps;
        ci.GraphicsPipeline.NumRenderTargets = 0;
        ci.GraphicsPipeline.DSVFormat = TEX_FORMAT_D32_FLOAT;
        ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_BACK;
        ci.GraphicsPipeline.RasterizerDesc.FrontCounterClockwise = true;
        ci.GraphicsPipeline.RasterizerDesc.DepthBias = 1;
        ci.GraphicsPipeline.RasterizerDesc.SlopeScaledDepthBias = 1.0f;
        ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthWriteEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthFunc = COMPARISON_FUNC_LESS;
        ci.GraphicsPipeline.InputLayout.LayoutElements = mesh_layout;
        ci.GraphicsPipeline.InputLayout.NumElements = 4;
        gpu->device->CreateGraphicsPipelineState(ci, &s->vsm_render_pso);
        if (!s->vsm_render_pso) return false;
        s->vsm_render_pso->GetStaticVariableByName(SHADER_TYPE_VERTEX, "VsmRenderCB")->Set(s->vsm_render_cb);
        s->vsm_render_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL,  "VsmRenderCB")->Set(s->vsm_render_cb);
    }

    {
        auto vs = gpu_load_shader(gpu, "vol_shadow.hlsl", "VSMain", SHADER_TYPE_VERTEX);
        auto ps = gpu_load_shader(gpu, "vol_shadow.hlsl", "PSMain", SHADER_TYPE_PIXEL);
        if (!vs || !ps) return false;
        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "Volumetric Shadow PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.pVS = vs; ci.pPS = ps;
        ci.GraphicsPipeline.NumRenderTargets = 1;
        ci.GraphicsPipeline.RTVFormats[0] = TEX_FORMAT_RGBA16_FLOAT;
        ci.GraphicsPipeline.DSVFormat = TEX_FORMAT_UNKNOWN;
        ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_NONE;
        ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = false;
        auto& rt0 = ci.GraphicsPipeline.BlendDesc.RenderTargets[0];
        rt0.BlendEnable    = true;
        rt0.SrcBlend       = BLEND_FACTOR_ONE;
        rt0.DestBlend      = BLEND_FACTOR_ONE;
        rt0.SrcBlendAlpha  = BLEND_FACTOR_ONE;
        rt0.DestBlendAlpha = BLEND_FACTOR_ONE;
        gpu->device->CreateGraphicsPipelineState(ci, &s->vol_shadow_pso);
        if (!s->vol_shadow_pso) return false;
        s->vol_shadow_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL, "VolShadowCB")->Set(s->vol_shadow_cb);
        s->vol_shadow_pso->CreateShaderResourceBinding(&s->vol_shadow_srb, true);
    }

    return true;
}

void shadows_shutdown(ShadowSystem* s) {
    s->classic_srbs.clear();
    s->vsm_srbs.clear();
    s->vsm_clear_srb.Release();
    s->vsm_mark_srb.Release();
    s->vsm_alloc_srb.Release();
    s->vol_shadow_srb.Release();
    s->shadow_pso.Release();
    s->vsm_clear_pso.Release();
    s->vsm_mark_pso.Release();
    s->vsm_alloc_pso.Release();
    s->vsm_render_pso.Release();
    s->vol_shadow_pso.Release();
    s->shadow_cb.Release();
    s->vsm_alloc_cb.Release();
    s->vsm_mark_cb.Release();
    s->vsm_render_cb.Release();
    s->vol_shadow_cb.Release();
    s->classic_inst_vb.Release();
    s->vsm_req_buf.Release();
    s->vsm_table_buf.Release();
    s->vsm_active_buf.Release();
    s->vsm_counter_buf.Release();
    s->vsm_indirect_buf.Release();
    s->vsm_caster_mask_buf.Release();
    s->vsm_casters_buf.Release();
    s->vsm_batches_buf.Release();
    s->vsm_pairs_buf.Release();
    s->vsm_batch_bases_buf.Release();
    s->shadow_map.Release();
    s->vsm_pool.Release();
    s->vol_shadow_map.Release();
}

void shadows_invalidate_srbs(ShadowSystem* s) {
    s->classic_srbs.clear();
    s->vsm_srbs.clear();
}

void shadows_bind_depth(ShadowSystem* s, ITextureView* depth_srv) {
    if (!s->vsm_mark_pso || !depth_srv) return;
    s->vsm_mark_srb.Release();
    s->vsm_mark_pso->CreateShaderResourceBinding(&s->vsm_mark_srb, true);
    s->vsm_mark_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "VsmMarkCB")->Set(s->vsm_mark_cb);
    s->vsm_mark_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_depth")->Set(depth_srv);
    s->vsm_mark_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_caster_mask")->Set(s->vsm_caster_mask_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
    s->vsm_mark_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_page_request")->Set(s->vsm_req_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
}

void shadows_compute_light_vp(
    float3 light_dir,
    double eye_x, double eye_y, double eye_z,
    float3 focus_rel, float radius, uint32_t snap_res, float min_depth_half,
    float4x4* out_light_vp, float* out_ray_len)
{
    // Quantize ortho half-extent to power-of-2 steps and snap light XY origin in double-precision
    // world space so shadow texels and VSM virtual page borders stay world-locked during pan/zoom.
    float r    = std::exp2(std::ceil(std::log2(std::max(radius, 32.0f))));
    float dist = std::max(r * 2.5f, min_depth_half);
    float zfar = dist * 2.0f;

    double ldx = light_dir.x, ldy = light_dir.y, ldz = light_dir.z;
    double ldl = std::sqrt(ldx * ldx + ldy * ldy + ldz * ldz);
    if (ldl > 1e-12) { ldx /= ldl; ldy /= ldl; ldz /= ldl; }
    else             { ldx = 0.0; ldy = 1.0; ldz = 0.0; }

    double fx  = -ldx, fy = -ldy, fz = -ldz;
    double upx = (std::fabs(ldy) < 0.99) ? 0.0 : 1.0;
    double upy = (std::fabs(ldy) < 0.99) ? 1.0 : 0.0;
    double upz = 0.0;

    double rx = fy * upz - fz * upy;
    double ry = fz * upx - fx * upz;
    double rz = fx * upy - fy * upx;
    double rl = std::sqrt(rx * rx + ry * ry + rz * rz);
    rx /= rl; ry /= rl; rz /= rl;

    double ux = ry * fz - rz * fy;
    double uy = rz * fx - rx * fz;
    double uz = rx * fy - ry * fx;

    double fwx    = eye_x + static_cast<double>(focus_rel.x);
    double fwy    = eye_y + static_cast<double>(focus_rel.y);
    double fwz    = eye_z + static_cast<double>(focus_rel.z);
    double proj_x = fwx * rx + fwy * ry + fwz * rz;
    double proj_y = fwx * ux + fwy * uy + fwz * uz;
    double proj_z = fwx * fx + fwy * fy + fwz * fz;

    double step   = (2.0 * static_cast<double>(r)) / static_cast<double>(std::max(snap_res, 1u));
    double snap_x = std::floor(proj_x / step + 0.5) * step;
    double snap_y = std::floor(proj_y / step + 0.5) * step;

    float tx = static_cast<float>(eye_x * rx + eye_y * ry + eye_z * rz - snap_x);
    float ty = static_cast<float>(eye_x * ux + eye_y * uy + eye_z * uz - snap_y);
    float tz = static_cast<float>(proj_z - static_cast<double>(dist) - (eye_x * fx + eye_y * fy + eye_z * fz));

    float4x4 lview(
        static_cast<float>(rx), static_cast<float>(ux), static_cast<float>(-fx), 0.0f,
        static_cast<float>(ry), static_cast<float>(uy), static_cast<float>(-fy), 0.0f,
        static_cast<float>(rz), static_cast<float>(uz), static_cast<float>(-fz), 0.0f,
        tx,                     ty,                     tz,                      1.0f
    );
    *out_light_vp = lview * mat_ortho_rh_zo(r, r, 1.0f, zfar);
    if (out_ray_len) *out_ray_len = zfar - 1.0f;
}

void shadows_render_classic(
    ShadowSystem* s, GpuContext* gpu, const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    const std::vector<std::vector<uint32_t>>& active_clusters_per_model,
    const float4x4& light_vp,
    float px_per_rad, float min_screen_px)
{
    std::vector<ClassicSortItem> items;
    items.reserve(models.size());
    for (size_t i = 0; i < models.size(); ++i) {
        const RenderModelInstance& inst = models[i];
        if (inst.mesh_id >= assets->meshes.size()) continue;
        const MeshAsset& mesh = assets->meshes[inst.mesh_id];
        if (!mesh.vb || !mesh.ib) continue;
        if (caster_below_screen_px(mesh.header, inst.model_rel, px_per_rad, min_screen_px)) continue;

        if (i < active_clusters_per_model.size() && !active_clusters_per_model[i].empty()) {
            for (uint32_t ci : active_clusters_per_model[i]) {
                const MeshCluster& c = mesh.clusters[ci];
                items.push_back({inst.trimsheet_id, inst.mesh_id, c.index_offset, c.index_count, static_cast<uint32_t>(i)});
            }
        } else {
            items.push_back({inst.trimsheet_id, inst.mesh_id, 0u, mesh.header.base_triangles * 3u, static_cast<uint32_t>(i)});
        }
    }

    std::vector<VsmBatchHost> batches;
    if (!items.empty()) {
        std::sort(items.begin(), items.end(), [](const ClassicSortItem& a, const ClassicSortItem& b) {
            if (a.trimsheet_id != b.trimsheet_id) return a.trimsheet_id < b.trimsheet_id;
            if (a.mesh_id      != b.mesh_id)      return a.mesh_id      < b.mesh_id;
            if (a.first_index  != b.first_index)  return a.first_index  < b.first_index;
            return a.index_count < b.index_count;
        });

        const size_t total = std::min<size_t>(items.size(), kVsmMaxCasters);
        std::vector<float4x4> mats;
        mats.reserve(total);

        for (size_t i = 0; i < total; ++i) {
            const auto& it = items[i];
            mats.push_back(models[it.model_idx].model_rel);
            if (!batches.empty()) {
                auto& b = batches.back();
                if (b.trimsheet_id == it.trimsheet_id && b.mesh_id == it.mesh_id &&
                    b.first_index == it.first_index && b.index_count == it.index_count) {
                    b.caster_count += 1;
                    continue;
                }
            }
            batches.push_back({it.trimsheet_id, it.mesh_id, it.index_count, it.first_index, static_cast<uint32_t>(i), 1u});
        }

        // Upload and transition outside any active render pass.
        gpu->ctx->UpdateBuffer(
            s->classic_inst_vb, 0,
            static_cast<Uint64>(mats.size() * sizeof(float4x4)),
            mats.data(),
            RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        StateTransitionDesc vb_bar{s->classic_inst_vb, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_VERTEX_BUFFER, STATE_TRANSITION_FLAG_UPDATE_STATE};
        gpu->ctx->TransitionResourceStates(1, &vb_bar);
    }

    ITextureView* dsv = s->shadow_map->GetDefaultView(TEXTURE_VIEW_DEPTH_STENCIL);
    gpu->ctx->SetRenderTargets(0, nullptr, dsv, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->ClearDepthStencil(dsv, CLEAR_DEPTH_FLAG, 1.0f, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

    if (!batches.empty()) {
        {
            MapHelper<ShadowCB> cb(gpu->ctx, s->shadow_cb, MAP_WRITE, MAP_FLAG_DISCARD);
            cb->light_vp      = light_vp;
            cb->shadow_params = float4{0.5f, 0.0f, 0.0f, 0.0f};
        }

        gpu->ctx->SetPipelineState(s->shadow_pso);
        uint32_t last_trim = UINT32_MAX;
        uint32_t last_mesh = UINT32_MAX;
        for (const auto& b : batches) {
            if (b.trimsheet_id != last_trim) {
                gpu->ctx->CommitShaderResources(get_classic_srb(s, assets, b.trimsheet_id), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
                last_trim = b.trimsheet_id;
            }
            const MeshAsset& mesh = assets->meshes[b.mesh_id];
            IBuffer* vbs[] = {mesh.vb, s->classic_inst_vb};
            Uint64   off[] = {0, static_cast<Uint64>(b.caster_start) * sizeof(float4x4)};
            gpu->ctx->SetVertexBuffers(0, 2, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
            if (b.mesh_id != last_mesh) {
                gpu->ctx->SetIndexBuffer(mesh.ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
                last_mesh = b.mesh_id;
            }
            DrawIndexedAttribs draw;
            draw.IndexType             = VT_UINT32;
            draw.NumIndices            = b.index_count;
            draw.NumInstances          = b.caster_count;
            draw.FirstIndexLocation    = b.first_index;
            draw.FirstInstanceLocation = 0;
            draw.Flags                 = DRAW_FLAG_NONE;
            gpu->ctx->DrawIndexed(draw);
        }
    }
    gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
    StateTransitionDesc smap_bar{s->shadow_map, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_SHADER_RESOURCE, STATE_TRANSITION_FLAG_UPDATE_STATE};
    gpu->ctx->TransitionResourceStates(1, &smap_bar);
}

void shadows_render_vsm(
    ShadowSystem* s, GpuContext* gpu, const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    const std::vector<std::vector<uint32_t>>& active_clusters_per_model,
    const float4x4& inv_vp, const float4x4& light_vp,
    uint32_t fb_w, uint32_t fb_h, uint32_t vsm_vpages,
    float px_per_rad, float min_screen_px)
{
    if (!s->vsm_mark_srb) return;
    uint32_t total_vpages = vsm_vpages * vsm_vpages;

    std::array<uint32_t, kVsmCasterMaskWords> caster_mask{};
    std::vector<VsmSortItem>                  items;
    items.reserve(models.size());

    float all_min_u = 1.0f, all_min_v = 1.0f, all_max_u = 0.0f, all_max_v = 0.0f;
    const float vpages_f = static_cast<float>(vsm_vpages);
    const float pcf_pad  = 2.0f / (vpages_f * 128.0f);

    for (size_t i = 0; i < models.size(); ++i) {
        const RenderModelInstance& inst = models[i];
        if (inst.mesh_id >= assets->meshes.size()) continue;
        const MeshAsset& mesh = assets->meshes[inst.mesh_id];
        if (!mesh.vb || !mesh.ib) continue;

        const MeshHeader& h = mesh.header;
        if (caster_below_screen_px(h, inst.model_rel, px_per_rad, min_screen_px)) continue;
        float4x4 mvp_l = inst.model_rel * light_vp;
        float min_u =  1e9f, min_v =  1e9f, min_z =  1e9f;
        float max_u = -1e9f, max_v = -1e9f, max_z = -1e9f;
        for (int c = 0; c < 8; ++c) {
            float4 corner{
                (c & 1) ? h.bounds_max[0] : h.bounds_min[0],
                (c & 2) ? h.bounds_max[1] : h.bounds_min[1],
                (c & 4) ? h.bounds_max[2] : h.bounds_min[2],
                1.0f
            };
            float4 lp    = corner * mvp_l;
            float  inv_w = 1.0f / lp.w;
            float  u     = (lp.x * inv_w) * 0.5f + 0.5f;
            float  v     = 0.5f - (lp.y * inv_w) * 0.5f;
            float  z     = lp.z * inv_w;
            min_u = std::min(min_u, u); max_u = std::max(max_u, u);
            min_v = std::min(min_v, v); max_v = std::max(max_v, v);
            min_z = std::min(min_z, z); max_z = std::max(max_z, z);
        }

        if (max_u < 0.0f || min_u >= 1.0f || max_v < 0.0f || min_v >= 1.0f || max_z < 0.0f || min_z > 1.0f) {
            continue;
        }

        const uint32_t vx0 = static_cast<uint32_t>(std::clamp(static_cast<int>(std::floor((min_u - pcf_pad) * vpages_f)), 0, static_cast<int>(vsm_vpages) - 1));
        const uint32_t vx1 = static_cast<uint32_t>(std::clamp(static_cast<int>(std::floor((max_u + pcf_pad) * vpages_f)), 0, static_cast<int>(vsm_vpages) - 1));
        const uint32_t vy0 = static_cast<uint32_t>(std::clamp(static_cast<int>(std::floor((min_v - pcf_pad) * vpages_f)), 0, static_cast<int>(vsm_vpages) - 1));
        const uint32_t vy1 = static_cast<uint32_t>(std::clamp(static_cast<int>(std::floor((max_v + pcf_pad) * vpages_f)), 0, static_cast<int>(vsm_vpages) - 1));

        for (uint32_t vy = vy0; vy <= vy1; ++vy) {
            uint32_t row = vy * vsm_vpages;
            for (uint32_t vx = vx0; vx <= vx1; ++vx) {
                uint32_t idx = row + vx;
                caster_mask[idx >> 5] |= (1u << (idx & 31u));
            }
        }

        all_min_u = std::min(all_min_u, static_cast<float>(vx0) / vpages_f);
        all_min_v = std::min(all_min_v, static_cast<float>(vy0) / vpages_f);
        all_max_u = std::max(all_max_u, static_cast<float>(vx1 + 1u) / vpages_f);
        all_max_v = std::max(all_max_v, static_cast<float>(vy1 + 1u) / vpages_f);

        if (i < active_clusters_per_model.size() && !active_clusters_per_model[i].empty()) {
            for (uint32_t ci : active_clusters_per_model[i]) {
                const MeshCluster& cl = mesh.clusters[ci];
                items.push_back({inst.trimsheet_id, inst.mesh_id, cl.index_offset, cl.index_count, mvp_l, {vx0, vy0, vx1, vy1}});
            }
        } else {
            items.push_back({inst.trimsheet_id, inst.mesh_id, 0u, h.base_triangles * 3u, mvp_l, {vx0, vy0, vx1, vy1}});
        }
    }

    // Group casters into instanced mesh/trim batches
    std::sort(items.begin(), items.end(), [](const VsmSortItem& a, const VsmSortItem& b) {
        if (a.trimsheet_id != b.trimsheet_id) return a.trimsheet_id < b.trimsheet_id;
        if (a.mesh_id      != b.mesh_id)      return a.mesh_id      < b.mesh_id;
        if (a.first_index  != b.first_index)  return a.first_index  < b.first_index;
        return a.index_count < b.index_count;
    });

    const size_t total_casters = std::min<size_t>(items.size(), kVsmMaxCasters);
    std::vector<VsmCasterGPU>    casters_gpu;
    std::vector<VsmBatchDescGPU> batches_gpu;
    std::vector<VsmBatchHost>    batches_host;
    casters_gpu.reserve(total_casters);

    for (size_t i = 0; i < total_casters; ++i) {
        const auto& it = items[i];
        if (!batches_host.empty()) {
            auto& bh = batches_host.back();
            if (bh.trimsheet_id == it.trimsheet_id && bh.mesh_id == it.mesh_id &&
                bh.first_index == it.first_index && bh.index_count == it.index_count) {
                bh.caster_count += 1;
                batches_gpu.back().caster_count += 1;
                casters_gpu.push_back({it.mvp_light, {it.rect[0], it.rect[1], it.rect[2], it.rect[3]}});
                continue;
            }
        }
        if (batches_host.size() >= kVsmMaxBatches) break;
        const uint32_t c_start = static_cast<uint32_t>(casters_gpu.size());
        casters_gpu.push_back({it.mvp_light, {it.rect[0], it.rect[1], it.rect[2], it.rect[3]}});
        batches_host.push_back({it.trimsheet_id, it.mesh_id, it.index_count, it.first_index, c_start, 1u});
        batches_gpu.push_back({it.index_count, it.first_index, c_start, 1u});
    }

    // Explicit UAV barriers prevent cross-frame WAR/WAW overlap on persistent-UAV buffers
    StateTransitionDesc pre_clear_bars[] = {
        {s->vsm_req_buf,     RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE},
        {s->vsm_counter_buf, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE},
    };
    gpu->ctx->TransitionResourceStates(2, pre_clear_bars);

    {
        MapHelper<VsmAllocCB> cb(gpu->ctx, s->vsm_alloc_cb, MAP_WRITE, MAP_FLAG_DISCARD);
        cb->vsm_cfg[0] = vsm_vpages;
        cb->vsm_cfg[1] = kVsmPhysPerSide;
        cb->vsm_cfg[2] = kVsmMaxPhysPages;
        cb->vsm_cfg[3] = static_cast<uint32_t>(batches_gpu.size());
        cb->vsm_lim[0] = kVsmMaxPairs;
        cb->vsm_lim[1] = 0;
        cb->vsm_lim[2] = 0;
        cb->vsm_lim[3] = 0;
    }
    gpu->ctx->SetPipelineState(s->vsm_clear_pso);
    gpu->ctx->CommitShaderResources(s->vsm_clear_srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->DispatchCompute(DispatchComputeAttribs{(total_vpages + 63) / 64, 1, 1});

    if (batches_host.empty() || casters_gpu.empty()) {
        StateTransitionDesc tbl_bar{s->vsm_table_buf, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_SHADER_RESOURCE, STATE_TRANSITION_FLAG_UPDATE_STATE};
        gpu->ctx->TransitionResourceStates(1, &tbl_bar);
        return;
    }

    gpu->ctx->UpdateBuffer(
        s->vsm_caster_mask_buf, 0,
        static_cast<Uint64>(caster_mask.size() * sizeof(uint32_t)),
        caster_mask.data(),
        RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->UpdateBuffer(
        s->vsm_casters_buf, 0,
        static_cast<Uint64>(casters_gpu.size() * sizeof(VsmCasterGPU)),
        casters_gpu.data(),
        RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->UpdateBuffer(
        s->vsm_batches_buf, 0,
        static_cast<Uint64>(batches_gpu.size() * sizeof(VsmBatchDescGPU)),
        batches_gpu.data(),
        RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

    StateTransitionDesc uav_req{s->vsm_req_buf, RESOURCE_STATE_UNORDERED_ACCESS, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_NONE};
    gpu->ctx->TransitionResourceStates(1, &uav_req);

    const float mark_pad = 4.0f / (vpages_f * 128.0f);
    float4 caster_uv{
        std::clamp(all_min_u - mark_pad, 0.0f, 1.0f),
        std::clamp(all_min_v - mark_pad, 0.0f, 1.0f),
        std::clamp(all_max_u + mark_pad, 0.0f, 1.0f),
        std::clamp(all_max_v + mark_pad, 0.0f, 1.0f)
    };

    const uint32_t kMarkStride = 1;
    {
        MapHelper<VsmMarkCB> cb(gpu->ctx, s->vsm_mark_cb, MAP_WRITE, MAP_FLAG_DISCARD);
        cb->inv_vp        = inv_vp;
        cb->light_vp      = light_vp;
        cb->screen_vsm[0] = fb_w;
        cb->screen_vsm[1] = fb_h;
        cb->screen_vsm[2] = vsm_vpages;
        cb->screen_vsm[3] = kMarkStride;
        cb->caster_uv     = caster_uv;
    }
    gpu->ctx->SetPipelineState(s->vsm_mark_pso);
    gpu->ctx->CommitShaderResources(s->vsm_mark_srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    uint32_t mx = ((fb_w + kMarkStride - 1) / kMarkStride + 7) / 8;
    uint32_t my = ((fb_h + kMarkStride - 1) / kMarkStride + 7) / 8;
    gpu->ctx->DispatchCompute(DispatchComputeAttribs{mx, my, 1});

    StateTransitionDesc uav_bars[] = {
        {s->vsm_req_buf,         RESOURCE_STATE_UNORDERED_ACCESS, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_NONE},
        {s->vsm_table_buf,       RESOURCE_STATE_UNORDERED_ACCESS, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_NONE},
        {s->vsm_counter_buf,     RESOURCE_STATE_UNORDERED_ACCESS, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_NONE},
        {s->vsm_pairs_buf,       RESOURCE_STATE_UNKNOWN,          RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE},
        {s->vsm_batch_bases_buf, RESOURCE_STATE_UNKNOWN,          RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE},
        {s->vsm_indirect_buf,    RESOURCE_STATE_UNKNOWN,          RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE},
    };
    gpu->ctx->TransitionResourceStates(6, uav_bars);

    gpu->ctx->SetPipelineState(s->vsm_alloc_pso);
    gpu->ctx->CommitShaderResources(s->vsm_alloc_srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->DispatchCompute(DispatchComputeAttribs{1, 1, 1});

    StateTransitionDesc pre_render_bars[] = {
        {s->vsm_active_buf,      RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_SHADER_RESOURCE,   STATE_TRANSITION_FLAG_UPDATE_STATE},
        {s->vsm_pairs_buf,       RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_SHADER_RESOURCE,   STATE_TRANSITION_FLAG_UPDATE_STATE},
        {s->vsm_batch_bases_buf, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_SHADER_RESOURCE,   STATE_TRANSITION_FLAG_UPDATE_STATE},
        {s->vsm_indirect_buf,    RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_INDIRECT_ARGUMENT, STATE_TRANSITION_FLAG_UPDATE_STATE},
    };
    gpu->ctx->TransitionResourceStates(4, pre_render_bars);

    ITextureView* sdsv = s->vsm_pool->GetDefaultView(TEXTURE_VIEW_DEPTH_STENCIL);
    gpu->ctx->SetRenderTargets(0, nullptr, sdsv, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->ClearDepthStencil(sdsv, CLEAR_DEPTH_FLAG, 1.0f, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->SetPipelineState(s->vsm_render_pso);

    uint32_t last_mesh = UINT32_MAX;
    for (size_t bi = 0; bi < batches_host.size(); ++bi) {
        const auto& b = batches_host[bi];
        {
            MapHelper<VsmRenderCB> cb(gpu->ctx, s->vsm_render_cb, MAP_WRITE, MAP_FLAG_DISCARD);
            cb->vsm_params = float4{vpages_f, static_cast<float>(kVsmPhysPerSide), 0.5f, static_cast<float>(bi)};
        }
        // Always commit SRB after MAP_FLAG_DISCARD on VsmRenderCB so Vulkan updates its dynamic buffer offset.
        gpu->ctx->CommitShaderResources(get_vsm_srb(s, assets, b.trimsheet_id), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        if (b.mesh_id != last_mesh) {
            const MeshAsset& mesh = assets->meshes[b.mesh_id];
            IBuffer* vbs[] = {mesh.vb};
            Uint64   off[] = {0};
            gpu->ctx->SetVertexBuffers(0, 1, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
            gpu->ctx->SetIndexBuffer(mesh.ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            last_mesh = b.mesh_id;
        }

        DrawIndexedIndirectAttribs idraw;
        idraw.IndexType                        = VT_UINT32;
        idraw.pAttribsBuffer                   = s->vsm_indirect_buf;
        idraw.DrawArgsOffset                   = static_cast<Uint64>(bi) * sizeof(uint32_t) * 5u;
        idraw.Flags                            = DRAW_FLAG_NONE;
        idraw.AttribsBufferStateTransitionMode = RESOURCE_STATE_TRANSITION_MODE_VERIFY;
        gpu->ctx->DrawIndexedIndirect(idraw);
    }

    gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);

    // Transition VSM outputs to SRV outside the HDR render pass.
    StateTransitionDesc post_vsm_bars[] = {
        {s->vsm_table_buf, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_SHADER_RESOURCE, STATE_TRANSITION_FLAG_UPDATE_STATE},
        {s->vsm_pool,      RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_SHADER_RESOURCE, STATE_TRANSITION_FLAG_UPDATE_STATE},
    };
    gpu->ctx->TransitionResourceStates(2, post_vsm_bars);
}

void shadows_render_volumes(
    ShadowSystem* s, GpuContext* gpu,
    const float4x4& light_vp, float light_ray_len,
    const std::vector<RenderVolumeCone>& volumes, bool enabled)
{
    ITextureView* rtv = s->vol_shadow_map->GetDefaultView(TEXTURE_VIEW_RENDER_TARGET);
    gpu->ctx->SetRenderTargets(1, &rtv, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    const float zero4[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    gpu->ctx->ClearRenderTarget(rtv, zero4, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

    if (enabled && !volumes.empty()) {
        float4x4 inv_light_vp = light_vp.Inverse();
        gpu->ctx->SetPipelineState(s->vol_shadow_pso);
        gpu->ctx->CommitShaderResources(s->vol_shadow_srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

        for (const auto& cone : volumes) {
            if (cone.shadow_density <= 0.0f) continue;
            float4x4 cm = volume_model_matrix(cone);
            {
                MapHelper<VolShadowCB> cb(gpu->ctx, s->vol_shadow_cb, MAP_WRITE, MAP_FLAG_DISCARD);
                cb->light_ndc_to_cone = inv_light_vp * cm.Inverse();
                cb->vol_params        = float4{cone.shadow_density, cone.axial_pow * 0.55f, 0.16f, light_ray_len};
            }
            gpu->ctx->Draw(DrawAttribs{3, DRAW_FLAG_NONE});
        }
    }
    gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
    StateTransitionDesc vol_bar{s->vol_shadow_map, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_SHADER_RESOURCE, STATE_TRANSITION_FLAG_UPDATE_STATE};
    gpu->ctx->TransitionResourceStates(1, &vol_bar);
}

} // namespace rts
