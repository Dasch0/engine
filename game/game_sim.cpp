#include "game_sim.h"

#include <Jolt/Physics/Collision/Shape/SphereShape.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

namespace game {

namespace {

using Clock = std::chrono::steady_clock;

void sys_air_movement(
    void* user_ctx, lockstep::Frame* frame,
    std::span<const lockstep::CmdPacket> tick_cmds, double fixed_dt, bool is_resimulating)
{
    auto* ctx = static_cast<GameSimContext*>(user_ctx);
    if (!ctx) return;

    if (!is_resimulating && ctx->sim &&
        ctx->sim->world.config.mode == lockstep::SessionMode::Offline) {
        ctx->last_exec_tick = frame->tick;
        ctx->last_exec_cmds.assign(tick_cmds.begin(), tick_cmds.end());
    }

    for (const auto& pkt : tick_cmds) {
        if (pkt.cmd_type == kCmdSpawnUnit) {
            CmdSpawnUnit cmd{};
            if (!lockstep::cmd_unpack(pkt, &cmd)) continue;
            const UnitDef* def = unit_find(cmd.unit_def_id);
            if (!def || ctx->unit_proto == lockstep::kInvalidPrototypeId) continue;

            lockstep::Entity e = lockstep::frame_spawn(frame, ctx->unit_proto);
            if (e == lockstep::kInvalidEntity) continue;

            double gnd = ctx->terrain ? rts::heightmap_sample_m(ctx->terrain, cmd.x, cmd.z) : 0.0;
            lockstep::SimTransform xf{};
            xf.x  = cmd.x;
            xf.y  = gnd + def->air.high_agl_m;
            xf.z  = cmd.z;
            xf.qw = 1.0f;
            lockstep::frame_set<lockstep::SimTransform>(frame, e, xf);

            uint32_t mesh_id = (def->id < ctx->unit_mesh_ids.size()) ? ctx->unit_mesh_ids[def->id] : 0;
            lockstep::frame_set<rts::ModelComp>(frame, e, rts::ModelComp{
                mesh_id, ctx->trimsheet_id, 1.0f, 1.0f, 1.0f, 0
            });

            rts::AirMoverComp air{};
            air.altitude_mode = static_cast<uint8_t>(rts::AltitudeMode::High);
            air.alt_blend     = 1.0;
            air.ground_y      = gnd;
            lockstep::frame_set<rts::AirMoverComp>(frame, e, air);
            lockstep::frame_set<rts::MoveOrderComp>(frame, e, rts::MoveOrderComp{});
            lockstep::frame_set<UnitMetaComp>(frame, e, UnitMetaComp{def->id, cmd.owner_slot, 0});

            const uint8_t team = static_cast<uint8_t>(cmd.owner_slot % rts::kSensorMaxTeams);

            rts::SensorComp sen = def->sensors;
            sen.team            = team;
            sen.active_radar_on = 0;
            lockstep::frame_set<rts::SignatureComp>(frame, e, def->signature);
            lockstep::frame_set<rts::SensorComp>(frame, e, sen);

            const size_t pidx = static_cast<size_t>(team) * ctx->unit_def_count + def->id;
            if (pidx < ctx->unit_body_presets.size() &&
                ctx->unit_body_presets[pidx] != lockstep::kInvalidBodyPresetId) {
                lockstep::SimBody body{};
                body.preset_id = ctx->unit_body_presets[pidx];
                body.active    = 0;
                lockstep::frame_set<lockstep::SimBody>(frame, e, body);
            }
        } else if (pkt.cmd_type == kCmdAirMove) {
            CmdAirMove cmd{};
            if (!lockstep::cmd_unpack(pkt, &cmd)) continue;
            lockstep::Entity e{cmd.entity_raw};
            if (auto* ord = lockstep::frame_get<rts::MoveOrderComp>(frame, e)) {
                ord->target_x   = cmd.target_x;
                ord->target_z   = cmd.target_z;
                ord->has_target = 1;
            }
        } else if (pkt.cmd_type == kCmdAirAltitude) {
            CmdAirAltitude cmd{};
            if (!lockstep::cmd_unpack(pkt, &cmd)) continue;
            lockstep::Entity e{cmd.entity_raw};
            if (auto* air = lockstep::frame_get<rts::AirMoverComp>(frame, e)) {
                air->altitude_mode = (cmd.altitude_mode != 0)
                    ? static_cast<uint8_t>(rts::AltitudeMode::High)
                    : static_cast<uint8_t>(rts::AltitudeMode::Low);
            }
        } else if (pkt.cmd_type == kCmdToggleRadar) {
            CmdToggleRadar cmd{};
            if (!lockstep::cmd_unpack(pkt, &cmd)) continue;
            lockstep::Entity e{cmd.entity_raw};
            if (auto* sen = lockstep::frame_get<rts::SensorComp>(frame, e)) {
                sen->active_radar_on = (cmd.enabled != 0) ? 1u : 0u;
            }
        }
    }

    lockstep::frame_each<lockstep::SimTransform, rts::AirMoverComp, UnitMetaComp>(
        frame, [&](lockstep::Entity e, lockstep::SimTransform& xf,
                   rts::AirMoverComp& air, UnitMetaComp& meta)
        {
            const UnitDef* def = unit_find(meta.unit_def_id);
            const rts::AirMoverSpec spec = def ? def->air : rts::air_mover_default_helicopter();
            auto* ord = lockstep::frame_get<rts::MoveOrderComp>(frame, e);
            rts::air_mover_step_unit(&xf, &air, ord, spec, ctx->terrain, fixed_dt);
            // Push kinematic transform into Jolt immediately so sys_sensors queries current-tick positions
            lockstep::physics_set_transform(frame, e, xf, JPH::EActivation::DontActivate);
        });
}

void sys_sensors(
    void* user_ctx, lockstep::Frame* frame,
    std::span<const lockstep::CmdPacket>, double fixed_dt, bool)
{
    auto* ctx = static_cast<GameSimContext*>(user_ctx);
    if (!ctx) return;

    const auto t0 = Clock::now();
    rts::SensorStepConfig cfg{};
    cfg.team_layer_base    = kPhysicsLayerTeamBase;
    cfg.track_memory_ticks = static_cast<uint32_t>(std::max(1.0, std::round(5.0 / std::max(fixed_dt, 1e-3))));
    cfg.stagger_ticks      = std::max<uint32_t>(1u, ctx->sensor_stagger_ticks);
    cfg.eye_offset_m       = 2.0;

    rts::sensors_step_frame(frame, ctx->terrain, &ctx->los_index, cfg, &ctx->sensor_scratch, ctx->sensor_profile);
    ctx->last_sensor_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

void on_match_started(void* user_ctx, const lockstep::MatchStartMsg* msg) {
    auto* ctx = static_cast<GameSimContext*>(user_ctx);
    if (!ctx || !msg || !ctx->sim || !ctx->recorder || !ctx->recorder->active) return;

    if (msg->start_tick != 0) {
        // Late-join snapshot sessions lack ticks 1..start_tick, so disable from-tick-0 replay recording.
        ctx->recorder->active = false;
        return;
    }

    ctx->recorder->data.header.initial_seed = msg->initial_seed;
    ctx->recorder->data.header.player_count = msg->player_count;
    ctx->recorder->data.header.tick_rate_hz = ctx->sim->world.config.sim.tick_rate_hz;
    ctx->recorder->data.header.schema_hash  = ctx->sim->world.schema.schema_hash;
}

void on_tick_verified(void* user_ctx, const lockstep::Frame* verified_frame) {
    auto* ctx = static_cast<GameSimContext*>(user_ctx);
    if (!ctx || !verified_frame || !ctx->sim || !ctx->recorder || !ctx->recorder->active) return;

    const lockstep::Tick tick = verified_frame->tick;
    if (ctx->sim->world.config.mode == lockstep::SessionMode::Offline) {
        std::span<const lockstep::CmdPacket> cmds{};
        if (ctx->last_exec_tick == tick) {
            cmds = ctx->last_exec_cmds;
        }
        rts::replay_recorder_record_tick(ctx->recorder, tick, cmds);
    } else {
        // world.cpp invokes on_tick_verified before pruning confirmed_cmds[tick], so relay-confirmed
        // commands are still intact here and never duplicated across rollbacks.
        const auto& conf = ctx->sim->world.confirmed_cmds;
        const auto  it   = conf.find(tick);
        if (it != conf.end()) {
            rts::replay_recorder_record_tick(ctx->recorder, tick, it->second);
        } else {
            rts::replay_recorder_record_tick(ctx->recorder, tick, {});
        }
    }
}

void reset_match_session(
    MatchSession* match,
    MatchMode mode,
    const MatchLaunchInfo& launch,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    rts::ReplayRecorder* recorder)
{
    game_match_shutdown(match);
    match->mode              = mode;
    match->paused            = false;
    match->playback_speed    = 1.0f;
    match->step_accum        = 0.0;
    match->perf              = {};
    match->launch            = launch;
    match->ctx               = {};
    match->ctx.unit_mesh_ids = unit_mesh_ids;
    match->ctx.trimsheet_id  = trimsheet_id;
    match->ctx.terrain       = terrain;
    match->ctx.sim           = &match->sim;
    match->ctx.recorder      = recorder;
    rts::terrain_los_build(&match->ctx.los_index, terrain);
}

bool init_sim_world(
    MatchSession* match,
    lockstep::WorldConfig wcfg,
    std::string* err_out)
{
    wcfg.hooks.user_ctx         = &match->ctx;
    wcfg.hooks.on_match_started = on_match_started;
    wcfg.hooks.on_tick_verified = on_tick_verified;
    for (uint32_t t = 0; t < rts::kSensorMaxTeams; ++t) {
        wcfg.physics.layer_collision_masks[kPhysicsLayerTeamBase + t] = 0;
    }

    if (!rts::sim_init(&match->sim, wcfg, err_out)) {
        return false;
    }

    lockstep::world_register_component<rts::AirMoverComp>(&match->sim.world, "AirMoverComp");
    lockstep::world_register_component<rts::MoveOrderComp>(&match->sim.world, "MoveOrderComp");
    lockstep::world_register_component<UnitMetaComp>(&match->sim.world, "UnitMetaComp");
    lockstep::world_register_component<rts::SignatureComp>(&match->sim.world, "SignatureComp");
    lockstep::world_register_component<rts::SensorComp>(&match->sim.world, "SensorComp");
    lockstep::world_register_singleton<rts::TeamIntelState>(&match->sim.world, "TeamIntelState");

    lockstep::world_add_system(&match->sim.world, "air_movement", sys_air_movement, &match->ctx);
    lockstep::world_add_system(&match->sim.world, "sensors",      sys_sensors,      &match->ctx);

    const auto cat = unit_catalog();
    match->ctx.unit_def_count = static_cast<uint32_t>(cat.size());
    match->ctx.unit_body_presets.assign(
        static_cast<size_t>(rts::kSensorMaxTeams) * cat.size(),
        lockstep::kInvalidBodyPresetId);
    for (uint32_t t = 0; t < rts::kSensorMaxTeams; ++t) {
        const JPH::ObjectLayer layer = static_cast<JPH::ObjectLayer>(kPhysicsLayerTeamBase + t);
        for (const UnitDef& u : cat) {
            JPH::BodyCreationSettings bcs(
                new JPH::SphereShape(std::max(u.sphere_radius_m, 1.0f)),
                JPH::RVec3::sZero(),
                JPH::Quat::sIdentity(),
                JPH::EMotionType::Kinematic,
                layer);
            bcs.mIsSensor = true;
            std::string pname = "unit_body_t" + std::to_string(t) + "_" + u.key;
            if (u.id < cat.size()) {
                const size_t pidx = static_cast<size_t>(t) * cat.size() + u.id;
                match->ctx.unit_body_presets[pidx] =
                    lockstep::world_register_body_preset(&match->sim.world, pname.c_str(), bcs);
            }
        }
    }

    match->ctx.unit_proto = lockstep::world_begin_prototype(&match->sim.world, "air_unit");
    lockstep::world_prototype_set(&match->sim.world, match->ctx.unit_proto, lockstep::SimTransform{});
    lockstep::world_prototype_set(&match->sim.world, match->ctx.unit_proto, rts::ModelComp{});
    lockstep::world_prototype_set(&match->sim.world, match->ctx.unit_proto, rts::AirMoverComp{});
    lockstep::world_prototype_set(&match->sim.world, match->ctx.unit_proto, rts::MoveOrderComp{});
    lockstep::world_prototype_set(&match->sim.world, match->ctx.unit_proto, UnitMetaComp{});
    lockstep::world_prototype_set(&match->sim.world, match->ctx.unit_proto, rts::SignatureComp{});
    lockstep::world_prototype_set(&match->sim.world, match->ctx.unit_proto, rts::SensorComp{});

    if (!rts::sim_start(&match->sim)) {
        if (err_out) *err_out = "sim_start failed";
        rts::sim_shutdown(&match->sim);
        return false;
    }

    return true;
}

void begin_session_recorder(MatchSession* match, const std::string& map_name, uint8_t player_count) {
    rts::ReplayHeader hdr{};
    rts::replay_header_set_map(&hdr, map_name);
    hdr.initial_seed = match->sim.world.config.sim.initial_seed;
    hdr.tick_rate_hz = match->sim.world.config.sim.tick_rate_hz;
    hdr.player_count = player_count;
    hdr.total_ticks  = 0;
    hdr.schema_hash  = match->sim.world.schema.schema_hash;
    rts::replay_recorder_begin(&match->recorder, hdr);
}

void update_perf_stats(MatchSession* match, double tick_ms) {
    if (!match) return;
    if (tick_ms > 0.0) {
        match->perf.last_tick_ms = tick_ms;
        match->perf.avg_tick_ms  = (match->perf.avg_tick_ms <= 0.0)
            ? tick_ms
            : (match->perf.avg_tick_ms * 0.9 + tick_ms * 0.1);
    }
    match->perf.last_sensor_ms = match->ctx.last_sensor_ms;

    const lockstep::Frame* cur = lockstep::world_current_frame(&match->sim.world);
    if (!cur) return;
    match->perf.unit_count = cur->alive_count;
    if (const auto* intel = lockstep::frame_singleton_const<rts::TeamIntelState>(cur)) {
        match->perf.tracks_t0 = intel->teams[0].count;
        match->perf.tracks_t1 = intel->teams[1].count;
    }
}

void interp_quat(const lockstep::SimTransform* p, const lockstep::SimTransform& c, float t,
                 float* qx, float* qy, float* qz, float* qw) {
    if (!p) { *qx = c.qx; *qy = c.qy; *qz = c.qz; *qw = c.qw; return; }
    float bx = c.qx, by = c.qy, bz = c.qz, bw = c.qw;
    if (p->qx * bx + p->qy * by + p->qz * bz + p->qw * bw < 0.0f) {
        bx = -bx; by = -by; bz = -bz; bw = -bw;
    }
    float rx = p->qx + (bx - p->qx) * t;
    float ry = p->qy + (by - p->qy) * t;
    float rz = p->qz + (bz - p->qz) * t;
    float rw = p->qw + (bw - p->qw) * t;
    float len = std::sqrt(rx * rx + ry * ry + rz * rz + rw * rw);
    if (len > 1e-6f) { *qx = rx / len; *qy = ry / len; *qz = rz / len; *qw = rw / len; }
    else             { *qx = 0.0f; *qy = 0.0f; *qz = 0.0f; *qw = 1.0f; }
}

void build_track_lut(
    const rts::TeamIntelState* intel,
    uint8_t team,
    uint32_t max_entities,
    std::vector<const rts::TrackEntry*>* lut)
{
    lut->assign(max_entities, nullptr);
    if (!intel || team >= rts::kSensorMaxTeams) return;
    const rts::TeamTrackTable& tbl = intel->teams[team];
    const uint32_t n = std::min(tbl.count, rts::kSensorMaxTracksPerTeam);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t idx = lockstep::entity_index(lockstep::Entity{tbl.entries[i].target_raw});
        if (idx < max_entities) (*lut)[idx] = &tbl.entries[i];
    }
}

const rts::TrackEntry* lookup_track_lut(
    const std::vector<const rts::TrackEntry*>& lut,
    lockstep::Entity e)
{
    const uint32_t idx = lockstep::entity_index(e);
    if (idx >= lut.size()) return nullptr;
    const rts::TrackEntry* tr = lut[idx];
    return (tr && tr->target_raw == e.raw) ? tr : nullptr;
}

} // namespace

bool game_match_start(
    MatchSession* match,
    const MatchLaunchInfo& launch,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    std::string* err_out)
{
    reset_match_session(match, MatchMode::Play, launch, terrain, unit_mesh_ids, trimsheet_id, &match->recorder);

    const bool online = launch.players.size() > 1;
    if (online && launch.is_host) {
        lockstep::RelayConfig rcfg{};
        rcfg.sim.initial_seed       = launch.match_seed;
        rcfg.net.listen_port        = launch.match_port;
        rcfg.net.allow_without_auth = 2;
        rcfg.expected_players       = static_cast<uint8_t>(launch.players.size());
        rcfg.auto_start             = true;
        if (!lockstep::relay_init(&match->relay, rcfg, err_out)) {
            return false;
        }
        match->relay_active = true;
    }

    lockstep::WorldConfig wcfg{};
    wcfg.sim.initial_seed       = launch.match_seed;
    wcfg.mode                   = online ? lockstep::SessionMode::Online : lockstep::SessionMode::Offline;
    wcfg.net.server_address     = online ? match->launch.host_ip.c_str() : nullptr;
    wcfg.net.server_port        = online ? launch.match_port : 0;
    wcfg.net.allow_without_auth = 2;

    if (!init_sim_world(match, wcfg, err_out)) {
        game_match_shutdown(match);
        return false;
    }

    const uint8_t pcount = static_cast<uint8_t>(std::max<size_t>(1, launch.players.size()));
    begin_session_recorder(match, launch.map_name, pcount);

    match->active = true;
    return true;
}

bool game_match_start_spectator(
    MatchSession* match,
    const std::string& host_ip,
    uint16_t match_port,
    const std::string& map_name,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    std::string* err_out)
{
    MatchLaunchInfo launch{};
    launch.map_name   = map_name;
    launch.is_host    = false;
    launch.host_ip    = host_ip;
    launch.match_port = match_port;
    launch.local_slot = 0;

    reset_match_session(match, MatchMode::SpectatorLive, launch, terrain, unit_mesh_ids, trimsheet_id, &match->recorder);

    lockstep::WorldConfig wcfg{};
    wcfg.mode                   = lockstep::SessionMode::Spectator;
    wcfg.net.server_address     = match->launch.host_ip.c_str();
    wcfg.net.server_port        = match_port;
    wcfg.net.allow_without_auth = 2;

    if (!init_sim_world(match, wcfg, err_out)) {
        game_match_shutdown(match);
        return false;
    }

    begin_session_recorder(match, map_name, 0);

    match->active = true;
    return true;
}

bool game_match_start_replay(
    MatchSession* match,
    const rts::ReplayData& replay,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    std::string* err_out)
{
    MatchLaunchInfo launch{};
    launch.map_name   = replay.header.map_name;
    launch.match_seed = replay.header.initial_seed;
    launch.is_host    = true;
    launch.local_slot = 0;

    reset_match_session(match, MatchMode::Replay, launch, terrain, unit_mesh_ids, trimsheet_id, nullptr);

    rts::replay_player_init(&match->replay_player, replay);
    match->recorder.active = false;

    lockstep::WorldConfig wcfg{};
    wcfg.sim.initial_seed = replay.header.initial_seed;
    wcfg.sim.tick_rate_hz = (replay.header.tick_rate_hz > 0) ? replay.header.tick_rate_hz : 20u;
    wcfg.mode             = lockstep::SessionMode::Offline;

    if (!init_sim_world(match, wcfg, err_out)) {
        game_match_shutdown(match);
        return false;
    }

    if (replay.header.schema_hash != 0 &&
        replay.header.schema_hash != match->sim.world.schema.schema_hash) {
        if (err_out) *err_out = "Replay schema hash mismatch";
        game_match_shutdown(match);
        return false;
    }

    match->active = true;
    return true;
}

bool game_match_start_scenario(
    MatchSession* match,
    const ScenarioDef& scenario,
    double center_x,
    double center_z,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    std::string* err_out)
{
    const std::string map_name = scenario.map_name ? scenario.map_name : "";

    MatchLaunchInfo launch{};
    launch.map_name   = map_name;
    launch.match_seed = scenario.seed;
    launch.is_host    = true;
    launch.local_slot = 0;

    reset_match_session(match, MatchMode::Scenario, launch, terrain, unit_mesh_ids, trimsheet_id, &match->recorder);

    AiScript script{};
    scenario_build_script(scenario, center_x, center_z, &script);
    ai_runner_init(&match->ai_runner, script);

    lockstep::WorldConfig wcfg{};
    wcfg.sim.initial_seed = scenario.seed;
    wcfg.mode             = lockstep::SessionMode::Offline;

    if (!init_sim_world(match, wcfg, err_out)) {
        game_match_shutdown(match);
        return false;
    }

    begin_session_recorder(match, map_name, 2);

    match->active = true;
    return true;
}

bool game_match_save_replay(const MatchSession* match, const std::string& path) {
    if (!match) return false;
    if (match->mode == MatchMode::Replay) {
        if (match->replay_player.data.header.total_ticks == 0) return false;
        return rts::replay_save(match->replay_player.data, path);
    }
    if (match->recorder.data.header.total_ticks == 0) return false;
    return rts::replay_save(match->recorder.data, path);
}

bool game_match_seek_replay(MatchSession* match, lockstep::Tick target_tick) {
    if (!match || !match->active || match->mode != MatchMode::Replay) return false;

    const rts::ReplayHeader& hdr      = match->replay_player.data.header;
    const lockstep::Tick     clamped  = std::min(target_tick, hdr.total_ticks);
    const lockstep::Tick     cur_tick = match->sim.world.current_tick;
    const double             fixed_dt = lockstep::fixed_dt(match->sim.world.config.sim);

    lockstep::Tick start_tick = cur_tick + 1u;
    if (clamped < cur_tick) {
        const bool  was_paused  = match->paused;
        const float saved_speed = match->playback_speed;

        // Backward seek: restart from tick 0 while keeping cached terrain LOS index and replay data.
        rts::sim_shutdown(&match->sim);
        match->ctx.last_exec_tick = 0;
        match->ctx.last_exec_cmds.clear();
        match->ctx.last_sensor_ms = 0.0;

        lockstep::WorldConfig wcfg{};
        wcfg.sim.initial_seed = hdr.initial_seed;
        wcfg.sim.tick_rate_hz = (hdr.tick_rate_hz > 0) ? hdr.tick_rate_hz : 20u;
        wcfg.mode             = lockstep::SessionMode::Offline;

        if (!init_sim_world(match, wcfg, nullptr)) {
            match->active = false;
            return false;
        }

        rts::replay_player_reset(&match->replay_player);
        match->paused         = was_paused;
        match->playback_speed = saved_speed;
        match->perf           = {};
        start_tick            = 1u;
    }

    match->step_accum = 0.0;

    for (lockstep::Tick t = start_tick; t <= clamped; ++t) {
        auto cmds = rts::replay_player_cmds_for_tick(&match->replay_player, t);
        if (!lockstep::world_step_offline_cmds(&match->sim.world, cmds)) {
            return false;
        }
    }

    match->replay_player.finished = (clamped >= hdr.total_ticks);
    // When paused or at the end, set accumulator = fixed_dt (alpha = 1.0) so rendering shows exact tick `clamped`.
    match->sim.world.accumulator =
        (clamped > 0 && (match->paused || match->replay_player.finished)) ? fixed_dt : 0.0;
    update_perf_stats(match, 0.0);
    return true;
}

void game_match_step(MatchSession* match, double dt) {
    if (!match || !match->active) return;

    if (match->mode == MatchMode::Play || match->mode == MatchMode::SpectatorLive) {
        if (match->relay_active) lockstep::relay_poll(&match->relay);
        const lockstep::Tick before = match->sim.world.current_tick;
        const auto           t0     = Clock::now();
        rts::sim_step(&match->sim, dt);
        const double         ms     = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        const lockstep::Tick after  = match->sim.world.current_tick;
        if (after > before) {
            update_perf_stats(match, ms / static_cast<double>(after - before));
        }
        return;
    }

    if (match->mode == MatchMode::Replay && match->replay_player.finished) return;
    if (match->paused) return;

    const double   speed     = std::clamp(static_cast<double>(match->playback_speed), 0.05, 16.0);
    const double   fixed_dt  = lockstep::fixed_dt(match->sim.world.config.sim);
    const uint32_t max_steps = std::max<uint32_t>(8u, static_cast<uint32_t>(std::ceil(speed * 4.0)));

    if (dt > 0.0) {
        match->step_accum += std::min(dt, 0.25) * speed;
    }

    uint32_t steps = 0;
    while (match->step_accum >= fixed_dt && steps < max_steps) {
        const lockstep::Tick next_tick = match->sim.world.current_tick + 1u;

        std::span<const lockstep::CmdPacket> cmds{};
        if (match->mode == MatchMode::Replay) {
            if (next_tick > match->replay_player.data.header.total_ticks) {
                match->replay_player.finished = true;
                match->step_accum             = 0.0;
                break;
            }
            cmds = rts::replay_player_cmds_for_tick(&match->replay_player, next_tick);
        } else {
            const lockstep::Frame* cur = lockstep::world_current_frame(&match->sim.world);
            ai_runner_step_tick(&match->ai_runner, next_tick, cur, &match->ctx.ai_cmd_scratch);
            cmds = match->ctx.ai_cmd_scratch;
        }

        const auto   t0      = Clock::now();
        const bool   ok      = lockstep::world_step_offline_cmds(&match->sim.world, cmds);
        const double tick_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        if (!ok) {
            match->step_accum = std::min(match->step_accum, fixed_dt * 0.99);
            break;
        }
        update_perf_stats(match, tick_ms);

        match->step_accum -= fixed_dt;
        ++steps;

        if (match->mode == MatchMode::Replay &&
            next_tick >= match->replay_player.data.header.total_ticks) {
            match->replay_player.finished = true;
            match->step_accum             = 0.0;
            break;
        }
    }

    if (steps >= max_steps) {
        match->step_accum = std::min(match->step_accum, fixed_dt * 0.99);
    }

    if (match->mode == MatchMode::Replay && match->replay_player.finished) {
        match->sim.world.accumulator = (match->sim.world.current_tick > 0) ? fixed_dt : 0.0;
    } else {
        // Keep world accumulator synced so world_render_alpha interpolates smoothly across playback speeds.
        match->sim.world.accumulator = std::clamp(match->step_accum, 0.0, fixed_dt);
    }
}

void game_match_shutdown(MatchSession* match) {
    if (!match) return;
    rts::sim_shutdown(&match->sim);
    if (match->relay_active) {
        lockstep::relay_shutdown(&match->relay);
        match->relay_active = false;
    }
    match->recorder.active = false;
    match->active          = false;
    match->paused          = false;
    match->step_accum      = 0.0;
}

void game_sim_filter_visible_scene(
    const rts::SimSession* sim,
    uint8_t viewer_team,
    bool reveal_all,
    rts::ExtractedScene* scene)
{
    if (!scene || !sim || !sim->active || reveal_all) return;
    const lockstep::Frame* cur = lockstep::world_current_frame(&sim->world);
    if (!cur) return;
    const uint8_t  vteam    = static_cast<uint8_t>(viewer_team % rts::kSensorMaxTeams);
    const auto*    intel    = lockstep::frame_singleton_const<rts::TeamIntelState>(cur);
    const uint32_t cur_tick = static_cast<uint32_t>(cur->tick);

    thread_local std::vector<const rts::TrackEntry*> track_lut;
    build_track_lut(intel, vteam, cur->max_entities, &track_lut);

    auto it = std::remove_if(scene->models.begin(), scene->models.end(), [&](const rts::RenderModelInstance& inst) {
        const auto* meta = lockstep::frame_get_const<UnitMetaComp>(cur, inst.entity);
        if (!meta || (meta->owner_slot % rts::kSensorMaxTeams) == vteam) return false;
        const rts::TrackEntry* tr = lookup_track_lut(track_lut, inst.entity);
        if (!tr) return true;
        const uint32_t age  = (cur_tick >= tr->last_seen_tick) ? (cur_tick - tr->last_seen_tick) : 0u;
        const bool     live = (age <= kSensorStaggerTicks);
        return !(live && tr->quality == static_cast<uint8_t>(rts::TrackQuality::Identified));
    });
    scene->models.erase(it, scene->models.end());
}

void game_sim_list_air_units(
    const rts::SimSession* sim,
    const rts::HeightMapAsset* terrain,
    uint8_t viewer_team,
    bool reveal_all,
    std::vector<AirUnitView>* out)
{
    if (!out) return;
    out->clear();
    if (!sim || !sim->active) return;

    const lockstep::Frame* cur  = lockstep::world_current_frame(&sim->world);
    const lockstep::Frame* prev = lockstep::world_previous_frame(&sim->world);
    if (!cur) return;

    const uint8_t  vteam    = static_cast<uint8_t>(viewer_team % rts::kSensorMaxTeams);
    const auto*    intel    = lockstep::frame_singleton_const<rts::TeamIntelState>(cur);
    const uint32_t cur_tick = static_cast<uint32_t>(cur->tick);
    const double   alpha    = lockstep::world_render_alpha(&sim->world);
    const float    alphaf   = static_cast<float>(alpha);

    thread_local std::vector<const rts::TrackEntry*> track_lut;
    build_track_lut(intel, vteam, cur->max_entities, &track_lut);

    lockstep::frame_each_const<lockstep::SimTransform, rts::AirMoverComp, rts::MoveOrderComp, UnitMetaComp>(
        cur, [&](lockstep::Entity e, const lockstep::SimTransform& xf,
                 const rts::AirMoverComp& air, const rts::MoveOrderComp& ord, const UnitMetaComp& meta)
        {
            const bool owned = ((meta.owner_slot % rts::kSensorMaxTeams) == vteam);
            const rts::TrackEntry* tr = owned ? nullptr : lookup_track_lut(track_lut, e);

            if (!owned && !reveal_all && !tr) return;

            const lockstep::SimTransform* p = prev
                ? lockstep::frame_get_const<lockstep::SimTransform>(prev, e)
                : nullptr;

            AirUnitView v{};
            v.entity      = e;
            v.unit_def_id = meta.unit_def_id;
            v.owner_slot  = meta.owner_slot;

            const uint32_t age = (tr && cur_tick >= tr->last_seen_tick) ? (cur_tick - tr->last_seen_tick) : 0u;
            const bool     live_track    = (tr && age <= kSensorStaggerTicks);
            const bool     use_ghost_pos = (!owned && !reveal_all && tr && !live_track);
            if (use_ghost_pos) {
                v.x        = tr->last_x;
                v.y        = tr->last_y;
                v.z        = tr->last_z;
                v.qw       = 1.0f;
                v.ground_y = terrain ? rts::heightmap_sample_m(terrain, v.x, v.z) : 0.0;
            } else {
                v.x        = p ? (p->x + (xf.x - p->x) * alpha) : xf.x;
                v.y        = p ? (p->y + (xf.y - p->y) * alpha) : xf.y;
                v.z        = p ? (p->z + (xf.z - p->z) * alpha) : xf.z;
                interp_quat(p, xf, alphaf, &v.qx, &v.qy, &v.qz, &v.qw);
                v.ground_y = air.ground_y;
            }

            v.yaw           = air.yaw;
            v.vx            = air.vx;
            v.vy            = air.vy;
            v.vz            = air.vz;
            v.alt_blend     = air.alt_blend;
            v.altitude_mode = (air.altitude_mode != 0) ? rts::AltitudeMode::High : rts::AltitudeMode::Low;
            v.has_target    = ord.has_target != 0;
            v.target_x      = ord.target_x;
            v.target_z      = ord.target_z;

            if (const auto* sen = lockstep::frame_get_const<rts::SensorComp>(cur, e)) {
                v.sensors         = *sen;
                v.active_radar_on = (sen->active_radar_on != 0);
            }

            if (owned) {
                v.track_quality = rts::TrackQuality::Identified;
                v.spotted       = true;
            } else if (tr) {
                v.track_quality   = static_cast<rts::TrackQuality>(tr->quality);
                v.track_source    = static_cast<rts::SensorKind>(tr->source_kind);
                v.track_age_ticks = live_track ? 0u : age;
                v.spotted         = live_track;
            } else {
                v.track_quality = rts::TrackQuality::None;
                v.spotted       = false;
            }

            out->push_back(v);
        });
}

void build_track_lut(
    const rts::TeamIntelState* intel,
    uint8_t team,
    uint32_t max_entities,
    std::vector<const rts::TrackEntry*>* lut)
{
    lut->assign(max_entities, nullptr);
    if (!intel || team >= rts::kSensorMaxTeams) return;
    const rts::TeamTrackTable& tbl = intel->teams[team];
    const uint32_t n = std::min(tbl.count, rts::kSensorMaxTracksPerTeam);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t idx = lockstep::entity_index(lockstep::Entity{tbl.entries[i].target_raw});
        if (idx < max_entities) (*lut)[idx] = &tbl.entries[i];
    }
}

const rts::TrackEntry* lookup_track_lut(
    const std::vector<const rts::TrackEntry*>& lut,
    lockstep::Entity e)
{
    const uint32_t idx = lockstep::entity_index(e);
    if (idx >= lut.size()) return nullptr;
    const rts::TrackEntry* tr = lut[idx];
    return (tr && tr->target_raw == e.raw) ? tr : nullptr;
}

} // namespace game
