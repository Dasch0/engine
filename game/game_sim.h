#pragma once

#include "assets/asset_loader.h"
#include "core/sim.h"
#include "sim/movement.h"

#include <cstdint>
#include <string>
#include <vector>

namespace game {

inline constexpr uint16_t kCmdAirMove     = 1;
inline constexpr uint16_t kCmdAirAltitude = 2;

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

struct AirUnitView {
    lockstep::Entity  entity        = lockstep::kInvalidEntity;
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
    uint32_t                   starter_mesh_id      = 0;
    uint32_t                   starter_trimsheet_id = 0;
    const rts::HeightMapAsset* terrain              = nullptr;
    double                     spawn_x              = 0.0;
    double                     spawn_z              = 0.0;
    rts::AirMoverSpec          air_spec             = rts::air_mover_default_helicopter();
    lockstep::PrototypeId      unit_proto           = lockstep::kInvalidPrototypeId;
};

bool game_sim_setup(rts::SimSession* sim, GameSimContext* ctx, std::string* err_out = nullptr);

void game_sim_list_air_units(
    const rts::SimSession* sim,
    const rts::HeightMapAsset* terrain,
    std::vector<AirUnitView>* out);

} // namespace game
