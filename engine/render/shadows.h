#pragma once

#include "assets/asset_loader.h"
#include "core/config.h"
#include "core/gpu.h"
#include "core/sim.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace rts {

inline constexpr uint32_t kShadowMapSize      = 2048;
inline constexpr uint32_t kVsmPoolSize        = 4096;
inline constexpr uint32_t kVsmPhysPerSide     = 32;
inline constexpr uint32_t kVsmMaxPhysPages    = kVsmPhysPerSide * kVsmPhysPerSide;
inline constexpr uint32_t kVsmMaxVirtPages    = 128 * 128;
inline constexpr uint32_t kVsmCasterMaskWords = kVsmMaxVirtPages / 32;
inline constexpr uint32_t kVsmMaxBatches      = 1024;
inline constexpr uint32_t kVsmMaxCasters      = 16384;
inline constexpr uint32_t kVsmMaxPairs        = 65536;
inline constexpr uint32_t kVolShadowSize      = 512;

struct ShadowSystem {
    Diligent::RefCntAutoPtr<Diligent::ITexture> shadow_map;
    Diligent::RefCntAutoPtr<Diligent::ITexture> vsm_pool;
    Diligent::RefCntAutoPtr<Diligent::ITexture> vol_shadow_map;

    Diligent::RefCntAutoPtr<Diligent::IBuffer> classic_inst_vb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_req_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_table_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_active_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_counter_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_indirect_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_caster_mask_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_casters_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_batches_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_pairs_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_batch_bases_buf;

    Diligent::RefCntAutoPtr<Diligent::IBuffer> shadow_cb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_alloc_cb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_mark_cb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vsm_render_cb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> vol_shadow_cb;

    Diligent::RefCntAutoPtr<Diligent::IPipelineState> shadow_pso;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState> vsm_clear_pso;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState> vsm_mark_pso;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState> vsm_alloc_pso;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState> vsm_render_pso;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState> vol_shadow_pso;

    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> vsm_clear_srb;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> vsm_mark_srb;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> vsm_alloc_srb;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> vol_shadow_srb;

    std::unordered_map<uint32_t, Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding>> classic_srbs;
    std::unordered_map<uint32_t, Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding>> vsm_srbs;
};

bool shadows_init(ShadowSystem* s, GpuContext* gpu);
void shadows_shutdown(ShadowSystem* s);
void shadows_invalidate_srbs(ShadowSystem* s);
void shadows_bind_depth(ShadowSystem* s, Diligent::ITextureView* depth_srv);

void shadows_compute_light_vp(
    Diligent::float3 light_dir,
    double eye_x, double eye_y, double eye_z,
    Diligent::float3 focus_rel,
    float radius,
    uint32_t snap_res,
    float min_depth_half,
    Diligent::float4x4* out_light_vp,
    float* out_ray_len);

void shadows_render_classic(
    ShadowSystem* s, GpuContext* gpu, const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    const std::vector<std::vector<uint32_t>>& active_clusters_per_model,
    const Diligent::float4x4& light_vp,
    float px_per_rad = 0.0f, float min_screen_px = 0.0f);

void shadows_render_vsm(
    ShadowSystem* s, GpuContext* gpu, const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    const std::vector<std::vector<uint32_t>>& active_clusters_per_model,
    const Diligent::float4x4& inv_vp, const Diligent::float4x4& light_vp,
    uint32_t fb_w, uint32_t fb_h, uint32_t vsm_vpages,
    float px_per_rad = 0.0f, float min_screen_px = 0.0f);

void shadows_render_volumes(
    ShadowSystem* s, GpuContext* gpu,
    const Diligent::float4x4& light_vp, float light_ray_len,
    const std::vector<RenderVolumeCone>& volumes, bool enabled);

} // namespace rts
