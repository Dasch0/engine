#include "assets/asset_loader.h"
#include "audio/audio.h"
#include "core/camera.h"
#include "core/config.h"
#include "core/gpu.h"
#include "core/input.h"
#include "deck.h"
#include "editor/model_viewer.h"
#include "game_sim.h"
#include "lobby.h"
#include "render/renderer.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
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

void sync_lobby_ui(
    rts::UiSystem* ui,
    const game::LobbySession& lobby,
    const std::vector<std::string>& maps,
    const std::vector<game::Deck>& decks,
    int sel_deck)
{
    int sel_map = 0;
    for (size_t i = 0; i < maps.size(); ++i) {
        if (maps[i] == lobby.map_name) { sel_map = static_cast<int>(i); break; }
    }
    std::vector<std::string> deck_names;
    deck_names.reserve(decks.size());
    for (const auto& d : decks) deck_names.push_back(d.name);

    std::vector<rts::UiLobbyPlayerInfo> players;
    players.reserve(lobby.players.size());
    for (const auto& p : lobby.players) {
        players.push_back({p.name, p.deck.name, p.ready, p.is_leader});
    }
    rts::ui_sync_lobby(
        ui,
        lobby.role == game::LobbyRole::Host,
        lobby.status_text,
        lobby.host_ip,
        lobby.port,
        maps, sel_map, lobby.map_name,
        deck_names, sel_deck,
        lobby.local_ready,
        players);
}

void sync_scenarios_ui(
    rts::UiSystem* ui,
    const std::vector<std::string>& replay_paths,
    const std::string& status)
{
    std::vector<rts::UiScenarioInfo> scenarios;
    for (const auto& sc : game::scenario_catalog()) {
        scenarios.push_back({static_cast<int>(sc.id), sc.label});
    }
    std::vector<std::string> replay_names;
    replay_names.reserve(replay_paths.size());
    for (const auto& p : replay_paths) {
        replay_names.push_back(std::filesystem::path(p).filename().string());
    }
    rts::ui_sync_scenarios(ui, scenarios, replay_names, status);
}

bool can_save_replay(const game::MatchSession& match) {
    return match.active &&
           match.mode != game::MatchMode::Replay &&
           match.recorder.active &&
           match.recorder.data.header.total_ticks > 0;
}

void sync_match_ui(
    rts::UiSystem* ui,
    const game::MatchSession& match,
    const game::Deck& active_deck,
    int armed_unit_id,
    uint8_t active_team,
    bool reveal_all,
    int spectator_pov,
    const std::string& save_status)
{
    std::string status = save_status;
    const bool is_play = (match.mode == game::MatchMode::Play);
    const bool sandbox = match.active && is_play && match.launch.players.size() <= 1;
    if (match.active && status.empty()) {
        if (match.sim.world.handshake_rejected) {
            status = (match.mode == game::MatchMode::SpectatorLive)
                ? "Spectate rejected"
                : "Connection rejected";
        } else if (is_play && match.launch.players.size() > 1 && !match.sim.world.match_started) {
            status = "Waiting for peers...";
        } else if (match.mode == game::MatchMode::SpectatorLive && !match.sim.world.match_started) {
            status = "Connecting...";
        } else if (is_play && armed_unit_id >= 0) {
            const game::UnitDef* def = game::unit_find(static_cast<uint16_t>(armed_unit_id));
            status = def ? (std::string("Deploy: ") + def->label) : "Deploy";
        }
    }

    std::vector<rts::UiDeckUnitInfo> units;
    if (is_play) {
        for (uint16_t uid : active_deck.unit_ids) {
            if (const game::UnitDef* def = game::unit_find(uid)) {
                units.push_back({static_cast<int>(def->id), def->label, false});
            }
        }
    }

    rts::UiPlaybackState pb{};
    pb.mode       = static_cast<int>(match.mode);
    pb.paused     = match.paused;
    pb.speed_x100 = static_cast<int>(std::lround(match.playback_speed * 100.0f));
    pb.can_save   = can_save_replay(match);
    pb.pov        = spectator_pov;

    rts::ui_sync_match(ui, match.active, status, units, armed_unit_id,
                       sandbox, static_cast<int>(active_team), reveal_all, pb);
}

std::string format_perf_text(const game::MatchSession& match, double fps, uint32_t scenario_duration) {
    const char* mode_str = "Live";
    if (match.mode == game::MatchMode::Replay)   mode_str = "Replay";
    if (match.mode == game::MatchMode::Scenario) mode_str = "Scenario";

    char buf[192];
    int n = std::snprintf(buf, sizeof(buf),
                          "%s | %.0f FPS | Tick %.1fms (Sen %.1fms) | %uu | T %u/%u | t=%u",
                          mode_str, fps, match.perf.avg_tick_ms, match.perf.last_sensor_ms,
                          match.perf.unit_count, match.perf.tracks_t0, match.perf.tracks_t1,
                          match.sim.world.current_tick);
    if (n < 0) return {};
    size_t pos = std::min<size_t>(static_cast<size_t>(n), sizeof(buf) - 1);

    const uint32_t total = (match.mode == game::MatchMode::Replay)
        ? match.replay_player.data.header.total_ticks
        : ((match.mode == game::MatchMode::Scenario) ? scenario_duration : 0u);
    if (total > 0 && pos < sizeof(buf) - 1) {
        int m = std::snprintf(buf + pos, sizeof(buf) - pos, "/%u", total);
        if (m > 0) pos = std::min<size_t>(pos + static_cast<size_t>(m), sizeof(buf) - 1);
    }
    if (match.mode == game::MatchMode::Replay && match.replay_player.finished && pos < sizeof(buf) - 1) {
        std::snprintf(buf + pos, sizeof(buf) - pos, " [END]");
    }
    return buf;
}

void draw_sensor_cone(
    rts::LineBatch* lb,
    const rts::RtsCamera& cam,
    const rts::HeightMapAsset* terrain,
    const rts::TerrainLosIndex* los_idx,
    const game::AirUnitView& u,
    const rts::SensorSlot& slot,
    Diligent::float4 col_edge,
    Diligent::float4 col_arc)
{
    const bool omni   = (slot.cos_half_fov <= -0.999f);
    const float half  = omni ? 3.14159265f : std::acos(std::clamp(slot.cos_half_fov, -1.0f, 1.0f));
    const int   segs  = omni ? 48 : 32;
    const double r    = static_cast<double>(slot.max_range_m);
    const double eye_y = u.y + 2.0;

    std::vector<Diligent::float3> pts;
    pts.reserve(static_cast<size_t>(segs) + 1);

    for (int i = 0; i <= segs; ++i) {
        const double frac = static_cast<double>(i) / static_cast<double>(segs);
        const double ang  = omni
            ? (u.yaw + frac * 6.28318530718)
            : (u.yaw - static_cast<double>(half) + frac * 2.0 * static_cast<double>(half));
        const double ex   = u.x + std::sin(ang) * r;
        const double ez   = u.z + std::cos(ang) * r;
        const double egnd = terrain ? rts::heightmap_sample_m(terrain, ex, ez) : 0.0;
        const double ey   = egnd + 8.0; // Low-altitude envelope horizon

        double hit_t = 1.0;
        rts::terrain_los_trace(terrain, los_idx, u.x, eye_y, u.z, ex, ey, ez, &hit_t);

        const double px   = u.x + (ex - u.x) * hit_t;
        const double pz   = u.z + (ez - u.z) * hit_t;
        const double pgnd = terrain ? rts::heightmap_sample_m(terrain, px, pz) : 0.0;
        pts.push_back({
            static_cast<float>(px - cam.eye_x),
            static_cast<float>(pgnd + 1.5 - cam.eye_y),
            static_cast<float>(pz - cam.eye_z)
        });
    }

    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        rts::lines_line_3d(lb, pts[i], pts[i + 1], 1.5f, col_arc, col_arc, true, true, 0.18f);
    }

    if (!omni && pts.size() >= 2) {
        Diligent::float3 origin_rel{
            static_cast<float>(u.x - cam.eye_x),
            static_cast<float>(u.ground_y + 1.5 - cam.eye_y),
            static_cast<float>(u.z - cam.eye_z)
        };
        rts::lines_line_3d(lb, origin_rel, pts.front(), 1.3f, col_edge, col_arc, true, true, 0.18f, 10.0f, 0.5f);
        rts::lines_line_3d(lb, origin_rel, pts.back(),  1.3f, col_edge, col_arc, true, true, 0.18f, 10.0f, 0.5f);
    }
}

