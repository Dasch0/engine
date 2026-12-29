#include "render/shadows.h"
#include "render/volumes.h"

#include <algorithm>
#include <cmath>

namespace rts {

using namespace Diligent;

namespace {

struct ShadowCB {
    float4x4 light_vp;
    float4   shadow_params;
};

struct VsmAllocCB {
    uint32_t vsm_cfg[4];
};

struct VsmMarkCB {
    float4x4 inv_vp;
    float4x4 light_vp;
    uint32_t screen_vsm[4];
    float4   caster_uv;
};

struct VsmRenderCB {
    float4x4 light_vp;
    float4   vsm_params;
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
    ITexture* tex = (trim_id < assets->trimsheets.size()) ? assets->trimsheets[trim_id].albedo_alpha.RawPtr() : nullptr;
    if (tex) srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_albedo_alpha")->Set(tex->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    auto* raw = srb.RawPtr();
    s->vsm_srbs[trim_id] = std::move(srb);
    return raw;
}

} // namespace

bool shadows_init(ShadowSystem* s, GpuContext* gpu) {
    GpuSamplers samp = gpu_default_samplers();

    s->shadow_map     = gpu_create_texture_2d(gpu, "Classic Shadow Map", kShadowMapSize, kShadowMapSize, TEX_FORMAT_D32_FLOAT, BIND_DEPTH_STENCIL | BIND_SHADER_RESOURCE);
    s->vsm_pool       = gpu_create_texture_2d(gpu, "VSM Physical Pool", kVsmPoolSize, kVsmPoolSize, TEX_FORMAT_D32_FLOAT, BIND_DEPTH_STENCIL | BIND_SHADER_RESOURCE);
    s->vol_shadow_map = gpu_create_texture_2d(gpu, "Volumetric Shadow Map", kVolShadowSize, kVolShadowSize, TEX_FORMAT_RGBA16_FLOAT, BIND_RENDER_TARGET | BIND_SHADER_RESOURCE);

    s->vsm_req_buf      = gpu_create_structured_buffer(gpu, "VSM Page Requests", kVsmMaxVirtPages, sizeof(uint32_t), BIND_UNORDERED_ACCESS | BIND_SHADER_RESOURCE);
    s->vsm_table_buf    = gpu_create_structured_buffer(gpu, "VSM Page Table",    kVsmMaxVirtPages, sizeof(uint32_t), BIND_UNORDERED_ACCESS | BIND_SHADER_RESOURCE);
    s->vsm_active_buf   = gpu_create_structured_buffer(gpu, "VSM Active Pages",  kVsmMaxPhysPages, sizeof(uint32_t) * 4, BIND_UNORDERED_ACCESS | BIND_SHADER_RESOURCE);
    s->vsm_counter_buf  = gpu_create_structured_buffer(gpu, "VSM Alloc Counter", 2, sizeof(uint32_t), BIND_UNORDERED_ACCESS);
    s->vsm_indirect_buf = gpu_create_structured_buffer(gpu, "VSM Indirect Args", 5, sizeof(uint32_t), BIND_UNORDERED_ACCESS | BIND_INDIRECT_DRAW_ARGS);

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
        ci.GraphicsPipeline.InputLayout.LayoutElements = mesh_layout;
        ci.GraphicsPipeline.InputLayout.NumElements = 4;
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
        s->vsm_clear_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_indirect_args")->Set(s->vsm_indirect_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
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
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_page_table")->Set(s->vsm_table_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_active_pages")->Set(s->vsm_active_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_alloc_counter")->Set(s->vsm_counter_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        s->vsm_alloc_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_indirect_args")->Set(s->vsm_indirect_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
    }

