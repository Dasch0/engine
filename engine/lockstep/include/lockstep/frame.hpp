#pragma once

#include "lockstep/heap.hpp"
#include "lockstep/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace lockstep {

struct Frame;
struct PhysicsWorld;

inline constexpr std::uint32_t kInvalidDenseIndex = 0xFFFFFFFFu;

namespace detail {

template <typename T>
inline const void* type_key() noexcept {
    static const char tag = 0;
    return &tag;
}

} // namespace detail

/// Optional component lifecycle hooks invoked when a component is set/removed or its entity destroyed.
using ComponentSetFn = void (*)(Frame* frame, Entity entity, void* component_ptr);
using ComponentDestroyFn = void (*)(Frame* frame, Entity entity, void* component_ptr);

struct ComponentMeta {
    ComponentId id = kInvalidComponentId;
    std::uint32_t size = 0;
    std::uint32_t alignment = 0;
    std::string name;
    const void* type_key = nullptr;
    ComponentSetFn on_set = nullptr;
    ComponentDestroyFn on_destroy = nullptr;
};

struct SingletonMeta {
    SingletonId id = kInvalidSingletonId;
    std::uint32_t size = 0;
    std::uint32_t alignment = 0;
    std::string name;
    const void* type_key = nullptr;
    std::vector<std::uint8_t> initial_bytes;
};

struct PrototypeComponent {
    ComponentId component_id = kInvalidComponentId;
    std::vector<std::uint8_t> bytes;
};

struct PrototypeDef {
    PrototypeId id = kInvalidPrototypeId;
    std::string name;
    std::vector<PrototypeComponent> components;
};

/// Immutable declarative schema shared across all Frames in a World.
struct Schema {
    std::vector<ComponentMeta> components;
    std::vector<SingletonMeta> singletons;
    std::vector<PrototypeDef> prototypes;
    std::unordered_map<const void*, ComponentId> component_lookup;
    std::unordered_map<const void*, SingletonId> singleton_lookup;
    std::unordered_map<std::string, PrototypeId> prototype_lookup;
    std::uint64_t schema_hash = 0;
    bool finalized = false;
};

/// Contiguous sparse-set storage for one component type inside a Frame.
struct SparsePool {
    ComponentId component_id = kInvalidComponentId;
    std::uint32_t elem_size = 0;
    std::vector<std::uint32_t> sparse;
    std::vector<Entity> dense_entities;
    std::vector<std::uint8_t> dense_data;
    std::uint64_t version = 0;
};

/// Singleton POD storage slot inside a Frame.
struct SingletonSlot {
    SingletonId singleton_id = kInvalidSingletonId;
    std::vector<std::uint8_t> data;
    std::uint64_t version = 0;
};

/// Complete self-contained deterministic simulation state for a single tick.
struct Frame {
    const Schema* schema = nullptr;
    PhysicsWorld* physics = nullptr; // Bound on the live simulation frame; null on historical snapshots
    Tick tick = 0;
    PrngState rng = {};

    std::uint32_t max_entities = 0;
    std::uint32_t next_slot = 1;
    std::uint32_t alive_count = 0;
    std::vector<std::uint16_t> generations;
    std::vector<std::uint8_t> alive;
    std::vector<std::uint32_t> free_list;
    std::uint64_t entity_version = 0;

    std::vector<SparsePool> pools;
    std::vector<SingletonSlot> singletons;
    FrameHeap heap = {};

    std::vector<std::uint8_t> jolt_state_bytes;
    std::uint64_t jolt_state_version = 0;
};

// -----------------------------------------------------------------------------
// Schema Registration API
// -----------------------------------------------------------------------------

void schema_init(Schema* schema);
void schema_reset(Schema* schema);

ComponentId schema_register_component_raw(Schema* schema,
                                          const char* name,
                                          const void* type_key,
                                          std::uint32_t size,
                                          std::uint32_t alignment,
                                          ComponentDestroyFn on_destroy = nullptr,
                                          ComponentSetFn on_set = nullptr);

