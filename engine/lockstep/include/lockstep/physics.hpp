#pragma once

#include "lockstep/types.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/EActivation.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace JPH {
class PhysicsSystem;
} // namespace JPH

namespace lockstep {

struct Frame;

using BodyPresetId = std::uint16_t;
inline constexpr BodyPresetId kInvalidBodyPresetId = 0xFFFFu;
inline constexpr std::uint16_t kMaxPhysicsLayers = 16;

/// Built-in deterministic double-precision transform synced automatically with Jolt Physics.
struct SimTransform {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    float qx = 0.0f;
    float qy = 0.0f;
    float qz = 0.0f;
    float qw = 1.0f;
};
static_assert(sizeof(SimTransform) == 40, "SimTransform must have no padding bytes");

/// Built-in component binding an entity to a deterministic Jolt rigid body.
/// Attaching a SimBody with a valid `preset_id` automatically creates the Jolt body;
/// removing SimBody or destroying the entity automatically destroys it.
struct SimBody {
    std::uint32_t body_id_raw = JPH::BodyID::cInvalidBodyID;
    BodyPresetId preset_id = kInvalidBodyPresetId;
    std::uint8_t teleport = 0; // Set to 1 after editing SimTransform directly to push into Jolt
    std::uint8_t active = 1;
};
static_assert(sizeof(SimBody) == 8 && std::has_unique_object_representations_v<SimBody>,
              "SimBody must have zero padding bytes for deterministic hashing");

struct BodyPreset {
    BodyPresetId id = kInvalidBodyPresetId;
    std::string name;
    JPH::BodyCreationSettings settings;
};

struct RaycastHit {
    Entity entity = kInvalidEntity;
    float fraction = 1.0f;
    double hit_x = 0.0;
    double hit_y = 0.0;
    double hit_z = 0.0;
    float normal_x = 0.0f;
    float normal_y = 0.0f;
    float normal_z = 0.0f;
};

constexpr std::array<std::uint16_t, kMaxPhysicsLayers> default_layer_collision_masks() noexcept {
    std::array<std::uint16_t, kMaxPhysicsLayers> masks{};
    for (std::size_t i = 0; i < kMaxPhysicsLayers; ++i) {
        masks[i] = 0xFFFFu;
    }
    return masks;
}

struct PhysicsConfig {
    std::uint32_t max_bodies = 65536;
    std::uint32_t max_body_pairs = 65536;
    std::uint32_t max_contact_constraints = 32768;
    std::uint32_t temp_allocator_bytes = 16u * 1024u * 1024u;
    std::uint32_t max_jobs = 2048;
    std::uint32_t num_body_mutexes = 0; // 0 = Jolt auto
    int collision_steps = 1;
    float gravity_x = 0.0f;
    float gravity_y = -9.81f;
    float gravity_z = 0.0f;
    /// Per-ObjectLayer collision bitmask: bit `j` set in `layer_collision_masks[i]` allows i <-> j.
    std::array<std::uint16_t, kMaxPhysicsLayers> layer_collision_masks = default_layer_collision_masks();
    /// Bitmask of ObjectLayers assigned to the non-moving BroadPhaseLayer (layer 0 = static by default).
    std::uint16_t static_layer_mask = 0x0001u;
};

struct PhysicsImpl;

struct PhysicsImplDeleter {
    void operator()(PhysicsImpl* ptr) const noexcept;
};

/// Deterministic Jolt Physics world owned by lockstep::World.
/// Uses a single live JPH::PhysicsSystem coupled to per-Frame StateRecorder blobs and SimBody pools.
struct PhysicsWorld {
    PhysicsWorld() = default;
    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;
    PhysicsWorld(PhysicsWorld&&) = delete;
    PhysicsWorld& operator=(PhysicsWorld&&) = delete;

