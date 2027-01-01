#include "game_sim.h"

#include <Jolt/Physics/Collision/Shape/SphereShape.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace game {

namespace {

void sys_air_movement(
    void* user_ctx, lockstep::Frame* frame,
    std::span<const lockstep::CmdPacket> tick_cmds, double fixed_dt, bool)
{
    auto* ctx = static_cast<GameSimContext*>(user_ctx);
    if (!ctx) return;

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

    rts::SensorStepConfig cfg{};
    cfg.team_layer_base    = kPhysicsLayerTeamBase;
    cfg.track_memory_ticks = static_cast<uint32_t>(std::max(1.0, std::round(5.0 / std::max(fixed_dt, 1e-3))));
    cfg.stagger_ticks      = std::max<uint32_t>(1u, ctx->sensor_stagger_ticks);
    cfg.eye_offset_m       = 2.0;

    rts::sensors_step_frame(frame, ctx->terrain, &ctx->los_index, cfg, &ctx->sensor_scratch, ctx->sensor_profile);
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

} // namespace

bool game_match_start(
    MatchSession* match,
    const MatchLaunchInfo& launch,
    const rts::HeightMapAsset* terrain,
    const std::vector<uint32_t>& unit_mesh_ids,
    uint32_t trimsheet_id,
    std::string* err_out)
{
    game_match_shutdown(match);

    match->launch            = launch;
    match->ctx               = {};
    match->ctx.unit_mesh_ids = unit_mesh_ids;
    match->ctx.trimsheet_id  = trimsheet_id;
    match->ctx.terrain       = terrain;
    rts::terrain_los_build(&match->ctx.los_index, terrain);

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
    wcfg.hooks.user_ctx         = &match->ctx;
    for (uint32_t t = 0; t < rts::kSensorMaxTeams; ++t) {
        wcfg.physics.layer_collision_masks[kPhysicsLayerTeamBase + t] = 0;
    }

    if (!rts::sim_init(&match->sim, wcfg, err_out)) {
        game_match_shutdown(match);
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
        game_match_shutdown(match);
        return false;
    }

    match->active = true;
    return true;
}

void game_match_step(MatchSession* match, double dt) {
    if (!match || !match->active) return;
    if (match->relay_active) lockstep::relay_poll(&match->relay);
    rts::sim_step(&match->sim, dt);
}

void game_match_shutdown(MatchSession* match) {
    if (!match) return;
    rts::sim_shutdown(&match->sim);
    if (match->relay_active) {
        lockstep::relay_shutdown(&match->relay);
        match->relay_active = false;
    }
    match->active = false;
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

    auto it = std::remove_if(scene->models.begin(), scene->models.end(), [&](const rts::RenderModelInstance& inst) {
        const auto* meta = lockstep::frame_get_const<UnitMetaComp>(cur, inst.entity);
        if (!meta || (meta->owner_slot % rts::kSensorMaxTeams) == vteam) return false;
        const rts::TrackEntry* tr = rts::team_intel_find(intel, vteam, inst.entity);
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

    lockstep::frame_each_const<lockstep::SimTransform, rts::AirMoverComp, rts::MoveOrderComp, UnitMetaComp>(
        cur, [&](lockstep::Entity e, const lockstep::SimTransform& xf,
                 const rts::AirMoverComp& air, const rts::MoveOrderComp& ord, const UnitMetaComp& meta)
        {
            const bool owned = ((meta.owner_slot % rts::kSensorMaxTeams) == vteam);
            const rts::TrackEntry* tr = owned ? nullptr : rts::team_intel_find(intel, vteam, e);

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
                v.x  = tr->last_x;
                v.y  = tr->last_y;
                v.z  = tr->last_z;
                v.qw = 1.0f;
            } else {
                v.x = p ? (p->x + (xf.x - p->x) * alpha) : xf.x;
                v.y = p ? (p->y + (xf.y - p->y) * alpha) : xf.y;
                v.z = p ? (p->z + (xf.z - p->z) * alpha) : xf.z;
                interp_quat(p, xf, alphaf, &v.qx, &v.qy, &v.qz, &v.qw);
            }

            v.ground_y      = terrain ? rts::heightmap_sample_m(terrain, v.x, v.z) : 0.0;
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

} // namespace game
