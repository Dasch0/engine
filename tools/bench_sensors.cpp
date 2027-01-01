#include "assets/asset_loader.h"
#include "deck.h"
#include "game_sim.h"
#include "sim/sensors.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

struct ScenarioSpec {
    const char* name;
    uint32_t    units_per_team;
    double      spread_x_m;
    double      spread_z_m;
    double      team_gap_m;
    float       low_alt_frac;
    float       radar_on_frac;
    bool        moving;
};

struct Rng {
    uint64_t s = 0x9e3779b97f4a7c15ull;
    uint64_t next() {
        uint64_t x = s;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        s = x;
        return x * 0x2545F4914F6CDD1Dull;
    }
    double unit() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
    double range(double lo, double hi) { return lo + (hi - lo) * unit(); }
};

game::MatchLaunchInfo make_bench_launch(uint64_t seed) {
    game::MatchLaunchInfo info{};
    info.is_host    = true;
    info.local_slot = 0;
    info.match_seed = seed;
    game::LobbyPlayer p{};
    p.slot      = 0;
    p.name      = "Bench";
    p.deck      = game::deck_default();
    p.ready     = true;
    p.is_leader = true;
    info.players.push_back(p);
    return info;
}

void run_scenario(
    const ScenarioSpec& sc,
    const rts::HeightMapAsset& terrain,
    double center_x, double center_z,
    int warmup_ticks, int measure_ticks,
    uint32_t stagger_ticks)
{
    std::vector<uint32_t> meshes{0, 1, 2};
    game::MatchSession match{};
    std::string err;
    if (!game::game_match_start(&match, make_bench_launch(1337), &terrain, meshes, 0, &err)) {
        std::fprintf(stderr, "[%s] match start failed: %s\n", sc.name, err.c_str());
        return;
    }
    match.ctx.sensor_stagger_ticks = stagger_ticks;

    Rng rng{};
    const uint32_t total_units = sc.units_per_team * 2u;

    // Batch spawns across ticks (respecting kMaxCmdsPerTickMessage = 64)
    uint32_t spawned = 0;
    while (spawned < total_units) {
        uint32_t batch = std::min<uint32_t>(32u, total_units - spawned);
        for (uint32_t i = 0; i < batch; ++i) {
            const uint32_t idx  = spawned + i;
            const uint8_t  team = static_cast<uint8_t>(idx & 1u);
            const uint16_t def  = static_cast<uint16_t>((idx / 2u) % 3u);
            const double   side = (team == 0) ? -0.5 : 0.5;
            const double   x    = center_x + rng.range(-sc.spread_x_m * 0.5, sc.spread_x_m * 0.5);
            const double   z    = center_z + side * sc.team_gap_m + rng.range(-sc.spread_z_m * 0.5, sc.spread_z_m * 0.5);

            game::CmdSpawnUnit cmd{};
            cmd.unit_def_id = def;
            cmd.owner_slot  = team;
            cmd.x           = x;
            cmd.z           = z;
            rts::sim_submit_cmd(&match.sim, lockstep::cmd_pack(game::kCmdSpawnUnit, cmd));
        }
        lockstep::world_step_one_tick(&match.sim.world);
        spawned += batch;
    }

    // Collect spawned entities and issue altitude, radar, and move orders
    std::vector<game::AirUnitView> units;
    game::game_sim_list_air_units(&match.sim, &terrain, 0, true, &units);

    size_t cursor = 0;
    while (cursor < units.size()) {
        size_t end = std::min(units.size(), cursor + 16);
        for (size_t i = cursor; i < end; ++i) {
            const auto& u = units[i];
            if (rng.unit() < sc.low_alt_frac) {
                game::CmdAirAltitude alt{u.entity.raw, static_cast<uint8_t>(rts::AltitudeMode::Low), {}};
                rts::sim_submit_cmd(&match.sim, lockstep::cmd_pack(game::kCmdAirAltitude, alt));
            }
            if (rng.unit() < sc.radar_on_frac) {
                game::CmdToggleRadar rad{u.entity.raw, 1u, {}};
                rts::sim_submit_cmd(&match.sim, lockstep::cmd_pack(game::kCmdToggleRadar, rad));
            }
            if (sc.moving) {
                const double dir = (u.owner_slot == 0) ? 1.0 : -1.0;
                game::CmdAirMove mv{};
                mv.entity_raw = u.entity.raw;
                mv.target_x   = u.x + rng.range(-300.0, 300.0);
                mv.target_z   = u.z + dir * rng.range(400.0, 1200.0);
                rts::sim_submit_cmd(&match.sim, lockstep::cmd_pack(game::kCmdAirMove, mv));
            }
        }
        lockstep::world_step_one_tick(&match.sim.world);
        cursor = end;
    }

    for (int t = 0; t < warmup_ticks; ++t) {
        lockstep::world_step_one_tick(&match.sim.world);
    }

    // Pass 1: uninstrumented full tick wall time (zero profiling overhead)
    std::vector<double> tick_ms;
    tick_ms.reserve(static_cast<size_t>(measure_ticks));
    match.ctx.sensor_profile = nullptr;
    for (int t = 0; t < measure_ticks; ++t) {
        const auto t0 = Clock::now();
        lockstep::world_step_one_tick(&match.sim.world);
        tick_ms.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
    }

    // Pass 2: instrumented sensor phase breakdown & counters
    const int prof_ticks = std::max(10, measure_ticks / 2);
    rts::SensorProfileStats agg{};
    match.ctx.sensor_profile = &agg;
    for (int t = 0; t < prof_ticks; ++t) {
        lockstep::world_step_one_tick(&match.sim.world);
    }
    match.ctx.sensor_profile = nullptr;

    std::sort(tick_ms.begin(), tick_ms.end());
    double sum_tick = 0.0;
    for (double v : tick_ms) sum_tick += v;
    const double avg_tick_ms = sum_tick / static_cast<double>(measure_ticks);
    const double p99_tick_ms = tick_ms[static_cast<size_t>(std::min<int>(measure_ticks - 1, static_cast<int>(measure_ticks * 0.99)))];

    const double inv_n      = 1.0 / static_cast<double>(prof_ticks);
    const double sen_ms     = agg.total_us        * 1e-3 * inv_n;
    const double jolt_q_ms  = agg.jolt_query_us   * 1e-3 * inv_n;
    const double cone_ms    = agg.cone_eval_us    * 1e-3 * inv_n;
    const double los_ms     = agg.los_trace_us    * 1e-3 * inv_n;
    const double trk_ms     = agg.track_update_us * 1e-3 * inv_n;
    const double other_ms   = std::max(0.0, avg_tick_ms - sen_ms);

    const double cands_tick = static_cast<double>(agg.jolt_candidates) * inv_n;
    const double rays_tick  = static_cast<double>(agg.los_traces)      * inv_n;
    const double skips_tick = static_cast<double>(agg.los_coarse_skips)* inv_n;
    const double samp_ray   = (agg.los_traces > 0)
        ? (static_cast<double>(agg.los_ray_samples) / static_cast<double>(agg.los_traces))
        : 0.0;
    const double det_tick   = static_cast<double>(agg.detections)      * inv_n;

    const auto* cur_f = lockstep::world_current_frame(&match.sim.world);
    const auto* intel = cur_f ? lockstep::frame_singleton_const<rts::TeamIntelState>(cur_f) : nullptr;
    const uint32_t t0_tracks = intel ? intel->teams[0].count : 0;
    const uint32_t t1_tracks = intel ? intel->teams[1].count : 0;

    std::printf(
        "%-26s | %4u | %6.2f (%6.2f) | %6.2f | %5.2f | %5.2f | %6.2f | %4.2f | %5.2f | %7.0f | %6.0f | %5.1f | %4.0f%% | %3u/%3u\n",
        sc.name,
        total_units,
        avg_tick_ms, p99_tick_ms,
        sen_ms,
        jolt_q_ms, cone_ms, los_ms, trk_ms,
        other_ms,
        cands_tick,
        rays_tick,
        samp_ray,
        (rays_tick > 0.5) ? (100.0 * skips_tick / rays_tick) : 0.0,
        t0_tracks, t1_tracks);
    (void)det_tick;

    // Measure per-unit weapon fire-order LOS cost (cold vs persistent temporal LosWitness over moving ticks)
    if (sc.units_per_team == 250 || sc.units_per_team == 500) {
        std::vector<lockstep::Entity> t0, t1;
        for (const auto& u : units) {
            if (u.owner_slot == 0) t0.push_back(u.entity);
            else                   t1.push_back(u.entity);
        }
        const size_t n_pairs = std::min(t0.size(), t1.size());
        std::vector<rts::LosWitness> witnesses(n_pairs);

        // Cold pass (fresh target assignment, no witness)
        uint64_t cold_clear = 0;
        const auto* frame0 = lockstep::world_current_frame(&match.sim.world);
        const auto t_c0 = Clock::now();
        for (size_t i = 0; i < n_pairs; ++i) {
            if (rts::sensors_has_los(frame0, &terrain, &match.ctx.los_index, t0[i], t1[i], 2.0, &witnesses[i])) {
                cold_clear += 1;
            }
        }
        const double cold_ms = std::chrono::duration<double, std::milli>(Clock::now() - t_c0).count();

        // Steady-state moving pass (units move each tick while tracking same target with LosWitness)
        const int reps = 20;
        double witness_sum_ms = 0.0;
        uint64_t wit_clear = 0;
        for (int r = 0; r < reps; ++r) {
            lockstep::world_step_one_tick(&match.sim.world);
            const auto* fr = lockstep::world_current_frame(&match.sim.world);
            const auto tw0 = Clock::now();
            for (size_t i = 0; i < n_pairs; ++i) {
                if (rts::sensors_has_los(fr, &terrain, &match.ctx.los_index, t0[i], t1[i], 2.0, &witnesses[i])) {
                    wit_clear += 1;
                }
            }
            witness_sum_ms += std::chrono::duration<double, std::milli>(Clock::now() - tw0).count();
        }
        std::printf("  -> Fire-order LOS (%zu shooters): cold %.2f ms | with LosWitness %.2f ms/tick (%.1f%% clear)\n",
                    n_pairs, cold_ms, witness_sum_ms / static_cast<double>(reps),
                    (n_pairs > 0) ? (100.0 * static_cast<double>(wit_clear) / static_cast<double>(n_pairs * reps)) : 0.0);
        (void)cold_clear;
    }

    game::game_match_shutdown(&match);
}

} // namespace

