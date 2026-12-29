#include "lockstep/frame.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace lockstep {
namespace {

std::atomic<std::uint64_t> g_frame_version_counter{1};

std::uint64_t next_version() noexcept {
    return g_frame_version_counter.fetch_add(1, std::memory_order_relaxed);
}

std::uint64_t hash_str(std::uint64_t h, const std::string& s) noexcept {
    const auto len = static_cast<std::uint32_t>(s.size());
    h = hash_pod(h, len);
    return hash_bytes(h, s.data(), s.size());
}

void write_bytes_raw(std::vector<std::uint8_t>* out, const void* src, std::size_t len) {
    if (!src || len == 0) {
        return;
    }
    const auto* p = static_cast<const std::uint8_t*>(src);
    out->insert(out->end(), p, p + len);
}

template <typename T>
void write_pod_raw(std::vector<std::uint8_t>* out, const T& value) {
    static_assert(std::is_trivially_copyable_v<T>, "write_pod_raw requires trivially copyable type");
    write_bytes_raw(out, &value, sizeof(T));
}

struct SliceReader {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;

    bool read_bytes(void* dst, std::size_t len) noexcept {
        if (len > size - pos) {
            return false;
        }
        if (len > 0 && dst) {
            std::memcpy(dst, data + pos, len);
        }
        pos += len;
        return true;
    }

    template <typename T>
    bool read_pod(T* out) noexcept {
        static_assert(std::is_trivially_copyable_v<T>, "read_pod requires trivially copyable type");
        return read_bytes(out, sizeof(T));
    }
};

} // namespace

// -----------------------------------------------------------------------------
// Schema Implementation
// -----------------------------------------------------------------------------

void schema_init(Schema* schema) {
    if (!schema) {
        return;
    }
    schema_reset(schema);
}

void schema_reset(Schema* schema) {
    if (!schema) {
        return;
    }
    schema->components.clear();
    schema->singletons.clear();
    schema->prototypes.clear();
    schema->component_lookup.clear();
    schema->singleton_lookup.clear();
    schema->prototype_lookup.clear();
    schema->schema_hash = 0;
    schema->finalized = false;
}

ComponentId schema_register_component_raw(Schema* schema,
                                          const char* name,
                                          const void* type_key,
                                          std::uint32_t size,
                                          std::uint32_t alignment,
                                          ComponentDestroyFn on_destroy,
                                          ComponentSetFn on_set) {
    if (!schema || schema->finalized || !name || !type_key || size == 0) {
        return kInvalidComponentId;
    }
    if (auto it = schema->component_lookup.find(type_key); it != schema->component_lookup.end()) {
        return it->second;
    }
    if (schema->components.size() >= kInvalidComponentId) {
        return kInvalidComponentId;
    }

    const auto id = static_cast<ComponentId>(schema->components.size());
    ComponentMeta meta{};
    meta.id = id;
    meta.size = size;
    meta.alignment = alignment;
    meta.name = name;
    meta.type_key = type_key;
    meta.on_set = on_set;
    meta.on_destroy = on_destroy;
    schema->components.push_back(std::move(meta));
    schema->component_lookup.emplace(type_key, id);
    return id;
}

SingletonId schema_register_singleton_raw(Schema* schema,
                                          const char* name,
                                          const void* type_key,
                                          std::uint32_t size,
                                          std::uint32_t alignment,
                                          const void* initial_data) {
    if (!schema || schema->finalized || !name || !type_key || size == 0) {
        return kInvalidSingletonId;
    }
    if (auto it = schema->singleton_lookup.find(type_key); it != schema->singleton_lookup.end()) {
        return it->second;
    }
    if (schema->singletons.size() >= kInvalidSingletonId) {
        return kInvalidSingletonId;
    }

    const auto id = static_cast<SingletonId>(schema->singletons.size());
    SingletonMeta meta{};
    meta.id = id;
    meta.size = size;
    meta.alignment = alignment;
    meta.name = name;
    meta.type_key = type_key;
    meta.initial_bytes.assign(size, 0);
    if (initial_data) {
        std::memcpy(meta.initial_bytes.data(), initial_data, size);
    }
    schema->singletons.push_back(std::move(meta));
    schema->singleton_lookup.emplace(type_key, id);
    return id;
}