Diligent::float3 quat_rotate_vec(float qx, float qy, float qz, float qw, Diligent::float3 v) {
    Diligent::float3 u{qx, qy, qz};
    return 2.0f * Diligent::dot(u, v) * u
         + (qw * qw - Diligent::dot(u, u)) * v
         + 2.0f * qw * Diligent::cross(u, v);
}

bool project_world_to_window(
    const rts::RtsCamera& cam,
    int win_w, int win_h,
    double wx, double wy, double wz,
    float* out_x, float* out_y)
{
    float aspect = static_cast<float>(win_w) / static_cast<float>(std::max(1, win_h));
    Diligent::float4x4 vp_rel;
    cam.build_matrices(aspect, nullptr, nullptr, &vp_rel);

    Diligent::float4 p{
        static_cast<float>(wx - cam.eye_x),
        static_cast<float>(wy - cam.eye_y),
        static_cast<float>(wz - cam.eye_z),
        1.0f
    };
    Diligent::float4 clip = p * vp_rel;
    if (clip.w <= 1e-4f) return false;
    float inv_w = 1.0f / clip.w;
    float ndc_x = clip.x * inv_w;
    float ndc_y = clip.y * inv_w;
    float ndc_z = clip.z * inv_w;
    if (ndc_z < 0.0f || ndc_z > 1.0f) return false;
    *out_x = (ndc_x * 0.5f + 0.5f) * static_cast<float>(win_w);
    *out_y = (0.5f - ndc_y * 0.5f) * static_cast<float>(win_h);
    return true;
}

bool is_selected(const std::vector<lockstep::Entity>& sel, lockstep::Entity e) {
    return std::find(sel.begin(), sel.end(), e) != sel.end();
}

} // namespace

