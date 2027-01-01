#include "scenario.h"
#include "deck.h"
#include "lockstep/types.hpp"
#include "sim/movement.h"

#include <algorithm>
#include <array>

namespace game {

namespace {

struct ScenarioLayout {
    double spread_x_m;
    double spread_z_m;
    double team_gap_m;
    float  low_alt_frac;
    float  radar_on_frac;
};

constexpr std::array<ScenarioDef, 4> kScenarios = {{
    { 0, "skirmish_40",    "Skirmish 40 (POI 3km)",  "moon_imbrium", 0x51A0001ull, 1800,  40, 0.0, 0.0, 2400.0 },
    { 1, "large_200",      "Large Battle 200 (6km)", "moon_imbrium", 0x51A0002ull, 2400, 200, 0.0, 0.0, 4200.0 },
    { 2, "noe_brawl_200",  "NOE Crater Brawl 200",   "moon_imbrium", 0x51A0003ull, 2400, 200, 0.0, 0.0, 2600.0 },
    { 3, "heavy_500",      "Heavy Army 500 (10km)",  "moon_imbrium", 0x51A0004ull, 2400, 500, 0.0, 0.0, 6500.0 },
}};

ScenarioLayout layout_for(uint16_t id) {
    switch (id) {
    case 0:  return {  3000.0, 2000.0, 1200.0, 0.35f, 0.25f };
    case 1:  return {  6000.0, 3500.0, 1600.0, 0.35f, 0.30f };
    case 2:  return {  2200.0, 1800.0,  800.0, 1.00f, 1.00f };
    case 3:  return { 10000.0, 6000.0, 2200.0, 0.35f, 0.25f };
    default: return {  3000.0, 2000.0, 1200.0, 0.35f, 0.25f };
    }
}

double rand_range(lockstep::PrngState* rng, double lo, double hi) {
    return lo + (hi - lo) * static_cast<double>(lockstep::prng_unit_f32(rng));
}

} // namespace

std::span<const ScenarioDef> scenario_catalog() {
    return kScenarios;
}

const ScenarioDef* scenario_find(uint16_t id) {
    for (const auto& sc : kScenarios) {
        if (sc.id == id) return &sc;
    }
    return nullptr;
}

void scenario_build_script(
    const ScenarioDef& def,
    double map_center_x,
    double map_center_z,
    AiScript* out)
{
    if (!out) return;
    out->events.clear();

    const ScenarioLayout lay       = layout_for(def.id);
    const uint32_t       def_count = std::max<uint32_t>(1u, static_cast<uint32_t>(unit_catalog().size()));
    const uint32_t       total     = def.unit_count;

    lockstep::PrngState rng{};
    lockstep::prng_seed(&rng, def.seed);

    struct SpawnInfo {
        uint32_t tag;
        uint8_t  team;
        double   x;
        double   z;
    };
    std::vector<SpawnInfo> spawned;
    spawned.reserve(total);

    constexpr uint32_t kSpawnsPerTick = 32;
    uint32_t spawn_end_tick = 1;
    for (uint32_t i = 0; i < total; ++i) {
        const uint32_t tick = 1u + (i / kSpawnsPerTick);
        spawn_end_tick      = tick;

        const uint8_t  team = static_cast<uint8_t>(i & 1u);
        const uint16_t uid  = static_cast<uint16_t>((i / 2u) % def_count);
        const double   side = (team == 0) ? -0.5 : 0.5;
        const double   x    = map_center_x + rand_range(&rng, -lay.spread_x_m * 0.5, lay.spread_x_m * 0.5);
        const double   z    = map_center_z + side * lay.team_gap_m
                            + rand_range(&rng, -lay.spread_z_m * 0.5, lay.spread_z_m * 0.5);

        AiEvent ev{};
        ev.tick        = tick;
        ev.team        = team;
        ev.kind        = AiEventKind::SpawnUnit;
        ev.unit_def_id = uid;
        ev.unit_tag    = i + 1u;
        ev.x           = x;
        ev.z           = z;
        out->events.push_back(ev);
        spawned.push_back({ev.unit_tag, team, x, z});
    }

    // Initial altitude, radar, and engagement move orders paced across ticks (<= 48 cmds/tick).
    constexpr uint32_t kOrderUnitsPerTick = 16;
    const uint32_t     order_base_tick    = spawn_end_tick + 1u;
    for (uint32_t i = 0; i < total; ++i) {
        const SpawnInfo& u    = spawned[i];
        const uint32_t   tick = order_base_tick + (i / kOrderUnitsPerTick);

        if (lockstep::prng_unit_f32(&rng) < lay.low_alt_frac) {
            AiEvent alt{};
            alt.tick     = tick;
            alt.team     = u.team;
            alt.kind     = AiEventKind::SetAltitude;
            alt.unit_tag = u.tag;
            alt.flag     = static_cast<uint8_t>(rts::AltitudeMode::Low);
            out->events.push_back(alt);
        }

        if (lockstep::prng_unit_f32(&rng) < lay.radar_on_frac) {
            AiEvent rad{};
            rad.tick     = tick;
            rad.team     = u.team;
            rad.kind     = AiEventKind::ToggleRadar;
            rad.unit_tag = u.tag;
            rad.flag     = 1u;
            out->events.push_back(rad);
        }

        const double dir = (u.team == 0) ? 1.0 : -1.0;
        AiEvent mv{};
        mv.tick     = tick;
        mv.team     = u.team;
        mv.kind     = AiEventKind::MoveUnit;
        mv.unit_tag = u.tag;
        mv.x        = u.x + rand_range(&rng, -350.0, 350.0);
        mv.z        = u.z + dir * rand_range(&rng, 450.0, lay.team_gap_m + 350.0);
        out->events.push_back(mv);
    }

    // Periodic patrol sweeps across the crater rim throughout the scenario duration.
    constexpr uint32_t kPatrolInterval  = 360;
    constexpr uint32_t kMovesPerTick    = 32;
    for (uint32_t wave_tick = kPatrolInterval; wave_tick + 60u < def.duration_ticks; wave_tick += kPatrolInterval) {
        const uint32_t wave_idx = wave_tick / kPatrolInterval;
        for (uint32_t i = 0; i < total; ++i) {
            const SpawnInfo& u    = spawned[i];
            const uint32_t   tick = wave_tick + (i / kMovesPerTick);
            const double     flip = ((wave_idx & 1u) == 0u) ? 1.0 : -1.0;
            const double     dir  = ((u.team == 0) ? 1.0 : -1.0) * flip;

            AiEvent mv{};
            mv.tick     = tick;
            mv.team     = u.team;
            mv.kind     = AiEventKind::MoveUnit;
            mv.unit_tag = u.tag;
            mv.x        = map_center_x + rand_range(&rng, -lay.spread_x_m * 0.45, lay.spread_x_m * 0.45);
            mv.z        = map_center_z + dir * rand_range(&rng, 100.0, lay.team_gap_m * 0.75);
            out->events.push_back(mv);
        }
    }
}

} // namespace game
