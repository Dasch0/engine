#include "assets/asset_loader.h"
#include "core/camera.h"
#include "core/config.h"
#include "core/gpu.h"
#include "core/input.h"
#include "core/sim.h"
#include "editor/model_viewer.h"
#include "game_sim.h"
#include "render/renderer.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

void sync_model_viewer_ui(rts::UiSystem* ui, const rts::ModelViewer* mv, const rts::AssetStore* assets) {
    std::string              info = "No model loaded";
    std::vector<std::string> sock_names;

    if (mv->mesh_id < assets->meshes.size()) {
        const rts::MeshAsset& m = assets->meshes[mv->mesh_id];
        char buf[192];
        std::string base = std::filesystem::path(mv->loaded_mesh_name).filename().string();
        std::snprintf(buf, sizeof(buf), "%s | %u tris | %u cl | %u sock",
                      base.c_str(), m.header.base_triangles, m.header.cluster_count, m.header.socket_count);
        info = buf;
        sock_names.reserve(m.sockets.size());
        for (const auto& s : m.sockets) sock_names.emplace_back(s.name);
    }

    rts::ui_sync_model_viewer(
        ui, mv->mesh_files, mv->selected_mesh_idx,
        mv->trim_dirs, mv->selected_trim_idx, info,
        sock_names, mv->socket_fx_enabled, mv->selected_socket,
        mv->show_sockets, mv->show_grid, mv->show_bounds);
}

} // namespace

