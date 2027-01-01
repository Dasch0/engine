#pragma once

#include "assets/asset_loader.h"
#include "core/config.h"
#include "core/gpu.h"
#include "core/sim.h"
#include "render/shadows.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace rts {

inline constexpr uint32_t kModelsMaxInstances = 16384;
inline constexpr float    kModelMinScreenPx   = 3.0f;

struct ModelInstanceGPU {
    Diligent::float4x4 model;
    Diligent::float4x4 mvp;
};

struct ModelDrawBatch {
    uint32_t trimsheet_id   = 0;
    uint32_t mesh_id        = 0;
    uint32_t index_count    = 0;
    uint32_t first_index    = 0;
    uint32_t first_instance = 0;
    uint32_t instance_count = 0;
};

struct ModelRenderer {
    Diligent::RefCntAutoPtr<Diligent::IPipelineState> prepass_pso;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState> pbr_pso;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>        prepass_cb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>        frame_cb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>        inst_vb;

    std::vector<ModelInstanceGPU> inst_scratch;
    std::vector<ModelDrawBatch>   batches;

    std::unordered_map<uint32_t, Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding>> prepass_srbs;
    std::unordered_map<uint32_t, Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding>> pbr_classic_srbs;
    std::unordered_map<uint32_t, Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding>> pbr_vsm_srbs;
};

bool models_init(ModelRenderer* m, GpuContext* gpu, Diligent::TEXTURE_FORMAT hdr_fmt);
void models_shutdown(ModelRenderer* m);
void models_invalidate_srbs(ModelRenderer* m);

void models_select_clod(
    const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    float znear, float proj_y, float screen_h, float error_px,
    std::vector<std::vector<uint32_t>>* out_clusters);

void models_prepare_batches(
    ModelRenderer* m, GpuContext* gpu, const AssetStore* assets,
    const std::vector<RenderModelInstance>& models,
    const std::vector<std::vector<uint32_t>>& active_clusters,
    const Diligent::float4x4& vp_rel,
    float px_per_rad = 0.0f);

void models_draw_prepass(
    ModelRenderer* m, GpuContext* gpu, const AssetStore* assets,
    const Diligent::float4x4& vp_rel);

void models_draw_pbr(
    ModelRenderer* m, GpuContext* gpu, const AssetStore* assets,
    const ShadowSystem* shadows, Diligent::ITextureView* ao_view,
    const Diligent::float4x4& vp_rel, const Diligent::float4x4& light_vp,
    Diligent::float3 light_dir, bool vol_shadow_on,
    ShadowQuality shadow_q, bool ao_enabled, uint32_t fb_w, uint32_t fb_h);

} // namespace rts
