#pragma once

#include "assets/asset_loader.h"
#include "core/gpu.h"

#include <cstdint>
#include <vector>

namespace rts {

inline constexpr uint32_t kLinesMaxInstances = 16384;
inline constexpr float    kLinesTau          = 6.28318530718f;

struct LineInstance {
    Diligent::float4 p0;
    Diligent::float4 p1;
    Diligent::float4 p2;
    Diligent::float4 dash;
    Diligent::float4 color0;
    Diligent::float4 color1;
    Diligent::float4 meta;
};

struct LineBatch {
    Diligent::RefCntAutoPtr<Diligent::IPipelineState>         pso;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> srb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                cb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                inst_vb;
    Diligent::RefCntAutoPtr<Diligent::ITexture>               fallback_atlas;
    Diligent::ITextureView*                                   depth_srv   = nullptr;
    Diligent::ITextureView*                                   atlas_srv   = nullptr;
    float                                                     atlas_w     = 1.0f;
    float                                                     atlas_h     = 1.0f;
    float                                                     atlas_range = 8.0f;
    std::vector<LineInstance>                                 instances;

    Diligent::float4x4 vp        = Diligent::float4x4::Identity();
    float              fb_w      = 1.0f;
    float              fb_h      = 1.0f;
    float              dpi       = 1.0f;
    float              logical_w = 1.0f;
    float              logical_h = 1.0f;
};

Diligent::float4 lines_color_hex(uint32_t rgb, float a = 1.0f);

bool lines_init(LineBatch* lb, GpuContext* gpu, Diligent::TEXTURE_FORMAT rt_fmt);
void lines_shutdown(LineBatch* lb);
void lines_bind_depth(LineBatch* lb, Diligent::ITextureView* depth_srv);
void lines_bind_atlas(LineBatch* lb, const IconAtlasAsset* atlas);

void lines_begin(LineBatch* lb, const Diligent::float4x4& vp_rel, uint32_t fb_w, uint32_t fb_h, float dpi_scale);
bool lines_project_world(const LineBatch* lb, Diligent::float3 rel_pos, Diligent::float2* out_dp);

void lines_line_2d(
    LineBatch* lb, Diligent::float2 a, Diligent::float2 b, float thickness_dp,
    Diligent::float4 col0, Diligent::float4 col1,
    bool round_caps = true, float dash_period_dp = 0.0f, float dash_ratio = 0.5f, float dash_phase_dp = 0.0f);

void lines_ring_2d(
    LineBatch* lb, Diligent::float2 center, float radius_dp, float thickness_dp,
    Diligent::float4 col0, Diligent::float4 col1,
    float angle_start = 0.0f, float angle_span = kLinesTau,
    bool round_caps = true, float dash_count = 0.0f, float dash_ratio = 0.5f, float dash_phase = 0.0f,
    bool track_bg = false);

void lines_disc_2d(LineBatch* lb, Diligent::float2 center, float radius_dp, Diligent::float4 col);

void lines_rect_2d(
    LineBatch* lb, Diligent::float2 center, Diligent::float2 half_size_dp,
    float corner_r_dp, float thickness_dp,
    Diligent::float4 stroke_or_fill, Diligent::float4 bg_fill = {0.0f, 0.0f, 0.0f, 0.0f});

void lines_bar_2d(
    LineBatch* lb, Diligent::float2 center, Diligent::float2 half_size_dp,
    float corner_r_dp, float fill_frac,
    Diligent::float4 fill_col, Diligent::float4 track_col, float border_dp = 1.0f);

void lines_bracket_2d(
    LineBatch* lb, Diligent::float2 center, Diligent::float2 half_size_dp,
    float arm_len_dp, float thickness_dp, float corner_r_dp,
    Diligent::float4 col, Diligent::float4 bg_tint = {0.0f, 0.0f, 0.0f, 0.0f});

void lines_poly_2d(
    LineBatch* lb, Diligent::float2 center, float radius_dp, int sides, float rotation_rad,
    float thickness_dp, float corner_r_dp,
    Diligent::float4 col, Diligent::float4 bg_fill = {0.0f, 0.0f, 0.0f, 0.0f});

void lines_icon_2d(
    LineBatch* lb, Diligent::float2 center, Diligent::float2 half_size_dp,
    Diligent::float4 fill_col,
    Diligent::float4 outline_col = {0.04f, 0.06f, 0.10f, 0.90f}, float outline_dp = 1.4f,
    float rotation_rad = 0.0f, float glow_dp = 0.0f,
    Diligent::float2 uv0 = {0.0f, 0.0f}, Diligent::float2 uv1 = {1.0f, 1.0f});

void lines_line_3d(
    LineBatch* lb, Diligent::float3 a_rel, Diligent::float3 b_rel, float thickness_dp,
    Diligent::float4 col0, Diligent::float4 col1,
    bool round_caps = true, bool depth_test = true, float occlude_alpha = 0.22f,
    float dash_period_dp = 0.0f, float dash_ratio = 0.5f, float dash_phase_dp = 0.0f);

void lines_ring_3d(
    LineBatch* lb, Diligent::float3 center_rel, Diligent::float3 u_axis, Diligent::float3 v_axis,
    float radius_m, float thickness, Diligent::float4 col0, Diligent::float4 col1,
    float angle_start = 0.0f, float angle_span = kLinesTau,
    bool round_caps = true, bool depth_test = true, float occlude_alpha = 0.22f,
    float dash_count = 0.0f, float dash_ratio = 0.5f, float dash_phase = 0.0f,
    bool world_thick = false);

void lines_poly_3d(
    LineBatch* lb, Diligent::float3 center_rel, Diligent::float3 u_axis, Diligent::float3 v_axis,
    float radius_m, int sides, float rotation_rad, float thickness, float corner_r_m,
    Diligent::float4 col, bool depth_test = true, float occlude_alpha = 0.22f, bool world_thick = false);

void lines_flush(LineBatch* lb, GpuContext* gpu);

} // namespace rts
