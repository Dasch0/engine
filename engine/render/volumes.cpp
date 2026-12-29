#include "render/volumes.h"

#include <cmath>

namespace rts {

using namespace Diligent;

namespace {

struct ConeVertex {
    float pos[3];
    float normal[3];
    float uv[2];
};

struct ConeCB {
    float4x4 mvp;
    float4x4 model;
    float4x4 light_vp;
    float4   color_intensity;
    float4   fade_params;
    float4   proj_params;
};

void build_unit_cone(std::vector<ConeVertex>* verts, std::vector<uint32_t>* inds) {
    const int segs    = 32;
    const int rings   = 8;
    const float r0    = 0.16f;
    const float r1    = 1.0f;
    const float slope = r1 - r0;
    const float inv_n = 1.0f / std::sqrt(1.0f + slope * slope);

    for (int ri = 0; ri <= rings; ++ri) {
        float v = static_cast<float>(ri) / rings;
        float r = r0 + (r1 - r0) * v;
        for (int si = 0; si <= segs; ++si) {
            float u  = static_cast<float>(si) / segs;
            float a  = u * 6.2831853f;
            float ca = std::cos(a), sa = std::sin(a);
            ConeVertex cv{};
            cv.pos[0]    = ca * r;      cv.pos[1]    = sa * r;      cv.pos[2]    = v;
            cv.normal[0] = ca * inv_n;  cv.normal[1] = sa * inv_n;  cv.normal[2] = -slope * inv_n;
            cv.uv[0]     = u;           cv.uv[1]     = v;
            verts->push_back(cv);
        }
    }
    int stride = segs + 1;
    for (int ri = 0; ri < rings; ++ri) {
        for (int si = 0; si < segs; ++si) {
            uint32_t a = ri * stride + si, b = a + 1, c = (ri + 1) * stride + si, d = c + 1;
            inds->push_back(a); inds->push_back(c); inds->push_back(b);
            inds->push_back(b); inds->push_back(c); inds->push_back(d);
        }
    }
}

} // namespace

float4x4 volume_model_matrix(const RenderVolumeCone& c) {
    float3 f  = normalize(c.dir);
    float3 up = (std::fabs(f.y) < 0.99f) ? float3{0.0f, 1.0f, 0.0f} : float3{1.0f, 0.0f, 0.0f};
    float3 r  = normalize(cross(up, f));
    float3 u  = cross(f, r);
    return float4x4(
        r.x * c.radius_end, r.y * c.radius_end, r.z * c.radius_end, 0.0f,
        u.x * c.radius_end, u.y * c.radius_end, u.z * c.radius_end, 0.0f,
        f.x * c.length,     f.y * c.length,     f.z * c.length,     0.0f,
        c.origin_rel.x,     c.origin_rel.y,     c.origin_rel.z,     1.0f
    );
}

bool volumes_init(VolumeRenderer* v, GpuContext* gpu, TEXTURE_FORMAT hdr_fmt) {
    std::vector<ConeVertex> verts;
    std::vector<uint32_t>   inds;
    build_unit_cone(&verts, &inds);
    v->index_count = static_cast<uint32_t>(inds.size());
    v->vb = gpu_create_static_buffer(gpu, "Volume Cone VB", verts.data(), verts.size() * sizeof(ConeVertex), BIND_VERTEX_BUFFER);
    v->ib = gpu_create_static_buffer(gpu, "Volume Cone IB", inds.data(),  inds.size() * sizeof(uint32_t),    BIND_INDEX_BUFFER);
    v->cb = gpu_create_dynamic_buffer(gpu, "Volume Cone CB", sizeof(ConeCB), BIND_UNIFORM_BUFFER);

    auto vs = gpu_load_shader(gpu, "volume_cone.hlsl", "VSMain", SHADER_TYPE_VERTEX);
    auto ps = gpu_load_shader(gpu, "volume_cone.hlsl", "PSMain", SHADER_TYPE_PIXEL);
    if (!vs || !ps) return false;

    GpuSamplers samp = gpu_default_samplers();
    LayoutElement layout[] = {
        {0, 0, 3, VT_FLOAT32, false, offsetof(ConeVertex, pos),    sizeof(ConeVertex)},
        {1, 0, 3, VT_FLOAT32, false, offsetof(ConeVertex, normal), sizeof(ConeVertex)},
        {2, 0, 2, VT_FLOAT32, false, offsetof(ConeVertex, uv),     sizeof(ConeVertex)},
    };
    ShaderResourceVariableDesc vars[] = {
        {SHADER_TYPE_PIXEL, "g_scene_depth",    SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
        {SHADER_TYPE_PIXEL, "g_shadow_map",     SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
        {SHADER_TYPE_PIXEL, "g_vsm_page_table", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
    };
    ImmutableSamplerDesc isamp[] = {{SHADER_TYPE_PIXEL, "g_shadow_cmp", samp.shadow_cmp}};

    GraphicsPipelineStateCreateInfo ci;
    ci.PSODesc.Name = "Volume Cone PSO";
    ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
    ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
    ci.PSODesc.ResourceLayout.Variables = vars;
    ci.PSODesc.ResourceLayout.NumVariables = 3;
    ci.PSODesc.ResourceLayout.ImmutableSamplers = isamp;
    ci.PSODesc.ResourceLayout.NumImmutableSamplers = 1;
    ci.pVS = vs; ci.pPS = ps;
    ci.GraphicsPipeline.NumRenderTargets = 1;
    ci.GraphicsPipeline.RTVFormats[0] = hdr_fmt;
    ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_NONE;
    ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = false;
    auto& rt0 = ci.GraphicsPipeline.BlendDesc.RenderTargets[0];
    rt0.BlendEnable    = true;
    rt0.SrcBlend       = BLEND_FACTOR_ONE;
    rt0.DestBlend      = BLEND_FACTOR_ONE;
    rt0.SrcBlendAlpha  = BLEND_FACTOR_ONE;
    rt0.DestBlendAlpha = BLEND_FACTOR_ONE;
    ci.GraphicsPipeline.InputLayout.LayoutElements = layout;
    ci.GraphicsPipeline.InputLayout.NumElements = 3;

    gpu->device->CreateGraphicsPipelineState(ci, &v->pso);
    if (!v->pso) return false;
    v->pso->GetStaticVariableByName(SHADER_TYPE_VERTEX, "ConeCB")->Set(v->cb);
    v->pso->GetStaticVariableByName(SHADER_TYPE_PIXEL,  "ConeCB")->Set(v->cb);
    return true;
}

void volumes_shutdown(VolumeRenderer* v) {
    v->srb_classic.Release();
    v->srb_vsm.Release();
    v->pso.Release();
    v->cb.Release();
    v->ib.Release();
    v->vb.Release();
}

void volumes_bind_resources(VolumeRenderer* v, ITextureView* depth_srv, const ShadowSystem* shadows) {
    if (!v->pso || !depth_srv || !shadows) return;

    auto build = [&](RefCntAutoPtr<IShaderResourceBinding>& out, ITextureView* shadow_srv) {
        out.Release();
        v->pso->CreateShaderResourceBinding(&out, true);
        out->GetVariableByName(SHADER_TYPE_PIXEL, "g_scene_depth")->Set(depth_srv);
        out->GetVariableByName(SHADER_TYPE_PIXEL, "g_shadow_map")->Set(shadow_srv);
        out->GetVariableByName(SHADER_TYPE_PIXEL, "g_vsm_page_table")->Set(shadows->vsm_table_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
    };
    build(v->srb_classic, shadows->shadow_map->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    build(v->srb_vsm,     shadows->vsm_pool->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
}

void volumes_draw(
    VolumeRenderer* v, GpuContext* gpu,
    const std::vector<RenderVolumeCone>& volumes,
    const float4x4& vp_rel, const float4x4& light_vp,
    float znear, float zfar, ShadowQuality shadow_q)
{
    if (volumes.empty() || !v->pso || !v->srb_classic) return;

    bool use_vsm    = (shadow_q == ShadowQuality::Vsm8K || shadow_q == ShadowQuality::Vsm16K);
    float smode     = (shadow_q == ShadowQuality::Off) ? 0.0f : (use_vsm ? 2.0f : 1.0f);
    float vpages    = static_cast<float>(shadow_vsm_virtual_pages(shadow_q));

    gpu->ctx->SetPipelineState(v->pso);
    gpu->ctx->CommitShaderResources(use_vsm ? v->srb_vsm : v->srb_classic, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

    IBuffer* vbs[] = {v->vb};
    Uint64   off[] = {0};
    gpu->ctx->SetVertexBuffers(0, 1, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
    gpu->ctx->SetIndexBuffer(v->ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

    for (const auto& cone : volumes) {
        float4x4 m = volume_model_matrix(cone);
        {
            MapHelper<ConeCB> cb(gpu->ctx, v->cb, MAP_WRITE, MAP_FLAG_DISCARD);
            cb->mvp             = m * vp_rel;
            cb->model           = m;
            cb->light_vp        = light_vp;
            cb->color_intensity = cone.color_intensity;
            cb->fade_params     = float4{cone.fresnel_pow, cone.axial_pow, 4.0f, smode};
            cb->proj_params     = float4{znear, zfar, 1.0f / static_cast<float>(kShadowMapSize), vpages};
        }
        gpu->ctx->DrawIndexed(DrawIndexedAttribs{v->index_count, VT_UINT32, DRAW_FLAG_VERIFY_ALL});
    }
}

} // namespace rts
