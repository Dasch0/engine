#pragma once

#include "assets/asset_loader.h"
#include "core/camera.h"
#include "core/gpu.h"
#include "core/sim.h"
#include "render/lines.h"
#include "render/renderer.h"

#include <cstdint>
#include <string>
#include <vector>

namespace rts {

struct ModelViewer {
    bool                     active            = false;
    OrbitCamera              camera{};
    std::vector<std::string> mesh_files;
    std::vector<std::string> trim_dirs;
    int                      selected_mesh_idx = -1;
    int                      selected_trim_idx = -1;
    std::string              loaded_mesh_name;
    std::string              loaded_trim_name;
    uint32_t                 mesh_id           = UINT32_MAX;
    uint32_t                 trimsheet_id      = 0;

    bool                     show_sockets      = true;
    int                      selected_socket   = -1;
    bool                     show_grid         = true;
    bool                     show_bounds       = false;

    // Parallel to active mesh sockets; placeholder hook for socket-attached FX previews
    std::vector<uint8_t>     socket_fx_enabled;
};

void model_viewer_refresh_lists(ModelViewer* mv, const AssetStore* assets);

bool model_viewer_load_mesh(
    ModelViewer* mv, AssetStore* assets, GpuContext* gpu,
    const std::string& name_or_path, bool force_reload = false);

bool model_viewer_load_trimsheet(
    ModelViewer* mv, AssetStore* assets, GpuContext* gpu, Renderer* renderer,
    const std::string& name_or_dir, bool force_reload = false);

void model_viewer_frame(ModelViewer* mv, const AssetStore* assets);
void model_viewer_focus_socket(ModelViewer* mv, const AssetStore* assets, int socket_idx);
void model_viewer_toggle_socket_fx(ModelViewer* mv, int socket_idx);

void model_viewer_build_scene(
    const ModelViewer* mv, const AssetStore* assets, ExtractedScene* out);

void model_viewer_draw_overlays(
    const ModelViewer* mv, const AssetStore* assets, LineBatch* lb);

} // namespace rts
