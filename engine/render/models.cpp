#include "render/models.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace rts {

using namespace Diligent;

namespace {

struct PrepassCB {
    float4x4 mvp;
    float4   prepass_params;
};

struct ModelFrameCB {
    float4x4 mvp;
    float4x4 model;
    float4x4 light_vp;
    float4   light_dir;
    float4   params;
    float4   pbr_params;
    float4   screen_params;
};

IShaderResourceBinding* get_prepass_srb(ModelRenderer* m, const AssetStore* assets, uint32_t trim_id) {
    auto it = m->prepass_srbs.find(trim_id);
    if (it != m->prepass_srbs.end()) return it->second;
    RefCntAutoPtr<IShaderResourceBinding> srb;
    m->prepass_pso->CreateShaderResourceBinding(&srb, true);
    if (trim_id < assets->trimsheets.size() && assets->trimsheets[trim_id].albedo_alpha) {
        srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_albedo_alpha")->Set(
            assets->trimsheets[trim_id].albedo_alpha->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    }
    auto* raw = srb.RawPtr();
    m->prepass_srbs[trim_id] = std::move(srb);
    return raw;
}

IShaderResourceBinding* get_pbr_srb(
    ModelRenderer* m, const AssetStore* assets, const ShadowSystem* shadows,
    ITextureView* ao_view, uint32_t trim_id, bool use_vsm)
{
    auto& cache = use_vsm ? m->pbr_vsm_srbs : m->pbr_classic_srbs;
    auto it = cache.find(trim_id);
    if (it != cache.end()) return it->second;

    RefCntAutoPtr<IShaderResourceBinding> srb;
    m->pbr_pso->CreateShaderResourceBinding(&srb, true);
    if (trim_id < assets->trimsheets.size()) {
        const TrimsheetAsset& t = assets->trimsheets[trim_id];
        if (t.albedo_alpha) srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_albedo_alpha")->Set(t.albedo_alpha->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
        if (t.normal)       srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_normal")->Set(t.normal->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
        if (t.metal_rough)  srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_mr")->Set(t.metal_rough->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
        if (t.emissive)     srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_emissive")->Set(t.emissive->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    }
    ITexture* smap = use_vsm ? shadows->vsm_pool.RawPtr() : shadows->shadow_map.RawPtr();
    srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_shadow_map")->Set(smap->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_vol_shadow_map")->Set(shadows->vol_shadow_map->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_ssao_map")->Set(ao_view);
    srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_vsm_page_table")->Set(shadows->vsm_table_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));

    auto* raw = srb.RawPtr();
    cache[trim_id] = std::move(srb);
    return raw;
}

float project_group_error_px(
    const MeshClusterGroup& g, const float4x4& model_rel, float max_scale,
    float znear, float proj_y, float screen_h)
{
    if (g.error >= FLT_MAX * 0.5f) return FLT_MAX;
    float4 c_rel = float4{g.center[0], g.center[1], g.center[2], 1.0f} * model_rel;
    float  d     = std::max(length(float3{c_rel.x, c_rel.y, c_rel.z}) - g.radius * max_scale, znear);
    return ((g.error * max_scale) / d) * (proj_y * 0.5f) * screen_h;
}

} // namespace

bool models_init(ModelRenderer* m, GpuContext* gpu, TEXTURE_FORMAT hdr_fmt) {
    GpuSamplers samp = gpu_default_samplers();

    m->prepass_cb = gpu_create_dynamic_buffer(gpu, "Model Prepass CB", sizeof(PrepassCB),    BIND_UNIFORM_BUFFER);
    m->frame_cb   = gpu_create_dynamic_buffer(gpu, "Model Frame CB",   sizeof(ModelFrameCB), BIND_UNIFORM_BUFFER);

    LayoutElement layout[] = {
        {0, 0, 3, VT_FLOAT32, false, offsetof(Vertex, pos),     sizeof(Vertex)},
        {1, 0, 3, VT_FLOAT32, false, offsetof(Vertex, normal),  sizeof(Vertex)},
        {2, 0, 4, VT_FLOAT32, false, offsetof(Vertex, tangent), sizeof(Vertex)},
        {3, 0, 2, VT_FLOAT32, false, offsetof(Vertex, uv),      sizeof(Vertex)},
    };

    {
        auto vs = gpu_load_shader(gpu, "depth_prepass.hlsl", "VSMain", SHADER_TYPE_VERTEX);
        auto ps = gpu_load_shader(gpu, "depth_prepass.hlsl", "PSMain", SHADER_TYPE_PIXEL);
        if (!vs || !ps) return false;
        ShaderResourceVariableDesc vars[] = {{SHADER_TYPE_PIXEL, "g_albedo_alpha", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE}};
        ImmutableSamplerDesc isamp[]      = {{SHADER_TYPE_PIXEL, "g_sampler", samp.linear_wrap_aniso}};

        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "Model Prepass PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.PSODesc.ResourceLayout.Variables = vars;
        ci.PSODesc.ResourceLayout.NumVariables = 1;
        ci.PSODesc.ResourceLayout.ImmutableSamplers = isamp;
        ci.PSODesc.ResourceLayout.NumImmutableSamplers = 1;
        ci.pVS = vs; ci.pPS = ps;
        ci.GraphicsPipeline.NumRenderTargets = 0;
        ci.GraphicsPipeline.DSVFormat = TEX_FORMAT_D32_FLOAT;
        ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_BACK;
        ci.GraphicsPipeline.RasterizerDesc.FrontCounterClockwise = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthWriteEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthFunc = COMPARISON_FUNC_LESS;
        ci.GraphicsPipeline.InputLayout.LayoutElements = layout;
        ci.GraphicsPipeline.InputLayout.NumElements = 4;
        gpu->device->CreateGraphicsPipelineState(ci, &m->prepass_pso);
        if (!m->prepass_pso) return false;
        m->prepass_pso->GetStaticVariableByName(SHADER_TYPE_VERTEX, "PrepassCB")->Set(m->prepass_cb);
        m->prepass_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL,  "PrepassCB")->Set(m->prepass_cb);
    }

