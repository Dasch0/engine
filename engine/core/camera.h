#pragma once

#include "BasicMath.hpp"
#include "core/gpu.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace rts {

struct RtsCamera {
    static constexpr double kPi = 3.14159265358979323846;

    double world_half_x = 2000000.0;
    double world_half_z = 2000000.0;
    double min_dist     = 25.0;
    double max_dist     = 6000000.0;
    double fov_y_rad    = 50.0 * (kPi / 180.0);

    double target_x     = 0.0;
    double target_z     = 0.0;
    double target_dist  = 400.0;
    double target_yaw   = 0.0;
    double pitch_bias   = 0.0;

    double cur_x        = 0.0;
    double cur_z        = 0.0;
    double cur_y        = 0.0;
    double cur_dist     = 400.0;
    double cur_yaw      = 0.0;
    double cur_pitch    = 0.65;

    double eye_x        = 0.0;
    double eye_y        = 240.0;
    double eye_z        = 320.0;
    double eye_alt_agl  = 240.0;
    float  znear        = 1.0f;
    float  zfar         = 50000.0f;

    bool   grabbing     = false;
    double grab_wx      = 0.0;
    double grab_wy      = 0.0;
    double grab_wz      = 0.0;

    using HeightFn = std::function<double(double, double)>;

    void configure_world(double world_w_m, double world_d_m) {
        world_half_x = world_w_m * 0.5;
        world_half_z = world_d_m * 0.5;
        max_dist     = std::max(world_w_m, world_d_m) * 1.45;
        min_dist     = std::clamp(std::min(world_w_m, world_d_m) * 0.000015, 20.0, 120.0);
    }

    double auto_pitch(double dist) const {
        double lo = std::log(std::max(min_dist, 20.0));
        double hi = std::log(std::max(max_dist * 0.65, min_dist * 10.0));
        double t  = std::clamp((std::log(std::max(dist, min_dist)) - lo) / std::max(hi - lo, 1e-6), 0.0, 1.0);
        double s  = t * t * (3.0 - 2.0 * t);
        return (26.0 + 57.0 * s) * (kPi / 180.0);
    }

    void snap_to(double tx, double tz, double dist, double yaw_rad, double explicit_pitch_rad, const HeightFn& sample_h) {
        target_x    = cur_x    = std::clamp(tx, -world_half_x, world_half_x);
        target_z    = cur_z    = std::clamp(tz, -world_half_z, world_half_z);
        target_dist = cur_dist = std::clamp(dist, min_dist, max_dist);
        target_yaw  = cur_yaw  = yaw_rad;
        pitch_bias  = (explicit_pitch_rad > 0.0) ? (explicit_pitch_rad - auto_pitch(cur_dist)) : 0.0;
        cur_y       = sample_h(cur_x, cur_z);
        cur_pitch   = std::clamp(auto_pitch(cur_dist) + pitch_bias, 0.14, 1.54);
        recompute_eye(sample_h);
    }

    void reset_orbit() {
        target_yaw = 0.0;
        pitch_bias = 0.0;
    }

    void recompute_eye(const HeightFn& sample_h) {
        double cp = std::cos(cur_pitch);
        double sp = std::sin(cur_pitch);
        eye_x = cur_x + cur_dist * cp * std::sin(cur_yaw);
        eye_y = cur_y + cur_dist * sp;
        eye_z = cur_z + cur_dist * cp * std::cos(cur_yaw);

        double ground = sample_h(eye_x, eye_z);
        double min_clear = std::max(8.0, cur_dist * 0.025);
        if (eye_y < ground + min_clear) eye_y = ground + min_clear;
        eye_alt_agl = std::max(1.0, eye_y - ground);

        znear = static_cast<float>(std::clamp(eye_alt_agl * 0.015, 0.5, 8000.0));
        zfar  = static_cast<float>(std::max(cur_dist * 18.0, static_cast<double>(znear) * 4000.0));
    }

    void update(double dt, const HeightFn& sample_h) {
        double k = 1.0 - std::exp(-14.0 * std::clamp(dt, 0.0, 0.1));
        target_x    = std::clamp(target_x, -world_half_x, world_half_x);
        target_z    = std::clamp(target_z, -world_half_z, world_half_z);
        target_dist = std::clamp(target_dist, min_dist, max_dist);

        cur_x += (target_x - cur_x) * k;
        cur_z += (target_z - cur_z) * k;

        double log_cur = std::log(std::max(cur_dist, 1.0));
        double log_tgt = std::log(std::max(target_dist, 1.0));
        cur_dist = std::exp(log_cur + (log_tgt - log_cur) * k);

        cur_yaw += (target_yaw - cur_yaw) * k;
        double desired_pitch = std::clamp(auto_pitch(cur_dist) + pitch_bias, 0.14, 1.54);
        cur_pitch += (desired_pitch - cur_pitch) * k;

        cur_y += (sample_h(cur_x, cur_z) - cur_y) * std::min(1.0, k * 1.4);
        recompute_eye(sample_h);
    }

