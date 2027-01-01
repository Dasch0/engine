#include "render/lines.h"

#include <algorithm>
#include <cstring>

namespace rts {

using namespace Diligent;

namespace {

enum ShapeKind : uint32_t {
    KindLine     = 0,
    KindRing     = 1,
    KindRect     = 2,
    KindBracket  = 3,
    KindPoly     = 4,
    KindMsdfIcon = 5,
};

enum ShapeFlags : uint32_t {
    FlagNone       = 0u,
    FlagWorld      = 1u << 0,
    FlagRoundCaps  = 1u << 1,
    FlagWorldThick = 1u << 2,
    FlagDepthTest  = 1u << 3,
    FlagFilledBg   = 1u << 4,
    FlagProgress   = 1u << 5,
};

struct ShapesCB {
    float4x4 vp;
    float4   screen;
    float4   atlas;
    float4   depth_scale;
};

void rebuild_srb(LineBatch* lb) {
    if (!lb->pso || !lb->depth_srv) return;
    lb->srb.Release();
    lb->pso->CreateShaderResourceBinding(&lb->srb, true);
    lb->srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_depth")->Set(lb->depth_srv);
    ITextureView* av = lb->atlas_srv
        ? lb->atlas_srv
        : lb->fallback_atlas->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
    lb->srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_icon_atlas")->Set(av);
}

void push_inst(LineBatch* lb, const LineInstance& inst) {
    if (lb->instances.size() < kLinesMaxInstances) lb->instances.push_back(inst);
}

} // namespace

float4 lines_color_hex(uint32_t rgb, float a) {
    return float4{
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >>  8) & 0xFF) / 255.0f,
        static_cast<float>( rgb        & 0xFF) / 255.0f,
        a
    };
}

