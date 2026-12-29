#pragma once

#include "assets/asset_loader.h"
#include "core/sim.h"

#include <cstdint>
#include <string>

namespace game {

struct GameSimContext {
    uint32_t             starter_mesh_id      = 0;
    uint32_t             starter_trimsheet_id = 0;
    const rts::HeightMapAsset* terrain        = nullptr;
    lockstep::PrototypeId      unit_proto     = lockstep::kInvalidPrototypeId;
};

struct UnitOrderComp {
    double target_x = 0.0;
    double target_z = 0.0;
    double speed_mps = 12.0;
    uint8_t has_target = 0;
};

bool game_sim_setup(rts::SimSession* sim, GameSimContext* ctx, std::string* err_out = nullptr);

} // namespace game