    void pan_keys(double forward_in, double right_in, double dt) {
        if (forward_in == 0.0 && right_in == 0.0) return;
        double speed = cur_dist * 0.85 * dt;
        double fx = -std::sin(cur_yaw), fz = -std::cos(cur_yaw);
        double rx =  std::cos(cur_yaw), rz = -std::sin(cur_yaw);
        target_x += (fx * forward_in + rx * right_in) * speed;
        target_z += (fz * forward_in + rz * right_in) * speed;
    }

    void orbit_delta(double dx_px, double dy_px) {
        target_yaw -= dx_px * 0.0045;
        pitch_bias  = std::clamp(pitch_bias + dy_px * 0.0045, -1.10, 0.85);
    }

    void build_matrices(float aspect, Diligent::float4x4* out_view_rel, Diligent::float4x4* out_proj, Diligent::float4x4* out_vp_rel) const {
        using namespace Diligent;
        double lx = cur_x - eye_x, ly = cur_y - eye_y, lz = cur_z - eye_z;
        double ll = std::sqrt(lx * lx + ly * ly + lz * lz);
        if (ll < 1e-9) { lx = 0.0; ly = -1.0; lz = 0.0; ll = 1.0; }
        float3 f{static_cast<float>(lx / ll), static_cast<float>(ly / ll), static_cast<float>(lz / ll)};
        float3 up{0.0f, 1.0f, 0.0f};
        // Avoid gimbal lock when straight top-down in orbital view
        if (std::fabs(f.y) > 0.995f) {
            up = float3{-static_cast<float>(std::sin(cur_yaw)), 0.0f, -static_cast<float>(std::cos(cur_yaw))};
        }
        float3 r = normalize(cross(f, up));
        float3 u = cross(r, f);

        float4x4 vrel(
            r.x, u.x, -f.x, 0.0f,
            r.y, u.y, -f.y, 0.0f,
            r.z, u.z, -f.z, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f
        );
        float4x4 proj = mat_perspective_rh_zo(static_cast<float>(fov_y_rad), aspect, znear, zfar);
        if (out_view_rel) *out_view_rel = vrel;
        if (out_proj)     *out_proj     = proj;
        if (out_vp_rel)   *out_vp_rel   = vrel * proj;
    }

    void screen_ray(double mx, double my, double win_w, double win_h, double* dx, double* dy, double* dz) const {
        double ndc_x = (mx / std::max(1.0, win_w)) * 2.0 - 1.0;
        double ndc_y = 1.0 - (my / std::max(1.0, win_h)) * 2.0;
        double aspect = win_w / std::max(1.0, win_h);
        double t = std::tan(fov_y_rad * 0.5);

        double lx = cur_x - eye_x, ly = cur_y - eye_y, lz = cur_z - eye_z;
        double ll = std::sqrt(lx * lx + ly * ly + lz * lz);
        double fx = lx / ll, fy = ly / ll, fz = lz / ll;

        double ux0 = 0.0, uy0 = 1.0, uz0 = 0.0;
        if (std::fabs(fy) > 0.995) {
            ux0 = -std::sin(cur_yaw); uy0 = 0.0; uz0 = -std::cos(cur_yaw);
        }
        double rx = fy * uz0 - fz * uy0;
        double ry = fz * ux0 - fx * uz0;
        double rz = fx * uy0 - fy * ux0;
        double rl = std::sqrt(rx * rx + ry * ry + rz * rz);
        rx /= rl; ry /= rl; rz /= rl;
        double ux = ry * fz - rz * fy;
        double uy = rz * fx - rx * fz;
        double uz = rx * fy - ry * fx;

        double vx = fx + rx * (ndc_x * aspect * t) + ux * (ndc_y * t);
        double vy = fy + ry * (ndc_x * aspect * t) + uy * (ndc_y * t);
        double vz = fz + rz * (ndc_x * aspect * t) + uz * (ndc_y * t);
        double vl = std::sqrt(vx * vx + vy * vy + vz * vz);
        *dx = vx / vl; *dy = vy / vl; *dz = vz / vl;
    }