    {
        auto vs = gpu_load_shader(gpu, "model_pbr.hlsl", "VSMain", SHADER_TYPE_VERTEX);
        auto ps = gpu_load_shader(gpu, "model_pbr.hlsl", "PSMain", SHADER_TYPE_PIXEL);
        if (!vs || !ps) return false;
        ShaderResourceVariableDesc vars[] = {
            {SHADER_TYPE_PIXEL, "g_albedo_alpha",   SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL, "g_normal",         SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL, "g_mr",             SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL, "g_emissive",       SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL, "g_shadow_map",     SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL, "g_vol_shadow_map", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL, "g_ssao_map",       SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL, "g_vsm_page_table", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
        };
        ImmutableSamplerDesc isamp[] = {
            {SHADER_TYPE_PIXEL, "g_sampler",      samp.linear_wrap_aniso},
            {SHADER_TYPE_PIXEL, "g_shadow_cmp",   samp.shadow_cmp},
            {SHADER_TYPE_PIXEL, "g_linear_clamp", samp.linear_clamp},
        };

        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "Model PBR PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.PSODesc.ResourceLayout.Variables = vars;
        ci.PSODesc.ResourceLayout.NumVariables = 8;
        ci.PSODesc.ResourceLayout.ImmutableSamplers = isamp;
        ci.PSODesc.ResourceLayout.NumImmutableSamplers = 3;
        ci.pVS = vs; ci.pPS = ps;
        ci.GraphicsPipeline.NumRenderTargets = 1;
        ci.GraphicsPipeline.RTVFormats[0] = hdr_fmt;
        ci.GraphicsPipeline.DSVFormat = TEX_FORMAT_D32_FLOAT;
        ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_BACK;
        ci.GraphicsPipeline.RasterizerDesc.FrontCounterClockwise = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthWriteEnable = false;
        ci.GraphicsPipeline.DepthStencilDesc.DepthFunc = COMPARISON_FUNC_LESS_EQUAL;
        ci.GraphicsPipeline.InputLayout.LayoutElements = layout;
        ci.GraphicsPipeline.InputLayout.NumElements = 4;
        gpu->device->CreateGraphicsPipelineState(ci, &m->pbr_pso);
        if (!m->pbr_pso) return false;
        m->pbr_pso->GetStaticVariableByName(SHADER_TYPE_VERTEX, "ModelFrameCB")->Set(m->frame_cb);
        m->pbr_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL,  "ModelFrameCB")->Set(m->frame_cb);
    }

