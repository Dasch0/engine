#include "lockstep/physics.hpp"

#include "lockstep/frame.hpp"

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Geometry/AABox.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseQuery.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorder.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <cstring>
#include <mutex>

namespace lockstep {

namespace {

std::mutex g_jolt_mutex;
int g_jolt_ref_count = 0;

constexpr JPH::BroadPhaseLayer kBpLayerNonMoving(0);
constexpr JPH::BroadPhaseLayer kBpLayerMoving(1);
constexpr JPH::uint kNumBroadPhaseLayers = 2;

class MatrixBroadPhaseLayerInterface final : public JPH::BroadPhaseLayerInterface {
public:
    explicit MatrixBroadPhaseLayerInterface(std::uint16_t static_mask) noexcept
        : static_mask_(static_mask) {}

    JPH::uint GetNumBroadPhaseLayers() const override { return kNumBroadPhaseLayers; }

    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override {
        if (inLayer < kMaxPhysicsLayers && (static_mask_ & (1u << inLayer)) != 0) {
            return kBpLayerNonMoving;
        }
        return kBpLayerMoving;
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override {
        return (inLayer == kBpLayerNonMoving) ? "NonMoving" : "Moving";
    }
#endif

private:
    std::uint16_t static_mask_ = 0x0001u;
};

class MatrixObjectVsBroadPhaseFilter final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    MatrixObjectVsBroadPhaseFilter(const std::array<std::uint16_t, kMaxPhysicsLayers>& masks,
                                   std::uint16_t static_mask) noexcept
        : masks_(masks), static_mask_(static_mask) {}

    bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override {
        if (inLayer1 >= kMaxPhysicsLayers) {
            return false;
        }
        const std::uint16_t row = masks_[inLayer1];
        if (inLayer2 == kBpLayerNonMoving) {
            return (row & static_mask_) != 0;
        }
        const std::uint16_t moving_mask = static_cast<std::uint16_t>(~static_mask_);
        return (row & moving_mask) != 0;
    }

private:
    std::array<std::uint16_t, kMaxPhysicsLayers> masks_{};
    std::uint16_t static_mask_ = 0x0001u;
};

class MatrixObjectLayerPairFilter final : public JPH::ObjectLayerPairFilter {
public:
    explicit MatrixObjectLayerPairFilter(
        const std::array<std::uint16_t, kMaxPhysicsLayers>& masks) noexcept
        : masks_(masks) {}

    bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override {
        if (inObject1 >= kMaxPhysicsLayers || inObject2 >= kMaxPhysicsLayers) {
            return false;
        }
        return ((masks_[inObject1] & (1u << inObject2)) != 0) &&
               ((masks_[inObject2] & (1u << inObject1)) != 0);
    }

private:
    std::array<std::uint16_t, kMaxPhysicsLayers> masks_{};
};

class LayerMaskObjectFilter final : public JPH::ObjectLayerFilter {
public:
    explicit LayerMaskObjectFilter(std::uint16_t mask) noexcept : mask_(mask) {}

    bool ShouldCollide(JPH::ObjectLayer inLayer) const override {
        if (inLayer >= kMaxPhysicsLayers) {
            return false;
        }
        return (mask_ & (1u << inLayer)) != 0;
    }

private:
    std::uint16_t mask_ = 0xFFFFu;
};

class EntityHitCollector final : public JPH::CollideShapeBodyCollector {
public:
    EntityHitCollector(const JPH::BodyInterface* bi,
                       const Frame* frame,
                       std::vector<Entity>* out) noexcept
        : bi_(bi), frame_(frame), out_(out) {}

    void AddHit(const JPH::BodyID& inResult) override {
        if (!bi_ || !frame_ || !out_) {
            return;
        }
        const Entity e{static_cast<std::uint32_t>(bi_->GetUserData(inResult))};
        if (frame_is_alive(frame_, e)) {
            out_->push_back(e);
        }
    }

private:
    const JPH::BodyInterface* bi_ = nullptr;
    const Frame* frame_ = nullptr;
    std::vector<Entity>* out_ = nullptr;
};

class ByteVectorWriter final : public JPH::StateRecorder {
public:
    explicit ByteVectorWriter(std::vector<std::uint8_t>* storage) noexcept : storage_(storage) {}

