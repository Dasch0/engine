#pragma once

#include "BasicMath.hpp"
#include "lockstep/world.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace rts {

struct ModelComp {
    uint32_t mesh_id      = 0;
    uint32_t trimsheet_id = 0;
    float    scale_x      = 1.0f;
    float    scale_y      = 1.0f;
    float    scale_z      = 1.0f;
    uint32_t flags        = 0;
};

struct VolumeComp {
    float local_offset[3]   = {0.0f, 0.0f, 0.0f};
    float local_dir[3]      = {0.0f, 0.0f, -1.0f};
    float length            = 30.0f;
    float radius_end        = 8.0f;
    float color[4]          = {0.32f, 0.78f, 1.0f, 2.0f};
    float fresnel_pow       = 2.2f;
    float axial_pow         = 2.5f;
    float shadow_density    = 0.45f;
};

struct RenderModelInstance {
    lockstep::Entity   entity       = lockstep::kInvalidEntity;
    uint32_t           mesh_id      = 0;
    uint32_t           trimsheet_id = 0;
    Diligent::float4x4 model_rel    = Diligent::float4x4::Identity();
    Diligent::float3   pos_rel{0.0f, 0.0f, 0.0f};
};

struct RenderVolumeCone {
    Diligent::float3 origin_rel{0.0f, 0.0f, 0.0f};
    Diligent::float3 dir{0.0f, 0.0f, -1.0f};
    float            length         = 30.0f;
    float            radius_end     = 8.0f;
    Diligent::float4 color_intensity{0.32f, 0.78f, 1.0f, 2.0f};
    float            fresnel_pow    = 2.2f;
    float            axial_pow      = 2.5f;
    float            shadow_density = 0.45f;
};

struct ExtractedScene {
    std::vector<RenderModelInstance> models;
    std::vector<RenderVolumeCone>    volumes;
};

struct SimSession {
    lockstep::World world;
    bool            active = false;
};

bool sim_init(SimSession* sim, lockstep::WorldConfig cfg, std::string* err_out = nullptr);
bool sim_start(SimSession* sim);
void sim_step(SimSession* sim, double real_dt);
bool sim_submit_cmd(SimSession* sim, lockstep::CmdPacket cmd);
void sim_shutdown(SimSession* sim);

void sim_extract_scene(
    const SimSession* sim,
    double cam_x, double cam_y, double cam_z,
    ExtractedScene* out);

} // namespace rts