    return true;
}

void models_shutdown(ModelRenderer* m) {
    m->prepass_srbs.clear();
    m->pbr_classic_srbs.clear();
    m->pbr_vsm_srbs.clear();
    m->prepass_pso.Release();
    m->pbr_pso.Release();
    m->prepass_cb.Release();
    m->frame_cb.Release();
}

void models_invalidate_srbs(ModelRenderer* m) {
    m->pbr_classic_srbs.clear();
    m->pbr_vsm_srbs.clear();
}

void models_select_clod(
    const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    float znear, float proj_y, float screen_h, float error_px,
    std::vector<std::vector<uint32_t>>* out_clusters)
{
    out_clusters->resize(models.size());
    std::vector<float> group_errors;

    for (size_t i = 0; i < models.size(); ++i) {
        auto& active = (*out_clusters)[i];
        active.clear();
        const RenderModelInstance& inst = models[i];
        if (inst.mesh_id >= assets->meshes.size()) continue;
        const MeshAsset& mesh = assets->meshes[inst.mesh_id];
        if (mesh.clusters.empty()) continue;

        float sx = length(float3{inst.model_rel.m00, inst.model_rel.m01, inst.model_rel.m02});
        float sy = length(float3{inst.model_rel.m10, inst.model_rel.m11, inst.model_rel.m12});
        float sz = length(float3{inst.model_rel.m20, inst.model_rel.m21, inst.model_rel.m22});
        float max_scale = std::max({sx, sy, sz, 1e-4f});

        group_errors.resize(mesh.groups.size());
        for (size_t gi = 0; gi < mesh.groups.size(); ++gi) {
            group_errors[gi] = project_group_error_px(mesh.groups[gi], inst.model_rel, max_scale, znear, proj_y, screen_h);
        }

        for (uint32_t ci = 0; ci < mesh.clusters.size(); ++ci) {
            const MeshCluster& c = mesh.clusters[ci];
            bool pick = (group_errors[c.group_id] > error_px) &&
                        (c.refined_group_id < 0 || group_errors[c.refined_group_id] <= error_px);
            if (pick) active.push_back(ci);
        }
    }
}