    PhysicsConfig config = {};
    std::unique_ptr<PhysicsImpl, PhysicsImplDeleter> impl;
    std::vector<BodyPreset> presets;
    std::unordered_map<std::string, BodyPresetId> preset_lookup;
    std::vector<std::uint32_t> live_body_ids; // sorted active JPH::BodyID raw values
    bool initialized = false;
};

// -----------------------------------------------------------------------------
// Lifecycle & Preset Registration
// -----------------------------------------------------------------------------

bool physics_global_init();
void physics_global_shutdown();

bool physics_world_init(PhysicsWorld* pw, PhysicsConfig config);
void physics_world_shutdown(PhysicsWorld* pw);

BodyPresetId physics_register_body_preset(PhysicsWorld* pw,
                                          const char* name,
                                          const JPH::BodyCreationSettings& settings);
BodyPresetId physics_find_body_preset(const PhysicsWorld* pw, const char* name) noexcept;

/// Internal lifecycle hooks wired into Schema for SimBody automatic spawn/destroy.
void physics_on_sim_body_set(Frame* frame, Entity entity, void* comp_ptr);
void physics_on_sim_body_destroy(Frame* frame, Entity entity, void* comp_ptr);

/// Advances Jolt by one tick (pushing teleported SimTransforms before Update and pulling active
/// transforms back into SimTransform after Update) and saves StateRecorder bytes into `frame`.
void physics_step_and_sync(PhysicsWorld* pw, Frame* frame, double dt);

/// Saves the current Jolt StateRecorder bytes into `frame->jolt_state_bytes`.
bool physics_save_to_frame(PhysicsWorld* pw, Frame* frame);

/// Reconciles live bodies against `frame`'s SimBody pool (destroying speculative bodies and
/// recreating missing bodies with original BodyIDs & presets) and restores `frame->jolt_state_bytes`.
bool physics_restore_from_frame(PhysicsWorld* pw, const Frame* frame);

/// Clears all live Jolt bodies (e.g., on match reset at tick 0).
void physics_clear_bodies(PhysicsWorld* pw);

// -----------------------------------------------------------------------------
// Deterministic Spatial Queries & Body Helpers (Callable Directly from Systems)
// -----------------------------------------------------------------------------

/// Deterministic broadphase AABB query returning alive entities sorted by Entity::raw.
void physics_query_aabb(const Frame* frame,
                        double min_x,
                        double min_y,
                        double min_z,
                        double max_x,
                        double max_y,
                        double max_z,
                        std::uint16_t layer_mask,
                        std::vector<Entity>* out_entities);

/// Deterministic broadphase sphere query returning alive entities sorted by Entity::raw.
void physics_query_sphere(const Frame* frame,
                          double cx,
                          double cy,
                          double cz,
                          float radius,
                          std::uint16_t layer_mask,
                          std::vector<Entity>* out_entities);

/// Deterministic narrowphase closest-hit raycast returning the hit entity, point, and surface normal.
bool physics_raycast(const Frame* frame,
                     double origin_x,
                     double origin_y,
                     double origin_z,
                     double dir_x,
                     double dir_y,
                     double dir_z,
                     std::uint16_t layer_mask,
                     RaycastHit* out_hit);

/// Updates an entity's SimTransform and immediately repositions its Jolt body if present.
bool physics_set_transform(Frame* frame,
                           Entity entity,
                           const SimTransform& transform,
                           JPH::EActivation activation = JPH::EActivation::Activate);

bool physics_set_linear_velocity(Frame* frame, Entity entity, float vx, float vy, float vz);
bool physics_get_linear_velocity(const Frame* frame,
                                 Entity entity,
                                 float* out_vx,
                                 float* out_vy,
                                 float* out_vz) noexcept;
bool physics_add_impulse(Frame* frame, Entity entity, float ix, float iy, float iz);

/// Direct access to the underlying JPH::PhysicsSystem for advanced queries or constraints.
JPH::PhysicsSystem* physics_system(Frame* frame) noexcept;
const JPH::PhysicsSystem* physics_system_const(const Frame* frame) noexcept;

} // namespace lockstep