bool lines_init(LineBatch* lb, GpuContext* gpu, TEXTURE_FORMAT rt_fmt) {
    GpuSamplers samp = gpu_default_samplers();

    lb->cb      = gpu_create_dynamic_buffer(gpu, "Lines CB", sizeof(ShapesCB), BIND_UNIFORM_BUFFER);
    lb->inst_vb = gpu_create_dynamic_buffer(gpu, "Lines Instances", static_cast<size_t>(kLinesMaxInstances) * sizeof(LineInstance), BIND_VERTEX_BUFFER);

    auto vs = gpu_load_shader(gpu, "lines.hlsl", "VSMain", SHADER_TYPE_VERTEX);
    auto ps = gpu_load_shader(gpu, "lines.hlsl", "PSMain", SHADER_TYPE_PIXEL);
    if (!vs || !ps) return false;

    LayoutElement layout[] = {
        {0, 0, 4, VT_FLOAT32, false, offsetof(LineInstance, p0),     sizeof(LineInstance), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {1, 0, 4, VT_FLOAT32, false, offsetof(LineInstance, p1),     sizeof(LineInstance), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {2, 0, 4, VT_FLOAT32, false, offsetof(LineInstance, p2),     sizeof(LineInstance), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {3, 0, 4, VT_FLOAT32, false, offsetof(LineInstance, dash),   sizeof(LineInstance), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {4, 0, 4, VT_FLOAT32, false, offsetof(LineInstance, color0), sizeof(LineInstance), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {5, 0, 4, VT_FLOAT32, false, offsetof(LineInstance, color1), sizeof(LineInstance), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
        {6, 0, 4, VT_FLOAT32, false, offsetof(LineInstance, meta),   sizeof(LineInstance), INPUT_ELEMENT_FREQUENCY_PER_INSTANCE, 1},
    };
    ShaderResourceVariableDesc vars[] = {
        {SHADER_TYPE_PIXEL, "g_depth",      SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
        {SHADER_TYPE_PIXEL, "g_icon_atlas", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
    };
    ImmutableSamplerDesc isamp[] = {{SHADER_TYPE_PIXEL, "g_icon_sampler", samp.linear_clamp}};

    GraphicsPipelineStateCreateInfo ci;
    ci.PSODesc.Name = "Lines PSO";
    ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
    ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
    ci.PSODesc.ResourceLayout.Variables = vars;
    ci.PSODesc.ResourceLayout.NumVariables = 2;
    ci.PSODesc.ResourceLayout.ImmutableSamplers = isamp;
    ci.PSODesc.ResourceLayout.NumImmutableSamplers = 1;
    ci.pVS = vs; ci.pPS = ps;
    ci.GraphicsPipeline.NumRenderTargets = 1;
    ci.GraphicsPipeline.RTVFormats[0] = rt_fmt;
    ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_NONE;
    ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = false;
    auto& rt0 = ci.GraphicsPipeline.BlendDesc.RenderTargets[0];
    rt0.BlendEnable    = true;
    rt0.SrcBlend       = BLEND_FACTOR_ONE;
    rt0.DestBlend      = BLEND_FACTOR_INV_SRC_ALPHA;
    rt0.SrcBlendAlpha  = BLEND_FACTOR_ONE;
    rt0.DestBlendAlpha = BLEND_FACTOR_INV_SRC_ALPHA;
    ci.GraphicsPipeline.InputLayout.LayoutElements = layout;
    ci.GraphicsPipeline.InputLayout.NumElements = 7;

    gpu->device->CreateGraphicsPipelineState(ci, &lb->pso);
    if (!lb->pso) return false;
    lb->pso->GetStaticVariableByName(SHADER_TYPE_VERTEX, "ShapesCB")->Set(lb->cb);
    lb->pso->GetStaticVariableByName(SHADER_TYPE_PIXEL,  "ShapesCB")->Set(lb->cb);

    const uint8_t white[4] = {255, 255, 255, 255};
    lb->fallback_atlas = gpu_upload_rgba_texture(gpu, "Lines Fallback Atlas", 1, 1, white, TEX_FORMAT_RGBA8_UNORM, false);
    lb->instances.reserve(512);
    return true;
}

void lines_shutdown(LineBatch* lb) {
    lb->depth_srv = nullptr;
    lb->atlas_srv = nullptr;
    lb->fallback_atlas.Release();
    lb->srb.Release();
    lb->pso.Release();
    lb->inst_vb.Release();
    lb->cb.Release();
    lb->instances.clear();
}

void lines_bind_depth(LineBatch* lb, ITextureView* depth_srv) {
    lb->depth_srv = depth_srv;
    rebuild_srb(lb);
}

void lines_bind_atlas(LineBatch* lb, const IconAtlasAsset* atlas) {
    if (atlas && atlas->tex) {
        lb->atlas_srv   = atlas->tex->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
        lb->atlas_w     = static_cast<float>(std::max(1u, atlas->width));
        lb->atlas_h     = static_cast<float>(std::max(1u, atlas->height));
        lb->atlas_range = std::max(1.0f, atlas->px_range);
    } else {
        lb->atlas_srv   = nullptr;
        lb->atlas_w     = 1.0f;
        lb->atlas_h     = 1.0f;
        lb->atlas_range = 8.0f;
    }
    rebuild_srb(lb);
}

void lines_begin(LineBatch* lb, const float4x4& vp_rel, uint32_t fb_w, uint32_t fb_h, float dpi_scale) {
    lb->vp        = vp_rel;
    lb->fb_w      = static_cast<float>(std::max(1u, fb_w));
    lb->fb_h      = static_cast<float>(std::max(1u, fb_h));
    lb->dpi       = std::max(dpi_scale, 1.0f);
    lb->logical_w = lb->fb_w / lb->dpi;
    lb->logical_h = lb->fb_h / lb->dpi;
    lb->instances.clear();
}

bool lines_project_world(const LineBatch* lb, float3 rel_pos, float2* out_dp) {
    float4 c = float4{rel_pos.x, rel_pos.y, rel_pos.z, 1.0f} * lb->vp;
    if (c.w <= 1e-4f) return false;
    out_dp->x = ((c.x / c.w) * 0.5f + 0.5f) * lb->logical_w;
    out_dp->y = (0.5f - (c.y / c.w) * 0.5f) * lb->logical_h;
    return true;
}

void lines_line_2d(
    LineBatch* lb, float2 a, float2 b, float thickness_dp, float4 col0, float4 col1,
    bool round_caps, float dash_period_dp, float dash_ratio, float dash_phase_dp)
{
    uint32_t fl = round_caps ? FlagRoundCaps : FlagNone;
    push_inst(lb, {
        {a.x, a.y, 0.0f, 0.0f},
        {b.x, b.y, 0.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, thickness_dp},
        {dash_period_dp, dash_ratio, dash_phase_dp, 0.0f},
        col0, col1,
        {static_cast<float>(KindLine), static_cast<float>(fl), 1.0f, 0.0f}
    });
}

void lines_ring_2d(
    LineBatch* lb, float2 center, float radius_dp, float thickness_dp, float4 col0, float4 col1,
    float angle_start, float angle_span, bool round_caps, float dash_count, float dash_ratio, float dash_phase, bool track_bg)
{
    uint32_t fl = (round_caps ? FlagRoundCaps : FlagNone) | (track_bg ? FlagFilledBg : FlagNone);
    push_inst(lb, {
        {center.x, center.y, 0.0f, radius_dp},
        {angle_start, angle_span, 0.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, thickness_dp},
        {dash_count, dash_ratio, dash_phase, 0.0f},
        col0, col1,
        {static_cast<float>(KindRing), static_cast<float>(fl), 1.0f, 0.0f}
    });
}

void lines_disc_2d(LineBatch* lb, float2 center, float radius_dp, float4 col) {
    lines_ring_2d(lb, center, radius_dp, 0.0f, col, col, 0.0f, kLinesTau, false);
}

void lines_rect_2d(
    LineBatch* lb, float2 center, float2 half_size_dp, float corner_r_dp, float thickness_dp,
    float4 stroke_or_fill, float4 bg_fill)
{
    uint32_t fl = (thickness_dp > 0.0f && bg_fill.w > 0.001f) ? FlagFilledBg : FlagNone;
    push_inst(lb, {
        {center.x, center.y, 0.0f, half_size_dp.x},
        {half_size_dp.y, corner_r_dp, 0.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, thickness_dp},
        {0.0f, 0.0f, 0.0f, 0.0f},
        stroke_or_fill, bg_fill,
        {static_cast<float>(KindRect), static_cast<float>(fl), 1.0f, 0.0f}
    });
}

void lines_bar_2d(
    LineBatch* lb, float2 center, float2 half_size_dp, float corner_r_dp, float fill_frac,
    float4 fill_col, float4 track_col, float border_dp)
{
    push_inst(lb, {
        {center.x, center.y, 0.0f, half_size_dp.x},
        {half_size_dp.y, corner_r_dp, 0.0f, std::clamp(fill_frac, 0.0f, 1.0f)},
        {0.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, border_dp},
        fill_col, track_col,
        {static_cast<float>(KindRect), static_cast<float>(FlagProgress), 1.0f, 0.0f}
    });
}

void lines_bracket_2d(
    LineBatch* lb, float2 center, float2 half_size_dp, float arm_len_dp,
    float thickness_dp, float corner_r_dp, float4 col, float4 bg_tint)
{
    uint32_t fl = (bg_tint.w > 0.001f) ? FlagFilledBg : FlagNone;
    push_inst(lb, {
        {center.x, center.y, 0.0f, half_size_dp.x},
        {half_size_dp.y, corner_r_dp, arm_len_dp, 0.0f},
        {0.0f, 0.0f, 0.0f, thickness_dp},
        {0.0f, 0.0f, 0.0f, 0.0f},
        col, bg_tint,
        {static_cast<float>(KindBracket), static_cast<float>(fl), 1.0f, 0.0f}
    });
}

void lines_poly_2d(
    LineBatch* lb, float2 center, float radius_dp, int sides, float rotation_rad,
    float thickness_dp, float corner_r_dp, float4 col, float4 bg_fill)
{
    uint32_t fl = (thickness_dp > 0.0f && bg_fill.w > 0.001f) ? FlagFilledBg : FlagNone;
    push_inst(lb, {
        {center.x, center.y, 0.0f, radius_dp},
        {0.0f, corner_r_dp, rotation_rad, static_cast<float>(std::max(sides, 3))},
        {0.0f, 0.0f, 0.0f, thickness_dp},
        {0.0f, 0.0f, 0.0f, 0.0f},
        col, bg_fill,
        {static_cast<float>(KindPoly), static_cast<float>(fl), 1.0f, 0.0f}
    });
}

void lines_icon_2d(
    LineBatch* lb, float2 center, float2 half_size_dp, float4 fill_col,
    float4 outline_col, float outline_dp, float rotation_rad, float glow_dp, float2 uv0, float2 uv1)
{
    push_inst(lb, {
        {center.x, center.y, 0.0f, half_size_dp.x},
        {half_size_dp.y, rotation_rad, outline_dp, glow_dp},
        {uv0.x, uv0.y, uv1.x, uv1.y},
        {0.0f, 0.0f, 0.0f, 0.0f},
        fill_col, outline_col,
        {static_cast<float>(KindMsdfIcon), 0.0f, 1.0f, 0.0f}
    });
}

void lines_line_3d(
    LineBatch* lb, float3 a_rel, float3 b_rel, float thickness_dp, float4 col0, float4 col1,
    bool round_caps, bool depth_test, float occlude_alpha,
    float dash_period_dp, float dash_ratio, float dash_phase_dp)
{
    uint32_t fl = FlagWorld | (round_caps ? FlagRoundCaps : FlagNone) | (depth_test ? FlagDepthTest : FlagNone);
    push_inst(lb, {
        {a_rel.x, a_rel.y, a_rel.z, 0.0f},
        {b_rel.x, b_rel.y, b_rel.z, 0.0f},
        {0.0f, 0.0f, 0.0f, thickness_dp},
        {dash_period_dp, dash_ratio, dash_phase_dp, 0.0f},
        col0, col1,
        {static_cast<float>(KindLine), static_cast<float>(fl), occlude_alpha, 0.0f}
    });
}

void lines_ring_3d(
    LineBatch* lb, float3 center_rel, float3 u_axis, float3 v_axis, float radius_m, float thickness,
    float4 col0, float4 col1, float angle_start, float angle_span,
    bool round_caps, bool depth_test, float occlude_alpha,
    float dash_count, float dash_ratio, float dash_phase, bool world_thick)
{
    uint32_t fl = FlagWorld
                | (round_caps  ? FlagRoundCaps  : FlagNone)
                | (depth_test  ? FlagDepthTest  : FlagNone)
                | (world_thick ? FlagWorldThick : FlagNone);
    push_inst(lb, {
        {center_rel.x, center_rel.y, center_rel.z, radius_m},
        {u_axis.x, u_axis.y, u_axis.z, angle_start},
        {v_axis.x, v_axis.y, v_axis.z, thickness},
        {dash_count, dash_ratio, dash_phase, angle_span},
        col0, col1,
        {static_cast<float>(KindRing), static_cast<float>(fl), occlude_alpha, 0.0f}
    });
}

void lines_poly_3d(
    LineBatch* lb, float3 center_rel, float3 u_axis, float3 v_axis, float radius_m, int sides,
    float rotation_rad, float thickness, float corner_r_m, float4 col,
    bool depth_test, float occlude_alpha, bool world_thick)
{
    uint32_t fl = FlagWorld | (depth_test ? FlagDepthTest : FlagNone) | (world_thick ? FlagWorldThick : FlagNone);
    push_inst(lb, {
        {center_rel.x, center_rel.y, center_rel.z, radius_m},
        {u_axis.x, u_axis.y, u_axis.z, rotation_rad},
        {v_axis.x, v_axis.y, v_axis.z, thickness},
        {corner_r_m, 0.0f, 0.0f, static_cast<float>(std::max(sides, 3))},
        col, col,
        {static_cast<float>(KindPoly), static_cast<float>(fl), occlude_alpha, 0.0f}
    });
}

void lines_flush(LineBatch* lb, GpuContext* gpu) {
    if (lb->instances.empty() || !lb->pso || !lb->srb) return;

    {
        float d_sx = 1.0f, d_sy = 1.0f;
        if (lb->depth_srv) {
            const auto& dd = lb->depth_srv->GetTexture()->GetDesc();
            d_sx = static_cast<float>(dd.Width)  / lb->fb_w;
            d_sy = static_cast<float>(dd.Height) / lb->fb_h;
        }
        MapHelper<ShapesCB> cb(gpu->ctx, lb->cb, MAP_WRITE, MAP_FLAG_DISCARD);
        cb->vp          = lb->vp;
        cb->screen      = float4{lb->fb_w, lb->fb_h, lb->dpi, 1.0f / lb->dpi};
        cb->atlas       = float4{lb->atlas_w, lb->atlas_h, lb->atlas_range, 0.0f};
        cb->depth_scale = float4{d_sx, d_sy, 0.0f, 0.0f};
    }
    {
        MapHelper<LineInstance> dst(gpu->ctx, lb->inst_vb, MAP_WRITE, MAP_FLAG_DISCARD);
        std::memcpy(dst, lb->instances.data(), lb->instances.size() * sizeof(LineInstance));
    }

    IBuffer* vbs[] = {lb->inst_vb};
    Uint64   off[] = {0};
    gpu->ctx->SetPipelineState(lb->pso);
    gpu->ctx->CommitShaderResources(lb->srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->SetVertexBuffers(0, 1, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
    gpu->ctx->Draw(DrawAttribs{6, DRAW_FLAG_NONE, static_cast<Uint32>(lb->instances.size())});
}

} // namespace rts