void models_draw_prepass(
    ModelRenderer* m, GpuContext* gpu, const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    const std::vector<std::vector<uint32_t>>& active_clusters,
    const float4x4& vp_rel)
{
    if (models.empty() || !m->prepass_pso) return;
    gpu->ctx->SetPipelineState(m->prepass_pso);

    for (size_t i = 0; i < models.size(); ++i) {
        const RenderModelInstance& inst = models[i];
        if (inst.mesh_id >= assets->meshes.size()) continue;
        const MeshAsset& mesh = assets->meshes[inst.mesh_id];
        if (!mesh.vb || !mesh.ib) continue;

        {
            MapHelper<PrepassCB> cb(gpu->ctx, m->prepass_cb, MAP_WRITE, MAP_FLAG_DISCARD);
            cb->mvp            = inst.model_rel * vp_rel;
            cb->prepass_params = float4{0.5f, 0.0f, 0.0f, 0.0f};
        }
        gpu->ctx->CommitShaderResources(get_prepass_srb(m, assets, inst.trimsheet_id), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        IBuffer* vbs[] = {mesh.vb};
        Uint64   off[] = {0};
        gpu->ctx->SetVertexBuffers(0, 1, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
        gpu->ctx->SetIndexBuffer(mesh.ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

        if (i < active_clusters.size() && !active_clusters[i].empty()) {
            for (uint32_t ci : active_clusters[i]) {
                const MeshCluster& c = mesh.clusters[ci];
                gpu->ctx->DrawIndexed(DrawIndexedAttribs{c.index_count, VT_UINT32, DRAW_FLAG_VERIFY_ALL, 1, c.index_offset});
            }
        } else {
            gpu->ctx->DrawIndexed(DrawIndexedAttribs{mesh.header.base_triangles * 3, VT_UINT32, DRAW_FLAG_VERIFY_ALL});
        }
    }
}

void models_draw_pbr(
    ModelRenderer* m, GpuContext* gpu, const AssetStore* assets,
    const ShadowSystem* shadows, ITextureView* ao_view,
    const std::vector<RenderModelInstance>& models,
    const std::vector<std::vector<uint32_t>>& active_clusters,
    const float4x4& vp_rel, const float4x4& light_vp,
    float3 light_dir, bool vol_shadow_on,
    ShadowQuality shadow_q, bool ao_enabled, uint32_t fb_w, uint32_t fb_h)
{
    if (models.empty() || !m->pbr_pso) return;

    bool use_vsm = (shadow_q == ShadowQuality::Vsm8K || shadow_q == ShadowQuality::Vsm16K);
    float smode  = (shadow_q == ShadowQuality::Off) ? 0.0f : (use_vsm ? 2.0f : 1.0f);
    float vpages = static_cast<float>(shadow_vsm_virtual_pages(shadow_q));
    float inv_w  = 1.0f / static_cast<float>(std::max(1u, fb_w));
    float inv_h  = 1.0f / static_cast<float>(std::max(1u, fb_h));

    gpu->ctx->SetPipelineState(m->pbr_pso);

    for (size_t i = 0; i < models.size(); ++i) {
        const RenderModelInstance& inst = models[i];
        if (inst.mesh_id >= assets->meshes.size()) continue;
        const MeshAsset& mesh = assets->meshes[inst.mesh_id];
        if (!mesh.vb || !mesh.ib) continue;

        {
            MapHelper<ModelFrameCB> cb(gpu->ctx, m->frame_cb, MAP_WRITE, MAP_FLAG_DISCARD);
            cb->mvp           = inst.model_rel * vp_rel;
            cb->model         = inst.model_rel;
            cb->light_vp      = light_vp;
            cb->light_dir     = float4{light_dir.x, light_dir.y, light_dir.z, vol_shadow_on ? 1.0f : 0.0f};
            cb->params        = float4{0.5f, 0.0f, smode, ao_enabled ? 1.0f : 0.0f};
            cb->pbr_params    = float4{6.5f, 0.45f, 1.0f / static_cast<float>(kShadowMapSize), vpages};
            cb->screen_params = float4{inv_w, inv_h, 0.0f, 0.0f};
        }
        gpu->ctx->CommitShaderResources(
            get_pbr_srb(m, assets, shadows, ao_view, inst.trimsheet_id, use_vsm),
            RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

        IBuffer* vbs[] = {mesh.vb};
        Uint64   off[] = {0};
        gpu->ctx->SetVertexBuffers(0, 1, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
        gpu->ctx->SetIndexBuffer(mesh.ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

        if (i < active_clusters.size() && !active_clusters[i].empty()) {
            for (uint32_t ci : active_clusters[i]) {
                const MeshCluster& c = mesh.clusters[ci];
                gpu->ctx->DrawIndexed(DrawIndexedAttribs{c.index_count, VT_UINT32, DRAW_FLAG_VERIFY_ALL, 1, c.index_offset});
            }
        } else {
            gpu->ctx->DrawIndexed(DrawIndexedAttribs{mesh.header.base_triangles * 3, VT_UINT32, DRAW_FLAG_VERIFY_ALL});
        }
    }
}

} // namespace rts
