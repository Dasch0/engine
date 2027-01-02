#include "assets/asset_loader.h"
#include "core/config.h"
#include "game_sim.h"
#include "scenario.h"
#include "sim/sensors.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

struct RunOpts {
    bool        list_only    = false;
    bool        run_all      = true;
    bool        fire_los     = true;
    std::string target;
    int         warmup_ticks = 120;
    int         measure_ticks = 60;
    uint32_t    stagger_ticks = game::kSensorStaggerTicks;
    std::string save_replay_path;
};

void print_usage() {
    std::printf(
        "Usage: run_scenario [--list] [--all | <key_or_id>] [options]\n"
        "  --warmup N          Warmup ticks before profiling (default 120)\n"
        "  --ticks N           Measured ticks (default 60)\n"
        "  --stagger N         Sensor stagger cadence in ticks (default %u)\n"
        "  --no-fire-los       Skip per-unit weapon fire-order LOS probe\n"
        "  --save-replay PATH  Save recorded replay after scenario run\n",
        game::kSensorStaggerTicks);
}

bool step_scenario_tick(game::MatchSession* match) {
    const double fixed_dt = lockstep::fixed_dt(match->sim.world.config.sim);
    const lockstep::Tick before = match->sim.world.current_tick;
    game::game_match_step(match, fixed_dt);
    return match->sim.world.current_tick > before;
}