int main(int argc, char** argv) {
    using namespace rts;

    std::string profile_scenario_key;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--profile") == 0) {
            profile_scenario_key = argv[++i];
        }
    }

    const std::string content_dir   = resolve_runtime_dir("content", RTS_CONTENT_DIR);
    const std::string shaders_dir   = resolve_runtime_dir("shaders", RTS_SHADERS_DIR);
    const std::string settings_path = content_dir + "/config/settings.cfg";
    const std::string actions_tpl   = content_dir + "/config/actions.tpl";
    const std::string controls_path = content_dir + "/config/controls.cfg";

    GraphicsSettings settings{};
    settings_load(settings_path, &settings);

    InputMap input{};
    input_load_template(&input, actions_tpl);
    input_load_bindings(&input, controls_path);

    const ActionId act_menu    = input_find_action(&input, "toggle_menu");
    const ActionId act_fwd     = input_find_action(&input, "camera_forward");
    const ActionId act_back    = input_find_action(&input, "camera_back");
    const ActionId act_left    = input_find_action(&input, "camera_left");
    const ActionId act_right   = input_find_action(&input, "camera_right");
    const ActionId act_reset   = input_find_action(&input, "camera_reset");
    const ActionId act_tmode   = input_find_action(&input, "terrain_mode");
    const ActionId act_sun_l   = input_find_action(&input, "sun_ccw");
    const ActionId act_sun_r   = input_find_action(&input, "sun_cw");
    const ActionId act_alt     = input_find_action(&input, "toggle_altitude");
    const ActionId act_radar   = input_find_action(&input, "toggle_radar");
    const ActionId act_fog       = input_find_action(&input, "toggle_fog_debug");
    const ActionId act_sel_all   = input_find_action(&input, "select_all");
    const ActionId act_pause     = input_find_action(&input, "toggle_pause");
    const ActionId act_cycle_pov = input_find_action(&input, "cycle_pov");

    GpuContext gpu{};
    if (!gpu_init(&gpu, "RTS Engine", settings, shaders_dir.c_str())) {
        std::fprintf(stderr, "gpu_init failed\n");
        return 1;
    }

    AssetStore assets{};
    assets_init(&assets, content_dir);

    AudioSystem audio{};
    audio_init(&audio, content_dir);

    uint32_t trim_id = assets_load_trimsheet(&assets, &gpu, "default");
    std::vector<uint32_t> unit_mesh_ids;
    for (const auto& u : game::unit_catalog()) {
        unit_mesh_ids.push_back(assets_create_sphere_mesh(
            &assets, &gpu, std::string("unit_") + u.key, u.sphere_radius_m));
    }

    Renderer renderer{};
    if (!renderer_init(&renderer, &gpu, &settings, &input, content_dir)) {
        std::fprintf(stderr, "renderer_init failed\n");
        audio_shutdown(&audio);
        assets_shutdown(&assets);
        gpu_shutdown(&gpu);
        return 1;
    }

    ModelViewer model_viewer{};
    model_viewer.trimsheet_id     = trim_id;
    model_viewer.loaded_trim_name = "default";
    model_viewer_refresh_lists(&model_viewer, &assets);
    if (!model_viewer.mesh_files.empty()) {
        model_viewer_load_mesh(&model_viewer, &assets, &gpu, model_viewer.mesh_files[0]);
    }
    sync_model_viewer_ui(&renderer.ui, &model_viewer, &assets);

    std::vector<std::string> avail_maps = assets_list_maps(&assets);
    std::vector<game::Deck>  decks{game::deck_default()};
    int sel_deck = 0;

    game::LobbySession lobby{};
    game::MatchSession match{};
    game::Deck         match_deck{};
    int                armed_deploy_unit = -1;
    uint8_t            active_team       = 0;
    bool               reveal_all_debug  = false;
    double             lobby_flush_timer   = 0.0;
    bool               prev_match_ready    = false;
    bool               prev_match_rejected = false;
    bool               prev_can_save       = false;

    HeightMapAsset terrain_map{};
    bool           has_terrain = false;

    RtsCamera camera{};
    camera.configure_world(4000.0, 4000.0);
    auto sample_h = [&](double wx, double wz) -> double {
        return has_terrain ? heightmap_sample_m(&terrain_map, wx, wz) : 0.0;
    };
    camera.snap_to(0.0, 0.0, 400.0, 0.0, 0.0, sample_h);

    const std::string        replays_dir = content_dir + "/replays";
    std::vector<std::string> replay_files;
    std::string              scenario_status;
    uint32_t                 active_scenario_duration = 0;
    int                      spectator_pov            = 0; // 0=All, 1=Team 1, 2=Team 2
    std::string              save_status_text;
    double                   save_status_timer        = 0.0;
    double                   smoothed_fps             = 60.0;
    double                   perf_ui_timer            = 0.0;

    std::vector<game::AirUnitView> air_units;
    std::vector<lockstep::Entity>  selected;

    auto sync_match = [&]() {
        sync_match_ui(&renderer.ui, match, match_deck, armed_deploy_unit,
                      active_team, reveal_all_debug, spectator_pov, save_status_text);
    };

    auto refresh_replays = [&](const std::string& status = {}) {
        replay_files    = replay_list_files(replays_dir);
        scenario_status = status;
        sync_scenarios_ui(&renderer.ui, replay_files, scenario_status);
    };

    auto apply_spectator_pov = [&](int pov) {
        spectator_pov    = ((pov % 3) + 3) % 3;
        reveal_all_debug = (spectator_pov == 0);
        active_team      = (spectator_pov == 2) ? 1u : 0u;
        selected.clear();
        sync_match();
    };

    auto clear_terrain = [&]() {
        if (gpu.ctx) gpu.ctx->WaitForIdle();
        renderer_set_terrain(&renderer, nullptr);
        terrain_map = {};
        has_terrain = false;
    };

    auto load_match_terrain = [&](const std::string& map_name, double cam_dist,
                                  double cam_ox, double cam_oz,
                                  double* out_cx, double* out_cz) -> bool {
        game::game_match_shutdown(&match);
        clear_terrain();
        has_terrain = assets_load_heightmap(&assets, &gpu, map_name, &terrain_map);
        if (!has_terrain) return false;
        renderer_set_terrain(&renderer, &terrain_map);

        double cx = 0.0, cz = 0.0;
        if (!terrain_map.insets.regions.empty()) {
            const auto& r = terrain_map.insets.regions.back();
            cx = r.world_min_x_m + r.world_width_m * 0.5;
            cz = r.world_min_z_m + r.world_depth_m * 0.5;
        }
        camera.configure_world(terrain_map.header.world_width_m, terrain_map.header.world_depth_m);
        camera.snap_to(cx + cam_ox, cz + cam_oz, cam_dist, 0.0, 0.0, sample_h);
        if (out_cx) *out_cx = cx;
        if (out_cz) *out_cz = cz;
        return true;
    };

    auto finalize_match_start = [&]() {
        model_viewer.active       = false;
        renderer.ui.editor_active = false;
        selected.clear();
        air_units.clear();
        armed_deploy_unit   = -1;
        save_status_text.clear();
        save_status_timer   = 0.0;
        perf_ui_timer       = 1.0;
        prev_match_ready    = match.sim.world.match_started;
        prev_match_rejected = match.sim.world.handshake_rejected;
        prev_can_save       = can_save_replay(match);
        ui_set_menu_open(&renderer.ui, false);
        sync_match();
    };

    sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
    refresh_replays();
    sync_match();

    auto end_match = [&]() {
        game::game_match_shutdown(&match);
        clear_terrain();
        selected.clear();
        air_units.clear();
        armed_deploy_unit        = -1;
        active_team              = 0;
        reveal_all_debug         = false;
        spectator_pov            = 0;
        active_scenario_duration = 0;
        save_status_text.clear();
        save_status_timer        = 0.0;
        prev_match_ready         = false;
        prev_match_rejected      = false;
        prev_can_save            = false;
        sync_match();
        ui_set_menu_open(&renderer.ui, true);
        ui_set_screen(&renderer.ui, 0);
    };

    auto begin_match = [&](const game::MatchLaunchInfo& info) {
        if (!load_match_terrain(info.map_name, 450.0, 0.0, 0.0, nullptr, nullptr)) {
            lobby.status_text = "Failed to load map: " + info.map_name;
            sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
            return;
        }

        std::string err;
        if (!game::game_match_start(&match, info, &terrain_map, unit_mesh_ids, trim_id, &err)) {
            lobby.status_text = "Match start failed: " + err;
            clear_terrain();
            sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
            return;
        }

        match_deck = decks[static_cast<size_t>(std::clamp(sel_deck, 0, static_cast<int>(decks.size()) - 1))];
        for (const auto& p : info.players) {
            if (p.slot == info.local_slot && !p.deck.unit_ids.empty()) {
                match_deck = p.deck;
                break;
            }
        }

        active_scenario_duration = 0;
        spectator_pov            = 0;
        active_team              = info.local_slot;
        reveal_all_debug         = false;

        // Keep host lobby socket briefly open so remote clients finish receiving kMsgStart
        if (info.is_host && info.players.size() > 1) {
            lobby_flush_timer = 0.35;
        } else {
            game::lobby_leave(&lobby);
            lobby_flush_timer = 0.0;
        }

        finalize_match_start();
    };

    auto begin_scenario = [&](uint16_t scenario_id) {
        const game::ScenarioDef* sc = game::scenario_find(scenario_id);
        if (!sc) {
            refresh_replays("Scenario not found");
            return;
        }
        const std::string map_name = (sc->map_name && sc->map_name[0]) ? sc->map_name : "moon_imbrium";
        double cx = 0.0, cz = 0.0;
        if (!load_match_terrain(map_name, sc->cam_dist, sc->cam_offset_x, sc->cam_offset_z, &cx, &cz)) {
            refresh_replays("Failed to load map: " + map_name);
            return;
        }

        std::string err;
        if (!game::game_match_start_scenario(&match, *sc, cx, cz, &terrain_map, unit_mesh_ids, trim_id, &err)) {
            clear_terrain();
            refresh_replays("Scenario start failed: " + err);
            return;
        }

        game::lobby_leave(&lobby);
        lobby_flush_timer        = 0.0;
        active_scenario_duration = sc->duration_ticks;
        spectator_pov            = 0;
        active_team              = 0;
        reveal_all_debug         = true;
        finalize_match_start();
    };

    auto begin_replay = [&](int replay_idx) {
        if (replay_idx < 0 || static_cast<size_t>(replay_idx) >= replay_files.size()) {
            refresh_replays("Invalid replay selection");
            return;
        }
        const std::string path = replay_files[static_cast<size_t>(replay_idx)];
        ReplayData rdata{};
        if (!replay_load(path, &rdata)) {
            refresh_replays("Failed to load replay: " + std::filesystem::path(path).filename().string());
            return;
        }

        const std::string map_name = rdata.header.map_name[0] ? std::string(rdata.header.map_name) : "moon_imbrium";
        if (!load_match_terrain(map_name, 2400.0, 0.0, 0.0, nullptr, nullptr)) {
            refresh_replays("Failed to load map: " + map_name);
            return;
        }

        std::string err;
        if (!game::game_match_start_replay(&match, rdata, &terrain_map, unit_mesh_ids, trim_id, &err)) {
            clear_terrain();
            refresh_replays("Replay start failed: " + err);
            return;
        }

        game::lobby_leave(&lobby);
        lobby_flush_timer        = 0.0;
        active_scenario_duration = 0;
        spectator_pov            = 0;
        active_team              = 0;
        reveal_all_debug         = true;
        finalize_match_start();
    };

    auto begin_spectator = [&](const std::string& host_ip, uint16_t lobby_port) {
        std::string map_name = "moon_imbrium";
        if (!lobby.map_name.empty()) {
            map_name = lobby.map_name;
        } else if (!avail_maps.empty()) {
            bool has_default = std::find(avail_maps.begin(), avail_maps.end(), map_name) != avail_maps.end();
            if (!has_default) map_name = avail_maps[0];
        }

        if (!load_match_terrain(map_name, 1200.0, 0.0, 0.0, nullptr, nullptr)) {
            lobby.status_text = "Failed to load map: " + map_name;
            sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
            return;
        }

        // Lobby hosts the match RelayServer on lobby_port + 1.
        const uint16_t match_port = static_cast<uint16_t>(lobby_port + 1);
        std::string err;
        if (!game::game_match_start_spectator(&match, host_ip, match_port, map_name, &terrain_map,
                                              unit_mesh_ids, trim_id, &err)) {
            clear_terrain();
            lobby.status_text = "Spectate failed: " + err;
            sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
            return;
        }

        game::lobby_leave(&lobby);
        lobby_flush_timer        = 0.0;
        active_scenario_duration = 0;
        spectator_pov            = 0;
        active_team              = 0;
        reveal_all_debug         = true;
        finalize_match_start();
    };

    auto save_current_replay = [&]() {
        if (!can_save_replay(match)) return;
        std::error_code ec;
        std::filesystem::create_directories(replays_dir, ec);

        const std::time_t now = std::time(nullptr);
        std::tm           tm_buf{};
#ifdef _WIN32
        localtime_s(&tm_buf, &now);
#else
        localtime_r(&now, &tm_buf);
#endif
        char ts[32];
        std::strftime(ts, sizeof(ts), "%Y%m%d_%H%M%S", &tm_buf);
        std::string fname = std::string(ts) + ".replay";
        std::string fpath = replays_dir + "/" + fname;

        if (game::game_match_save_replay(&match, fpath)) {
            save_status_text  = "Saved: " + fname;
            save_status_timer = 4.0;
            refresh_replays();
        } else {
            save_status_text  = "Save failed";
            save_status_timer = 4.0;
        }
        sync_match();
    };

    ExtractedScene              scene{};
    std::vector<UiEditorAction> ed_actions;
    std::vector<UiMatchAction>  m_actions;
    float    sun_yaw      = 0.65f;
    bool     rmb_down     = false;
    bool     orbiting     = false;
    float    rmb_start_x  = 0.0f;
    float    rmb_start_y  = 0.0f;
    bool     lmb_down     = false;
    bool     lmb_dragging = false;
    float    lmb_start_x  = 0.0f;
    float    lmb_start_y  = 0.0f;
    float    lmb_cur_x    = 0.0f;
    float    lmb_cur_y    = 0.0f;
    bool     mv_orbiting  = false;
    bool     mv_panning   = false;
    bool     running      = true;
    uint64_t prev_ns      = SDL_GetTicksNS();

    auto draw_match_overlays = [&](LineBatch* lb, uint64_t ms_now) {
        const bool  is_play        = (match.mode == game::MatchMode::Play);
        const bool  observer_all   = (!is_play && reveal_all_debug);
        const float pulse          = 0.5f + 0.5f * std::sin(static_cast<float>(ms_now) * 0.008f);
        const bool  per_unit_cones = (selected.size() <= 4);
        double      ens_sum_x      = 0.0;
        double      ens_sum_z      = 0.0;
        int         ens_count      = 0;
        float       ens_opt_r      = 0.0f;
        float       ens_rad_r      = 0.0f;

        constexpr float kGizmoLodDistSq = 900.0f * 900.0f;
        constexpr float kScreenPadDp    = 48.0f;
        constexpr float kNearPadDp      = 160.0f;
        const float     max_x           = lb->logical_w;
        const float     max_y           = lb->logical_h;

        for (const auto& u : air_units) {
            const bool owned       = (u.owner_slot == active_team);
            const bool can_inspect = observer_all || owned;
            const bool sel         = can_inspect && is_selected(selected, u.entity);
            const bool high        = (u.altitude_mode == AltitudeMode::High);
            const bool live_id     = observer_all || owned || (u.spotted && u.track_quality == TrackQuality::Identified);
            const bool live_det    = !observer_all && !owned && u.spotted && u.track_quality == TrackQuality::Detected;
            const bool live_rwr    = !observer_all && !owned && u.spotted && u.track_quality == TrackQuality::EmissionPing;
            const bool stale       = !observer_all && !owned && !u.spotted && u.track_quality != TrackQuality::None;
            const bool debug_hid   = !observer_all && !owned && !u.spotted && u.track_quality == TrackQuality::None;

            Diligent::float3 pos_rel{
                static_cast<float>(u.x - camera.eye_x),
                static_cast<float>(u.y - camera.eye_y),
                static_cast<float>(u.z - camera.eye_z)
            };
            const float dist_sq = pos_rel.x * pos_rel.x + pos_rel.y * pos_rel.y + pos_rel.z * pos_rel.z;

            Diligent::float2 screen_dp{};
            const bool projected = lines_project_world(lb, pos_rel, &screen_dp);
            const bool on_screen = projected &&
                screen_dp.x >= -kScreenPadDp && screen_dp.x <= max_x + kScreenPadDp &&
                screen_dp.y >= -kScreenPadDp && screen_dp.y <= max_y + kScreenPadDp;
            const bool near_screen = projected &&
                screen_dp.x >= -kNearPadDp && screen_dp.x <= max_x + kNearPadDp &&
                screen_dp.y >= -kNearPadDp && screen_dp.y <= max_y + kNearPadDp;
            const bool draw_3d = sel || (dist_sq < kGizmoLodDistSq && near_screen);

            if (!sel && !on_screen && !draw_3d) continue;

            Diligent::float3 gnd_rel{
                static_cast<float>(u.x - camera.eye_x),
                static_cast<float>(u.ground_y + 0.4 - camera.eye_y),
                static_cast<float>(u.z - camera.eye_z)
            };

            if (live_rwr) {
                Diligent::float4 col_rwr = lines_color_hex(0xFFB703, 0.70f + 0.25f * pulse);
                if (draw_3d) {
                    lines_ring_3d(lb, gnd_rel, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                                  12.0f + 6.0f * pulse, 1.6f, col_rwr, col_rwr,
                                  0.0f, kLinesTau, true, true, 0.22f, 12.0f, 0.5f);
                }
                if (on_screen) {
                    Diligent::float2 b{screen_dp.x, screen_dp.y - 16.0f};
                    lines_poly_2d(lb, b, 9.0f + 2.5f * pulse, 4, 0.0f, 1.8f, 1.0f,
                                  col_rwr, lines_color_hex(0xFF5D8F, 0.25f));
                }
                continue;
            }

            if (live_det || stale || debug_hid) {
                const float fade = stale
                    ? std::clamp(1.0f - static_cast<float>(u.track_age_ticks) / 150.0f, 0.18f, 0.70f)
                    : (debug_hid ? 0.42f : 0.85f);
                const uint32_t hex = debug_hid ? 0x8D99AE : 0xEF476F;
                Diligent::float4 col = lines_color_hex(hex, fade);
                if (draw_3d) {
                    lines_ring_3d(lb, gnd_rel, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                                  7.5f, 1.4f, col, col, 0.0f, kLinesTau, true, true, 0.2f, 10.0f, 0.5f);
                    lines_line_3d(lb, gnd_rel, pos_rel, 1.1f, lines_color_hex(hex, fade * 0.45f), col,
                                  true, true, 0.2f, 10.0f, 0.5f);
                }
                if (on_screen) {
                    constexpr float kTriUpRot = 1.5707963f;
                    Diligent::float2 b{screen_dp.x, screen_dp.y - 16.0f};
                    lines_poly_2d(lb, b, 8.5f, 3, kTriUpRot, 1.6f, 1.2f,
                                  col, lines_color_hex(hex, live_det ? 0.22f : 0.0f));
                }
                continue;
            }

            if (!live_id) continue;

            uint32_t hex_main = !owned
                ? (sel ? (high ? 0xFFD166 : 0x80FF72) : (high ? 0xEF476F : 0xF77F00))
                : (high ? (sel ? 0xFFD166 : 0x4CC9F0) : (sel ? 0x80FF72 : 0x2EC4B6));
            Diligent::float4 col_main   = lines_color_hex(hex_main, sel ? 0.95f : 0.78f);
            Diligent::float4 col_tether = lines_color_hex(hex_main, 0.45f);

            if (sel) {
                const uint8_t nslots = std::min<uint8_t>(u.sensors.slot_count, static_cast<uint8_t>(kSensorMaxSlots));
                if (per_unit_cones) {
                    for (uint8_t s = 0; s < nslots; ++s) {
                        const SensorSlot& slot = u.sensors.slots[s];
                        if (slot.enabled == 0) continue;
                        if (slot.kind == SensorKind::Optical) {
                            draw_sensor_cone(lb, camera, match.ctx.terrain, &match.ctx.los_index, u, slot,
                                             lines_color_hex(0x4CC9F0, 0.40f),
                                             lines_color_hex(0x4CC9F0, 0.68f));
                        } else if (slot.kind == SensorKind::ActiveRadar && u.active_radar_on) {
                            draw_sensor_cone(lb, camera, match.ctx.terrain, &match.ctx.los_index, u, slot,
                                             lines_color_hex(0xFF9F1C, 0.42f),
                                             lines_color_hex(0xFF9F1C, 0.72f));
                        }
                    }
                } else {
                    ens_sum_x += u.x;
                    ens_sum_z += u.z;
                    ens_count += 1;
                    for (uint8_t s = 0; s < nslots; ++s) {
                        const SensorSlot& slot = u.sensors.slots[s];
                        if (slot.enabled == 0) continue;
                        if (slot.kind == SensorKind::Optical) {
                            ens_opt_r = std::max(ens_opt_r, slot.max_range_m);
                        } else if (slot.kind == SensorKind::ActiveRadar && u.active_radar_on) {
                            ens_rad_r = std::max(ens_rad_r, slot.max_range_m);
                        }
                    }
                }
            }

            if (draw_3d) {
                lines_ring_3d(lb, gnd_rel, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                              sel ? 8.5f : 6.5f, sel ? 2.0f : 1.3f, col_main, col_main);
                if (sel) {
                    lines_ring_3d(lb, gnd_rel, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                                  11.5f, 1.2f, col_tether, col_tether);
                }
                if (can_inspect && u.active_radar_on) {
                    Diligent::float4 col_rad = lines_color_hex(0xFF9F1C, 0.65f + 0.25f * pulse);
                    lines_ring_3d(lb, pos_rel, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                                  13.0f + 3.0f * pulse, 1.5f, col_rad, col_rad,
                                  0.0f, kLinesTau, true, true, 0.2f, 8.0f, 0.5f,
                                  static_cast<float>(ms_now) * 0.002f);
                }

                lines_line_3d(lb, gnd_rel, pos_rel, 1.3f, col_tether, col_main,
                              true, true, 0.2f, high ? 10.0f : 0.0f, 0.55f);

                Diligent::float3 nose = quat_rotate_vec(u.qx, u.qy, u.qz, u.qw, {0.0f, 0.0f, 1.0f});
                Diligent::float3 wing = quat_rotate_vec(u.qx, u.qy, u.qz, u.qw, {1.0f, 0.0f, 0.0f});
                lines_line_3d(lb, pos_rel, pos_rel + nose * 14.0f, 2.2f,
                              lines_color_hex(0xFFFFFF, 0.95f), col_main);
                lines_line_3d(lb, pos_rel - wing * 9.0f, pos_rel + wing * 9.0f, 1.8f,
                              col_main, col_main);

                float speed = static_cast<float>(std::sqrt(u.vx * u.vx + u.vy * u.vy + u.vz * u.vz));
                if (speed > 1.0f) {
                    float vlen = std::min(speed * 0.25f, 24.0f);
                    Diligent::float3 vdir{
                        static_cast<float>(u.vx) / speed,
                        static_cast<float>(u.vy) / speed,
                        static_cast<float>(u.vz) / speed
                    };
                    lines_line_3d(lb, pos_rel, pos_rel + vdir * vlen, 1.5f,
                                  lines_color_hex(0xFF9F1C, 0.85f), lines_color_hex(0xFF9F1C, 0.35f));
                }
            }

            const bool show_order = is_play ? owned : sel;
            if (u.has_target && show_order) {
                double ty = sample_h(u.target_x, u.target_z);
                Diligent::float3 tgt_rel{
                    static_cast<float>(u.target_x - camera.eye_x),
                    static_cast<float>(ty + 0.5 - camera.eye_y),
                    static_cast<float>(u.target_z - camera.eye_z)
                };
                lines_line_3d(lb, pos_rel, tgt_rel, 1.5f, col_tether, col_main,
                              true, true, 0.25f, 12.0f, 0.5f);
                lines_ring_3d(lb, tgt_rel, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                              7.0f, 1.6f, col_main, col_main);
            }

            if (on_screen) {
                constexpr float kTriUpRot = 1.5707963f;
                const float tri_r = sel ? 10.0f : 8.0f;
                Diligent::float2 banner_dp{screen_dp.x, screen_dp.y - 16.0f};
                if (draw_3d) {
                    lines_line_2d(lb, {screen_dp.x, screen_dp.y - 3.0f},
                                  {banner_dp.x, banner_dp.y + tri_r * 0.5f},
                                  1.2f, col_tether, col_main);
                }
                lines_poly_2d(lb, banner_dp, tri_r, 3, kTriUpRot,
                              sel ? 2.0f : 1.6f, 1.2f,
                              sel ? lines_color_hex(0xFFFFFF, 0.95f) : lines_color_hex(0x0B0F17, 0.95f),
                              col_main);
                if (sel) {
                    lines_poly_2d(lb, banner_dp, tri_r + 3.5f, 3, kTriUpRot,
                                  1.2f, 1.5f, col_main);
                }
                if (can_inspect && u.active_radar_on) {
                    lines_ring_2d(lb, banner_dp, tri_r + 6.5f, 1.4f,
                                  lines_color_hex(0xFF9F1C, 0.85f), lines_color_hex(0xFF9F1C, 0.85f),
                                  0.0f, kLinesTau, true, 6.0f, 0.5f);
                }
            }
        }

        if (!per_unit_cones && ens_count > 0) {
            const double cx = ens_sum_x / static_cast<double>(ens_count);
            const double cz = ens_sum_z / static_cast<double>(ens_count);
            double spread_r = 0.0;
            for (const auto& u : air_units) {
                if ((observer_all || u.owner_slot == active_team) && is_selected(selected, u.entity)) {
                    spread_r = std::max(spread_r, std::hypot(u.x - cx, u.z - cz));
                }
            }
            Diligent::float3 cen_rel{
                static_cast<float>(cx - camera.eye_x),
                static_cast<float>(sample_h(cx, cz) + 2.0 - camera.eye_y),
                static_cast<float>(cz - camera.eye_z)
            };
            if (ens_opt_r > 0.0f) {
                Diligent::float4 c_opt = lines_color_hex(0x4CC9F0, 0.55f);
                lines_ring_3d(lb, cen_rel, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                              static_cast<float>(spread_r) + ens_opt_r, 1.6f, c_opt, c_opt,
                              0.0f, kLinesTau, true, true, 0.18f, 48.0f, 0.55f);
            }
            if (ens_rad_r > 0.0f) {
                Diligent::float4 c_rad = lines_color_hex(0xFF9F1C, 0.60f);
                lines_ring_3d(lb, cen_rel, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                              static_cast<float>(spread_r) + ens_rad_r, 1.8f, c_rad, c_rad,
                              0.0f, kLinesTau, true, true, 0.18f, 64.0f, 0.50f);
            }
        }

        if (lmb_dragging) {
            Diligent::float2 c{(lmb_start_x + lmb_cur_x) * 0.5f, (lmb_start_y + lmb_cur_y) * 0.5f};
            Diligent::float2 hs{std::fabs(lmb_cur_x - lmb_start_x) * 0.5f,
                                std::fabs(lmb_cur_y - lmb_start_y) * 0.5f};
            lines_rect_2d(lb, c, hs, 2.0f, 1.4f,
                          lines_color_hex(0xFFD166, 0.90f),
                          lines_color_hex(0xFFD166, 0.12f));
        }
    };

    if (!profile_scenario_key.empty()) {
        const game::ScenarioDef* psc = game::scenario_find_by_key(profile_scenario_key);
        if (!psc) {
            std::fprintf(stderr, "Unknown profile scenario: %s\n", profile_scenario_key.c_str());
            running = false;
        } else {
            begin_scenario(psc->id);
            const double fixed_dt = lockstep::fixed_dt(match.sim.world.config.sim);
            for (int t = 0; t < 120; ++t) game::game_match_step(&match, fixed_dt);

            double map_cx = 0.0, map_cz = 0.0;
            if (!terrain_map.insets.regions.empty()) {
                const auto& r = terrain_map.insets.regions.back();
                map_cx = r.world_min_x_m + r.world_width_m * 0.5;
                map_cz = r.world_min_z_m + r.world_depth_m * 0.5;
            }
            const Diligent::float3 light_dir = Diligent::normalize(Diligent::float3{
                std::cos(sun_yaw) * 0.72f, 0.69f, std::sin(sun_yaw) * 0.72f
            });
            const float aspect = static_cast<float>(gpu.fb_w) / static_cast<float>(std::max(1u, gpu.fb_h));

            std::printf("End-to-end GPU+CPU Frame Profile: %s (3D %ux%u / swap %ux%u, shadows=%d, ao=%d, pom=%d)\n",
                        psc->label, renderer.render_w, renderer.render_h, gpu.fb_w, gpu.fb_h,
                        static_cast<int>(settings.shadows),
                        settings.ao_enabled ? 1 : 0, settings.terrain_pom ? 1 : 0);
            std::printf("%-10s | %7s | %6s | %6s | %5s | %6s | %5s | %6s | %6s | %6s | %5s | %5s | %5s | %5s | %4s | %5s\n",
                        "Zoom", "Wall ms", "Extr", "Prep", "PreT", "PreM", "SSAO", "Shad", "HdrT", "HdrM", "Tone", "LnCPU", "LnGPU", "UI", "Mod", "Lines");
            std::printf("-----------+---------+--------+--------+-------+--------+-------+--------+--------+--------+-------+-------+-------+-------+------+------\n");

            const struct { const char* name; double dist; } zooms[] = {
                {"Close 500m",  500.0},
                {"Med  1500m", 1500.0},
                {"Med  3000m", 3000.0},
                {"Far  6500m", 6500.0},
            };

            using Clock = std::chrono::steady_clock;
            for (const auto& z : zooms) {
                camera.snap_to(map_cx, map_cz, z.dist, 0.0, 0.0, sample_h);
                camera.update(0.016, sample_h);
                CameraView cam = camera_view_from_rts(camera, aspect);

                // Warmup + unsynchronized real wall-clock frame time
                constexpr int kWarm = 5, kWall = 12, kSync = 8;
                for (int f = 0; f < kWarm; ++f) {
                    SDL_Event ev; while (SDL_PollEvent(&ev)) {}
                    sim_extract_scene(&match.sim, camera.eye_x, camera.eye_y, camera.eye_z, &scene);
                    game::game_sim_filter_visible_scene(&match.sim, active_team, reveal_all_debug, &scene);
                    game::game_sim_list_air_units(&match.sim, match.ctx.terrain, active_team, reveal_all_debug, &air_units);
                    renderer_render_frame(&renderer, &gpu, &assets, settings, cam, scene, light_dir, has_terrain,
                                          [&](LineBatch* lb) { draw_match_overlays(lb, SDL_GetTicks()); });
                    gpu.swap_chain->Present(0);
                }
                gpu.ctx->WaitForIdle();
                auto tw0 = Clock::now();
                for (int f = 0; f < kWall; ++f) {
                    SDL_Event ev; while (SDL_PollEvent(&ev)) {}
                    sim_extract_scene(&match.sim, camera.eye_x, camera.eye_y, camera.eye_z, &scene);
                    game::game_sim_filter_visible_scene(&match.sim, active_team, reveal_all_debug, &scene);
                    game::game_sim_list_air_units(&match.sim, match.ctx.terrain, active_team, reveal_all_debug, &air_units);
                    renderer_render_frame(&renderer, &gpu, &assets, settings, cam, scene, light_dir, has_terrain,
                                          [&](LineBatch* lb) { draw_match_overlays(lb, SDL_GetTicks()); });
                    gpu.swap_chain->Present(0);
                }
                gpu.ctx->WaitForIdle();
                const double wall_ms = std::chrono::duration<double, std::milli>(Clock::now() - tw0).count() / kWall;

                // Synchronized per-pass breakdown
                FrameProfile fp{};
                fp.sync_gpu = true;
                double extr_ms = 0.0;
                for (int f = 0; f < kSync; ++f) {
                    SDL_Event ev; while (SDL_PollEvent(&ev)) {}
                    auto te0 = Clock::now();
                    sim_extract_scene(&match.sim, camera.eye_x, camera.eye_y, camera.eye_z, &scene);
                    game::game_sim_filter_visible_scene(&match.sim, active_team, reveal_all_debug, &scene);
                    game::game_sim_list_air_units(&match.sim, match.ctx.terrain, active_team, reveal_all_debug, &air_units);
                    extr_ms += std::chrono::duration<double, std::milli>(Clock::now() - te0).count();
                    renderer_render_frame(&renderer, &gpu, &assets, settings, cam, scene, light_dir, has_terrain,
                                          [&](LineBatch* lb) { draw_match_overlays(lb, SDL_GetTicks()); }, &fp);
                    gpu.swap_chain->Present(0);
                }
                const double inv = 1.0 / static_cast<double>(kSync);
                std::printf("%-10s | %7.2f | %6.2f | %6.2f | %5.2f | %6.2f | %5.2f | %6.2f | %6.2f | %6.2f | %5.2f | %5.2f | %5.2f | %5.2f | %4u | %5u\n",
                            z.name, wall_ms, extr_ms * inv,
                            fp.prep_ms * inv, fp.prepass_terr_ms * inv, fp.prepass_mod_ms * inv,
                            fp.ssao_ms * inv, fp.shadows_ms * inv, fp.hdr_terr_ms * inv, fp.hdr_mod_ms * inv,
                            fp.tonemap_ms * inv, fp.lines_cpu_ms * inv, fp.lines_gpu_ms * inv, fp.ui_ms * inv,
                            fp.model_count, fp.line_instances);
            }
            running = false;
        }
    }

    while (running) {
        uint64_t now_ns = SDL_GetTicksNS();
        double   raw_dt = static_cast<double>(now_ns - prev_ns) * 1e-9;
        double   dt     = std::min(raw_dt, 0.1);
        prev_ns = now_ns;
        uint64_t now_ms = SDL_GetTicks();
        if (raw_dt > 1e-5) {
            smoothed_fps = smoothed_fps * 0.9 + (1.0 / raw_dt) * 0.1;
        }
        if (save_status_timer > 0.0) {
            save_status_timer -= raw_dt;
            if (save_status_timer <= 0.0) {
                save_status_timer = 0.0;
                save_status_text.clear();
                sync_match();
            }
        }

        input_begin_frame(&input, now_ms);

        double h_min = has_terrain ? terrain_map.header.height_min_m : -10.0;
        double h_max = has_terrain ? terrain_map.header.height_max_m :  10.0;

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
            if (ev.type == SDL_EVENT_DROP_FILE && ev.drop.data && !match.active) {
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

            int win_w = 1, win_h = 1;
            SDL_GetWindowSize(gpu.window, &win_w, &win_h);

            if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                const bool is_play      = (match.mode == game::MatchMode::Play);
                const bool observer_all = (!is_play && reveal_all_debug);
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    mv_orbiting = false;
                    if (lmb_down && match.active && !model_viewer.active && !ui_block) {
                        if (is_play && armed_deploy_unit >= 0 && !lmb_dragging) {
                            double hx = 0.0, hy = 0.0, hz = 0.0;
                            if (camera.raycast_terrain(ev.button.x, ev.button.y, win_w, win_h,
                                                       h_min, h_max, sample_h, &hx, &hy, &hz)) {
                                game::CmdSpawnUnit cmd{};
                                cmd.unit_def_id = static_cast<uint16_t>(armed_deploy_unit);
                                cmd.owner_slot  = active_team;
                                cmd.x           = hx;
                                cmd.z           = hz;
                                sim_submit_cmd(&match.sim, lockstep::cmd_pack(game::kCmdSpawnUnit, cmd));
                            }
                        } else if (!is_play || armed_deploy_unit < 0) {
                            bool shift = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                            if (lmb_dragging) {
                                float x0 = std::min(lmb_start_x, lmb_cur_x);
                                float x1 = std::max(lmb_start_x, lmb_cur_x);
                                float y0 = std::min(lmb_start_y, lmb_cur_y);
                                float y1 = std::max(lmb_start_y, lmb_cur_y);
                                if (!shift) selected.clear();
                                for (const auto& u : air_units) {
                                    if (!observer_all && u.owner_slot != active_team) continue;
                                    float sx = 0.0f, sy = 0.0f;
                                    bool hit = false;
                                    if (project_world_to_window(camera, win_w, win_h, u.x, u.y, u.z, &sx, &sy)) {
                                        if ((sx >= x0 && sx <= x1 && sy >= y0 && sy <= y1) ||
                                            (sx >= x0 && sx <= x1 && (sy - 16.0f) >= y0 && (sy - 16.0f) <= y1)) {
                                            hit = true;
                                        }
                                    }
                                    if (!hit && project_world_to_window(camera, win_w, win_h, u.x, u.ground_y, u.z, &sx, &sy) &&
                                        sx >= x0 && sx <= x1 && sy >= y0 && sy <= y1) {
                                        hit = true;
                                    }
                                    if (hit && !is_selected(selected, u.entity)) selected.push_back(u.entity);
                                }
                            } else {
                                lockstep::Entity best = lockstep::kInvalidEntity;
                                float best_d2 = 34.0f * 34.0f;
                                for (const auto& u : air_units) {
                                    if (!observer_all && u.owner_slot != active_team) continue;
                                    float sx = 0.0f, sy = 0.0f;
                                    if (project_world_to_window(camera, win_w, win_h, u.x, u.y, u.z, &sx, &sy)) {
                                        float dx = sx - ev.button.x, dy = sy - ev.button.y;
                                        float d2 = dx * dx + dy * dy;
                                        if (d2 < best_d2) { best_d2 = d2; best = u.entity; }
                                        float by = (sy - 16.0f) - ev.button.y;
                                        float bd2 = dx * dx + by * by;
                                        if (bd2 < best_d2) { best_d2 = bd2; best = u.entity; }
                                    }
                                    if (project_world_to_window(camera, win_w, win_h, u.x, u.ground_y, u.z, &sx, &sy)) {
                                        float dx = sx - ev.button.x, dy = sy - ev.button.y;
                                        float d2 = dx * dx + dy * dy;
                                        if (d2 < best_d2) { best_d2 = d2; best = u.entity; }
                                    }
                                }
                                if (best != lockstep::kInvalidEntity) {
                                    if (shift) {
                                        auto it = std::find(selected.begin(), selected.end(), best);
                                        if (it != selected.end()) selected.erase(it);
                                        else selected.push_back(best);
                                    } else {
                                        selected.assign(1, best);
                                    }
                                } else if (!shift) {
                                    selected.clear();
                                }
                            }
                        }
                    }
                    lmb_down     = false;
                    lmb_dragging = false;
                }
                if (ev.button.button == SDL_BUTTON_MIDDLE) {
                    camera.end_grab();
                    mv_panning = false;
                }
                if (ev.button.button == SDL_BUTTON_RIGHT) {
                    if (is_play && rmb_down && !orbiting && match.active && !model_viewer.active && !ui_block) {
                        if (armed_deploy_unit >= 0) {
                            armed_deploy_unit = -1;
                            sync_match();
                        } else if (!selected.empty()) {
                            double hx = 0.0, hy = 0.0, hz = 0.0;
                            if (camera.raycast_terrain(ev.button.x, ev.button.y, win_w, win_h,
                                                       h_min, h_max, sample_h, &hx, &hy, &hz)) {
                                const size_t n = selected.size();
                                const double spacing = 32.0;
                                const int cols = std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(n)))));
                                const int rows = static_cast<int>((n + static_cast<size_t>(cols) - 1) / static_cast<size_t>(cols));
                                for (size_t i = 0; i < n; ++i) {
                                    int col = static_cast<int>(i) % cols;
                                    int row = static_cast<int>(i) / cols;
                                    double ox = (static_cast<double>(col) - 0.5 * static_cast<double>(cols - 1)) * spacing;
                                    double oz = (static_cast<double>(row) - 0.5 * static_cast<double>(rows - 1)) * spacing;
                                    game::CmdAirMove cmd{};
                                    cmd.entity_raw = selected[i].raw;
                                    cmd.target_x   = hx + ox;
                                    cmd.target_z   = hz + oz;
                                    sim_submit_cmd(&match.sim, lockstep::cmd_pack(game::kCmdAirMove, cmd));
                                }
                            }
                        }
                    }
                    rmb_down    = false;
                    orbiting    = false;
                    mv_orbiting = false;
                }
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

            if (!match.active) continue;

            if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                float mx = 0.0f, my = 0.0f;
                SDL_GetMouseState(&mx, &my);
                camera.zoom_at_cursor(ev.wheel.y, mx, my, win_w, win_h, h_min, h_max, sample_h);
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    lmb_down     = true;
                    lmb_dragging = false;
                    lmb_start_x  = lmb_cur_x = ev.button.x;
                    lmb_start_y  = lmb_cur_y = ev.button.y;
                } else if (ev.button.button == SDL_BUTTON_MIDDLE) {
                    camera.begin_grab(ev.button.x, ev.button.y, win_w, win_h, h_min, h_max, sample_h);
                } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                    rmb_down    = true;
                    orbiting    = false;
                    rmb_start_x = ev.button.x;
                    rmb_start_y = ev.button.y;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                if (camera.grabbing) camera.update_grab(ev.motion.x, ev.motion.y, win_w, win_h);
                if (lmb_down) {
                    lmb_cur_x = ev.motion.x;
                    lmb_cur_y = ev.motion.y;
                    const bool can_drag = (match.mode != game::MatchMode::Play || armed_deploy_unit < 0);
                    if (can_drag && !lmb_dragging &&
                        std::hypot(lmb_cur_x - lmb_start_x, lmb_cur_y - lmb_start_y) >= 5.0f) {
                        lmb_dragging = true;
                    }
                }
                if (rmb_down) {
                    if (!orbiting && std::hypot(ev.motion.x - rmb_start_x, ev.motion.y - rmb_start_y) >= 5.0f) {
                        orbiting = true;
                    }
                    if (orbiting) camera.orbit_delta(ev.motion.xrel, ev.motion.yrel);
                }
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

        ui_consume_match_actions(&renderer.ui, &m_actions);
        if (!m_actions.empty()) {
            for (const auto& a : m_actions) {
                switch (a.cmd) {
                    case UiMatchCmd::HostLobby: {
                        avail_maps = assets_list_maps(&assets);
                        std::string map0 = avail_maps.empty() ? "" : avail_maps[0];
                        std::string err;
                        const game::Deck& d = decks[static_cast<size_t>(std::clamp(sel_deck, 0, static_cast<int>(decks.size()) - 1))];
                        if (game::lobby_host(&lobby, static_cast<uint16_t>(a.index), a.text, map0, d, &err)) {
                            ui_set_screen(&renderer.ui, 5);
                        }
                        sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
                        break;
                    }
                    case UiMatchCmd::JoinLobby: {
                        std::string err;
                        const game::Deck& d = decks[static_cast<size_t>(std::clamp(sel_deck, 0, static_cast<int>(decks.size()) - 1))];
                        if (game::lobby_join(&lobby, a.text2, static_cast<uint16_t>(a.index), a.text, d, &err)) {
                            ui_set_screen(&renderer.ui, 5);
                        }
                        sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
                        break;
                    }
                    case UiMatchCmd::SpectateLive:
                        avail_maps = assets_list_maps(&assets);
                        begin_spectator(a.text2, static_cast<uint16_t>(a.index));
                        break;
                    case UiMatchCmd::LeaveLobby:
                        game::lobby_leave(&lobby);
                        ui_set_screen(&renderer.ui, 4);
                        sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
                        break;
                    case UiMatchCmd::SelectLobbyMap:
                        if (a.index >= 0 && static_cast<size_t>(a.index) < avail_maps.size()) {
                            game::lobby_set_map(&lobby, avail_maps[static_cast<size_t>(a.index)]);
                            sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
                        }
                        break;
                    case UiMatchCmd::SelectLobbyDeck:
                        if (a.index >= 0 && static_cast<size_t>(a.index) < decks.size()) {
                            sel_deck = a.index;
                            game::lobby_set_deck(&lobby, decks[static_cast<size_t>(sel_deck)]);
                            sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
                        }
                        break;
                    case UiMatchCmd::ToggleReady:
                        game::lobby_toggle_ready(&lobby);
                        sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
                        break;
                    case UiMatchCmd::ArmDeployUnit:
                        if (match.active && match.mode == game::MatchMode::Play) {
                            armed_deploy_unit = (armed_deploy_unit == a.index) ? -1 : a.index;
                            sync_match();
                        }
                        break;
                    case UiMatchCmd::ToggleTestTeam:
                        if (match.active && match.mode == game::MatchMode::Play && match.launch.players.size() <= 1) {
                            active_team = (active_team == 0) ? 1 : 0;
                            selected.clear();
                            sync_match();
                        }
                        break;
                    case UiMatchCmd::ToggleFogDebug:
                        if (match.active && match.mode == game::MatchMode::Play && match.launch.players.size() <= 1) {
                            reveal_all_debug = !reveal_all_debug;
                            sync_match();
                        }
                        break;
                    case UiMatchCmd::LeaveMatch:
                        end_match();
                        break;
                    case UiMatchCmd::RefreshReplays:
                        refresh_replays();
                        break;
                    case UiMatchCmd::LaunchScenario:
                        begin_scenario(static_cast<uint16_t>(a.index));
                        break;
                    case UiMatchCmd::WatchReplay:
                        begin_replay(a.index);
                        break;
                    case UiMatchCmd::SaveReplay:
                        save_current_replay();
                        break;
                    case UiMatchCmd::TogglePause:
                        if (match.active && (match.mode == game::MatchMode::Replay || match.mode == game::MatchMode::Scenario)) {
                            match.paused = !match.paused;
                            sync_match();
                        }
                        break;
                    case UiMatchCmd::SetSpeed:
                        if (match.active && (match.mode == game::MatchMode::Replay || match.mode == game::MatchMode::Scenario) && a.index > 0) {
                            match.playback_speed = static_cast<float>(a.index) / 100.0f;
                            sync_match();
                        }
                        break;
                    case UiMatchCmd::SeekReplay:
                        if (match.active && match.mode == game::MatchMode::Replay) {
                            lockstep::Tick target = 0;
                            if (a.index < 0) {
                                const uint32_t back = static_cast<uint32_t>(-a.index);
                                const uint32_t cur  = match.sim.world.current_tick;
                                target = (cur > back) ? (cur - back) : 0u;
                            } else if (a.index > 0) {
                                target = match.sim.world.current_tick + static_cast<uint32_t>(a.index);
                            }
                            if (!game::game_match_seek_replay(&match, target)) {
                                end_match();
                                break;
                            }
                            selected.clear();
                            perf_ui_timer = 1.0;
                            sync_match();
                        }
                        break;
                    case UiMatchCmd::CyclePov:
                        if (match.active && match.mode != game::MatchMode::Play) {
                            apply_spectator_pov(spectator_pov + 1);
                        }
                        break;
                    default:
                        break;
                }
            }
            m_actions.clear();
        }

        if (lobby.role != game::LobbyRole::None) {
            game::lobby_poll(&lobby);
            if (lobby_flush_timer > 0.0) {
                lobby_flush_timer -= dt;
                if (lobby_flush_timer <= 0.0) {
                    game::lobby_leave(&lobby);
                    lobby_flush_timer = 0.0;
                }
            } else {
                if (game::lobby_consume_dirty(&lobby)) {
                    sync_lobby_ui(&renderer.ui, lobby, avail_maps, decks, sel_deck);
                }
                game::MatchLaunchInfo launch{};
                if (game::lobby_consume_launch(&lobby, &launch)) {
                    begin_match(launch);
                }
            }
        }

        if (input_pressed(&input, act_menu)) {
            if (match.active && !ui_is_menu_open(&renderer.ui) && armed_deploy_unit >= 0) {
                armed_deploy_unit = -1;
                sync_match();
            } else if (match.active || model_viewer.active) {
                ui_set_menu_open(&renderer.ui, !ui_is_menu_open(&renderer.ui));
            }
        }

        if (match.active) {
            game::game_match_step(&match, dt);
            const bool cur_can_save = can_save_replay(match);
            if (match.sim.world.match_started != prev_match_ready ||
                match.sim.world.handshake_rejected != prev_match_rejected ||
                cur_can_save != prev_can_save) {
                prev_match_ready    = match.sim.world.match_started;
                prev_match_rejected = match.sim.world.handshake_rejected;
                prev_can_save       = cur_can_save;
                sync_match();
            }
            if (match.mode != game::MatchMode::Play) {
                perf_ui_timer += raw_dt;
                if (perf_ui_timer >= 0.25) {
                    perf_ui_timer = 0.0;
                    ui_sync_match_perf(&renderer.ui, format_perf_text(match, smoothed_fps, active_scenario_duration));
                }
            }
        }

        if (!ui_is_menu_open(&renderer.ui)) {
            if (input_down(&input, act_sun_l)) sun_yaw -= static_cast<float>(dt * 0.9);
            if (input_down(&input, act_sun_r)) sun_yaw += static_cast<float>(dt * 0.9);

            if (model_viewer.active) {
                if (input_pressed(&input, act_reset)) model_viewer_frame(&model_viewer, &assets);
            } else if (match.active) {
                const bool is_play      = (match.mode == game::MatchMode::Play);
                const bool observer_all = (!is_play && reveal_all_debug);

                double fwd   = (input_down(&input, act_fwd)   ? 1.0 : 0.0) - (input_down(&input, act_back) ? 1.0 : 0.0);
                double right = (input_down(&input, act_right) ? 1.0 : 0.0) - (input_down(&input, act_left) ? 1.0 : 0.0);
                camera.pan_keys(fwd, right, dt);

                if (input_pressed(&input, act_reset)) camera.reset_orbit();
                if (input_pressed(&input, act_tmode)) {
                    if (settings.terrain_mode == TerrainShadeMode::ClayPbr)          settings.terrain_mode = TerrainShadeMode::ClayPbrFlat;
                    else if (settings.terrain_mode == TerrainShadeMode::ClayPbrFlat) settings.terrain_mode = TerrainShadeMode::Heightmap;
                    else                                                             settings.terrain_mode = TerrainShadeMode::ClayPbr;
                    settings_save(settings_path, settings);
                }
                if (input_pressed(&input, act_sel_all)) {
                    selected.clear();
                    for (const auto& u : air_units) {
                        if (observer_all || u.owner_slot == active_team) selected.push_back(u.entity);
                    }
                }
                if (is_play) {
                    if (input_pressed(&input, act_fog) && match.launch.players.size() <= 1) {
                        reveal_all_debug = !reveal_all_debug;
                        sync_match();
                    }
                    if (input_pressed(&input, act_alt) && !selected.empty()) {
                        AltitudeMode next_mode = AltitudeMode::Low;
                        for (const auto& u : air_units) {
                            if (u.entity == selected[0]) {
                                next_mode = (u.altitude_mode == AltitudeMode::High)
                                    ? AltitudeMode::Low
                                    : AltitudeMode::High;
                                break;
                            }
                        }
                        for (lockstep::Entity e : selected) {
                            game::CmdAirAltitude cmd{};
                            cmd.entity_raw    = e.raw;
                            cmd.altitude_mode = static_cast<uint8_t>(next_mode);
                            sim_submit_cmd(&match.sim, lockstep::cmd_pack(game::kCmdAirAltitude, cmd));
                        }
                    }
                    if (input_pressed(&input, act_radar) && !selected.empty()) {
                        uint8_t next_on = 1;
                        for (const auto& u : air_units) {
                            if (u.entity == selected[0]) {
                                next_on = u.active_radar_on ? 0u : 1u;
                                break;
                            }
                        }
                        for (lockstep::Entity e : selected) {
                            game::CmdToggleRadar cmd{};
                            cmd.entity_raw = e.raw;
                            cmd.enabled    = next_on;
                            sim_submit_cmd(&match.sim, lockstep::cmd_pack(game::kCmdToggleRadar, cmd));
                        }
                    }
                } else {
                    if (input_pressed(&input, act_pause) &&
                        (match.mode == game::MatchMode::Replay || match.mode == game::MatchMode::Scenario)) {
                        match.paused = !match.paused;
                        sync_match();
                    }
                    if (input_pressed(&input, act_cycle_pov)) {
                        apply_spectator_pov(spectator_pov + 1);
                    }
                }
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
        } else if (match.active) {
            camera.update(dt, sample_h);
            CameraView cam = camera_view_from_rts(camera, aspect);
            sim_extract_scene(&match.sim, camera.eye_x, camera.eye_y, camera.eye_z, &scene);
            game::game_sim_filter_visible_scene(&match.sim, active_team, reveal_all_debug, &scene);
            game::game_sim_list_air_units(&match.sim, match.ctx.terrain, active_team, reveal_all_debug, &air_units);

            renderer_render_frame(
                &renderer, &gpu, &assets, settings, cam, scene, light_dir, has_terrain,
                [&](LineBatch* lb) { draw_match_overlays(lb, now_ms); });
        } else {
            scene.models.clear();
            scene.volumes.clear();
            CameraView cam = camera_view_from_rts(camera, aspect);
            renderer_render_frame(&renderer, &gpu, &assets, settings, cam, scene, light_dir, false);
        }

        gpu_present(&gpu);
    }

    game::lobby_leave(&lobby);
    game::game_match_shutdown(&match);
    renderer_shutdown(&renderer);
    audio_shutdown(&audio);
    assets_shutdown(&assets);
    gpu_shutdown(&gpu);
    return 0;
}