ComponentId schema_find_component_raw(const Schema* schema, const void* type_key) noexcept {
    if (!schema || !type_key) {
        return kInvalidComponentId;
    }
    const auto it = schema->component_lookup.find(type_key);
    return (it != schema->component_lookup.end()) ? it->second : kInvalidComponentId;
}

SingletonId schema_find_singleton_raw(const Schema* schema, const void* type_key) noexcept {
    if (!schema || !type_key) {
        return kInvalidSingletonId;
    }
    const auto it = schema->singleton_lookup.find(type_key);
    return (it != schema->singleton_lookup.end()) ? it->second : kInvalidSingletonId;
}

PrototypeId schema_begin_prototype(Schema* schema, const char* name) {
    if (!schema || schema->finalized || !name || name[0] == '\0') {
        return kInvalidPrototypeId;
    }
    const std::string key(name);
    if (auto it = schema->prototype_lookup.find(key); it != schema->prototype_lookup.end()) {
        return it->second;
    }
    if (schema->prototypes.size() >= kInvalidPrototypeId) {
        return kInvalidPrototypeId;
    }

    const auto id = static_cast<PrototypeId>(schema->prototypes.size());
    PrototypeDef def{};
    def.id = id;
    def.name = key;
    schema->prototypes.push_back(std::move(def));
    schema->prototype_lookup.emplace(key, id);
    return id;
}

bool schema_prototype_set_raw(Schema* schema,
                              PrototypeId proto_id,
                              ComponentId comp_id,
                              const void* data,
                              std::uint32_t size) {
    if (!schema || schema->finalized || !data || proto_id >= schema->prototypes.size() ||
        comp_id >= schema->components.size()) {
        return false;
    }
    const ComponentMeta& cmeta = schema->components[comp_id];
    if (size != cmeta.size) {
        return false;
    }

    PrototypeDef& proto = schema->prototypes[proto_id];
    for (PrototypeComponent& entry : proto.components) {
        if (entry.component_id == comp_id) {
            entry.bytes.assign(size, 0);
            std::memcpy(entry.bytes.data(), data, size);
            return true;
        }
    }

    PrototypeComponent pc{};
    pc.component_id = comp_id;
    pc.bytes.assign(size, 0);
    std::memcpy(pc.bytes.data(), data, size);
    proto.components.push_back(std::move(pc));
    return true;
}

PrototypeId schema_find_prototype(const Schema* schema, const char* name) noexcept {
    if (!schema || !name) {
        return kInvalidPrototypeId;
    }
    const auto it = schema->prototype_lookup.find(name);
    return (it != schema->prototype_lookup.end()) ? it->second : kInvalidPrototypeId;
}

bool schema_finalize(Schema* schema) {
    if (!schema) {
        return false;
    }
    if (schema->finalized) {
        return true;
    }

    std::uint64_t h = kFnv64OffsetBasis;

    const auto comp_count = static_cast<std::uint32_t>(schema->components.size());
    h = hash_pod(h, comp_count);
    for (const ComponentMeta& c : schema->components) {
        h = hash_pod(h, c.id);
        h = hash_str(h, c.name);
        h = hash_pod(h, c.size);
        h = hash_pod(h, c.alignment);
    }

    const auto sing_count = static_cast<std::uint32_t>(schema->singletons.size());
    h = hash_pod(h, sing_count);
    for (const SingletonMeta& s : schema->singletons) {
        h = hash_pod(h, s.id);
        h = hash_str(h, s.name);
        h = hash_pod(h, s.size);
        h = hash_pod(h, s.alignment);
        h = hash_bytes(h, s.initial_bytes.data(), s.initial_bytes.size());
    }

    const auto proto_count = static_cast<std::uint32_t>(schema->prototypes.size());
    h = hash_pod(h, proto_count);
    for (PrototypeDef& p : schema->prototypes) {
        std::sort(p.components.begin(),
                  p.components.end(),
                  [](const PrototypeComponent& a, const PrototypeComponent& b) {
                      return a.component_id < b.component_id;
                  });
        h = hash_pod(h, p.id);
        h = hash_str(h, p.name);
        for (const PrototypeComponent& pc : p.components) {
            h = hash_pod(h, pc.component_id);
            h = hash_bytes(h, pc.bytes.data(), pc.bytes.size());
        }
    }

    schema->schema_hash = h;
    schema->finalized = true;
    return true;
}