SingletonId schema_register_singleton_raw(Schema* schema,
                                          const char* name,
                                          const void* type_key,
                                          std::uint32_t size,
                                          std::uint32_t alignment,
                                          const void* initial_data = nullptr);

ComponentId schema_find_component_raw(const Schema* schema, const void* type_key) noexcept;
SingletonId schema_find_singleton_raw(const Schema* schema, const void* type_key) noexcept;

PrototypeId schema_begin_prototype(Schema* schema, const char* name);
bool schema_prototype_set_raw(Schema* schema,
                              PrototypeId proto_id,
                              ComponentId comp_id,
                              const void* data,
                              std::uint32_t size);
PrototypeId schema_find_prototype(const Schema* schema, const char* name) noexcept;

/// Locks registration and computes the deterministic 64-bit schema_hash.
bool schema_finalize(Schema* schema);

template <typename T>
inline ComponentId schema_register_component(Schema* schema,
                                             const char* name,
                                             ComponentDestroyFn on_destroy = nullptr,
                                             ComponentSetFn on_set = nullptr) {
    static_assert(std::is_trivially_copyable_v<T>, "ECS components must be trivially copyable");
    return schema_register_component_raw(
        schema,
        name,
        detail::type_key<T>(),
        static_cast<std::uint32_t>(sizeof(T)),
        static_cast<std::uint32_t>(alignof(T)),
        on_destroy,
        on_set);
}

template <typename T>
inline SingletonId schema_register_singleton(Schema* schema,
                                             const char* name,
                                             const T& initial = T{}) {
    static_assert(std::is_trivially_copyable_v<T>, "ECS singletons must be trivially copyable");
    return schema_register_singleton_raw(
        schema,
        name,
        detail::type_key<T>(),
        static_cast<std::uint32_t>(sizeof(T)),
        static_cast<std::uint32_t>(alignof(T)),
        &initial);
}

template <typename T>
inline ComponentId schema_component_id(const Schema* schema) noexcept {
    return schema_find_component_raw(schema, detail::type_key<T>());
}

template <typename T>
inline SingletonId schema_singleton_id(const Schema* schema) noexcept {
    return schema_find_singleton_raw(schema, detail::type_key<T>());
}

template <typename T>
inline bool schema_prototype_set(Schema* schema, PrototypeId proto_id, const T& value) {
    static_assert(std::is_trivially_copyable_v<T>, "Prototype components must be trivially copyable");
    const ComponentId cid = schema_component_id<T>(schema);
    if (cid == kInvalidComponentId) {
        return false;
    }
    return schema_prototype_set_raw(schema, proto_id, cid, &value, static_cast<std::uint32_t>(sizeof(T)));
}

// -----------------------------------------------------------------------------
// Frame Lifecycle & Raw ECS Operations
// -----------------------------------------------------------------------------

bool frame_init(Frame* frame, const Schema* schema, SimConfig config);
void frame_reset(Frame* frame, std::uint64_t seed);
void frame_copy(Frame* dst, const Frame* src);
std::uint64_t frame_hash(const Frame* frame) noexcept;

/// Serializes the full Frame (entities, sparse pools, singletons, FrameHeap, and Jolt state)
/// into a deterministic binary blob for mid-match state transfer or save/load checkpoints.
bool frame_serialize(const Frame* frame, std::vector<std::uint8_t>* out_bytes);

/// Restores a Frame from a blob produced by `frame_serialize` (verifying schema_hash and bounds).
/// Callers syncing a live PhysicsWorld must follow up with `physics_restore_from_frame`.
bool frame_deserialize(Frame* frame, std::span<const std::uint8_t> bytes);

Entity frame_create(Frame* frame);
Entity frame_spawn(Frame* frame, PrototypeId proto_id);
void frame_destroy(Frame* frame, Entity entity);
bool frame_is_alive(const Frame* frame, Entity entity) noexcept;

