#include "game_sim.h"

#include <cmath>

namespace game {

namespace {

void on_init_frame(void* user_ctx, lockstep::Frame* frame) {
    auto* ctx = static_cast<GameSimContext*>(user_ctx);
    if (!ctx || ctx->unit_proto == lockstep::kInvalidPrototypeId) return;

    lockstep::Entity e = lockstep::frame_spawn(frame, ctx->unit_proto);
    if (e == lockstep::kInvalidEntity) return;

    double y = ctx->terrain ? rts::heightmap_sample_m(ctx->terrain, 0.0, 0.0) : 0.0;
    lockstep::SimTransform xf{};
    xf.x  = 0.0;
    xf.y  = y + 12.0;
    xf.z  = 0.0;
    xf.qw = 1.0f;
    lockstep::frame_set<lockstep::SimTransform>(frame, e, xf);
}

void sys_unit_move(
    void* user_ctx, lockstep::Frame* frame,
    std::span<const lockstep::CmdPacket>, double fixed_dt, bool)
{
    auto* ctx = static_cast<GameSimContext*>(user_ctx);
    lockstep::frame_each<lockstep::SimTransform, UnitOrderComp>(
        frame, [&](lockstep::Entity, lockstep::SimTransform& xf, UnitOrderComp& ord) {
            if (!ord.has_target) return;
            double dx   = ord.target_x - xf.x;
            double dz   = ord.target_z - xf.z;
            double dist = std::sqrt(dx * dx + dz * dz);
            double step = ord.speed_mps * fixed_dt;
            if (dist <= step || dist < 1e-6) {
                xf.x = ord.target_x;
                xf.z = ord.target_z;
                ord.has_target = 0;
            } else {
                xf.x += (dx / dist) * step;
                xf.z += (dz / dist) * step;
            }
            if (ctx && ctx->terrain) {
                xf.y = rts::heightmap_sample_m(ctx->terrain, xf.x, xf.z) + 12.0;
            }
        });
}

} // namespace

bool game_sim_setup(rts::SimSession* sim, GameSimContext* ctx, std::string* err_out) {
    lockstep::WorldConfig cfg{};
    cfg.mode                = lockstep::SessionMode::Offline;
    cfg.hooks.user_ctx      = ctx;
    cfg.hooks.on_init_frame = on_init_frame;

    if (!rts::sim_init(sim, cfg, err_out)) return false;

    lockstep::world_register_component<UnitOrderComp>(&sim->world, "UnitOrderComp");
    lockstep::world_add_system(&sim->world, "unit_move", sys_unit_move, ctx);

    ctx->unit_proto = lockstep::world_begin_prototype(&sim->world, "starter_unit");
    lockstep::world_prototype_set(&sim->world, ctx->unit_proto, lockstep::SimTransform{});
    lockstep::world_prototype_set(&sim->world, ctx->unit_proto, rts::ModelComp{
        ctx->starter_mesh_id, ctx->starter_trimsheet_id, 1.0f, 1.0f, 1.0f, 0
    });
    lockstep::world_prototype_set(&sim->world, ctx->unit_proto, rts::VolumeComp{
        {0.0f, 0.0f, -24.0f}, {0.0f, 0.0f, -1.0f}, 40.0f, 9.0f,
        {0.32f, 0.78f, 1.0f, 2.2f}, 2.2f, 2.5f, 0.45f
    });
    lockstep::world_prototype_set(&sim->world, ctx->unit_proto, UnitOrderComp{});

    return rts::sim_start(sim);
}

} // namespace game