// -----------------------------------------------------------------------------
// Frame Implementation
// -----------------------------------------------------------------------------

bool frame_init(Frame* frame, const Schema* schema, SimConfig config) {
    if (!frame || !schema || !schema->finalized) {
        return false;
    }

    const std::uint32_t clamped_entities =
        std::clamp<std::uint32_t>(config.max_entities, 64u, kMaxEntityIndex);

    frame->schema = schema;
    frame->physics = nullptr;
    frame->tick = 0;
    prng_seed(&frame->rng, config.initial_seed);

    frame->max_entities = clamped_entities;
    frame->next_slot = 1;
    frame->alive_count = 0;
    frame->generations.assign(clamped_entities + 1u, 1u);
    frame->alive.assign(clamped_entities + 1u, 0u);
    frame->free_list.clear();
    frame->entity_version = next_version();

    frame->pools.clear();
    frame->pools.resize(schema->components.size());
    for (std::size_t i = 0; i < schema->components.size(); ++i) {
        SparsePool& pool = frame->pools[i];
        pool.component_id = schema->components[i].id;
        pool.elem_size = schema->components[i].size;
        pool.sparse.assign(clamped_entities + 1u, kInvalidDenseIndex);
        pool.dense_entities.clear();
        pool.dense_data.clear();
        pool.version = next_version();
    }

    frame->singletons.clear();
    frame->singletons.resize(schema->singletons.size());
    for (std::size_t i = 0; i < schema->singletons.size(); ++i) {
        SingletonSlot& slot = frame->singletons[i];
        slot.singleton_id = schema->singletons[i].id;
        slot.data = schema->singletons[i].initial_bytes;
        slot.version = next_version();
    }

    frame_heap_init(&frame->heap, config.frame_heap_bytes);
    frame->jolt_state_bytes.clear();
    frame->jolt_state_version = next_version();
    return true;
}

void frame_reset(Frame* frame, std::uint64_t seed) {
    if (!frame || !frame->schema) {
        return;
    }

    frame->tick = 0;
    prng_seed(&frame->rng, seed);

    frame->next_slot = 1;
    frame->alive_count = 0;
    std::fill(frame->generations.begin(), frame->generations.end(), static_cast<std::uint16_t>(1u));
    std::fill(frame->alive.begin(), frame->alive.end(), static_cast<std::uint8_t>(0u));
    frame->free_list.clear();
    frame->entity_version = next_version();

    for (SparsePool& pool : frame->pools) {
        for (Entity e : pool.dense_entities) {
            pool.sparse[entity_index(e)] = kInvalidDenseIndex;
        }
        pool.dense_entities.clear();
        pool.dense_data.clear();
        pool.version = next_version();
    }

    for (std::size_t i = 0; i < frame->singletons.size(); ++i) {
        frame->singletons[i].data = frame->schema->singletons[i].initial_bytes;
        frame->singletons[i].version = next_version();
    }

    frame_heap_reset(&frame->heap);
    frame->jolt_state_bytes.clear();
    frame->jolt_state_version = next_version();
}