void* frame_set_raw(Frame* frame, Entity entity, ComponentId cid, const void* value);
void frame_remove_raw(Frame* frame, Entity entity, ComponentId cid);
bool frame_has_raw(const Frame* frame, Entity entity, ComponentId cid) noexcept;
void* frame_get_raw(Frame* frame, Entity entity, ComponentId cid) noexcept;
const void* frame_get_const_raw(const Frame* frame, Entity entity, ComponentId cid) noexcept;

void* frame_singleton_raw(Frame* frame, SingletonId sid) noexcept;
const void* frame_singleton_const_raw(const Frame* frame, SingletonId sid) noexcept;

void frame_mark_pool_dirty(Frame* frame, ComponentId cid) noexcept;
void frame_mark_physics_state_dirty(Frame* frame) noexcept;

// -----------------------------------------------------------------------------
// Typed Per-Frame ECS Helpers
// -----------------------------------------------------------------------------

template <typename T>
inline T* frame_set(Frame* frame, Entity entity, const T& value = T{}) {
    static_assert(std::is_trivially_copyable_v<T>, "ECS components must be trivially copyable");
    if (!frame || !frame->schema) {
        return nullptr;
    }
    const ComponentId cid = schema_component_id<T>(frame->schema);
    return static_cast<T*>(frame_set_raw(frame, entity, cid, &value));
}

template <typename T>
inline void frame_remove(Frame* frame, Entity entity) {
    if (!frame || !frame->schema) {
        return;
    }
    const ComponentId cid = schema_component_id<T>(frame->schema);
    frame_remove_raw(frame, entity, cid);
}

template <typename T>
inline bool frame_has(const Frame* frame, Entity entity) noexcept {
    if (!frame || !frame->schema) {
        return false;
    }
    const ComponentId cid = schema_component_id<T>(frame->schema);
    return frame_has_raw(frame, entity, cid);
}

template <typename T>
inline T* frame_get(Frame* frame, Entity entity) noexcept {
    if (!frame || !frame->schema) {
        return nullptr;
    }
    const ComponentId cid = schema_component_id<T>(frame->schema);
    return static_cast<T*>(frame_get_raw(frame, entity, cid));
}

template <typename T>
inline const T* frame_get_const(const Frame* frame, Entity entity) noexcept {
    if (!frame || !frame->schema) {
        return nullptr;
    }
    const ComponentId cid = schema_component_id<T>(frame->schema);
    return static_cast<const T*>(frame_get_const_raw(frame, entity, cid));
}

template <typename T>
inline T* frame_singleton(Frame* frame) noexcept {
    if (!frame || !frame->schema) {
        return nullptr;
    }
    const SingletonId sid = schema_singleton_id<T>(frame->schema);
    return static_cast<T*>(frame_singleton_raw(frame, sid));
}

template <typename T>
inline const T* frame_singleton_const(const Frame* frame) noexcept {
    if (!frame || !frame->schema) {
        return nullptr;
    }
    const SingletonId sid = schema_singleton_id<T>(frame->schema);
    return static_cast<const T*>(frame_singleton_const_raw(frame, sid));
}

namespace detail {

template <typename T>
inline T& pool_elem_mut(SparsePool* pool, std::uint32_t dense_idx) noexcept {
    return *reinterpret_cast<T*>(pool->dense_data.data() +
                                 static_cast<std::size_t>(dense_idx) * pool->elem_size);
}

template <typename T>
inline const T& pool_elem_const(const SparsePool* pool, std::uint32_t dense_idx) noexcept {
    return *reinterpret_cast<const T*>(pool->dense_data.data() +
                                       static_cast<std::size_t>(dense_idx) * pool->elem_size);
}

} // namespace detail