    void WriteBytes(const void* inData, std::size_t inNumBytes) override {
        if (!storage_ || !inData || inNumBytes == 0) {
            return;
        }
        const auto* src = static_cast<const std::uint8_t*>(inData);
        storage_->insert(storage_->end(), src, src + inNumBytes);
    }

    void ReadBytes(void* /*outData*/, std::size_t /*inNumBytes*/) override { failed_ = true; }
    bool IsEOF() const override { return false; }
    bool IsFailed() const override { return failed_; }

private:
    std::vector<std::uint8_t>* storage_ = nullptr;
    bool failed_ = false;
};

class ByteSpanReader final : public JPH::StateRecorder {
public:
    explicit ByteSpanReader(std::span<const std::uint8_t> storage) noexcept : storage_(storage) {}

    void WriteBytes(const void* /*inData*/, std::size_t /*inNumBytes*/) override { failed_ = true; }

    void ReadBytes(void* outData, std::size_t inNumBytes) override {
        if (!outData || inNumBytes == 0) {
            return;
        }
        if (read_pos_ + inNumBytes > storage_.size()) {
            failed_ = true;
            eof_ = true;
            return;
        }
        std::memcpy(outData, storage_.data() + read_pos_, inNumBytes);
        read_pos_ += inNumBytes;
        if (read_pos_ == storage_.size()) {
            eof_ = true;
        }
    }

    bool IsEOF() const override { return eof_; }
    bool IsFailed() const override { return failed_; }

private:
    std::span<const std::uint8_t> storage_;
    std::size_t read_pos_ = 0;
    bool eof_ = false;
    bool failed_ = false;
};

JPH::BodyID deterministic_body_id(Entity entity) noexcept {
    // Entity indices start at 1; Jolt BodyID sequence number uses 7 bits (bit 31 is cBroadPhaseBit).
    const std::uint32_t idx = entity_index(entity) - 1u;
    const auto seq = static_cast<JPH::uint8>(entity_generation(entity) & 0x7Fu);
    return JPH::BodyID(idx, seq);
}

void insert_live_body_id(PhysicsWorld* pw, std::uint32_t raw_id) {
    auto it = std::lower_bound(pw->live_body_ids.begin(), pw->live_body_ids.end(), raw_id);
    if (it == pw->live_body_ids.end() || *it != raw_id) {
        pw->live_body_ids.insert(it, raw_id);
    }
}

void remove_live_body_id(PhysicsWorld* pw, std::uint32_t raw_id) {
    auto it = std::lower_bound(pw->live_body_ids.begin(), pw->live_body_ids.end(), raw_id);
    if (it != pw->live_body_ids.end() && *it == raw_id) {
        pw->live_body_ids.erase(it);
    }
}

void finalize_sorted_entities(std::vector<Entity>* out) {
    if (!out || out->empty()) {
        return;
    }
    std::sort(out->begin(), out->end());
    out->erase(std::unique(out->begin(), out->end()), out->end());
}

} // namespace

struct PhysicsImpl {
    MatrixBroadPhaseLayerInterface bp_interface;
    MatrixObjectVsBroadPhaseFilter obj_vs_bp_filter;
    MatrixObjectLayerPairFilter obj_pair_filter;
    JPH::TempAllocatorImpl temp_allocator;
    JPH::JobSystemSingleThreaded job_system;
    JPH::PhysicsSystem physics_system;