void frame_copy(Frame* dst, const Frame* src) {
    if (!dst || !src || dst == src || !src->schema) {
        return;
    }

    dst->schema = src->schema;
    dst->tick = src->tick;
    dst->rng = src->rng;

    if (dst->entity_version == 0 || dst->entity_version != src->entity_version ||
        dst->max_entities != src->max_entities) {
        dst->max_entities = src->max_entities;
        dst->next_slot = src->next_slot;
        dst->alive_count = src->alive_count;
        dst->generations = src->generations;
        dst->alive = src->alive;
        dst->free_list = src->free_list;
        dst->entity_version = src->entity_version;
    }

    if (dst->pools.size() != src->pools.size()) {
        dst->pools.resize(src->pools.size());
    }
    for (std::size_t i = 0; i < src->pools.size(); ++i) {
        const SparsePool& sp = src->pools[i];
        SparsePool& dp = dst->pools[i];
        if (dp.version != 0 && dp.version == sp.version &&
            dp.sparse.size() == sp.sparse.size()) {
            continue;
        }
        dp.component_id = sp.component_id;
        dp.elem_size = sp.elem_size;

        if (dp.sparse.size() != sp.sparse.size()) {
            dp.sparse.assign(sp.sparse.size(), kInvalidDenseIndex);
        } else {
            for (Entity old_e : dp.dense_entities) {
                dp.sparse[entity_index(old_e)] = kInvalidDenseIndex;
            }
        }
        dp.dense_entities = sp.dense_entities;
        dp.dense_data = sp.dense_data;
        for (std::uint32_t d = 0; d < static_cast<std::uint32_t>(dp.dense_entities.size()); ++d) {
            dp.sparse[entity_index(dp.dense_entities[d])] = d;
        }
        dp.version = sp.version;
    }

    if (dst->singletons.size() != src->singletons.size()) {
        dst->singletons.resize(src->singletons.size());
    }
    for (std::size_t i = 0; i < src->singletons.size(); ++i) {
        const SingletonSlot& ss = src->singletons[i];
        SingletonSlot& ds = dst->singletons[i];
        if (ds.version != 0 && ds.version == ss.version && ds.data.size() == ss.data.size()) {
            continue;
        }
        ds.singleton_id = ss.singleton_id;
        ds.data = ss.data;
        ds.version = ss.version;
    }

    frame_heap_copy(&dst->heap, &src->heap);

    if (dst->jolt_state_version == 0 || dst->jolt_state_version != src->jolt_state_version) {
        dst->jolt_state_bytes = src->jolt_state_bytes;
        dst->jolt_state_version = src->jolt_state_version;
    }
}

std::uint64_t frame_hash(const Frame* frame) noexcept {
    if (!frame) {
        return 0;
    }
    std::uint64_t h = kFnv64OffsetBasis;
    h = hash_pod(h, frame->tick);
    h = hash_pod(h, frame->rng.state);
    h = hash_pod(h, frame->rng.inc);
    h = hash_pod(h, frame->next_slot);
    h = hash_pod(h, frame->alive_count);

    if (frame->next_slot > 1) {
        h = hash_bytes(h, frame->alive.data() + 1, frame->next_slot - 1u);
        h = hash_bytes(h,
                       frame->generations.data() + 1,
                       static_cast<std::size_t>(frame->next_slot - 1u) * sizeof(std::uint16_t));
    }
    if (!frame->free_list.empty()) {
        h = hash_bytes(h,
                       frame->free_list.data(),
                       frame->free_list.size() * sizeof(std::uint32_t));
    }

    for (const SparsePool& pool : frame->pools) {
        const auto count = static_cast<std::uint32_t>(pool.dense_entities.size());
        h = hash_pod(h, pool.component_id);
        h = hash_pod(h, count);
        if (count > 0) {
            h = hash_bytes(h, pool.dense_entities.data(), count * sizeof(Entity));
            h = hash_bytes(h, pool.dense_data.data(), pool.dense_data.size());
        }
    }

    for (const SingletonSlot& slot : frame->singletons) {
        h = hash_pod(h, slot.singleton_id);
        h = hash_bytes(h, slot.data.data(), slot.data.size());
    }

    h = frame_heap_hash(&frame->heap, h);

    const auto jolt_len = static_cast<std::uint32_t>(frame->jolt_state_bytes.size());
    h = hash_pod(h, jolt_len);
    h = hash_bytes(h, frame->jolt_state_bytes.data(), frame->jolt_state_bytes.size());
    return h;
}