    bool raycast_terrain(
        double mx, double my, double win_w, double win_h,
        double h_min, double h_max, const HeightFn& sample_h,
        double* out_x, double* out_y, double* out_z) const
    {
        double dx, dy, dz;
        screen_ray(mx, my, win_w, win_h, &dx, &dy, &dz);
        if (dy >= -1e-5 && eye_y > h_max) return false;

        double t_lo = 1.0;
        double t_hi = cur_dist * 12.0 + std::max(world_half_x, world_half_z) * 4.0;
        if (std::fabs(dy) > 1e-6) {
            double t1 = (h_max - eye_y) / dy;
            double t2 = (h_min - eye_y) / dy;
            t_lo = std::max(t_lo, std::min(t1, t2));
            t_hi = std::min(t_hi, std::max(t1, t2));
        }
        if (t_hi <= t_lo) return false;

        double prev_t = t_lo;
        if ((eye_y + dy * prev_t) - sample_h(eye_x + dx * prev_t, eye_z + dz * prev_t) <= 0.0) {
            *out_x = eye_x + dx * prev_t;
            *out_z = eye_z + dz * prev_t;
            *out_y = sample_h(*out_x, *out_z);
            return true;
        }

        for (int i = 1; i <= 96; ++i) {
            double frac = static_cast<double>(i) / 96.0;
            double t = t_lo + (t_hi - t_lo) * (frac * frac);
            double diff = (eye_y + dy * t) - sample_h(eye_x + dx * t, eye_z + dz * t);
            if (diff <= 0.0) {
                double a = prev_t, b = t;
                for (int k = 0; k < 12; ++k) {
                    double m = 0.5 * (a + b);
                    if ((eye_y + dy * m) - sample_h(eye_x + dx * m, eye_z + dz * m) > 0.0) a = m;
                    else b = m;
                }
                double thit = 0.5 * (a + b);
                *out_x = eye_x + dx * thit;
                *out_z = eye_z + dz * thit;
                *out_y = sample_h(*out_x, *out_z);
                return (std::fabs(*out_x) <= world_half_x * 1.05 && std::fabs(*out_z) <= world_half_z * 1.05);
            }
            prev_t = t;
        }
        return false;
    }

    void zoom_at_cursor(double wheel_y, double mx, double my, double win_w, double win_h,
                        double h_min, double h_max, const HeightFn& sample_h) {
        double old_dist = target_dist;
        target_dist = std::clamp(target_dist * std::pow(0.80, wheel_y), min_dist, max_dist);
        double ratio = target_dist / std::max(old_dist, 1e-6);
        double hx, hy, hz;
        if (wheel_y > 0.0 && raycast_terrain(mx, my, win_w, win_h, h_min, h_max, sample_h, &hx, &hy, &hz)) {
            double pull = 1.0 - ratio;
            target_x += (hx - target_x) * pull;
            target_z += (hz - target_z) * pull;
        }
    }

    void begin_grab(double mx, double my, double win_w, double win_h,
                    double h_min, double h_max, const HeightFn& sample_h) {
        grabbing = raycast_terrain(mx, my, win_w, win_h, h_min, h_max, sample_h, &grab_wx, &grab_wy, &grab_wz);
    }

    void update_grab(double mx, double my, double win_w, double win_h) {
        if (!grabbing) return;
        double dx, dy, dz;
        screen_ray(mx, my, win_w, win_h, &dx, &dy, &dz);
        if (std::fabs(dy) < 1e-4) return;
        double t = (grab_wy - eye_y) / dy;
        if (t <= 0.0) return;
        double shift_x = grab_wx - (eye_x + dx * t);
        double shift_z = grab_wz - (eye_z + dz * t);
        double max_jump = cur_dist * 0.65;
        double jump_len = std::sqrt(shift_x * shift_x + shift_z * shift_z);
        if (jump_len > max_jump && jump_len > 1e-6) {
            shift_x *= (max_jump / jump_len);
            shift_z *= (max_jump / jump_len);
        }
        target_x += shift_x;
        target_z += shift_z;
        cur_x    += shift_x * 0.85;
        cur_z    += shift_z * 0.85;
    }

    void end_grab() { grabbing = false; }
};

struct OrbitCamera {
    static constexpr double kPi = 3.14159265358979323846;

    Diligent::float3 target{0.0f, 0.0f, 0.0f};
    float            yaw       = 0.65f;
    float            pitch     = 0.35f;
    float            dist      = 120.0f;
    float            radius    = 50.0f;
    float            fov_y_rad = 45.0f * (3.14159265f / 180.0f);
    float            znear     = 0.5f;
    float            zfar      = 4000.0f;

    void frame_bounds(const float bmin[3], const float bmax[3]) {
        target = {
            (bmin[0] + bmax[0]) * 0.5f,
            (bmin[1] + bmax[1]) * 0.5f,
            (bmin[2] + bmax[2]) * 0.5f
        };
        float dx = bmax[0] - bmin[0];
        float dy = bmax[1] - bmin[1];
        float dz = bmax[2] - bmin[2];
        radius   = std::max(std::sqrt(dx * dx + dy * dy + dz * dz) * 0.5f, 1.0f);
        dist     = std::max(radius * 2.4f, 4.0f);
        yaw      = 0.65f;
        pitch    = 0.35f;
        update_clip();
    }