    explicit PhysicsImpl(const PhysicsConfig& cfg)
        : bp_interface(cfg.static_layer_mask),
          obj_vs_bp_filter(cfg.layer_collision_masks, cfg.static_layer_mask),
          obj_pair_filter(cfg.layer_collision_masks),
          temp_allocator(cfg.temp_allocator_bytes),
          job_system(cfg.max_jobs) {
        physics_system.Init(cfg.max_bodies,
                            cfg.num_body_mutexes,
                            cfg.max_body_pairs,
                            cfg.max_contact_constraints,
                            bp_interface,
                            obj_vs_bp_filter,
                            obj_pair_filter);
        physics_system.SetGravity(JPH::Vec3(cfg.gravity_x, cfg.gravity_y, cfg.gravity_z));
    }
};

void PhysicsImplDeleter::operator()(PhysicsImpl* ptr) const noexcept {
    delete ptr;
}

bool physics_global_init() {
    std::scoped_lock lock(g_jolt_mutex);
    if (g_jolt_ref_count == 0) {
        JPH::RegisterDefaultAllocator();
        if (JPH::Factory::sInstance == nullptr) {
            JPH::Factory::sInstance = new JPH::Factory();
            JPH::RegisterTypes();
        }
    }
    ++g_jolt_ref_count;
    return true;
}

void physics_global_shutdown() {
    std::scoped_lock lock(g_jolt_mutex);
    if (g_jolt_ref_count <= 0) {
        return;
    }
    --g_jolt_ref_count;
    if (g_jolt_ref_count == 0) {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
}

bool physics_world_init(PhysicsWorld* pw, PhysicsConfig config) {
    if (!pw) {
        return false;
    }
    if (pw->initialized) {
        return true;
    }
    if (!physics_global_init()) {
        return false;
    }

    if (config.collision_steps <= 0) {
        config.collision_steps = 1;
    }
    if (config.max_bodies < 64) {
        config.max_bodies = 64;
    }
    if (config.temp_allocator_bytes < 1024u * 1024u) {
        config.temp_allocator_bytes = 1024u * 1024u;
    }

    pw->config = config;
    pw->impl.reset(new PhysicsImpl(pw->config));
    pw->presets.clear();
    pw->preset_lookup.clear();
    pw->live_body_ids.clear();
    pw->initialized = true;
    return true;
}

void physics_world_shutdown(PhysicsWorld* pw) {
    if (!pw || !pw->initialized) {
        return;
    }
    physics_clear_bodies(pw);
    pw->presets.clear();
    pw->preset_lookup.clear();
    pw->live_body_ids.clear();
    pw->impl.reset();
    pw->initialized = false;
    physics_global_shutdown();
}

BodyPresetId physics_register_body_preset(PhysicsWorld* pw,
                                          const char* name,
                                          const JPH::BodyCreationSettings& settings) {
    if (!pw || !pw->initialized || !name || name[0] == '\0') {
        return kInvalidBodyPresetId;
    }
    const std::string key(name);
    if (auto it = pw->preset_lookup.find(key); it != pw->preset_lookup.end()) {
        return it->second;
    }
    if (pw->presets.size() >= kInvalidBodyPresetId) {
        return kInvalidBodyPresetId;
    }

    const auto id = static_cast<BodyPresetId>(pw->presets.size());
    BodyPreset preset{};
    preset.id = id;
    preset.name = key;
    preset.settings = settings;
    pw->presets.push_back(std::move(preset));
    pw->preset_lookup.emplace(key, id);
    return id;
}

BodyPresetId physics_find_body_preset(const PhysicsWorld* pw, const char* name) noexcept {
    if (!pw || !name) {
        return kInvalidBodyPresetId;
    }
    const auto it = pw->preset_lookup.find(name);
    return (it != pw->preset_lookup.end()) ? it->second : kInvalidBodyPresetId;
}

void physics_on_sim_body_set(Frame* frame, Entity entity, void* comp_ptr) {
    if (!frame || !frame->physics || !frame->physics->initialized || !comp_ptr) {
        return;
    }
    PhysicsWorld* pw = frame->physics;
    auto* body = static_cast<SimBody*>(comp_ptr);
    body->body_id_raw = JPH::BodyID::cInvalidBodyID;

    if (!entity_is_valid(entity) || body->preset_id >= pw->presets.size()) {
        return;
    }

    JPH::BodyCreationSettings bcs = pw->presets[body->preset_id].settings;
    if (const SimTransform* xf = frame_get_const<SimTransform>(frame, entity)) {
        bcs.mPosition = JPH::RVec3(xf->x, xf->y, xf->z);
        bcs.mRotation = JPH::Quat(xf->qx, xf->qy, xf->qz, xf->qw).Normalized();
    }
    bcs.mUserData = static_cast<JPH::uint64>(entity.raw);

    JPH::BodyInterface& bi = pw->impl->physics_system.GetBodyInterfaceNoLock();
    const JPH::BodyID bid = deterministic_body_id(entity);
    if (bi.CreateBodyWithID(bid, bcs) == nullptr) {
        return;
    }

    const JPH::EActivation act =
        (body->active != 0 && bcs.mMotionType != JPH::EMotionType::Static)
            ? JPH::EActivation::Activate
            : JPH::EActivation::DontActivate;
    bi.AddBody(bid, act);

    body->body_id_raw = bid.GetIndexAndSequenceNumber();
    body->teleport = 0;
    insert_live_body_id(pw, body->body_id_raw);
}

void physics_on_sim_body_destroy(Frame* frame, Entity /*entity*/, void* comp_ptr) {
    if (!frame || !frame->physics || !frame->physics->initialized || !comp_ptr) {
        return;
    }
    PhysicsWorld* pw = frame->physics;
    const auto* body = static_cast<const SimBody*>(comp_ptr);
    if (body->body_id_raw == JPH::BodyID::cInvalidBodyID) {
        return;
    }

    const JPH::BodyID bid(body->body_id_raw);
    JPH::BodyInterface& bi = pw->impl->physics_system.GetBodyInterfaceNoLock();
    if (bi.IsAdded(bid)) {
        bi.RemoveBody(bid);
    }
    bi.DestroyBody(bid);
    remove_live_body_id(pw, body->body_id_raw);
}

void physics_step_and_sync(PhysicsWorld* pw, Frame* frame, double dt) {
    if (!pw || !pw->initialized || !frame) {
        return;
    }

    JPH::BodyInterface& bi = pw->impl->physics_system.GetBodyInterfaceNoLock();

    // 1. Push any directly edited SimTransforms flagged with `teleport` into Jolt before stepping.
    frame_each<SimBody, SimTransform>(frame, [&](Entity /*e*/, SimBody& body, SimTransform& xf) {
        if (body.teleport != 0 && body.body_id_raw != JPH::BodyID::cInvalidBodyID) {
            const JPH::BodyID bid(body.body_id_raw);
            bi.SetPositionAndRotation(bid,
                                      JPH::RVec3(xf.x, xf.y, xf.z),
                                      JPH::Quat(xf.qx, xf.qy, xf.qz, xf.qw).Normalized(),
                                      JPH::EActivation::Activate);
            body.teleport = 0;
        }
    });

    // 2. Step deterministic Jolt Physics.
    pw->impl->physics_system.Update(static_cast<float>(dt),
                                    pw->config.collision_steps,
                                    &pw->impl->temp_allocator,
                                    &pw->impl->job_system);

    // 3. Pull resulting transforms back into Frame's SimTransform pool for SoA queries & interpolation.
    frame_each<SimBody, SimTransform>(frame, [&](Entity /*e*/, SimBody& body, SimTransform& xf) {
        if (body.body_id_raw == JPH::BodyID::cInvalidBodyID) {
            return;
        }
        const JPH::BodyID bid(body.body_id_raw);
        JPH::RVec3 pos;
        JPH::Quat rot;
        bi.GetPositionAndRotation(bid, pos, rot);
        xf.x = static_cast<double>(pos.GetX());
        xf.y = static_cast<double>(pos.GetY());
        xf.z = static_cast<double>(pos.GetZ());
        xf.qx = rot.GetX();
        xf.qy = rot.GetY();
        xf.qz = rot.GetZ();
        xf.qw = rot.GetW();
        body.active = bi.IsActive(bid) ? 1u : 0u;
    });

    // 4. Snapshot Jolt solver/contact state directly into this Frame.
    physics_save_to_frame(pw, frame);
}

bool physics_save_to_frame(PhysicsWorld* pw, Frame* frame) {
    if (!pw || !pw->initialized || !frame) {
        return false;
    }
    frame->jolt_state_bytes.clear();
    ByteVectorWriter recorder(&frame->jolt_state_bytes);
    pw->impl->physics_system.SaveState(recorder, JPH::EStateRecorderState::All);
    frame_mark_physics_state_dirty(frame);
    return !recorder.IsFailed();
}

bool physics_restore_from_frame(PhysicsWorld* pw, const Frame* frame) {
    if (!pw || !pw->initialized || !frame) {
        return false;
    }

    struct TargetBody {
        std::uint32_t body_id_raw = JPH::BodyID::cInvalidBodyID;
        BodyPresetId preset_id = kInvalidBodyPresetId;
        Entity entity = kInvalidEntity;
    };

    std::vector<TargetBody> target_bodies;
    frame_each_const<SimBody>(frame, [&](Entity e, const SimBody& body) {
        if (body.body_id_raw != JPH::BodyID::cInvalidBodyID) {
            target_bodies.push_back(TargetBody{body.body_id_raw, body.preset_id, e});
        }
    });
    std::sort(target_bodies.begin(),
              target_bodies.end(),
              [](const TargetBody& a, const TargetBody& b) {
                  return a.body_id_raw < b.body_id_raw;
              });

    JPH::BodyInterface& bi = pw->impl->physics_system.GetBodyInterfaceNoLock();

    // 1. Destroy bodies spawned speculatively after `frame->tick`.
    for (std::uint32_t cur_id : pw->live_body_ids) {
        const bool existed = std::binary_search(
            target_bodies.begin(),
            target_bodies.end(),
            TargetBody{cur_id, kInvalidBodyPresetId, kInvalidEntity},
            [](const TargetBody& a, const TargetBody& b) {
                return a.body_id_raw < b.body_id_raw;
            });
        if (!existed) {
            const JPH::BodyID bid(cur_id);
            if (bi.IsAdded(bid)) {
                bi.RemoveBody(bid);
            }
            bi.DestroyBody(bid);
        }
    }

    // 2. Recreate bodies destroyed after `frame->tick` with exact original BodyIDs & presets.
    for (const TargetBody& tb : target_bodies) {
        const bool still_exists =
            std::binary_search(pw->live_body_ids.begin(), pw->live_body_ids.end(), tb.body_id_raw);
        if (!still_exists && tb.preset_id < pw->presets.size()) {
            JPH::BodyCreationSettings bcs = pw->presets[tb.preset_id].settings;
            bcs.mUserData = static_cast<JPH::uint64>(tb.entity.raw);
            const JPH::BodyID bid(tb.body_id_raw);
            if (bi.CreateBodyWithID(bid, bcs) != nullptr) {
                bi.AddBody(bid, JPH::EActivation::DontActivate);
            }
        }
    }

    pw->live_body_ids.clear();
    pw->live_body_ids.reserve(target_bodies.size());
    for (const TargetBody& tb : target_bodies) {
        pw->live_body_ids.push_back(tb.body_id_raw);
    }

    // 3. Restore transforms, velocities, contacts, and solver state from `frame` without copying.
    ByteSpanReader recorder(frame->jolt_state_bytes);
    return pw->impl->physics_system.RestoreState(recorder);
}

void physics_clear_bodies(PhysicsWorld* pw) {
    if (!pw || !pw->initialized || !pw->impl) {
        return;
    }
    JPH::BodyInterface& bi = pw->impl->physics_system.GetBodyInterfaceNoLock();
    for (std::uint32_t raw_id : pw->live_body_ids) {
        const JPH::BodyID bid(raw_id);
        if (bi.IsAdded(bid)) {
            bi.RemoveBody(bid);
        }
        bi.DestroyBody(bid);
    }
    pw->live_body_ids.clear();
}

void physics_query_aabb(const Frame* frame,
                        double min_x,
                        double min_y,
                        double min_z,
                        double max_x,
                        double max_y,
                        double max_z,
                        std::uint16_t layer_mask,
                        std::vector<Entity>* out_entities) {
    if (!out_entities) {
        return;
    }
    out_entities->clear();
    if (!frame || !frame->physics || !frame->physics->initialized) {
        return;
    }

    const JPH::PhysicsSystem& ps = frame->physics->impl->physics_system;
    const JPH::BodyInterface& bi = ps.GetBodyInterfaceNoLock();
    const JPH::AABox box(
        JPH::Vec3(static_cast<float>(min_x), static_cast<float>(min_y), static_cast<float>(min_z)),
        JPH::Vec3(static_cast<float>(max_x), static_cast<float>(max_y), static_cast<float>(max_z)));

    EntityHitCollector collector(&bi, frame, out_entities);
    JPH::BroadPhaseLayerFilter bp_all;
    LayerMaskObjectFilter obj_filter(layer_mask);
    ps.GetBroadPhaseQuery().CollideAABox(box, collector, bp_all, obj_filter);
    finalize_sorted_entities(out_entities);
}

void physics_query_sphere(const Frame* frame,
                          double cx,
                          double cy,
                          double cz,
                          float radius,
                          std::uint16_t layer_mask,
                          std::vector<Entity>* out_entities) {
    if (!out_entities) {
        return;
    }
    out_entities->clear();
    if (!frame || !frame->physics || !frame->physics->initialized || radius <= 0.0f) {
        return;
    }

    const JPH::PhysicsSystem& ps = frame->physics->impl->physics_system;
    const JPH::BodyInterface& bi = ps.GetBodyInterfaceNoLock();

    EntityHitCollector collector(&bi, frame, out_entities);
    JPH::BroadPhaseLayerFilter bp_all;
    LayerMaskObjectFilter obj_filter(layer_mask);
    ps.GetBroadPhaseQuery().CollideSphere(
        JPH::Vec3(static_cast<float>(cx), static_cast<float>(cy), static_cast<float>(cz)),
        radius,
        collector,
        bp_all,
        obj_filter);
    finalize_sorted_entities(out_entities);
}

bool physics_raycast(const Frame* frame,
                     double origin_x,
                     double origin_y,
                     double origin_z,
                     double dir_x,
                     double dir_y,
                     double dir_z,
                     std::uint16_t layer_mask,
                     RaycastHit* out_hit) {
    if (!frame || !frame->physics || !frame->physics->initialized || !out_hit) {
        return false;
    }

    const JPH::PhysicsSystem& ps = frame->physics->impl->physics_system;
    const JPH::RRayCast ray(
        JPH::RVec3(origin_x, origin_y, origin_z),
        JPH::Vec3(static_cast<float>(dir_x), static_cast<float>(dir_y), static_cast<float>(dir_z)));

    JPH::RayCastResult hit{};
    JPH::BroadPhaseLayerFilter bp_all;
    LayerMaskObjectFilter obj_filter(layer_mask);
    if (!ps.GetNarrowPhaseQueryNoLock().CastRay(ray, hit, bp_all, obj_filter)) {
        return false;
    }

    JPH::BodyLockRead lock(ps.GetBodyLockInterfaceNoLock(), hit.mBodyID);
    if (!lock.Succeeded()) {
        return false;
    }
    const JPH::Body& body = lock.GetBody();
    const Entity e{static_cast<std::uint32_t>(body.GetUserData())};
    if (!frame_is_alive(frame, e)) {
        return false;
    }

    const JPH::RVec3 point = ray.GetPointOnRay(hit.mFraction);
    const JPH::Vec3 normal = body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point);

    out_hit->entity = e;
    out_hit->fraction = hit.mFraction;
    out_hit->hit_x = static_cast<double>(point.GetX());
    out_hit->hit_y = static_cast<double>(point.GetY());
    out_hit->hit_z = static_cast<double>(point.GetZ());
    out_hit->normal_x = normal.GetX();
    out_hit->normal_y = normal.GetY();
    out_hit->normal_z = normal.GetZ();
    return true;
}

bool physics_set_transform(Frame* frame,
                           Entity entity,
                           const SimTransform& transform,
                           JPH::EActivation activation) {
    if (!frame || !frame_is_alive(frame, entity)) {
        return false;
    }
    frame_set<SimTransform>(frame, entity, transform);
    if (SimBody* body = frame_get<SimBody>(frame, entity)) {
        if (frame->physics && frame->physics->initialized &&
            body->body_id_raw != JPH::BodyID::cInvalidBodyID) {
            JPH::BodyInterface& bi =
                frame->physics->impl->physics_system.GetBodyInterfaceNoLock();
            bi.SetPositionAndRotation(JPH::BodyID(body->body_id_raw),
                                      JPH::RVec3(transform.x, transform.y, transform.z),
                                      JPH::Quat(transform.qx, transform.qy, transform.qz, transform.qw).Normalized(),
                                      activation);
            body->teleport = 0;
        } else {
            body->teleport = 1;
        }
    }
    return true;
}

bool physics_set_linear_velocity(Frame* frame, Entity entity, float vx, float vy, float vz) {
    if (!frame || !frame->physics || !frame->physics->initialized) {
        return false;
    }
    const SimBody* body = frame_get_const<SimBody>(frame, entity);
    if (!body || body->body_id_raw == JPH::BodyID::cInvalidBodyID) {
        return false;
    }
    JPH::BodyInterface& bi = frame->physics->impl->physics_system.GetBodyInterfaceNoLock();
    bi.SetLinearVelocity(JPH::BodyID(body->body_id_raw), JPH::Vec3(vx, vy, vz));
    return true;
}

bool physics_get_linear_velocity(const Frame* frame,
                                 Entity entity,
                                 float* out_vx,
                                 float* out_vy,
                                 float* out_vz) noexcept {
    if (!frame || !frame->physics || !frame->physics->initialized) {
        return false;
    }
    const SimBody* body = frame_get_const<SimBody>(frame, entity);
    if (!body || body->body_id_raw == JPH::BodyID::cInvalidBodyID) {
        return false;
    }
    const JPH::BodyInterface& bi = frame->physics->impl->physics_system.GetBodyInterfaceNoLock();
    const JPH::Vec3 v = bi.GetLinearVelocity(JPH::BodyID(body->body_id_raw));
    if (out_vx) {
        *out_vx = v.GetX();
    }
    if (out_vy) {
        *out_vy = v.GetY();
    }
    if (out_vz) {
        *out_vz = v.GetZ();
    }
    return true;
}

bool physics_add_impulse(Frame* frame, Entity entity, float ix, float iy, float iz) {
    if (!frame || !frame->physics || !frame->physics->initialized) {
        return false;
    }
    const SimBody* body = frame_get_const<SimBody>(frame, entity);
    if (!body || body->body_id_raw == JPH::BodyID::cInvalidBodyID) {
        return false;
    }
    JPH::BodyInterface& bi = frame->physics->impl->physics_system.GetBodyInterfaceNoLock();
    bi.AddImpulse(JPH::BodyID(body->body_id_raw), JPH::Vec3(ix, iy, iz));
    return true;
}

JPH::PhysicsSystem* physics_system(Frame* frame) noexcept {
    if (!frame || !frame->physics || !frame->physics->initialized) {
        return nullptr;
    }
    return &frame->physics->impl->physics_system;
}

const JPH::PhysicsSystem* physics_system_const(const Frame* frame) noexcept {
    if (!frame || !frame->physics || !frame->physics->initialized) {
        return nullptr;
    }
    return &frame->physics->impl->physics_system;
}

} // namespace lockstep