bool frame_serialize(const Frame* frame, std::vector<std::uint8_t>* out_bytes) {
    if (!frame || !frame->schema || !frame->schema->finalized || !out_bytes) {
        return false;
    }

    out_bytes->clear();

    // Header
    write_pod_raw(out_bytes, frame->schema->schema_hash);
    write_pod_raw(out_bytes, frame->tick);
    write_pod_raw(out_bytes, frame->rng.state);
    write_pod_raw(out_bytes, frame->rng.inc);
    write_pod_raw(out_bytes, frame->max_entities);
    write_pod_raw(out_bytes, frame->next_slot);
    write_pod_raw(out_bytes, frame->alive_count);

    // Entity allocator state
    const std::uint32_t used_slots = (frame->next_slot > 1) ? (frame->next_slot - 1u) : 0u;
    if (used_slots > 0) {
        write_bytes_raw(out_bytes, frame->alive.data() + 1, used_slots);
        write_bytes_raw(out_bytes,
                        frame->generations.data() + 1,
                        static_cast<std::size_t>(used_slots) * sizeof(std::uint16_t));
    }
    const auto free_count = static_cast<std::uint32_t>(frame->free_list.size());
    write_pod_raw(out_bytes, free_count);
    if (free_count > 0) {
        write_bytes_raw(out_bytes,
                        frame->free_list.data(),
                        static_cast<std::size_t>(free_count) * sizeof(std::uint32_t));
    }

    // Sparse component pools
    const auto pool_count = static_cast<std::uint32_t>(frame->pools.size());
    write_pod_raw(out_bytes, pool_count);
    for (const SparsePool& pool : frame->pools) {
        const auto dense_count = static_cast<std::uint32_t>(pool.dense_entities.size());
        write_pod_raw(out_bytes, pool.component_id);
        write_pod_raw(out_bytes, pool.elem_size);
        write_pod_raw(out_bytes, dense_count);
        if (dense_count > 0) {
            write_bytes_raw(out_bytes,
                            pool.dense_entities.data(),
                            static_cast<std::size_t>(dense_count) * sizeof(Entity));
            write_bytes_raw(out_bytes, pool.dense_data.data(), pool.dense_data.size());
        }
    }

    // Singletons
    const auto sing_count = static_cast<std::uint32_t>(frame->singletons.size());
    write_pod_raw(out_bytes, sing_count);
    for (const SingletonSlot& slot : frame->singletons) {
        const auto data_len = static_cast<std::uint32_t>(slot.data.size());
        write_pod_raw(out_bytes, slot.singleton_id);
        write_pod_raw(out_bytes, data_len);
        write_bytes_raw(out_bytes, slot.data.data(), data_len);
    }

    // Per-frame rollback heap (active prefix up to high_water)
    const FrameHeap& heap = frame->heap;
    write_pod_raw(out_bytes, heap.high_water);
    write_pod_raw(out_bytes, heap.last_block_size);
    write_pod_raw(out_bytes, heap.live_bytes);
    write_pod_raw(out_bytes, heap.live_allocs);
    write_bytes_raw(out_bytes, heap.free_heads.data(), sizeof(heap.free_heads));
    if (heap.high_water > kHeapBaseOffset) {
        write_bytes_raw(out_bytes,
                        heap.bytes.data() + kHeapBaseOffset,
                        heap.high_water - kHeapBaseOffset);
    }

    // Jolt Physics state bytes
    const auto jolt_len = static_cast<std::uint32_t>(frame->jolt_state_bytes.size());
    write_pod_raw(out_bytes, jolt_len);
    write_bytes_raw(out_bytes, frame->jolt_state_bytes.data(), jolt_len);
    return true;
}

