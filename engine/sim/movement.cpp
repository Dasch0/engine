#include "sim/movement.h"

#include <algorithm>
#include <cmath>

namespace rts {

namespace {

constexpr double kPi  = 3.14159265358979323846;
constexpr double kTau = 6.28318530717958647692;

double wrap_angle(double a) {
    while (a >  kPi) a -= kTau;
    while (a < -kPi) a += kTau;
    return a;
}

double lerp_d(double a, double b, double t) {
    return a + (b - a) * t;
}

double sample_ground(const HeightMapAsset* terrain, double wx, double wz) {
    return terrain ? heightmap_sample_m(terrain, wx, wz) : 0.0;
}

// Forward terrain envelope so low-altitude flight climbs proactively before ridges
double sample_terrain_envelope(const HeightMapAsset* terrain, double x, double z, double vx, double vz, double high_blend) {
    double g0 = sample_ground(terrain, x, z);
    if (!terrain) return g0;

    double speed = std::sqrt(vx * vx + vz * vz);
    if (speed < 1.0) return g0;

    double look_scale = lerp_d(1.0, 1.35, high_blend);
    const double kLookTimes[3] = {0.45, 1.15, 2.20};
    double g_max = g0;
    for (double t : kLookTimes) {
        double ts = t * look_scale;
        double g  = sample_ground(terrain, x + vx * ts, z + vz * ts);
        g_max = std::max(g_max, g);
    }
    return g_max;
}

// Compose Y (yaw) -> X (pitch, nose down = +pitch around +X) -> Z (roll, bank right = -roll around +Z)
void euler_to_quat(double yaw, double pitch, double roll, float* qx, float* qy, float* qz, float* qw) {
    double cy = std::cos(yaw * 0.5),   sy = std::sin(yaw * 0.5);
    double cp = std::cos(pitch * 0.5), sp = std::sin(pitch * 0.5);
    double cr = std::cos(-roll * 0.5), sr = std::sin(-roll * 0.5);

    double w = cy * cp * cr + sy * sp * sr;
    double x = cy * sp * cr + sy * cp * sr;
    double y = sy * cp * cr - cy * sp * sr;
    double z = cy * cp * sr - sy * sp * cr;
    double l = std::sqrt(x * x + y * y + z * z + w * w);
    if (l > 1e-9) {
        x /= l; y /= l; z /= l; w /= l;
    } else {
        x = 0.0; y = 0.0; z = 0.0; w = 1.0;
    }
    *qx = static_cast<float>(x);
    *qy = static_cast<float>(y);
    *qz = static_cast<float>(z);
    *qw = static_cast<float>(w);
}

} // namespace

AirMoverSpec air_mover_default_helicopter() {
    return AirMoverSpec{};
}

void air_mover_step_unit(
    lockstep::SimTransform* xf,
    AirMoverComp* air,
    MoveOrderComp* order,
    const AirMoverSpec& spec,
    const HeightMapAsset* terrain,
    double dt)
{
    if (!xf || !air || dt <= 0.0) return;

    const bool   want_high  = (air->altitude_mode == static_cast<uint8_t>(AltitudeMode::High));
    const double ground_now = sample_ground(terrain, xf->x, xf->z);
    const double cur_agl    = std::max(0.0, xf->y - ground_now);

    // Physical altitude regime factor [0=Low .. 1=High] drives speed/agility envelopes smoothly during transitions
    double agl_span   = std::max(spec.high_agl_m - spec.low_agl_m, 1.0);
    // Unlock High envelope as unit climbs; in Low mode never surge speed back up when crossing a drop-off
    double phys_blend   = std::clamp((cur_agl - spec.low_agl_m) / agl_span, 0.0, 1.0);
    double target_blend = want_high ? phys_blend : std::min(air->alt_blend, phys_blend);
    air->alt_blend     += (target_blend - air->alt_blend) * (1.0 - std::exp(-dt * 4.0));

    const double max_speed   = lerp_d(spec.low_max_speed_mps, spec.high_max_speed_mps, air->alt_blend);
    const double max_accel   = lerp_d(spec.low_accel_mps2,    spec.high_accel_mps2,    air->alt_blend);
    const double max_decel   = lerp_d(spec.low_decel_mps2,    spec.high_decel_mps2,    air->alt_blend);
    const double max_yaw_rps = lerp_d(spec.low_yaw_rate_rps,  spec.high_yaw_rate_rps,  air->alt_blend);

    const double fwd_x    = std::sin(air->yaw);
    const double fwd_z    = std::cos(air->yaw);
    const double rgt_x    =  fwd_z;
    const double rgt_z    = -fwd_x;
    const double speed_xz = std::sqrt(air->vx * air->vx + air->vz * air->vz);

    double desired_fwd_speed = 0.0;
    double desired_lat_speed = 0.0;
    double throttle_demand   = 0.0;
    double yaw_err           = 0.0;
    bool   have_heading_tgt  = false;

    if (order && order->has_target) {
        double dx   = order->target_x - xf->x;
        double dz   = order->target_z - xf->z;
        double dist = std::sqrt(dx * dx + dz * dz);

        if (dist <= spec.arrive_radius_m && speed_xz < 4.0) {
            order->has_target = 0;
        } else {
            double dir_x = (dist > 1e-6) ? (dx / dist) : fwd_x;
            double dir_z = (dist > 1e-6) ? (dz / dist) : fwd_z;

            if (dist > spec.arrive_radius_m * 0.75) {
                double desired_yaw = std::atan2(dir_x, dir_z);
                yaw_err            = wrap_angle(desired_yaw - air->yaw);
                have_heading_tgt   = true;
            }

            // Stopping-distance approach curve so high-speed cruise flares smoothly into a hover
            double brake_speed = std::sqrt(std::max(0.0, 2.0 * max_decel * 0.72 * std::max(0.0, dist - spec.arrive_radius_m * 0.4)));
            double target_spd  = std::min(max_speed, brake_speed);

            // Reduce forward speed when making sharp turns so banked arcs feel weighted
            double align = std::cos(std::min(std::fabs(yaw_err), kPi));
            double turn_throttle = 0.28 + 0.72 * std::max(0.0, align);
            desired_fwd_speed = target_spd * turn_throttle;

            // Near waypoint at low speed, allow gentle lateral slide to settle directly on target
            if (dist < spec.arrive_radius_m * 4.0 && speed_xz < spec.low_max_speed_mps) {
                double lat_err = dx * rgt_x + dz * rgt_z;
                desired_lat_speed = std::clamp(lat_err * 0.9, -spec.low_max_speed_mps * 0.45, spec.low_max_speed_mps * 0.45);
            }
            throttle_demand = std::clamp(target_spd / std::max(max_speed, 1.0), 0.0, 1.0);
        }
    }

    // --- Turn hysteresis & angular momentum ---
    if (!have_heading_tgt) {
        air->turn_state = 0;
    } else {
        double abs_err = std::fabs(yaw_err);
        if (air->turn_state == 0) {
            if (abs_err > spec.turn_enter_rad) {
                air->turn_state = (yaw_err > 0.0) ? 1 : -1;
            }
        } else {
            // Require crossing past zero by enter_rad to flip direction, or settling inside exit_rad to stop
            if ((air->turn_state > 0 && yaw_err < -spec.turn_enter_rad) ||
                (air->turn_state < 0 && yaw_err >  spec.turn_enter_rad)) {
                air->turn_state = (yaw_err > 0.0) ? 1 : -1;
            } else if (abs_err < spec.turn_exit_rad && std::fabs(air->yaw_rate) < 0.25) {
                air->turn_state = 0;
            }
        }
    }

    double target_yaw_rate = 0.0;
    if (air->turn_state != 0) {
        // Stopping angle for angular inertia so yaw settles cleanly without overshoot
        double sign    = (yaw_err >= 0.0) ? 1.0 : -1.0;
        double stop_w  = std::sqrt(std::max(0.0, 2.0 * spec.yaw_accel_rps2 * 0.85 * std::fabs(yaw_err)));
        target_yaw_rate = sign * std::min(max_yaw_rps, stop_w);
    }

    double max_dw = spec.yaw_accel_rps2 * dt;
    double dw     = std::clamp(target_yaw_rate - air->yaw_rate, -max_dw, max_dw);
    air->yaw_rate += dw;
    air->yaw       = wrap_angle(air->yaw + air->yaw_rate * dt);

    // Recompute basis after yaw step
    const double n_fwd_x = std::sin(air->yaw);
    const double n_fwd_z = std::cos(air->yaw);
    const double n_rgt_x =  n_fwd_z;
    const double n_rgt_z = -n_fwd_x;

    // --- Non-linear acceleration curve (collective spool + translational lift bell + drag) ---
    double spool_alpha = 1.0 - std::exp(-dt / std::max(spec.spool_tau_s, 0.05));
    air->thrust_spool += (throttle_demand - air->thrust_spool) * spool_alpha;

    double speed_ratio = std::clamp(speed_xz / std::max(max_speed, 1.0), 0.0, 1.2);
    // Spool gives gentle start-up torque; translational lift peaks mid-speed and tapers smoothly near Vmax
    double lift_curve  = (0.42 + 0.58 * std::sin(std::min(speed_ratio, 1.0) * kPi)) * std::max(0.18, 1.0 - 0.55 * speed_ratio * speed_ratio);
    double eff_accel   = max_accel * (0.28 + 0.72 * air->thrust_spool) * lift_curve;

    double cur_fwd = air->vx * n_fwd_x + air->vz * n_fwd_z;
    double cur_lat = air->vx * n_rgt_x + air->vz * n_rgt_z;

    double fwd_diff  = desired_fwd_speed - cur_fwd;
    double fwd_limit = (fwd_diff >= 0.0) ? eff_accel : max_decel;
    double fwd_accel = std::clamp(fwd_diff / std::max(dt, 1e-4), -fwd_limit, fwd_limit);

    // Lateral velocity decays via aerodynamic drag -> natural banked drift on fast turns
    double lat_drag_accel = (desired_lat_speed - cur_lat) * spec.lateral_drag;
    double lat_limit      = max_accel * 0.65;
    double lat_accel      = std::clamp(lat_drag_accel, -lat_limit, lat_limit);

    double ax = n_fwd_x * fwd_accel + n_rgt_x * lat_accel;
    double az = n_fwd_z * fwd_accel + n_rgt_z * lat_accel;

    air->vx += ax * dt;
    air->vz += az * dt;

    // Gentle speed ceiling clamp when descending from High into Low regime
    double new_spd = std::sqrt(air->vx * air->vx + air->vz * air->vz);
    if (new_spd > max_speed && new_spd > 1e-6) {
        double bleed = std::min(new_spd - max_speed, max_decel * 1.15 * dt);
        double scale = (new_spd - bleed) / new_spd;
        air->vx *= scale;
        air->vz *= scale;
    }

    xf->x += air->vx * dt;
    xf->z += air->vz * dt;

    // --- Vertical collective dynamics with terrain-following lookahead ---
    double env_ground  = sample_terrain_envelope(terrain, xf->x, xf->z, air->vx, air->vz, air->alt_blend);
    double goal_agl    = want_high ? spec.high_agl_m : spec.low_agl_m;
    double target_y    = env_ground + goal_agl;
    double dy          = target_y - xf->y;

    double vert_sign   = (dy >= 0.0) ? 1.0 : -1.0;
    double max_vy      = (dy >= 0.0) ? spec.max_climb_mps : spec.max_descent_mps;
    double stop_vy     = std::sqrt(std::max(0.0, 2.0 * spec.max_vert_accel * 0.75 * std::fabs(dy)));
    double desired_vy  = vert_sign * std::min(max_vy, stop_vy);

    double max_dvy = spec.max_vert_accel * dt;
    air->vy += std::clamp(desired_vy - air->vy, -max_dvy, max_dvy);
    xf->y   += air->vy * dt;

    double post_ground = sample_ground(terrain, xf->x, xf->z);
    air->ground_y      = post_ground;
    if (xf->y < post_ground + spec.min_clearance_m) {
        xf->y   = post_ground + spec.min_clearance_m;
        air->vy = std::max(air->vy, 0.0);
    }

    // --- Coupled visual attitude (pitch from forward accel/speed, roll from centripetal turn + lateral thrust) ---
    double cruise_tilt   = (cur_fwd / std::max(max_speed, 1.0)) * (spec.max_pitch_rad * 0.45);
    double accel_tilt    = (fwd_accel / std::max(max_accel, 1.0)) * (spec.max_pitch_rad * 0.70);
    double target_pitch  = std::clamp(cruise_tilt + accel_tilt, -spec.max_pitch_rad, spec.max_pitch_rad);

    // Centripetal acceleration v * yaw_rate drives banking into turns
    double centripetal   = cur_fwd * air->yaw_rate;
    double target_roll   = std::clamp((centripetal / 28.0) + (lat_accel / std::max(max_accel, 1.0)) * 0.25,
                                      -spec.max_roll_rad, spec.max_roll_rad);

    double att_alpha = 1.0 - std::exp(-dt / std::max(spec.attitude_tau_s, 0.05));
    air->pitch += (target_pitch - air->pitch) * att_alpha;
    air->roll  += (target_roll  - air->roll)  * att_alpha;

    euler_to_quat(air->yaw, air->pitch, air->roll, &xf->qx, &xf->qy, &xf->qz, &xf->qw);
}

void air_mover_step_frame(
    lockstep::Frame* frame,
    const AirMoverSpec& spec,
    const HeightMapAsset* terrain,
    double dt)
{
    if (!frame) return;
    lockstep::frame_each<lockstep::SimTransform, AirMoverComp>(
        frame, [&](lockstep::Entity e, lockstep::SimTransform& xf, AirMoverComp& air) {
            MoveOrderComp* ord = lockstep::frame_get<MoveOrderComp>(frame, e);
            air_mover_step_unit(&xf, &air, ord, spec, terrain, dt);
        });
}

} // namespace rts
