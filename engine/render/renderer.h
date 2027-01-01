#pragma once

#include "assets/asset_loader.h"
#include "core/camera.h"
#include "core/config.h"
#include "core/gpu.h"
#include "core/input.h"
#include "core/sim.h"
#include "render/ao.h"
#include "render/lines.h"
#include "render/models.h"
#include "render/shadows.h"
#include "render/terrain.h"
#include "render/ui.h"
#include "render/volumes.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rts {

struct Renderer {
    Diligent::RefCntAutoPtr<Diligent::ITexture>               hdr_1x;
    Diligent::RefCntAutoPtr<Diligent::ITexture>               depth_1x;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                tonemap_cb;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState>         tonemap_pso;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> tonemap_srb;

    ShadowSystem    shadows;
    AoSystem        ao;
    ModelRenderer   models;
    VolumeRenderer  volumes;
    TerrainRenderer terrain;
    LineBatch       lines;
    UiSystem        ui;

    uint32_t        render_w = 1;
    uint32_t        render_h = 1;

    std::vector<std::vector<uint32_t>> active_clusters;
};

bool renderer_init(
    Renderer* r, GpuContext* gpu, GraphicsSettings* settings,
    InputMap* input, const std::string& content_root);

void renderer_shutdown(Renderer* r);
void renderer_resize(Renderer* r, GpuContext* gpu, uint32_t fb_w, uint32_t fb_h);
void renderer_set_terrain(Renderer* r, const HeightMapAsset* map);
void renderer_invalidate_materials(Renderer* r);

struct FrameProfile {
    bool     sync_gpu         = false;
    double   prep_ms          = 0.0;
    double   prepass_terr_ms  = 0.0;
    double   prepass_mod_ms   = 0.0;
    double   ssao_ms          = 0.0;
    double   shadows_ms       = 0.0;
    double   hdr_terr_ms      = 0.0;
    double   hdr_mod_ms       = 0.0;
    double   volumes_ms       = 0.0;
    double   tonemap_ms       = 0.0;
    double   lines_cpu_ms     = 0.0;
    double   lines_gpu_ms     = 0.0;
    double   ui_ms            = 0.0;
    uint32_t model_count      = 0;
    uint32_t line_instances   = 0;
};

void renderer_render_frame(
    Renderer* r, GpuContext* gpu, const AssetStore* assets,
    const GraphicsSettings& settings, const CameraView& cam,
    const ExtractedScene& scene, Diligent::float3 light_dir,
    bool render_terrain = true,
    const std::function<void(LineBatch*)>& draw_lines = {},
    FrameProfile* profile = nullptr);

} // namespace rts