bool frame_deserialize(Frame* frame, std::span<const std::uint8_t> bytes) {
    if (!frame || !frame->schema || !frame->schema->finalized || bytes.empty()) {
        return false;
    }

    SliceReader r{bytes.data(), bytes.size(), 0};

    std::uint64_t schema_hash = 0;
    Tick tick = 0;
    PrngState rng{};
    std::uint32_t max_entities = 0;
    std::uint32_t next_slot = 0;
    std::uint32_t alive_count = 0;

    if (!r.read_pod(&schema_hash) || schema_hash != frame->schema->schema_hash ||
        !r.read_pod(&tick) || !r.read_pod(&rng.state) || !r.read_pod(&rng.inc) ||
        !r.read_pod(&max_entities) || !r.read_pod(&next_slot) || !r.read_pod(&alive_count)) {
        return false;
    }
    if (max_entities > frame->max_entities || next_slot == 0 || next_slot > frame->max_entities + 1u) {
        return false;
    }

    frame_reset(frame, 0);
    frame->tick = tick;
    frame->rng = rng;
    frame->next_slot = next_slot;
    frame->alive_count = alive_count;

    const std::uint32_t used_slots = next_slot - 1u;
    if (used_slots > 0) {
        if (!r.read_bytes(frame->alive.data() + 1, used_slots) ||
            !r.read_bytes(frame->generations.data() + 1,
                          static_cast<std::size_t>(used_slots) * sizeof(std::uint16_t))) {
            return false;
        }
    }

    std::uint32_t free_count = 0;
    if (!r.read_pod(&free_count) || free_count > frame->max_entities) {
        return false;
    }
    frame->free_list.resize(free_count);
    if (free_count > 0 &&
        !r.read_bytes(frame->free_list.data(),
                      static_cast<std::size_t>(free_count) * sizeof(std::uint32_t))) {
        return false;
    }
    frame->entity_version = next_version();

    std::uint32_t pool_count = 0;
    if (!r.read_pod(&pool_count) || pool_count != frame->pools.size()) {
        return false;
    }
    for (std::uint32_t i = 0; i < pool_count; ++i) {
        ComponentId cid = kInvalidComponentId;
        std::uint32_t elem_size = 0;
        std::uint32_t dense_count = 0;
        if (!r.read_pod(&cid) || !r.read_pod(&elem_size) || !r.read_pod(&dense_count)) {
            return false;
        }
        SparsePool& pool = frame->pools[i];
        if (cid != pool.component_id || elem_size != pool.elem_size ||
            dense_count > frame->max_entities) {
            return false;
        }
        pool.dense_entities.resize(dense_count);
        pool.dense_data.resize(static_cast<std::size_t>(dense_count) * elem_size);
        if (dense_count > 0) {
            if (!r.read_bytes(pool.dense_entities.data(),
                              static_cast<std::size_t>(dense_count) * sizeof(Entity)) ||
                !r.read_bytes(pool.dense_data.data(), pool.dense_data.size())) {
                return false;
            }
            for (std::uint32_t d = 0; d < dense_count; ++d) {
                const std::uint32_t idx = entity_index(pool.dense_entities[d]);
                if (idx == 0 || idx >= pool.sparse.size()) {
                    return false;
                }
                pool.sparse[idx] = d;
            }
        }
        pool.version = next_version();
    }

    std::uint32_t sing_count = 0;
    if (!r.read_pod(&sing_count) || sing_count != frame->singletons.size()) {
        return false;
    }
    for (std::uint32_t i = 0; i < sing_count; ++i) {
        SingletonId sid = kInvalidSingletonId;
        std::uint32_t data_len = 0;
        if (!r.read_pod(&sid) || !r.read_pod(&data_len)) {
            return false;
        }
        SingletonSlot& slot = frame->singletons[i];
        if (sid != slot.singleton_id || data_len != slot.data.size()) {
            return false;
        }
        if (!r.read_bytes(slot.data.data(), data_len)) {
            return false;
        }
        slot.version = next_version();
    }

    FrameHeap& heap = frame->heap;
    std::uint32_t high_water = 0;
    std::uint32_t last_block_size = 0;
    std::uint32_t live_bytes = 0;
    std::uint32_t live_allocs = 0;
    if (!r.read_pod(&high_water) || !r.read_pod(&last_block_size) ||
        !r.read_pod(&live_bytes) || !r.read_pod(&live_allocs) ||
        high_water < kHeapBaseOffset || high_water > heap.bytes.size()) {
        return false;
    }
    if (!r.read_bytes(heap.free_heads.data(), sizeof(heap.free_heads))) {
        return false;
    }
    if (high_water > kHeapBaseOffset &&
        !r.read_bytes(heap.bytes.data() + kHeapBaseOffset, high_water - kHeapBaseOffset)) {
        return false;
    }
    heap.high_water = high_water;
    heap.last_block_size = last_block_size;
    heap.live_bytes = live_bytes;
    heap.live_allocs = live_allocs;
    frame_heap_mark_dirty(&heap);

    std::uint32_t jolt_len = 0;
    if (!r.read_pod(&jolt_len) || jolt_len > r.size - r.pos) {
        return false;
    }
    frame->jolt_state_bytes.resize(jolt_len);
    if (jolt_len > 0 && !r.read_bytes(frame->jolt_state_bytes.data(), jolt_len)) {
        return false;
    }
    frame->jolt_state_version = next_version();
    return r.pos == r.size;
}