bool profile_scenario(const game::ScenarioDef& sc, const RunOpts& opts) {
    rts::AssetStore assets{};
    rts::assets_init(&assets, rts::resolve_runtime_dir("content", RTS_CONTENT_DIR));

    const std::string map_name = (sc.map_name && sc.map_name[0]) ? sc.map_name : "moon_imbrium";
    rts::HeightMapAsset terrain{};
    const auto t_load = Clock::now();
    if (!rts::assets_load_heightmap(&assets, nullptr, map_name, &terrain)) {
        std::fprintf(stderr, "[%s] failed to load map '%s'\n", sc.key, map_name.c_str());
        return false;
    }
    const double load_ms = std::chrono::duration<double, std::milli>(Clock::now() - t_load).count();

    double cx = 0.0, cz = 0.0;
    if (!terrain.insets.regions.empty()) {
        const auto& r = terrain.insets.regions.back();
        cx = r.world_min_x_m + r.world_width_m * 0.5;
        cz = r.world_min_z_m + r.world_depth_m * 0.5;
    }

    std::vector<uint32_t> meshes{0, 1, 2};
    game::MatchSession match{};
    std::string err;
    const auto t_start = Clock::now();
    if (!game::game_match_start_scenario(&match, sc, cx, cz, &terrain, meshes, 0, &err)) {
        std::fprintf(stderr, "[%s] start failed: %s\n", sc.key, err.c_str());
        return false;
    }
    const double start_ms = std::chrono::duration<double, std::milli>(Clock::now() - t_start).count();
    match.ctx.sensor_stagger_ticks = std::max<uint32_t>(1u, opts.stagger_ticks);

    for (int t = 0; t < opts.warmup_ticks; ++t) {
        step_scenario_tick(&match);
    }

    // Pass 1: uninstrumented full tick timing
    std::vector<double> tick_ms;
    tick_ms.reserve(static_cast<size_t>(opts.measure_ticks));
    match.ctx.sensor_profile = nullptr;
    for (int t = 0; t < opts.measure_ticks; ++t) {
        const auto t0 = Clock::now();
        step_scenario_tick(&match);
        tick_ms.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
    }

    // Pass 2: instrumented sensor phase breakdown
    const int prof_ticks = std::max(12, opts.measure_ticks / 2);
    rts::SensorProfileStats agg{};
    match.ctx.sensor_profile = &agg;
    for (int t = 0; t < prof_ticks; ++t) {
        step_scenario_tick(&match);
    }
    match.ctx.sensor_profile = nullptr;

    std::sort(tick_ms.begin(), tick_ms.end());
    double sum_tick = 0.0;
    for (double v : tick_ms) sum_tick += v;
    const double avg_tick_ms = sum_tick / static_cast<double>(opts.measure_ticks);
    const double p99_tick_ms = tick_ms[static_cast<size_t>(std::min<int>(opts.measure_ticks - 1, static_cast<int>(opts.measure_ticks * 0.99)))];

    const double inv_n     = 1.0 / static_cast<double>(prof_ticks);
    const double sen_ms    = agg.total_us        * 1e-3 * inv_n;
    const double grid_ms   = agg.jolt_query_us   * 1e-3 * inv_n;
    const double cone_ms   = agg.cone_eval_us    * 1e-3 * inv_n;
    const double los_ms    = agg.los_trace_us    * 1e-3 * inv_n;
    const double trk_ms    = agg.track_update_us * 1e-3 * inv_n;
    const double other_ms  = std::max(0.0, avg_tick_ms - sen_ms);
    const double cands     = static_cast<double>(agg.jolt_candidates) * inv_n;
    const double rays      = static_cast<double>(agg.los_traces)      * inv_n;
    const double skips     = static_cast<double>(agg.los_coarse_skips)* inv_n;
    const double s_per_ray = (agg.los_traces > 0)
        ? (static_cast<double>(agg.los_ray_samples) / static_cast<double>(agg.los_traces))
        : 0.0;

    const auto*    cur_f = lockstep::world_current_frame(&match.sim.world);
    const uint64_t fhash = cur_f ? lockstep::frame_hash(cur_f) : 0ull;

    std::printf(
        "%-14s | %4u | %6.2f (%6.2f) | %6.2f | %5.2f | %5.2f | %6.2f | %4.2f | %5.2f | %6.0f | %5.0f | %5.1f | %4.0f%% | %3u/%3u | 0x%016llx\n",
        sc.label,
        match.perf.unit_count,
        avg_tick_ms, p99_tick_ms,
        sen_ms, grid_ms, cone_ms, los_ms, trk_ms, other_ms,
        cands, rays, s_per_ray,
        (rays > 0.5) ? (100.0 * skips / rays) : 0.0,
        match.perf.tracks_t0, match.perf.tracks_t1,
        static_cast<unsigned long long>(fhash));

    std::printf("  load %.1f ms, init+LOS %.1f ms, tick=%u\n",
                load_ms, start_ms, static_cast<unsigned>(match.sim.world.current_tick));

    if (opts.fire_los) {
        std::vector<game::AirUnitView> units;
        game::game_sim_list_air_units(&match.sim, &terrain, 0, true, &units);
        std::vector<lockstep::Entity> t0, t1;
        for (const auto& u : units) {
            if (u.owner_slot == 0) t0.push_back(u.entity);
            else                   t1.push_back(u.entity);
        }
        const size_t n_pairs = std::min(t0.size(), t1.size());
        if (n_pairs > 0) {
            std::vector<rts::LosWitness> witnesses(n_pairs);
            const auto* fr0 = lockstep::world_current_frame(&match.sim.world);
            const auto  tc0 = Clock::now();
            for (size_t i = 0; i < n_pairs; ++i) {
                rts::sensors_has_los(fr0, &terrain, &match.ctx.los_index, t0[i], t1[i], 2.0, &witnesses[i]);
            }
            const double cold_ms = std::chrono::duration<double, std::milli>(Clock::now() - tc0).count();

            constexpr int kReps = 20;
            double   wit_ms = 0.0;
            uint64_t clear  = 0;
            for (int r = 0; r < kReps; ++r) {
                step_scenario_tick(&match);
                const auto* fr  = lockstep::world_current_frame(&match.sim.world);
                const auto  tw0 = Clock::now();
                for (size_t i = 0; i < n_pairs; ++i) {
                    if (rts::sensors_has_los(fr, &terrain, &match.ctx.los_index, t0[i], t1[i], 2.0, &witnesses[i])) {
                        clear += 1;
                    }
                }
                wit_ms += std::chrono::duration<double, std::milli>(Clock::now() - tw0).count();
            }
            std::printf("  fire-order LOS (%zu shooters): cold %.2f ms | LosWitness %.2f ms/tick (%.1f%% clear)\n",
                        n_pairs, cold_ms, wit_ms / static_cast<double>(kReps),
                        100.0 * static_cast<double>(clear) / static_cast<double>(n_pairs * kReps));
        }
    }

    if (!opts.save_replay_path.empty()) {
        if (game::game_match_save_replay(&match, opts.save_replay_path)) {
            std::printf("  saved replay: %s (%u ticks)\n",
                        opts.save_replay_path.c_str(),
                        static_cast<unsigned>(match.recorder.data.header.total_ticks));
        } else {
            std::fprintf(stderr, "  failed to save replay: %s\n", opts.save_replay_path.c_str());
        }
    }

    game::game_match_shutdown(&match);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    RunOpts opts{};
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (std::strcmp(a, "--help") == 0 || std::strcmp(a, "-h") == 0) {
            print_usage();
            return 0;
        } else if (std::strcmp(a, "--list") == 0) {
            opts.list_only = true;
        } else if (std::strcmp(a, "--all") == 0) {
            opts.run_all = true;
            opts.target.clear();
        } else if (std::strcmp(a, "--no-fire-los") == 0) {
            opts.fire_los = false;
        } else if (std::strcmp(a, "--warmup") == 0 && i + 1 < argc) {
            opts.warmup_ticks = std::max(0, std::atoi(argv[++i]));
        } else if (std::strcmp(a, "--ticks") == 0 && i + 1 < argc) {
            opts.measure_ticks = std::max(1, std::atoi(argv[++i]));
        } else if (std::strcmp(a, "--stagger") == 0 && i + 1 < argc) {
            opts.stagger_ticks = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        } else if (std::strcmp(a, "--save-replay") == 0 && i + 1 < argc) {
            opts.save_replay_path = argv[++i];
        } else if (a[0] != '-') {
            opts.target  = a;
            opts.run_all = false;
        } else {
            std::fprintf(stderr, "Unknown option: %s\n", a);
            print_usage();
            return 1;
        }
    }

    const auto catalog = game::scenario_catalog();
    if (opts.list_only) {
        for (const auto& sc : catalog) {
            std::printf("%u  %-14s  %-14s  map=%s  units=%u  ticks=%u\n",
                        sc.id, sc.key, sc.label, sc.map_name, sc.unit_count, sc.duration_ticks);
        }
        return 0;
    }

    std::vector<const game::ScenarioDef*> to_run;
    if (opts.run_all) {
        for (const auto& sc : catalog) to_run.push_back(&sc);
    } else {
        const game::ScenarioDef* found = game::scenario_find_by_key(opts.target);
        if (!found) {
            char* endp = nullptr;
            long id = std::strtol(opts.target.c_str(), &endp, 10);
            if (endp && *endp == '\0' && id >= 0 && id <= 65535) {
                found = game::scenario_find(static_cast<uint16_t>(id));
            }
        }
        if (!found) {
            std::fprintf(stderr, "Scenario not found: '%s' (use --list)\n", opts.target.c_str());
            return 1;
        }
        to_run.push_back(found);
    }

    std::printf("Scenario Runner | warmup=%d ticks, measure=%d ticks, stagger=%u\n\n",
                opts.warmup_ticks, opts.measure_ticks, opts.stagger_ticks);
    std::printf(
        "%-14s | %4s | %15s | %6s | %5s | %5s | %6s | %4s | %5s | %6s | %5s | %5s | %5s | %7s | %-18s\n",
        "Scenario", "Unit", "Tick avg (p99)", "Sen ms", "Grid", "Cone", "LOS ms", "Trk", "Other",
        "Cands", "Rays", "S/Ray", "Skip%", "Trk0/1", "Hash");
    std::printf(
        "---------------+------+-----------------+--------+-------+-------+--------+------+-------+--------+-------+-------+-------+---------+-------------------\n");

    bool ok = true;
    for (const game::ScenarioDef* sc : to_run) {
        ok = profile_scenario(*sc, opts) && ok;
    }
    return ok ? 0 : 1;
}
