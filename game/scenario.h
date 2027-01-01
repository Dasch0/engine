#pragma once

#include "ai_script.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace game {

struct ScenarioDef {
    uint16_t    id             = 0;
    const char* key            = "";
    const char* label          = "";
    const char* map_name       = "moon_imbrium";
    uint64_t    seed           = 1;
    uint32_t    duration_ticks = 1200;
    uint32_t    unit_count     = 40;
    double      cam_offset_x   = 0.0;
    double      cam_offset_z   = 0.0;
    double      cam_dist       = 2400.0;
};

std::span<const ScenarioDef> scenario_catalog();
const ScenarioDef*           scenario_find(uint16_t id);
const ScenarioDef*           scenario_find_by_key(std::string_view key);

void scenario_build_script(
    const ScenarioDef& def,
    double map_center_x,
    double map_center_z,
    AiScript* out);

} // namespace game
