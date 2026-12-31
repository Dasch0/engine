#pragma once

#include "assets/asset_loader.h"
#include "core/sim.h"
#include "deck.h"
#include "lobby.h"
#include "lockstep/relay.hpp"
#include "sim/movement.h"

#include <cstdint>
#include <string>
#include <vector>

namespace game {

inline constexpr uint16_t kCmdAirMove     = 1;
inline constexpr uint16_t kCmdAirAltitude = 2;
inline constexpr uint16_t kCmdSpawnUnit   = 3;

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

struct UnitMetaComp {
    uint16_t unit_def_id = 0;
    uint8_t  owner_slot  = 0;
    uint8_t  pad         = 0;
};

struct AirUnitView {
    lockstep::Entity  entity        = lockstep::kInvalidEntity;
    uint16_t          unit_def_id   = 0;
    uint8_t           owner_slot    = 0;
    double            x             = 0.0;
    double            y             = 0.0;
    double            z             = 0.0;
    double            ground_y      = 0.0;
    float             qx            = 0.0f;
    float             qy            = 0.0f;
    float             qz            = 0.0f;
    float             qw            = 1.0f;
    double            vx            = 0.0;
    double            vy            = 0.0;
    double            vz            = 0.0;
    double            alt_blend     = 1.0;
    rts::AltitudeMode altitude_mode = rts::AltitudeMode::High;
    bool              has_target    = false;
    double            target_x      = 0.0;
    double            target_z      = 0.0;
};

struct GameSimContext {
    std::vector<uint32_t>      unit_mesh_ids;
    uint32_t                   trimsheet_id = 0;
    const rts::HeightMapAsset* terrain      = nullptr;
    lockstep::PrototypeId      unit_proto   = lockstep::kInvalidPrototypeId;
};

struct MatchSession {
    bool                  active       = false;
    bool                  relay_active = false;
    MatchLaunchInfo       launch;
    GameSimContext        ctx;
    lockstep::RelayServer relay;
    rts::SimSession       sim;
};

bool game_match_start(
    MatchSession* match,
    const MatchLaunchInfo& launch,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    std::string* err_out = nullptr);

void game_match_step(MatchSession* match, double dt);
void game_match_shutdown(MatchSession* match);

void game_sim_list_air_units(
    const rts::SimSession* sim,
    const rts::HeightMapAsset* terrain,
    std::vector<AirUnitView>* out);

} // namespace game