int main(int argc, char** argv) {
    std::string map_name = (argc > 1) ? argv[1] : "moon_imbrium";
    int ticks            = (argc > 2) ? std::max(10, std::atoi(argv[2])) : 60;

    rts::AssetStore assets{};
    rts::assets_init(&assets, RTS_CONTENT_DIR);

    rts::HeightMapAsset terrain{};
    const auto t_load = Clock::now();
    if (!rts::assets_load_heightmap(&assets, nullptr, map_name, &terrain)) {
        std::fprintf(stderr, "Failed to load heightmap '%s' from %s\n", map_name.c_str(), RTS_CONTENT_DIR);
        return 1;
    }
    const double load_ms = std::chrono::duration<double, std::milli>(Clock::now() - t_load).count();

    double cx = 0.0, cz = 0.0;
    if (!terrain.insets.regions.empty()) {
        const auto& r = terrain.insets.regions.back();
        cx = r.world_min_x_m + r.world_width_m * 0.5;
        cz = r.world_min_z_m + r.world_depth_m * 0.5;
    }

    rts::TerrainLosIndex los_probe{};
    const auto t_idx = Clock::now();
    rts::terrain_los_build(&los_probe, &terrain);
    const double idx_ms = std::chrono::duration<double, std::milli>(Clock::now() - t_idx).count();

    std::printf("Map: %s (%.1f km x %.1f km, %ux%u base, %zu bc4 tiles, %zu inset regions) | load %.1f ms, LOS index %.1f ms\n",
                map_name.c_str(),
                terrain.header.world_width_m * 1e-3,
                terrain.header.world_depth_m * 1e-3,
                terrain.header.width, terrain.header.height,
                terrain.bc4.meta.size(),
                terrain.insets.regions.size(),
                load_ms, idx_ms);
    std::printf("Measuring %d full lockstep ticks per scenario (after 90-tick warmup). Track cap/team = %u.\n\n",
                ticks, rts::kSensorMaxTracksPerTeam);

    auto print_header = [](const char* title) {
        std::printf("=== %s ===\n", title);
        std::printf(
            "%-26s | %4s | %15s | %6s | %5s | %5s | %6s | %4s | %5s | %7s | %6s | %5s | %5s | %7s\n",
            "Scenario", "Unit", "Tick avg (p99)", "Sen ms", "Grid", "Cone", "LOS ms", "Trk", "Other",
            "Cands", "Rays", "S/Ray", "Skip%", "Trk0/1");
        std::printf(
            "---------------------------+------+-----------------+--------+-------+-------+--------+------+-------+---------+--------+-------+-------+--------\n");
    };

    const ScenarioSpec scenarios[] = {
        { "1. Skirmish (POI 3km)",    20,  3000.0, 2000.0, 1200.0, 0.35f, 0.25f, true },
        { "2. Mid-Game (4km)",        50,  4000.0, 2500.0, 1400.0, 0.35f, 0.30f, true },
        { "3. Large Battle (6km)",   100,  6000.0, 3500.0, 1600.0, 0.35f, 0.30f, true },
        { "4. Heavy Army (10km)",    250, 10000.0, 6000.0, 2200.0, 0.35f, 0.25f, true },
        { "5. Deathball 200 High",   100,  1500.0, 1200.0,  600.0, 0.00f, 1.00f, true },
        { "6. NOE Crater Brawl 200", 100,  2200.0, 1800.0,  800.0, 1.00f, 1.00f, true },
        { "7. Massive 1000 (16km)",  500, 16000.0, 10000.0, 3000.0, 0.35f, 0.20f, true },
    };

    print_header("Production Shared-Vision (stagger=4 ticks)");
    for (const auto& sc : scenarios) {
        run_scenario(sc, terrain, cx, cz, 90, ticks, game::kSensorStaggerTicks);
    }

    std::printf("\n");
    print_header("Unstaggered Comparison (stagger=1 tick, worst-case)");
    run_scenario(scenarios[4], terrain, cx, cz, 90, ticks, 1u);
    run_scenario(scenarios[5], terrain, cx, cz, 90, ticks, 1u);
    run_scenario(scenarios[6], terrain, cx, cz, 90, ticks, 1u);

    return 0;
}