Entity frame_create(Frame* frame) {
    if (!frame) {
        return kInvalidEntity;
    }

    std::uint32_t slot = 0;
    if (!frame->free_list.empty()) {
        slot = frame->free_list.back();
        frame->free_list.pop_back();
    } else {
        if (frame->next_slot > frame->max_entities) {
            return kInvalidEntity;
        }
        slot = frame->next_slot++;
    }

    frame->alive[slot] = 1u;
    frame->alive_count += 1u;
    frame->entity_version = next_version();
    return entity_make(slot, frame->generations[slot]);
}

Entity frame_spawn(Frame* frame, PrototypeId proto_id) {
    if (!frame || !frame->schema || proto_id >= frame->schema->prototypes.size()) {
        return kInvalidEntity;
    }
    const Entity e = frame_create(frame);
    if (!entity_is_valid(e)) {
        return kInvalidEntity;
    }
    const PrototypeDef& proto = frame->schema->prototypes[proto_id];
    for (const PrototypeComponent& pc : proto.components) {
        frame_set_raw(frame, e, pc.component_id, pc.bytes.data());
    }
    return e;
}

void frame_destroy(Frame* frame, Entity entity) {
    if (!frame_is_alive(frame, entity)) {
        return;
    }

    const std::uint32_t idx = entity_index(entity);

    for (std::size_t i = 0; i < frame->pools.size(); ++i) {
        SparsePool& pool = frame->pools[i];
        if (idx < pool.sparse.size() && pool.sparse[idx] != kInvalidDenseIndex) {
            frame_remove_raw(frame, entity, static_cast<ComponentId>(i));
        }
    }

    frame->alive[idx] = 0u;
    std::uint16_t next_gen = static_cast<std::uint16_t>((frame->generations[idx] + 1u) & 0x0FFFu);
    if (next_gen == 0) {
        next_gen = 1u;
    }
    frame->generations[idx] = next_gen;
    frame->free_list.push_back(idx);
    if (frame->alive_count > 0) {
        frame->alive_count -= 1u;
    }
    frame->entity_version = next_version();
}

bool frame_is_alive(const Frame* frame, Entity entity) noexcept {
    if (!frame || !entity_is_valid(entity)) {
        return false;
    }
    const std::uint32_t idx = entity_index(entity);
    if (idx >= frame->alive.size() || frame->alive[idx] == 0u) {
        return false;
    }
    return frame->generations[idx] == entity_generation(entity);
}

void* frame_set_raw(Frame* frame, Entity entity, ComponentId cid, const void* value) {
    if (!frame_is_alive(frame, entity) || cid >= frame->pools.size()) {
        return nullptr;
    }

    SparsePool& pool = frame->pools[cid];
    const std::uint32_t idx = entity_index(entity);
    std::uint32_t dense_idx = pool.sparse[idx];
    const bool replacing = (dense_idx != kInvalidDenseIndex);

    if (replacing && frame->schema && frame->schema->components[cid].on_destroy) {
        std::uint8_t* prev_ptr =
            pool.dense_data.data() + static_cast<std::size_t>(dense_idx) * pool.elem_size;
        frame->schema->components[cid].on_destroy(frame, entity, prev_ptr);
    }

    if (!replacing) {
        dense_idx = static_cast<std::uint32_t>(pool.dense_entities.size());
        pool.sparse[idx] = dense_idx;
        pool.dense_entities.push_back(entity);
        pool.dense_data.resize(pool.dense_data.size() + pool.elem_size, 0u);
    }

    std::uint8_t* dst = pool.dense_data.data() + static_cast<std::size_t>(dense_idx) * pool.elem_size;
    if (value) {
        std::memcpy(dst, value, pool.elem_size);
    } else {
        std::memset(dst, 0, pool.elem_size);
    }

    if (frame->schema && frame->schema->components[cid].on_set) {
        frame->schema->components[cid].on_set(frame, entity, dst);
    }

    pool.version = next_version();
    return dst;
}

