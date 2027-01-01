#pragma once

#include "assets/asset_loader.h"
#include "lockstep/frame.hpp"
#include "lockstep/physics.hpp"

#include <cstdint>

namespace rts {

enum class AltitudeMode : uint8_t {
    Low  = 0, // Nap-of-the-earth (~8 m AGL, reduced speed, tight agility)
    High = 1, // Cruise (~100 m AGL, high speed, wider banked turns)
};

struct AirMoverSpec {
    double high_agl_m         = 100.0;
    double low_agl_m          = 8.0;
    double min_clearance_m    = 4.5;

    double high_max_speed_mps = 92.0;
    double low_max_speed_mps  = 28.0;
    double high_accel_mps2    = 26.0;
    double low_accel_mps2     = 14.0;
    double high_decel_mps2    = 30.0;
    double low_decel_mps2     = 22.0;

    double max_climb_mps      = 22.0;
    double max_descent_mps    = 18.0;
    double max_vert_accel     = 26.0;

    double high_yaw_rate_rps  = 1.10; // ~63 deg/s at cruise
    double low_yaw_rate_rps   = 1.75; // ~100 deg/s low/hover
    double yaw_accel_rps2     = 2.60;
    double turn_enter_rad     = 0.14; // ~8 deg hysteresis engage
    double turn_exit_rad      = 0.035; // ~2 deg hysteresis release

    double spool_tau_s        = 0.45; // Collective/thrust ramp time constant
    double lateral_drag       = 1.35; // Controls drift/slide during banked high-speed turns
    double arrive_radius_m    = 8.0;
    double max_pitch_rad      = 0.36; // ~21 deg nose down/up
    double max_roll_rad       = 0.58; // ~33 deg bank into turns
    double attitude_tau_s     = 0.28;
};

struct AirMoverComp {
    double  vx            = 0.0;
    double  vy            = 0.0;
    double  vz            = 0.0;
    double  yaw           = 0.0; // radians; 0 = +Z, +pi/2 = +X
    double  yaw_rate      = 0.0;
    double  pitch         = 0.0; // +pitch = nose down toward forward (+Z local)
    double  roll          = 0.0; // +roll  = bank right
    double  thrust_spool  = 0.0; // [0..1] smoothed throttle demand
    double  alt_blend     = 1.0; // [0=Low .. 1=High] smoothed physical altitude factor
    double  ground_y      = 0.0; // Cached terrain height (m) under unit from last sim step
    int8_t  turn_state    = 0;   // -1 left, 0 straight, +1 right (hysteresis latch)
    uint8_t altitude_mode = static_cast<uint8_t>(AltitudeMode::High);
    uint8_t pad[6]        = {};
};

struct MoveOrderComp {
    double  target_x   = 0.0;
    double  target_z   = 0.0;
    uint8_t has_target = 0;
    uint8_t pad[7]     = {};
};

AirMoverSpec air_mover_default_helicopter();

void air_mover_step_unit(
    lockstep::SimTransform* xf,
    AirMoverComp* air,
    MoveOrderComp* order,
    const AirMoverSpec& spec,
    const HeightMapAsset* terrain,
    double dt);

void air_mover_step_frame(
    lockstep::Frame* frame,
    const AirMoverSpec& spec,
    const HeightMapAsset* terrain,
    double dt);

} // namespace rts