/// Deterministic multi-component iteration in exact dense packed order of the smallest pool.
/// Marks all queried component pools dirty once up front.
template <typename... Ts, typename Fn>
inline void frame_each(Frame* frame, Fn&& fn) {
    static_assert(sizeof...(Ts) > 0, "frame_each requires at least one component type");
    if (!frame || !frame->schema) {
        return;
    }

    const std::array<ComponentId, sizeof...(Ts)> cids = {schema_component_id<Ts>(frame->schema)...};
    std::array<SparsePool*, sizeof...(Ts)> pools{};
    SparsePool* driver = nullptr;

    for (std::size_t i = 0; i < cids.size(); ++i) {
        if (cids[i] == kInvalidComponentId || cids[i] >= frame->pools.size()) {
            return;
        }
        pools[i] = &frame->pools[cids[i]];
        if (!driver || pools[i]->dense_entities.size() < driver->dense_entities.size()) {
            driver = pools[i];
        }
    }
    if (!driver || driver->dense_entities.empty()) {
        return;
    }

    for (ComponentId cid : cids) {
        frame_mark_pool_dirty(frame, cid);
    }

    for (std::size_t i = 0; i < driver->dense_entities.size();) {
        const Entity e = driver->dense_entities[i];
        const std::uint32_t idx = entity_index(e);

        std::array<std::uint32_t, sizeof...(Ts)> dense_indices{};
        bool matched = true;
        for (std::size_t k = 0; k < pools.size(); ++k) {
            if (idx >= pools[k]->sparse.size()) {
                matched = false;
                break;
            }
            const std::uint32_t di = pools[k]->sparse[idx];
            if (di == kInvalidDenseIndex) {
                matched = false;
                break;
            }
            dense_indices[k] = di;
        }

        if (matched) {
            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                fn(e, detail::pool_elem_mut<Ts>(pools[Is], dense_indices[Is])...);
            }(std::index_sequence_for<Ts...>{});
        }

        if (i < driver->dense_entities.size() && driver->dense_entities[i] == e) {
            ++i;
        }
    }
}

/// Read-only deterministic multi-component iteration (does not dirty pools).
template <typename... Ts, typename Fn>
inline void frame_each_const(const Frame* frame, Fn&& fn) {
    static_assert(sizeof...(Ts) > 0, "frame_each_const requires at least one component type");
    if (!frame || !frame->schema) {
        return;
    }

    const std::array<ComponentId, sizeof...(Ts)> cids = {schema_component_id<Ts>(frame->schema)...};
    std::array<const SparsePool*, sizeof...(Ts)> pools{};
    const SparsePool* driver = nullptr;

    for (std::size_t i = 0; i < cids.size(); ++i) {
        if (cids[i] == kInvalidComponentId || cids[i] >= frame->pools.size()) {
            return;
        }
        pools[i] = &frame->pools[cids[i]];
        if (!driver || pools[i]->dense_entities.size() < driver->dense_entities.size()) {
            driver = pools[i];
        }
    }
    if (!driver || driver->dense_entities.empty()) {
        return;
    }

    const std::size_t count = driver->dense_entities.size();
    for (std::size_t i = 0; i < count; ++i) {
        const Entity e = driver->dense_entities[i];
        const std::uint32_t idx = entity_index(e);

        std::array<std::uint32_t, sizeof...(Ts)> dense_indices{};
        bool matched = true;
        for (std::size_t k = 0; k < pools.size(); ++k) {
            if (idx >= pools[k]->sparse.size()) {
                matched = false;
                break;
            }
            const std::uint32_t di = pools[k]->sparse[idx];
            if (di == kInvalidDenseIndex) {
                matched = false;
                break;
            }
            dense_indices[k] = di;
        }

        if (matched) {
            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                fn(e, detail::pool_elem_const<Ts>(pools[Is], dense_indices[Is])...);
            }(std::index_sequence_for<Ts...>{});
        }
    }
}

} // namespace lockstep