void frame_remove_raw(Frame* frame, Entity entity, ComponentId cid) {
    if (!frame_is_alive(frame, entity) || cid >= frame->pools.size()) {
        return;
    }

    SparsePool& pool = frame->pools[cid];
    const std::uint32_t idx = entity_index(entity);
    const std::uint32_t dense_idx = pool.sparse[idx];
    if (dense_idx == kInvalidDenseIndex) {
        return;
    }

    if (frame->schema && frame->schema->components[cid].on_destroy) {
        std::uint8_t* comp_ptr =
            pool.dense_data.data() + static_cast<std::size_t>(dense_idx) * pool.elem_size;
        frame->schema->components[cid].on_destroy(frame, entity, comp_ptr);
    }

    const std::uint32_t last_dense = static_cast<std::uint32_t>(pool.dense_entities.size()) - 1u;
    if (dense_idx != last_dense) {
        const Entity moved_entity = pool.dense_entities[last_dense];
        pool.dense_entities[dense_idx] = moved_entity;
        pool.sparse[entity_index(moved_entity)] = dense_idx;
        std::memcpy(pool.dense_data.data() + static_cast<std::size_t>(dense_idx) * pool.elem_size,
                    pool.dense_data.data() + static_cast<std::size_t>(last_dense) * pool.elem_size,
                    pool.elem_size);
    }

    pool.sparse[idx] = kInvalidDenseIndex;
    pool.dense_entities.pop_back();
    pool.dense_data.resize(pool.dense_entities.size() * pool.elem_size);
    pool.version = next_version();
}

bool frame_has_raw(const Frame* frame, Entity entity, ComponentId cid) noexcept {
    if (!frame_is_alive(frame, entity) || cid >= frame->pools.size()) {
        return false;
    }
    return frame->pools[cid].sparse[entity_index(entity)] != kInvalidDenseIndex;
}

void* frame_get_raw(Frame* frame, Entity entity, ComponentId cid) noexcept {
    if (!frame_is_alive(frame, entity) || cid >= frame->pools.size()) {
        return nullptr;
    }
    SparsePool& pool = frame->pools[cid];
    const std::uint32_t dense_idx = pool.sparse[entity_index(entity)];
    if (dense_idx == kInvalidDenseIndex) {
        return nullptr;
    }
    pool.version = next_version();
    return pool.dense_data.data() + static_cast<std::size_t>(dense_idx) * pool.elem_size;
}

const void* frame_get_const_raw(const Frame* frame, Entity entity, ComponentId cid) noexcept {
    if (!frame_is_alive(frame, entity) || cid >= frame->pools.size()) {
        return nullptr;
    }
    const SparsePool& pool = frame->pools[cid];
    const std::uint32_t dense_idx = pool.sparse[entity_index(entity)];
    if (dense_idx == kInvalidDenseIndex) {
        return nullptr;
    }
    return pool.dense_data.data() + static_cast<std::size_t>(dense_idx) * pool.elem_size;
}

void* frame_singleton_raw(Frame* frame, SingletonId sid) noexcept {
    if (!frame || sid >= frame->singletons.size()) {
        return nullptr;
    }
    SingletonSlot& slot = frame->singletons[sid];
    slot.version = next_version();
    return slot.data.data();
}

const void* frame_singleton_const_raw(const Frame* frame, SingletonId sid) noexcept {
    if (!frame || sid >= frame->singletons.size()) {
        return nullptr;
    }
    return frame->singletons[sid].data.data();
}

void frame_mark_pool_dirty(Frame* frame, ComponentId cid) noexcept {
    if (!frame || cid >= frame->pools.size()) {
        return;
    }
    frame->pools[cid].version = next_version();
}

void frame_mark_physics_state_dirty(Frame* frame) noexcept {
    if (!frame) {
        return;
    }
    frame->jolt_state_version = next_version();
}

} // namespace lockstep
