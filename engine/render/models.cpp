#include "render/models.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace rts {

using namespace Diligent;

namespace {

struct PrepassCB {
    float4x4 vp;
    float4   prepass_params;
};

struct ModelFrameCB {
    float4x4 vp;
    float4x4 light_vp;
    float4   light_dir;
    float4   params;
    float4   pbr_params;
    float4   screen_params;
};

struct BatchSortItem {
    uint32_t trimsheet_id;
    uint32_t mesh_id;
    uint32_t first_index;
    uint32_t index_count;
    uint32_t model_idx;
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

void extract_frustum_planes(const float4x4& vp, float4 planes[6]) {
    auto norm = [](float4 p) {
        float l = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
        return (l > 1e-6f) ? (p / l) : p;
    };
    float4 c0{vp.m00, vp.m10, vp.m20, vp.m30};
    float4 c1{vp.m01, vp.m11, vp.m21, vp.m31};
    float4 c2{vp.m02, vp.m12, vp.m22, vp.m32};
    float4 c3{vp.m03, vp.m13, vp.m23, vp.m33};
    planes[0] = norm(c3 + c0); // Left
    planes[1] = norm(c3 - c0); // Right
    planes[2] = norm(c3 + c1); // Bottom
    planes[3] = norm(c3 - c1); // Top
    planes[4] = norm(c2);      // Near (ZO depth: z >= 0)
    planes[5] = norm(c3 - c2); // Far
}

bool sphere_in_frustum(const float4 planes[6], float3 center, float radius) {
    for (int i = 0; i < 6; ++i) {
        if (planes[i].x * center.x + planes[i].y * center.y + planes[i].z * center.z + planes[i].w < -radius) {
            return false;
        }
    }
    return true;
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

    m->prepass_cb = gpu_create_dynamic_buffer(gpu, "Model Prepass CB", sizeof(PrepassCB), BIND_UNIFORM_BUFFER);
    m->frame_cb   = gpu_create_dynamic_buffer(gpu, "Model Frame CB",   sizeof(ModelFrameCB), BIND_UNIFORM_BUFFER);
    {
        BufferDesc bd;
        bd.Name      = "Model Instances";
        bd.Size      = static_cast<Uint64>(kModelsMaxInstances) * sizeof(ModelInstanceGPU);
        bd.Usage     = USAGE_DEFAULT;
        bd.BindFlags = BIND_VERTEX_BUFFER;
        gpu->device->CreateBuffer(bd, nullptr, &m->inst_vb);
    }

    LayoutElement layout[] = {
        {0,  0, 3, VT_FLOAT32, false, offsetof(Vertex, pos),     sizeof(Vertex)},
        {1,  0, 3, VT_FLOAT32, false, offsetof(Vertex, normal),  sizeof(Vertex)},
        {2,  0, 4, VT_FLOAT32, false, offsetof(Vertex, tangent), sizeof(Vertex)},
        {3,  0, 2, VT_FLOAT32, false, offsetof(Vertex, uv),      sizeof(Vertex)},
        {4,  1, 4, VT_FLOAT32, false, offsetof(ModelInstanceGPU, model) +  0, sizeof(ModelInstanceGPU), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {5,  1, 4, VT_FLOAT32, false, offsetof(ModelInstanceGPU, model) + 16, sizeof(ModelInstanceGPU), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {6,  1, 4, VT_FLOAT32, false, offsetof(ModelInstanceGPU, model) + 32, sizeof(ModelInstanceGPU), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {7,  1, 4, VT_FLOAT32, false, offsetof(ModelInstanceGPU, model) + 48, sizeof(ModelInstanceGPU), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {8,  1, 4, VT_FLOAT32, false, offsetof(ModelInstanceGPU, mvp)   +  0, sizeof(ModelInstanceGPU), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {9,  1, 4, VT_FLOAT32, false, offsetof(ModelInstanceGPU, mvp)   + 16, sizeof(ModelInstanceGPU), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {10, 1, 4, VT_FLOAT32, false, offsetof(ModelInstanceGPU, mvp)   + 32, sizeof(ModelInstanceGPU), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {11, 1, 4, VT_FLOAT32, false, offsetof(ModelInstanceGPU, mvp)   + 48, sizeof(ModelInstanceGPU), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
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
        ci.GraphicsPipeline.InputLayout.NumElements = 12;
        gpu->device->CreateGraphicsPipelineState(ci, &m->prepass_pso);
        if (!m->prepass_pso) return false;
        if (auto* v = m->prepass_pso->GetStaticVariableByName(SHADER_TYPE_VERTEX, "PrepassCB")) v->Set(m->prepass_cb);
        if (auto* v = m->prepass_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL,  "PrepassCB")) v->Set(m->prepass_cb);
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
        ci.GraphicsPipeline.InputLayout.NumElements = 12;
        gpu->device->CreateGraphicsPipelineState(ci, &m->pbr_pso);
        if (!m->pbr_pso) return false;
        if (auto* v = m->pbr_pso->GetStaticVariableByName(SHADER_TYPE_VERTEX, "ModelFrameCB")) v->Set(m->frame_cb);
        if (auto* v = m->pbr_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL,  "ModelFrameCB")) v->Set(m->frame_cb);
    }

    return true;
}

void models_shutdown(ModelRenderer* m) {
    m->prepass_srbs.clear();
    m->pbr_classic_srbs.clear();
    m->pbr_vsm_srbs.clear();
    m->batches.clear();
    m->inst_scratch.clear();
    m->prepass_pso.Release();
    m->pbr_pso.Release();
    m->prepass_cb.Release();
    m->frame_cb.Release();
    m->inst_vb.Release();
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

void models_prepare_batches(
    ModelRenderer* m, GpuContext* gpu, const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    const std::vector<std::vector<uint32_t>>& active_clusters,
    const float4x4& vp_rel,
    float px_per_rad)
{
    m->batches.clear();
    m->inst_scratch.clear();
    if (models.empty()) return;

    float4 planes[6];
    extract_frustum_planes(vp_rel, planes);

    std::vector<BatchSortItem> items;
    items.reserve(models.size());

    for (size_t i = 0; i < models.size(); ++i) {
        const RenderModelInstance& inst = models[i];
        if (inst.mesh_id >= assets->meshes.size()) continue;
        const MeshAsset& mesh = assets->meshes[inst.mesh_id];
        if (!mesh.vb || !mesh.ib) continue;

        const MeshHeader& h = mesh.header;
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
        float  sx       = length(float3{inst.model_rel.m00, inst.model_rel.m01, inst.model_rel.m02});
        float  sy       = length(float3{inst.model_rel.m10, inst.model_rel.m11, inst.model_rel.m12});
        float  sz       = length(float3{inst.model_rel.m20, inst.model_rel.m21, inst.model_rel.m22});
        float  max_sc   = std::max({sx, sy, sz, 1e-4f});
        float  rad      = length(bext) * max_sc + 0.5f;
        float4 wc       = float4{bcenter.x, bcenter.y, bcenter.z, 1.0f} * inst.model_rel;
        if (px_per_rad > 0.0f) {
            float vis_rad = std::max({bext.x, bext.y, bext.z}) * max_sc;
            float dist    = std::max(length(float3{wc.x, wc.y, wc.z}), 1e-3f);
            if ((vis_rad / dist) * px_per_rad < kModelMinScreenPx) continue;
        }
        if (!sphere_in_frustum(planes, {wc.x, wc.y, wc.z}, rad)) continue;

        if (i < active_clusters.size() && !active_clusters[i].empty()) {
            for (uint32_t ci : active_clusters[i]) {
                const MeshCluster& c = mesh.clusters[ci];
                items.push_back({inst.trimsheet_id, inst.mesh_id, c.index_offset, c.index_count, static_cast<uint32_t>(i)});
            }
        } else {
            items.push_back({inst.trimsheet_id, inst.mesh_id, 0u, h.base_triangles * 3u, static_cast<uint32_t>(i)});
        }
    }

    if (items.empty()) return;

    std::sort(items.begin(), items.end(), [](const BatchSortItem& a, const BatchSortItem& b) {
        if (a.trimsheet_id != b.trimsheet_id) return a.trimsheet_id < b.trimsheet_id;
        if (a.mesh_id      != b.mesh_id)      return a.mesh_id      < b.mesh_id;
        if (a.first_index  != b.first_index)  return a.first_index  < b.first_index;
        return a.index_count < b.index_count;
    });

    const size_t total = std::min<size_t>(items.size(), kModelsMaxInstances);
    m->inst_scratch.reserve(total);

    for (size_t i = 0; i < total; ++i) {
        const auto& it  = items[i];
        const auto& mdl = models[it.model_idx].model_rel;
        m->inst_scratch.push_back({mdl, mdl * vp_rel});

        if (!m->batches.empty()) {
            auto& b = m->batches.back();
            if (b.trimsheet_id == it.trimsheet_id && b.mesh_id == it.mesh_id &&
                b.first_index == it.first_index && b.index_count == it.index_count) {
                b.instance_count += 1;
                continue;
            }
        }
        m->batches.push_back({
            it.trimsheet_id, it.mesh_id, it.index_count, it.first_index,
            static_cast<uint32_t>(i), 1u
        });
    }

    gpu->ctx->UpdateBuffer(
        m->inst_vb, 0,
        static_cast<Uint64>(m->inst_scratch.size() * sizeof(ModelInstanceGPU)),
        m->inst_scratch.data(),
        RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    // Transition outside any active render pass so depth prepass never splits mid-pass.
    StateTransitionDesc vb_bar{m->inst_vb, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_VERTEX_BUFFER, STATE_TRANSITION_FLAG_UPDATE_STATE};
    gpu->ctx->TransitionResourceStates(1, &vb_bar);
}

void models_draw_prepass(
    ModelRenderer* m, GpuContext* gpu, const AssetStore* assets,
    const float4x4& vp_rel)
{
    if (m->batches.empty() || !m->prepass_pso) return;
    gpu->ctx->SetPipelineState(m->prepass_pso);
    {
        MapHelper<PrepassCB> cb(gpu->ctx, m->prepass_cb, MAP_WRITE, MAP_FLAG_DISCARD);
        cb->vp             = vp_rel;
        cb->prepass_params = float4{0.5f, 0.0f, 0.0f, 0.0f};
    }

    uint32_t last_trim = UINT32_MAX;
    uint32_t last_mesh = UINT32_MAX;
    for (const auto& b : m->batches) {
        if (b.trimsheet_id != last_trim) {
            gpu->ctx->CommitShaderResources(get_prepass_srb(m, assets, b.trimsheet_id), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            last_trim = b.trimsheet_id;
        }
        const MeshAsset& mesh = assets->meshes[b.mesh_id];
        IBuffer* vbs[] = {mesh.vb, m->inst_vb};
        Uint64   off[] = {0, static_cast<Uint64>(b.first_instance) * sizeof(ModelInstanceGPU)};
        gpu->ctx->SetVertexBuffers(0, 2, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
        if (b.mesh_id != last_mesh) {
            gpu->ctx->SetIndexBuffer(mesh.ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            last_mesh = b.mesh_id;
        }
        DrawIndexedAttribs draw;
        draw.IndexType             = VT_UINT32;
        draw.NumIndices            = b.index_count;
        draw.NumInstances          = b.instance_count;
        draw.FirstIndexLocation    = b.first_index;
        draw.FirstInstanceLocation = 0;
        draw.Flags                 = DRAW_FLAG_NONE;
        gpu->ctx->DrawIndexed(draw);
    }
}

void models_draw_pbr(
    ModelRenderer* m, GpuContext* gpu, const AssetStore* assets,
    const ShadowSystem* shadows, ITextureView* ao_view,
    const float4x4& vp_rel, const float4x4& light_vp,
    float3 light_dir, bool vol_shadow_on,
    ShadowQuality shadow_q, bool ao_enabled, uint32_t fb_w, uint32_t fb_h)
{
    if (m->batches.empty() || !m->pbr_pso) return;

    bool  use_vsm = (shadow_q == ShadowQuality::Vsm8K || shadow_q == ShadowQuality::Vsm16K);
    float smode   = (shadow_q == ShadowQuality::Off) ? 0.0f : (use_vsm ? 2.0f : 1.0f);
    float vpages  = static_cast<float>(shadow_vsm_virtual_pages(shadow_q));
    float inv_w   = 1.0f / static_cast<float>(std::max(1u, fb_w));
    float inv_h   = 1.0f / static_cast<float>(std::max(1u, fb_h));

    gpu->ctx->SetPipelineState(m->pbr_pso);
    {
        MapHelper<ModelFrameCB> cb(gpu->ctx, m->frame_cb, MAP_WRITE, MAP_FLAG_DISCARD);
        cb->vp            = vp_rel;
        cb->light_vp      = light_vp;
        cb->light_dir     = float4{light_dir.x, light_dir.y, light_dir.z, vol_shadow_on ? 1.0f : 0.0f};
        cb->params        = float4{0.5f, 0.0f, smode, ao_enabled ? 1.0f : 0.0f};
        cb->pbr_params    = float4{6.5f, 0.45f, 1.0f / static_cast<float>(kShadowMapSize), vpages};
        cb->screen_params = float4{inv_w, inv_h, 0.0f, 0.0f};
    }

    uint32_t last_trim = UINT32_MAX;
    uint32_t last_mesh = UINT32_MAX;
    for (const auto& b : m->batches) {
        if (b.trimsheet_id != last_trim) {
            gpu->ctx->CommitShaderResources(
                get_pbr_srb(m, assets, shadows, ao_view, b.trimsheet_id, use_vsm),
                RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            last_trim = b.trimsheet_id;
        }
        const MeshAsset& mesh = assets->meshes[b.mesh_id];
        IBuffer* vbs[] = {mesh.vb, m->inst_vb};
        Uint64   off[] = {0, static_cast<Uint64>(b.first_instance) * sizeof(ModelInstanceGPU)};
        gpu->ctx->SetVertexBuffers(0, 2, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
        if (b.mesh_id != last_mesh) {
            gpu->ctx->SetIndexBuffer(mesh.ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            last_mesh = b.mesh_id;
        }
        DrawIndexedAttribs draw;
        draw.IndexType             = VT_UINT32;
        draw.NumIndices            = b.index_count;
        draw.NumInstances          = b.instance_count;
        draw.FirstIndexLocation    = b.first_index;
        draw.FirstInstanceLocation = 0;
        draw.Flags                 = DRAW_FLAG_NONE;
        gpu->ctx->DrawIndexed(draw);
    }
}

} // namespace rts