int main(int argc, char** argv) {
    using namespace rts;

    std::string content_dir  = RTS_CONTENT_DIR;
    std::string map_arg;
    std::string bc4_arg;
    std::string insets_arg;
    std::string mesh_arg;
    std::string trim_arg     = "default";
    bool        start_editor = false;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--map") == 0 && i + 1 < argc)          map_arg      = argv[++i];
        else if (std::strcmp(argv[i], "--bc4") == 0 && i + 1 < argc)     bc4_arg      = argv[++i];
        else if (std::strcmp(argv[i], "--insets") == 0 && i + 1 < argc)  insets_arg   = argv[++i];
        else if (std::strcmp(argv[i], "--mesh") == 0 && i + 1 < argc)    mesh_arg     = argv[++i];
        else if (std::strcmp(argv[i], "--trim") == 0 && i + 1 < argc)    trim_arg     = argv[++i];
        else if (std::strcmp(argv[i], "--content") == 0 && i + 1 < argc) content_dir  = argv[++i];
        else if (std::strcmp(argv[i], "--editor") == 0)                  start_editor = true;
    }

    const std::string settings_path = content_dir + "/config/settings.cfg";
    const std::string actions_tpl   = content_dir + "/config/actions.tpl";
    const std::string controls_path = content_dir + "/config/controls.cfg";

    GraphicsSettings settings{};
    settings_load(settings_path, &settings);

    InputMap input{};
    input_load_template(&input, actions_tpl);
    input_load_bindings(&input, controls_path);

    const ActionId act_menu   = input_find_action(&input, "toggle_menu");
    const ActionId act_fwd    = input_find_action(&input, "camera_forward");
    const ActionId act_back   = input_find_action(&input, "camera_back");
    const ActionId act_left   = input_find_action(&input, "camera_left");
    const ActionId act_right  = input_find_action(&input, "camera_right");
    const ActionId act_reset  = input_find_action(&input, "camera_reset");
    const ActionId act_tmode  = input_find_action(&input, "terrain_mode");
    const ActionId act_sun_l  = input_find_action(&input, "sun_ccw");
    const ActionId act_sun_r  = input_find_action(&input, "sun_cw");

    GpuContext gpu{};
    if (!gpu_init(&gpu, "RTS Engine", settings, RTS_SHADERS_DIR)) {
        std::fprintf(stderr, "gpu_init failed\n");
        return 1;
    }

    AssetStore assets{};
    assets_init(&assets, content_dir);

    HeightMapAsset terrain_map{};
    bool has_terrain = !map_arg.empty() && assets_load_heightmap(&assets, &gpu, map_arg, &terrain_map);
    if (has_terrain && !bc4_arg.empty()) {
        assets_load_heightmap_bc4(&assets, &gpu, bc4_arg, &terrain_map.bc4);
    }
    if (has_terrain && !insets_arg.empty()) {
        assets_load_heightmap_insets(&assets, &gpu, insets_arg, &terrain_map.insets);
    }

    uint32_t trim_id = assets_load_trimsheet(&assets, &gpu, trim_arg);
    uint32_t mesh_id = mesh_arg.empty() ? 0 : assets_load_mesh(&assets, &gpu, mesh_arg);

    Renderer renderer{};
    if (!renderer_init(&renderer, &gpu, &settings, &input, content_dir)) {
        std::fprintf(stderr, "renderer_init failed\n");
        assets_shutdown(&assets);
        gpu_shutdown(&gpu);
        return 1;
    }
    if (has_terrain) renderer_set_terrain(&renderer, &terrain_map);

    SimSession sim{};
    game::GameSimContext sim_ctx{};
    sim_ctx.starter_mesh_id      = mesh_id;
    sim_ctx.starter_trimsheet_id = trim_id;
    sim_ctx.terrain              = has_terrain ? &terrain_map : nullptr;

    std::string sim_err;
    if (!game::game_sim_setup(&sim, &sim_ctx, &sim_err)) {
        std::fprintf(stderr, "game_sim_setup failed: %s\n", sim_err.c_str());
    }

    ModelViewer model_viewer{};
    model_viewer.trimsheet_id     = trim_id;
    model_viewer.loaded_trim_name = trim_arg;
    model_viewer_refresh_lists(&model_viewer, &assets);
    if (!mesh_arg.empty()) {
        model_viewer_load_mesh(&model_viewer, &assets, &gpu, mesh_arg);
    } else if (!model_viewer.mesh_files.empty()) {
        model_viewer_load_mesh(&model_viewer, &assets, &gpu, model_viewer.mesh_files[0]);
    }
    if (start_editor) {
        model_viewer.active       = true;
        renderer.ui.editor_active = true;
        renderer.ui.menu_open     = false;
    }
    sync_model_viewer_ui(&renderer.ui, &model_viewer, &assets);

    RtsCamera camera{};
    auto sample_h = [&](double wx, double wz) -> double {
        return has_terrain ? heightmap_sample_m(&terrain_map, wx, wz) : 0.0;
    };
    double h_min = has_terrain ? terrain_map.header.height_min_m : -10.0;
    double h_max = has_terrain ? terrain_map.header.height_max_m :  10.0;
    if (has_terrain) {
        camera.configure_world(terrain_map.header.world_width_m, terrain_map.header.world_depth_m);
        double tx = 0.0, tz = 0.0;
        double dist = std::min(terrain_map.header.world_width_m * 0.12, 45000.0);
        if (!terrain_map.insets.regions.empty()) {
            const auto& r = terrain_map.insets.regions.back();
            tx = r.world_min_x_m + r.world_width_m * 0.5;
            tz = r.world_min_z_m + r.world_depth_m * 0.5;
            dist = std::max(r.world_width_m * 1.6, 2500.0);
        }
        camera.snap_to(tx, tz, dist, 0.0, 0.0, sample_h);
    } else {
        camera.configure_world(4000.0, 4000.0);
        camera.snap_to(0.0, 0.0, 220.0, 0.0, 0.0, sample_h);
    }

    ExtractedScene              scene{};
    std::vector<UiEditorAction> ed_actions;
    float    sun_yaw     = 0.65f;
    bool     orbiting    = false;
    bool     mv_orbiting = false;
    bool     mv_panning  = false;
    bool     running     = true;
    uint64_t prev_ns     = SDL_GetTicksNS();

    while (running) {
        uint64_t now_ns = SDL_GetTicksNS();
        double   dt     = static_cast<double>(now_ns - prev_ns) * 1e-9;
        if (dt > 0.1) dt = 0.1;
        prev_ns = now_ns;
        uint64_t now_ms = SDL_GetTicks();

        input_begin_frame(&input, now_ms);

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) {
                running = false;
                continue;
            }
            if (ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                int w = 0, h = 0;
                SDL_GetWindowSizeInPixels(gpu.window, &w, &h);
                if (w > 0 && h > 0) {
                    gpu_on_resize(&gpu, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
                    renderer_resize(&renderer, &gpu, gpu.fb_w, gpu.fb_h);
                }
                continue;
            }
            if (ev.type == SDL_EVENT_DROP_FILE && ev.drop.data) {
                std::string dropped = ev.drop.data;
                if (std::filesystem::path(dropped).extension() == ".mesh") {
                    model_viewer.active       = true;
                    renderer.ui.editor_active = true;
                    renderer.ui.menu_open     = false;
                    model_viewer_refresh_lists(&model_viewer, &assets);
                    model_viewer_load_mesh(&model_viewer, &assets, &gpu, dropped, true);
                    sync_model_viewer_ui(&renderer.ui, &model_viewer, &assets);
                }
                continue;
            }

            if (input.capturing) {
                input_process_event(&input, ev, now_ms, true);
                ui_sync(&renderer.ui);
                continue;
            }

            ui_process_event(&renderer.ui, gpu.window, &ev);
            bool ui_block = ui_wants_mouse(&renderer.ui);
            input_process_event(&input, ev, now_ms, !ui_block);

            if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                if (ev.button.button == SDL_BUTTON_LEFT)   mv_orbiting = false;
                if (ev.button.button == SDL_BUTTON_MIDDLE) { camera.end_grab(); mv_panning = false; }
                if (ev.button.button == SDL_BUTTON_RIGHT)  { orbiting = false; mv_orbiting = false; }
            }

            if (ui_block) continue;

            if (model_viewer.active) {
                if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                    model_viewer.camera.zoom_wheel(ev.wheel.y);
                } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                    if (ev.button.button == SDL_BUTTON_LEFT) {
                        if (SDL_GetModState() & SDL_KMOD_SHIFT) mv_panning  = true;
                        else                                    mv_orbiting = true;
                    } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                        mv_orbiting = true;
                    } else if (ev.button.button == SDL_BUTTON_MIDDLE) {
                        mv_panning = true;
                    }
                } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                    if (mv_orbiting) model_viewer.camera.orbit_delta(ev.motion.xrel, ev.motion.yrel);
                    if (mv_panning)  model_viewer.camera.pan_delta(ev.motion.xrel, ev.motion.yrel);
                }
                continue;
            }

            int win_w = 1, win_h = 1;
            SDL_GetWindowSize(gpu.window, &win_w, &win_h);

            if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                float mx = 0.0f, my = 0.0f;
                SDL_GetMouseState(&mx, &my);
                camera.zoom_at_cursor(ev.wheel.y, mx, my, win_w, win_h, h_min, h_max, sample_h);
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (ev.button.button == SDL_BUTTON_MIDDLE) {
                    camera.begin_grab(ev.button.x, ev.button.y, win_w, win_h, h_min, h_max, sample_h);
                } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                    orbiting = true;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                if (camera.grabbing) camera.update_grab(ev.motion.x, ev.motion.y, win_w, win_h);
                if (orbiting)        camera.orbit_delta(ev.motion.xrel, ev.motion.yrel);
            }
        }

        if (input_consume_capture_committed(&input)) {
            input_save_bindings(&input, controls_path);
            ui_sync(&renderer.ui);
        }
        if (ui_consume_bindings_changed(&renderer.ui)) {
            input_save_bindings(&input, controls_path);
        }
        if (ui_consume_display_changed(&renderer.ui)) {
            gpu_apply_display(&gpu, settings.width, settings.height, settings.window_mode);
            renderer_resize(&renderer, &gpu, gpu.fb_w, gpu.fb_h);
        }
        if (ui_consume_settings_changed(&renderer.ui)) {
            settings_save(settings_path, settings);
        }
        if (ui_consume_quit(&renderer.ui)) {
            running = false;
        }

        ui_consume_editor_actions(&renderer.ui, &ed_actions);
        if (!ed_actions.empty()) {
            for (const auto& a : ed_actions) {
                switch (a.cmd) {
                    case UiEditorCmd::OpenModelViewer:
                        model_viewer.active = true;
                        model_viewer_refresh_lists(&model_viewer, &assets);
                        if (model_viewer.mesh_id == UINT32_MAX && !model_viewer.mesh_files.empty()) {
                            model_viewer_load_mesh(&model_viewer, &assets, &gpu, model_viewer.mesh_files[0]);
                        }
                        break;
                    case UiEditorCmd::CloseEditor:
                        model_viewer.active = false;
                        break;
                    case UiEditorCmd::RefreshAssets:
                        model_viewer_refresh_lists(&model_viewer, &assets);
                        break;
                    case UiEditorCmd::SelectMesh:
                        if (a.index >= 0 && a.index != model_viewer.selected_mesh_idx &&
                            static_cast<size_t>(a.index) < model_viewer.mesh_files.size()) {
                            model_viewer_load_mesh(&model_viewer, &assets, &gpu, model_viewer.mesh_files[static_cast<size_t>(a.index)]);
                        }
                        break;
                    case UiEditorCmd::ReloadMesh:
                        if (!model_viewer.loaded_mesh_name.empty()) {
                            model_viewer_load_mesh(&model_viewer, &assets, &gpu, model_viewer.loaded_mesh_name, true);
                        }
                        if (!model_viewer.loaded_trim_name.empty()) {
                            model_viewer_load_trimsheet(&model_viewer, &assets, &gpu, &renderer, model_viewer.loaded_trim_name, true);
                        }
                        break;
                    case UiEditorCmd::SelectTrimsheet:
                        if (a.index >= 0 && a.index != model_viewer.selected_trim_idx &&
                            static_cast<size_t>(a.index) < model_viewer.trim_dirs.size()) {
                            model_viewer_load_trimsheet(&model_viewer, &assets, &gpu, &renderer, model_viewer.trim_dirs[static_cast<size_t>(a.index)]);
                        }
                        break;
                    case UiEditorCmd::SelectSocket:
                        model_viewer.selected_socket = a.index;
                        break;
                    case UiEditorCmd::FocusSocket:
                        model_viewer_focus_socket(&model_viewer, &assets, a.index);
                        break;
                    case UiEditorCmd::ToggleSocketFx:
                        model_viewer_toggle_socket_fx(&model_viewer, a.index);
                        break;
                    case UiEditorCmd::ToggleSockets:
                        model_viewer.show_sockets = !model_viewer.show_sockets;
                        break;
                    case UiEditorCmd::ToggleGrid:
                        model_viewer.show_grid = !model_viewer.show_grid;
                        break;
                    case UiEditorCmd::ToggleBounds:
                        model_viewer.show_bounds = !model_viewer.show_bounds;
                        break;
                    default:
                        break;
                }
            }
            sync_model_viewer_ui(&renderer.ui, &model_viewer, &assets);
            ed_actions.clear();
        }

        if (input_pressed(&input, act_menu)) {
            ui_set_menu_open(&renderer.ui, !ui_is_menu_open(&renderer.ui));
        }

        if (!ui_is_menu_open(&renderer.ui)) {
            if (input_down(&input, act_sun_l)) sun_yaw -= static_cast<float>(dt * 0.9);
            if (input_down(&input, act_sun_r)) sun_yaw += static_cast<float>(dt * 0.9);

            if (model_viewer.active) {
                if (input_pressed(&input, act_reset)) model_viewer_frame(&model_viewer, &assets);
            } else {
                double fwd   = (input_down(&input, act_fwd)   ? 1.0 : 0.0) - (input_down(&input, act_back) ? 1.0 : 0.0);
                double right = (input_down(&input, act_right) ? 1.0 : 0.0) - (input_down(&input, act_left) ? 1.0 : 0.0);
                camera.pan_keys(fwd, right, dt);

                if (input_pressed(&input, act_reset)) camera.reset_orbit();
                if (input_pressed(&input, act_tmode)) {
                    settings.terrain_mode = (settings.terrain_mode == TerrainShadeMode::ClayPbr)
                        ? TerrainShadeMode::Heightmap
                        : TerrainShadeMode::ClayPbr;
                    settings_save(settings_path, settings);
                }
                sim_step(&sim, dt);
            }
        }

        Diligent::float3 light_dir = Diligent::normalize(Diligent::float3{
            std::cos(sun_yaw) * 0.72f, 0.69f, std::sin(sun_yaw) * 0.72f
        });
        float aspect = static_cast<float>(gpu.fb_w) / static_cast<float>(std::max(1u, gpu.fb_h));

        if (model_viewer.active) {
            CameraView cam = camera_view_from_orbit(model_viewer.camera, aspect);
            model_viewer_build_scene(&model_viewer, &assets, &scene);
            renderer_render_frame(
                &renderer, &gpu, &assets, settings, cam, scene, light_dir, false,
                [&](LineBatch* lb) {
                    model_viewer_draw_overlays(&model_viewer, &assets, lb);
                });
        } else {
            camera.update(dt, sample_h);
            CameraView cam = camera_view_from_rts(camera, aspect);
            sim_extract_scene(&sim, camera.eye_x, camera.eye_y, camera.eye_z, &scene);
            renderer_render_frame(
                &renderer, &gpu, &assets, settings, cam, scene, light_dir, true,
                [&](LineBatch* lb) {
                    for (const auto& inst : scene.models) {
                        lines_ring_3d(
                            lb, inst.pos_rel, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                            16.0f, 1.5f,
                            lines_color_hex(0x4CC9F0, 0.85f), lines_color_hex(0x4CC9F0, 0.85f));
                    }
                });
        }

        gpu_present(&gpu);
    }

    sim_shutdown(&sim);
    renderer_shutdown(&renderer);
    assets_shutdown(&assets);
    gpu_shutdown(&gpu);
    return 0;
}