    void focus_point(Diligent::float3 p, float focus_dist) {
        target = p;
        dist   = std::clamp(focus_dist, std::max(radius * 0.08f, 1.5f), std::max(radius * 25.0f, 500.0f));
        update_clip();
    }

    void update_clip() {
        znear = std::max(radius * 0.005f, dist * 0.002f);
        zfar  = std::max(radius * 40.0f, dist * 8.0f);
    }

    Diligent::float3 eye_pos() const {
        float cp = std::cos(pitch);
        float sp = std::sin(pitch);
        return {
            target.x + dist * cp * std::sin(yaw),
            target.y + dist * sp,
            target.z + dist * cp * std::cos(yaw)
        };
    }

    void orbit_delta(float dx_px, float dy_px) {
        yaw   -= dx_px * 0.006f;
        pitch  = std::clamp(pitch + dy_px * 0.006f, -1.52f, 1.52f);
    }

    void pan_delta(float dx_px, float dy_px) {
        using namespace Diligent;
        float3 eye   = eye_pos();
        float3 f     = normalize(target - eye);
        float3 right = normalize(cross(f, float3{0.0f, 1.0f, 0.0f}));
        float3 up    = cross(right, f);
        float  scale = dist * 0.0014f;
        target       = target + right * (-dx_px * scale) + up * (dy_px * scale);
    }

    void zoom_wheel(float wheel_y) {
        dist = std::clamp(dist * std::pow(0.86f, wheel_y), std::max(radius * 0.08f, 1.0f), std::max(radius * 30.0f, 1000.0f));
        update_clip();
    }

    void build_matrices(float aspect, Diligent::float4x4* out_view_rel, Diligent::float4x4* out_proj, Diligent::float4x4* out_vp_rel) const {
        using namespace Diligent;
        float3 eye = eye_pos();
        float3 f   = normalize(target - eye);
        float3 up{0.0f, 1.0f, 0.0f};
        if (std::fabs(f.y) > 0.995f) up = float3{-std::sin(yaw), 0.0f, -std::cos(yaw)};
        float3 r = normalize(cross(f, up));
        float3 u = cross(r, f);

        float4x4 vrel(
            r.x, u.x, -f.x, 0.0f,
            r.y, u.y, -f.y, 0.0f,
            r.z, u.z, -f.z, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f
        );
        float4x4 proj = mat_perspective_rh_zo(fov_y_rad, aspect, znear, zfar);
        if (out_view_rel) *out_view_rel = vrel;
        if (out_proj)     *out_proj     = proj;
        if (out_vp_rel)   *out_vp_rel   = vrel * proj;
    }
};

struct CameraView {
    double             eye_x         = 0.0;
    double             eye_y         = 0.0;
    double             eye_z         = 0.0;
    Diligent::float3   focus_rel{0.0f, 0.0f, 0.0f};
    Diligent::float4x4 view_rel      = Diligent::float4x4::Identity();
    Diligent::float4x4 proj          = Diligent::float4x4::Identity();
    Diligent::float4x4 vp_rel        = Diligent::float4x4::Identity();
    float              znear         = 1.0f;
    float              zfar          = 10000.0f;
    float              shadow_radius = 160.0f;
};

inline CameraView camera_view_from_rts(const RtsCamera& c, float aspect) {
    CameraView v{};
    v.eye_x = c.eye_x;
    v.eye_y = c.eye_y;
    v.eye_z = c.eye_z;
    v.focus_rel = {
        static_cast<float>(c.cur_x - c.eye_x),
        static_cast<float>(c.cur_y - c.eye_y),
        static_cast<float>(c.cur_z - c.eye_z)
    };
    c.build_matrices(aspect, &v.view_rel, &v.proj, &v.vp_rel);
    v.znear         = c.znear;
    v.zfar          = c.zfar;
    v.shadow_radius = std::clamp(static_cast<float>(c.cur_dist * 0.75), 60.0f, 1200.0f);
    return v;
}

inline CameraView camera_view_from_orbit(const OrbitCamera& c, float aspect) {
    CameraView v{};
    Diligent::float3 eye = c.eye_pos();
    v.eye_x     = eye.x;
    v.eye_y     = eye.y;
    v.eye_z     = eye.z;
    v.focus_rel = c.target - eye;
    c.build_matrices(aspect, &v.view_rel, &v.proj, &v.vp_rel);
    v.znear         = c.znear;
    v.zfar          = c.zfar;
    v.shadow_radius = std::max(c.radius * 2.2f, 32.0f);
    return v;
}

} // namespace rts
