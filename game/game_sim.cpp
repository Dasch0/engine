#include "game_sim.h"

#include <cmath>

namespace game {

namespace {

void on_init_frame(void* user_ctx, lockstep::Frame* frame) {
    auto* ctx = static_cast<GameSimContext*>(user_ctx);
    if (!ctx || ctx->unit_proto == lockstep::kInvalidPrototypeId) return;

    struct SpawnDef {
        double            dx;
        double            dz;
        rts::AltitudeMode mode;
    };
    const SpawnDef spawns[] = {
        {  0.0,   0.0, rts::AltitudeMode::High },
        {-38.0, -26.0, rts::AltitudeMode::High },
        { 38.0, -26.0, rts::AltitudeMode::Low  },
    };

    for (const auto& s : spawns) {
        lockstep::Entity e = lockstep::frame_spawn(frame, ctx->unit_proto);
        if (e == lockstep::kInvalidEntity) continue;

        double wx  = ctx->spawn_x + s.dx;
        double wz  = ctx->spawn_z + s.dz;
        double gnd = ctx->terrain ? rts::heightmap_sample_m(ctx->terrain, wx, wz) : 0.0;
        double agl = (s.mode == rts::AltitudeMode::High) ? ctx->air_spec.high_agl_m : ctx->air_spec.low_agl_m;

        lockstep::SimTransform xf{};
        xf.x  = wx;
        xf.y  = gnd + agl;
        xf.z  = wz;
        xf.qw = 1.0f;
        lockstep::frame_set<lockstep::SimTransform>(frame, e, xf);

        rts::AirMoverComp air{};
        air.altitude_mode = static_cast<uint8_t>(s.mode);
        air.alt_blend     = (s.mode == rts::AltitudeMode::High) ? 1.0 : 0.0;
        lockstep::frame_set<rts::AirMoverComp>(frame, e, air);
    }
}

void sys_air_movement(
    void* user_ctx, lockstep::Frame* frame,
    std::span<const lockstep::CmdPacket> tick_cmds, double fixed_dt, bool)
{
    auto* ctx = static_cast<GameSimContext*>(user_ctx);
    if (!ctx) return;

    for (const auto& pkt : tick_cmds) {
        if (pkt.cmd_type == kCmdAirMove) {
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
        }
    }

    rts::air_mover_step_frame(frame, ctx->air_spec, ctx->terrain, fixed_dt);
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

bool game_sim_setup(rts::SimSession* sim, GameSimContext* ctx, std::string* err_out) {
    lockstep::WorldConfig cfg{};
    cfg.mode                = lockstep::SessionMode::Offline;
    cfg.hooks.user_ctx      = ctx;
    cfg.hooks.on_init_frame = on_init_frame;

    if (!rts::sim_init(sim, cfg, err_out)) return false;

    lockstep::world_register_component<rts::AirMoverComp>(&sim->world, "AirMoverComp");
    lockstep::world_register_component<rts::MoveOrderComp>(&sim->world, "MoveOrderComp");
    lockstep::world_add_system(&sim->world, "air_movement", sys_air_movement, ctx);

    ctx->unit_proto = lockstep::world_begin_prototype(&sim->world, "air_unit");
    lockstep::world_prototype_set(&sim->world, ctx->unit_proto, lockstep::SimTransform{});
    lockstep::world_prototype_set(&sim->world, ctx->unit_proto, rts::ModelComp{
        ctx->starter_mesh_id, ctx->starter_trimsheet_id, 1.0f, 1.0f, 1.0f, 0
    });
    lockstep::world_prototype_set(&sim->world, ctx->unit_proto, rts::AirMoverComp{});
    lockstep::world_prototype_set(&sim->world, ctx->unit_proto, rts::MoveOrderComp{});

    return rts::sim_start(sim);
}

void game_sim_list_air_units(
    const rts::SimSession* sim,
    const rts::HeightMapAsset* terrain,
    std::vector<AirUnitView>* out)
{
    if (!out) return;
    out->clear();
    if (!sim || !sim->active) return;

    const lockstep::Frame* cur  = lockstep::world_current_frame(&sim->world);
    const lockstep::Frame* prev = lockstep::world_previous_frame(&sim->world);
    if (!cur) return;

    const double alpha  = lockstep::world_render_alpha(&sim->world);
    const float  alphaf = static_cast<float>(alpha);

    lockstep::frame_each_const<lockstep::SimTransform, rts::AirMoverComp, rts::MoveOrderComp>(
        cur, [&](lockstep::Entity e, const lockstep::SimTransform& xf,
                 const rts::AirMoverComp& air, const rts::MoveOrderComp& ord)
        {
            const lockstep::SimTransform* p = prev
                ? lockstep::frame_get_const<lockstep::SimTransform>(prev, e)
                : nullptr;

            AirUnitView v{};
            v.entity = e;
            v.x = p ? (p->x + (xf.x - p->x) * alpha) : xf.x;
            v.y = p ? (p->y + (xf.y - p->y) * alpha) : xf.y;
            v.z = p ? (p->z + (xf.z - p->z) * alpha) : xf.z;
            interp_quat(p, xf, alphaf, &v.qx, &v.qy, &v.qz, &v.qw);
            v.ground_y      = terrain ? rts::heightmap_sample_m(terrain, v.x, v.z) : 0.0;
            v.vx            = air.vx;
            v.vy            = air.vy;
            v.vz            = air.vz;
            v.alt_blend     = air.alt_blend;
            v.altitude_mode = (air.altitude_mode != 0) ? rts::AltitudeMode::High : rts::AltitudeMode::Low;
            v.has_target    = ord.has_target != 0;
            v.target_x      = ord.target_x;
            v.target_z      = ord.target_z;
            out->push_back(v);
        });
}

} // namespace game