    {
        auto vs = gpu_load_shader(gpu, "vsm_render.hlsl", "VSMain", SHADER_TYPE_VERTEX);
        auto ps = gpu_load_shader(gpu, "vsm_render.hlsl", "PSMain", SHADER_TYPE_PIXEL);
        if (!vs || !ps) return false;
        ShaderResourceVariableDesc vars[] = {
            {SHADER_TYPE_VERTEX, "g_active_pages", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_albedo_alpha", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
        };
        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "VSM Render PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.PSODesc.ResourceLayout.Variables = vars;
        ci.PSODesc.ResourceLayout.NumVariables = 2;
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
    s->vsm_req_buf.Release();
    s->vsm_table_buf.Release();
    s->vsm_active_buf.Release();
    s->vsm_counter_buf.Release();
    s->vsm_indirect_buf.Release();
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
    s->vsm_mark_srb->GetVariableByName(SHADER_TYPE_COMPUTE, "g_page_request")->Set(s->vsm_req_buf->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
}

void shadows_compute_light_vp(
    float3 light_dir, float3 focus_rel, float radius, float4x4* out_light_vp, float* out_ray_len)
{
    float r       = std::max(radius, 32.0f);
    float dist    = r * 2.2f;
    float zfar    = dist * 2.0f;
    float3 ldir   = normalize(light_dir);
    float3 up     = (std::fabs(ldir.y) < 0.99f) ? float3{0.0f, 1.0f, 0.0f} : float3{1.0f, 0.0f, 0.0f};
    float3 lpos   = focus_rel + ldir * dist;
    *out_light_vp = mat_look_at_rh(lpos, focus_rel, up) * mat_ortho_rh_zo(r, r, 1.0f, zfar);
    if (out_ray_len) *out_ray_len = zfar - 1.0f;
}

void shadows_render_classic(
    ShadowSystem* s, GpuContext* gpu, const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    const std::vector<std::vector<uint32_t>>& active_clusters_per_model,
    const float4x4& light_vp)
{
    ITextureView* dsv = s->shadow_map->GetDefaultView(TEXTURE_VIEW_DEPTH_STENCIL);
    gpu->ctx->SetRenderTargets(0, nullptr, dsv, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->ClearDepthStencil(dsv, CLEAR_DEPTH_FLAG, 1.0f, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->SetPipelineState(s->shadow_pso);

    for (size_t i = 0; i < models.size(); ++i) {
        const RenderModelInstance& inst = models[i];
        if (inst.mesh_id >= assets->meshes.size()) continue;
        const MeshAsset& mesh = assets->meshes[inst.mesh_id];
        if (!mesh.vb || !mesh.ib) continue;

        {
            MapHelper<ShadowCB> cb(gpu->ctx, s->shadow_cb, MAP_WRITE, MAP_FLAG_DISCARD);
            cb->light_vp      = inst.model_rel * light_vp;
            cb->shadow_params = float4{0.5f, 0.0f, 0.0f, 0.0f};
        }
        gpu->ctx->CommitShaderResources(get_classic_srb(s, assets, inst.trimsheet_id), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        IBuffer* vbs[] = {mesh.vb};
        Uint64   off[] = {0};
        gpu->ctx->SetVertexBuffers(0, 1, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
        gpu->ctx->SetIndexBuffer(mesh.ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

        if (i < active_clusters_per_model.size() && !active_clusters_per_model[i].empty()) {
            for (uint32_t ci : active_clusters_per_model[i]) {
                const MeshCluster& c = mesh.clusters[ci];
                gpu->ctx->DrawIndexed(DrawIndexedAttribs{c.index_count, VT_UINT32, DRAW_FLAG_VERIFY_ALL, 1, c.index_offset});
            }
        } else {
            gpu->ctx->DrawIndexed(DrawIndexedAttribs{mesh.header.base_triangles * 3, VT_UINT32, DRAW_FLAG_VERIFY_ALL});
        }
    }
    gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
}

void shadows_render_vsm(
    ShadowSystem* s, GpuContext* gpu, const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    const float4x4& inv_vp, const float4x4& light_vp,
    uint32_t fb_w, uint32_t fb_h, uint32_t vsm_vpages)
{
    if (!s->vsm_mark_srb) return;
    uint32_t total_vpages = vsm_vpages * vsm_vpages;

    {
        MapHelper<VsmAllocCB> cb(gpu->ctx, s->vsm_alloc_cb, MAP_WRITE, MAP_FLAG_DISCARD);
        cb->vsm_cfg[0] = vsm_vpages;
        cb->vsm_cfg[1] = kVsmPhysPerSide;
        cb->vsm_cfg[2] = kVsmMaxPhysPages;
        cb->vsm_cfg[3] = 0;
    }
    gpu->ctx->SetPipelineState(s->vsm_clear_pso);
    gpu->ctx->CommitShaderResources(s->vsm_clear_srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->DispatchCompute(DispatchComputeAttribs{(total_vpages + 63) / 64, 1, 1});

    StateTransitionDesc uav_req{s->vsm_req_buf, RESOURCE_STATE_UNORDERED_ACCESS, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_NONE};
    gpu->ctx->TransitionResourceStates(1, &uav_req);

    float min_u = 1.0f, min_v = 1.0f, max_u = 0.0f, max_v = 0.0f;
    for (const auto& inst : models) {
        if (inst.mesh_id >= assets->meshes.size()) continue;
        const MeshHeader& h = assets->meshes[inst.mesh_id].header;
        float4x4 mvp_l = inst.model_rel * light_vp;
        for (int c = 0; c < 8; ++c) {
            float4 corner{
                (c & 1) ? h.bounds_max[0] : h.bounds_min[0],
                (c & 2) ? h.bounds_max[1] : h.bounds_min[1],
                (c & 4) ? h.bounds_max[2] : h.bounds_min[2],
                1.0f
            };
            float4 lp = corner * mvp_l;
            float  u  = (lp.x / lp.w) * 0.5f + 0.5f;
            float  v  = 0.5f - (lp.y / lp.w) * 0.5f;
            min_u = std::min(min_u, u); max_u = std::max(max_u, u);
            min_v = std::min(min_v, v); max_v = std::max(max_v, v);
        }
    }
    float pad = 1.0f / static_cast<float>(vsm_vpages);
    float4 caster_uv = (min_u <= max_u)
        ? float4{std::clamp(min_u - pad, 0.0f, 1.0f), std::clamp(min_v - pad, 0.0f, 1.0f),
                 std::clamp(max_u + pad, 0.0f, 1.0f), std::clamp(max_v + pad, 0.0f, 1.0f)}
        : float4{0.0f, 0.0f, 0.0f, 0.0f};

    const uint32_t kMarkStride = 2;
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
        {s->vsm_req_buf,      RESOURCE_STATE_UNORDERED_ACCESS, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_NONE},
        {s->vsm_table_buf,    RESOURCE_STATE_UNORDERED_ACCESS, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_NONE},
        {s->vsm_counter_buf,  RESOURCE_STATE_UNORDERED_ACCESS, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_NONE},
        {s->vsm_indirect_buf, RESOURCE_STATE_UNORDERED_ACCESS, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_NONE},
    };
    gpu->ctx->TransitionResourceStates(4, uav_bars);

    gpu->ctx->SetPipelineState(s->vsm_alloc_pso);
    gpu->ctx->CommitShaderResources(s->vsm_alloc_srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->DispatchCompute(DispatchComputeAttribs{(total_vpages + 63) / 64, 1, 1});

    ITextureView* sdsv = s->vsm_pool->GetDefaultView(TEXTURE_VIEW_DEPTH_STENCIL);
    gpu->ctx->SetRenderTargets(0, nullptr, sdsv, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->ClearDepthStencil(sdsv, CLEAR_DEPTH_FLAG, 1.0f, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->SetPipelineState(s->vsm_render_pso);

    for (const auto& inst : models) {
        if (inst.mesh_id >= assets->meshes.size()) continue;
        const MeshAsset& mesh = assets->meshes[inst.mesh_id];
        if (!mesh.vb || !mesh.ib) continue;

        // Patch bytes 0..3 (IndexCount) per mesh while preserving GPU-allocated InstanceCount in bytes 4..7
        uint32_t idx_count = mesh.header.base_triangles * 3;
        gpu->ctx->UpdateBuffer(s->vsm_indirect_buf, 0, sizeof(uint32_t), &idx_count, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

        {
            MapHelper<VsmRenderCB> cb(gpu->ctx, s->vsm_render_cb, MAP_WRITE, MAP_FLAG_DISCARD);
            cb->light_vp   = inst.model_rel * light_vp;
            cb->vsm_params = float4{static_cast<float>(vsm_vpages), static_cast<float>(kVsmPhysPerSide), 0.5f, 0.0f};
        }
        gpu->ctx->CommitShaderResources(get_vsm_srb(s, assets, inst.trimsheet_id), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        IBuffer* vbs[] = {mesh.vb};
        Uint64   off[] = {0};
        gpu->ctx->SetVertexBuffers(0, 1, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
        gpu->ctx->SetIndexBuffer(mesh.ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

        DrawIndexedIndirectAttribs idraw;
        idraw.IndexType                        = VT_UINT32;
        idraw.pAttribsBuffer                   = s->vsm_indirect_buf;
        idraw.Flags                            = DRAW_FLAG_VERIFY_ALL;
        idraw.AttribsBufferStateTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        gpu->ctx->DrawIndexedIndirect(idraw);
    }

    gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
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
            gpu->ctx->Draw(DrawAttribs{3, DRAW_FLAG_VERIFY_ALL});
        }
    }
    gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
}

} // namespace rts
