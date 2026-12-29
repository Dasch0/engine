#include "core/sim.h"
#include "core/gpu.h"

#include <cmath>

namespace rts {

namespace {

Diligent::float4 quat_nlerp(Diligent::float4 a, Diligent::float4 b, float t) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0.0f) { b = {-b.x, -b.y, -b.z, -b.w}; }
    Diligent::float4 q{
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        a.w + (b.w - a.w) * t
    };
    float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return (l > 1e-6f) ? Diligent::float4{q.x / l, q.y / l, q.z / l, q.w / l} : Diligent::float4{0, 0, 0, 1};
}

Diligent::float3 quat_rotate(Diligent::float4 q, Diligent::float3 v) {
    Diligent::float3 u{q.x, q.y, q.z};
    float s = q.w;
    return 2.0f * Diligent::dot(u, v) * u
         + (s * s - Diligent::dot(u, u)) * v
         + 2.0f * s * Diligent::cross(u, v);
}

void interp_transform(
    const lockstep::Frame* prev,
    lockstep::Entity e,
    const lockstep::SimTransform& cur,
    double alpha,
    double* out_x, double* out_y, double* out_z,
    Diligent::float4* out_q)
{
    const lockstep::SimTransform* p = prev ? lockstep::frame_get_const<lockstep::SimTransform>(prev, e) : nullptr;
    if (!p) {
        *out_x = cur.x;
        *out_y = cur.y;
        *out_z = cur.z;
        *out_q = {cur.qx, cur.qy, cur.qz, cur.qw};
        return;
    }
    *out_x = p->x + (cur.x - p->x) * alpha;
    *out_y = p->y + (cur.y - p->y) * alpha;
    *out_z = p->z + (cur.z - p->z) * alpha;
    *out_q = quat_nlerp({p->qx, p->qy, p->qz, p->qw}, {cur.qx, cur.qy, cur.qz, cur.qw}, static_cast<float>(alpha));
}

} // namespace

bool sim_init(SimSession* sim, lockstep::WorldConfig cfg, std::string* err_out) {
    if (!sim) return false;
    if (!lockstep::world_init(&sim->world, cfg, err_out)) return false;

    lockstep::world_register_component<ModelComp>(&sim->world, "ModelComp");
    lockstep::world_register_component<VolumeComp>(&sim->world, "VolumeComp");
    sim->active = true;
    return true;
}

bool sim_start(SimSession* sim) {
    if (!sim || !sim->active) return false;
    return lockstep::world_start(&sim->world);
}

void sim_step(SimSession* sim, double real_dt) {
    if (!sim || !sim->active) return;
    lockstep::world_step(&sim->world, real_dt);
}

bool sim_submit_cmd(SimSession* sim, lockstep::CmdPacket cmd) {
    if (!sim || !sim->active) return false;
    return lockstep::world_submit_cmd(&sim->world, cmd);
}

void sim_shutdown(SimSession* sim) {
    if (!sim || !sim->active) return;
    lockstep::world_shutdown(&sim->world);
    sim->active = false;
}

void sim_extract_scene(
    const SimSession* sim,
    double cam_x, double cam_y, double cam_z,
    ExtractedScene* out)
{
    if (!out) return;
    out->models.clear();
    out->volumes.clear();
    if (!sim || !sim->active) return;

    const lockstep::Frame* cur  = lockstep::world_current_frame(&sim->world);
    const lockstep::Frame* prev = lockstep::world_previous_frame(&sim->world);
    if (!cur) return;

    const double alpha = lockstep::world_render_alpha(&sim->world);

    lockstep::frame_each_const<lockstep::SimTransform, ModelComp>(
        cur, [&](lockstep::Entity e, const lockstep::SimTransform& xf, const ModelComp& mc) {
            double wx, wy, wz;
            Diligent::float4 q;
            interp_transform(prev, e, xf, alpha, &wx, &wy, &wz, &q);

            Diligent::float3 pos_rel{
                static_cast<float>(wx - cam_x),
                static_cast<float>(wy - cam_y),
                static_cast<float>(wz - cam_z)
            };
            RenderModelInstance inst{};
            inst.entity       = e;
            inst.mesh_id      = mc.mesh_id;
            inst.trimsheet_id = mc.trimsheet_id;
            inst.pos_rel      = pos_rel;
            inst.model_rel    = mat_trs(pos_rel, q, {mc.scale_x, mc.scale_y, mc.scale_z});
            out->models.push_back(inst);
        });

    lockstep::frame_each_const<lockstep::SimTransform, VolumeComp>(
        cur, [&](lockstep::Entity e, const lockstep::SimTransform& xf, const VolumeComp& vc) {
            double wx, wy, wz;
            Diligent::float4 q;
            interp_transform(prev, e, xf, alpha, &wx, &wy, &wz, &q);

            Diligent::float3 base_rel{
                static_cast<float>(wx - cam_x),
                static_cast<float>(wy - cam_y),
                static_cast<float>(wz - cam_z)
            };
            Diligent::float3 off_w = quat_rotate(q, {vc.local_offset[0], vc.local_offset[1], vc.local_offset[2]});
            Diligent::float3 dir_w = Diligent::normalize(quat_rotate(q, {vc.local_dir[0], vc.local_dir[1], vc.local_dir[2]}));

            RenderVolumeCone cone{};
            cone.origin_rel      = base_rel + off_w;
            cone.dir             = dir_w;
            cone.length          = vc.length;
            cone.radius_end      = vc.radius_end;
            cone.color_intensity = {vc.color[0], vc.color[1], vc.color[2], vc.color[3]};
            cone.fresnel_pow     = vc.fresnel_pow;
            cone.axial_pow       = vc.axial_pow;
            cone.shadow_density  = vc.shadow_density;
            out->volumes.push_back(cone);
        });
}

} // namespace rts
