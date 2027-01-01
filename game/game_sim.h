#pragma once

#include "ai_script.h"
#include "assets/asset_loader.h"
#include "core/sim.h"
#include "deck.h"
#include "lobby.h"
#include "lockstep/relay.hpp"
#include "scenario.h"
#include "sim/movement.h"
#include "sim/replay.h"
#include "sim/sensors.h"

#include <cstdint>
#include <string>
#include <vector>

namespace game {

inline constexpr uint16_t kCmdAirMove     = 1;
inline constexpr uint16_t kCmdAirAltitude = 2;
inline constexpr uint16_t kCmdSpawnUnit   = 3;
inline constexpr uint16_t kCmdToggleRadar = 4;

inline constexpr uint16_t kPhysicsLayerTeamBase = 1;
inline constexpr uint32_t kSensorStaggerTicks   = 4;

enum class MatchMode : uint8_t {
    Play          = 0,
    SpectatorLive = 1,
    Replay        = 2,
    Scenario      = 3,
};

struct MatchPerfStats {
    double   last_tick_ms   = 0.0;
    double   avg_tick_ms    = 0.0;
    double   last_sensor_ms = 0.0;
    uint32_t unit_count     = 0;
    uint32_t tracks_t0      = 0;
    uint32_t tracks_t1      = 0;
};

struct CmdAirMove {
    uint32_t entity_raw = 0;
    uint32_t pad        = 0;
    double   target_x   = 0.0;
    double   target_z   = 0.0;
};

struct CmdAirAltitude {
    uint32_t entity_raw    = 0;
    uint8_t  altitude_mode = static_cast<uint8_t>(rts::AltitudeMode::High);
    uint8_t  pad[3]        = {};
};

struct CmdSpawnUnit {
    uint16_t unit_def_id = 0;
    uint8_t  owner_slot  = 0;
    uint8_t  pad[5]      = {};
    double   x           = 0.0;
    double   z           = 0.0;
};

struct CmdToggleRadar {
    uint32_t entity_raw = 0;
    uint8_t  enabled    = 0;
    uint8_t  pad[3]     = {};
};

struct UnitMetaComp {
    uint16_t unit_def_id = 0;
    uint8_t  owner_slot  = 0;
    uint8_t  pad         = 0;
};

struct AirUnitView {
    lockstep::Entity  entity          = lockstep::kInvalidEntity;
    uint16_t          unit_def_id     = 0;
    uint8_t           owner_slot      = 0;
    double            x               = 0.0;
    double            y               = 0.0;
    double            z               = 0.0;
    double            ground_y        = 0.0;
    float             qx              = 0.0f;
    float             qy              = 0.0f;
    float             qz              = 0.0f;
    float             qw              = 1.0f;
    double            yaw             = 0.0;
    double            vx              = 0.0;
    double            vy              = 0.0;
    double            vz              = 0.0;
    double            alt_blend       = 1.0;
    rts::AltitudeMode altitude_mode   = rts::AltitudeMode::High;
    bool              has_target      = false;
    double            target_x        = 0.0;
    double            target_z        = 0.0;
    bool              active_radar_on = false;
    rts::SensorComp   sensors         = {};
    rts::TrackQuality track_quality   = rts::TrackQuality::None;
    rts::SensorKind   track_source    = rts::SensorKind::Optical;
    uint32_t          track_age_ticks = 0;
    bool              spotted         = false;
};

struct GameSimContext {
    std::vector<uint32_t>               unit_mesh_ids;
    std::vector<lockstep::BodyPresetId> unit_body_presets; // Indexed by [team * unit_def_count + def_id]
    uint32_t                            unit_def_count       = 0;
    uint32_t                            trimsheet_id         = 0;
    const rts::HeightMapAsset*          terrain              = nullptr;
    rts::TerrainLosIndex                los_index;
    lockstep::PrototypeId               unit_proto           = lockstep::kInvalidPrototypeId;
    uint32_t                            sensor_stagger_ticks = kSensorStaggerTicks;
    rts::SensorScratch                  sensor_scratch;
    rts::SensorProfileStats*            sensor_profile       = nullptr;
    rts::SimSession*                    sim                  = nullptr;
    rts::ReplayRecorder*                recorder             = nullptr;
    lockstep::Tick                      last_exec_tick       = 0;
    std::vector<lockstep::CmdPacket>    last_exec_cmds;
    std::vector<lockstep::CmdPacket>    ai_cmd_scratch;
    double                              last_sensor_ms       = 0.0;
};

struct MatchSession {
    bool                  active         = false;
    bool                  relay_active   = false;
    MatchMode             mode           = MatchMode::Play;
    bool                  paused         = false;
    float                 playback_speed = 1.0f;
    double                step_accum     = 0.0;
    MatchLaunchInfo       launch;
    GameSimContext        ctx;
    lockstep::RelayServer relay;
    rts::SimSession       sim;
    rts::ReplayRecorder   recorder;
    rts::ReplayPlayer     replay_player;
    AiRunner              ai_runner;
    MatchPerfStats        perf;
};

bool game_match_start(
    MatchSession* match,
    const MatchLaunchInfo& launch,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    std::string* err_out = nullptr);

bool game_match_start_spectator(
    MatchSession* match,
    const std::string& host_ip,
    uint16_t match_port,
    const std::string& map_name,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    std::string* err_out = nullptr);

bool game_match_start_replay(
    MatchSession* match,
    const rts::ReplayData& replay,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    std::string* err_out = nullptr);

bool game_match_start_scenario(
    MatchSession* match,
    const ScenarioDef& scenario,
    double center_x,
    double center_z,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    std::string* err_out = nullptr);

bool game_match_save_replay(const MatchSession* match, const std::string& path);
bool game_match_seek_replay(MatchSession* match, lockstep::Tick target_tick);

void game_match_step(MatchSession* match, double dt);
void game_match_shutdown(MatchSession* match);

void game_sim_filter_visible_scene(
    const rts::SimSession* sim,
    uint8_t viewer_team,
    bool reveal_all,
    rts::ExtractedScene* scene);

void game_sim_list_air_units(
    const rts::SimSession* sim,
    const rts::HeightMapAsset* terrain,
    uint8_t viewer_team,
    bool reveal_all,
    std::vector<AirUnitView>* out);

} // namespace game
