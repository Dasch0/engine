#pragma once

#include "assets/asset_loader.h"
#include "core/config.h"
#include "core/gpu.h"
#include "render/shadows.h"

#include <cstdint>
#include <vector>

namespace rts {

inline constexpr uint32_t kTerrainPatchGridDim = 32;
inline constexpr uint32_t kTerrainMaxPatches   = 2048;
inline constexpr uint32_t kTerrainMaxInsets    = 16;

struct HeightPatchGPU {
    Diligent::float4 rel_origin_size;
    Diligent::float4 uv_origin_size;
    Diligent::float4 morph_lod;
};

struct InsetRegionGPU {
    Diligent::float4 rel_min_size;
    Diligent::float4 elev_params;
    Diligent::float4 page_info;
    Diligent::float4 extra_info;
};

struct TerrainBoundsPyramid {
    static constexpr int kDepth = 9;
    std::vector<float> min_y[kDepth];
    std::vector<float> max_y[kDepth];
};

struct TerrainRenderer {
    const HeightMapAsset* map = nullptr;
    TerrainBoundsPyramid  bounds;
    int                   max_lod = 0;

    Diligent::RefCntAutoPtr<Diligent::IBuffer>                patch_vb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                patch_ib;
    uint32_t                                                  patch_index_count = 0;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                patch_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                inset_region_buf;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                cb;

    Diligent::RefCntAutoPtr<Diligent::IPipelineState>         depth_pso;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState>         color_pso;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> depth_srb;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> srb_classic;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> srb_vsm;

    Diligent::RefCntAutoPtr<Diligent::ITexture>               dummy_bc4_tiles;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                dummy_bc4_meta;
    Diligent::RefCntAutoPtr<Diligent::ITexture>               dummy_inset_pages;

    std::vector<HeightPatchGPU>                               patches;
};

bool terrain_init(TerrainRenderer* t, GpuContext* gpu, Diligent::TEXTURE_FORMAT hdr_fmt);
void terrain_shutdown(TerrainRenderer* t);
void terrain_set_map(TerrainRenderer* t, const HeightMapAsset* map);
void terrain_bind_resources(TerrainRenderer* t, const ShadowSystem* shadows, Diligent::ITextureView* ao_view);

void terrain_prepare(
    TerrainRenderer* t, GpuContext* gpu,
    double cam_x, double cam_y, double cam_z,
    const Diligent::float4x4& vp_rel, const Diligent::float4x4& light_vp,
    Diligent::float3 light_dir, bool vol_shadow_on,
    TerrainShadeMode shade_mode, ShadowQuality shadow_q, RenderDetail detail,
    bool ao_enabled, bool pom_enabled, uint32_t fb_w, uint32_t fb_h);

void terrain_draw_prepass(TerrainRenderer* t, GpuContext* gpu);
void terrain_draw_color(TerrainRenderer* t, GpuContext* gpu, ShadowQuality shadow_q);

} // namespace rts
