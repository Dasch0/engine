#pragma once

#include "lockstep/frame.hpp"
#include "lockstep/gns.hpp"
#include "lockstep/physics.hpp"
#include "lockstep/protocol.hpp"
#include "lockstep/types.hpp"

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace lockstep {

/// Deterministic simulation system callback executed in registration order every tick.
/// `is_resimulating` is true during rollback replay ticks so cosmetic/audio triggers can be skipped.
using SimSystemFn = void (*)(void* user_ctx,
                             Frame* frame,
                             std::span<const CmdPacket> tick_cmds,
                             double fixed_dt,
                             bool is_resimulating);

struct SimSystem {
    std::string name;
    SimSystemFn fn = nullptr;
    void* user_ctx = nullptr;
};

struct WorldHooks {
    void* user_ctx = nullptr;

    /// Called once when the match begins (tick 0) to spawn initial map/units into the base Frame.
    void (*on_init_frame)(void* user_ctx, Frame* frame) = nullptr;

    /// Called once the online handshake succeeds and PlayerId is assigned.
    void (*on_connected)(void* user_ctx, PlayerId local_player_id) = nullptr;

    /// Called if the relay rejects ClientHello (e.g., schema/protocol mismatch or room full).
    void (*on_handshake_rejected)(void* user_ctx, const ServerHelloMsg* msg) = nullptr;

    /// Called when the GNS connection drops in Online/Spectator mode.
    void (*on_disconnected)(void* user_ctx) = nullptr;

    /// Called when the relay broadcasts MatchStart (or immediately on world_start in Offline mode).
    void (*on_match_started)(void* user_ctx, const MatchStartMsg* msg) = nullptr;

    /// Called whenever a tick becomes relay-confirmed and immutable (ideal for confirmed audio/VFX/replay).
    void (*on_tick_verified)(void* user_ctx, const Frame* verified_frame) = nullptr;

    /// Called after a full mid-match snapshot is loaded (late-joining spectator or manual load).
    void (*on_snapshot_loaded)(void* user_ctx, Tick snapshot_tick) = nullptr;

    /// Called if the relay detects a cross-peer checksum mismatch.
    void (*on_desync)(void* user_ctx, const ServerDesyncMsg* msg) = nullptr;
};

struct WorldConfig {
    SimConfig sim = {};
    PhysicsConfig physics = {};
    SessionMode mode = SessionMode::Offline;
    GnsClientConfig net = {};
    WorldHooks hooks = {};
    std::uint32_t max_steps_per_update = 8;
};

struct WorldStats {
    Tick current_tick = 0;
    Tick verified_tick = 0;
    std::uint64_t rollback_count = 0;
    std::uint64_t misprediction_count = 0;
    std::uint32_t last_rollback_depth = 0;
    std::uint64_t last_checksum = 0;
    std::uint32_t heap_used_bytes = 0;
    bool stalled = false;
    bool desync_detected = false;
};

struct PendingSnapshotDownload {
    bool active = false;
    Tick snapshot_tick = kInvalidTick;
    std::uint32_t total_bytes = 0;
    std::uint32_t received_bytes = 0;
    std::vector<std::uint8_t> buffer;
};

/// Unified lockstep deterministic ECS, Jolt Physics world, and GNS rollback session.
/// Owns GnsClient, PhysicsWorld, declarative Schema, deterministic systems, and Frame ring buffer.
struct World {
    World() = default;
    World(const World&) = delete;
    World& operator=(const World&) = delete;
    World(World&&) = delete;
    World& operator=(World&&) = delete;

    WorldConfig config = {};
    GnsClient gns = {};
    PhysicsWorld physics = {};
    Schema schema = {};
    std::vector<SimSystem> systems;

    bool initialized = false;
    bool started = false;
    bool handshake_sent = false;
    bool handshake_accepted = false;
    bool handshake_rejected = false;
    bool match_started = false;
    bool awaiting_snapshot = false;

    PlayerId local_player_id = kInvalidPlayerId;
    std::uint32_t active_player_mask = 0;
    Tick current_tick = 0;
    Tick verified_tick = 0;
    Tick last_sent_input_tick = 0;
    double accumulator = 0.0;

    Frame verified_frame = {};
    std::vector<Frame> frame_ring;

    std::vector<CmdPacket> queued_local_cmds;
    std::map<Tick, std::vector<CmdPacket>> local_cmds;
    std::map<Tick, std::vector<CmdPacket>> simulated_cmds;
    std::map<Tick, std::vector<CmdPacket>> confirmed_cmds;

    bool has_pending_snapshot_request = false;
    ServerSnapshotRequestMsg pending_snapshot_request = {};
    PendingSnapshotDownload incoming_snapshot = {};
    MatchStartMsg pending_match_start = {};

    std::vector<GnsPacket> rx_scratch;
    std::vector<std::uint8_t> tx_scratch;
    WorldStats stats = {};
};

// -----------------------------------------------------------------------------
// World Lifecycle & Declarative Registration
// -----------------------------------------------------------------------------

bool world_init(World* world, WorldConfig config, std::string* error_out = nullptr);
void world_shutdown(World* world);

bool world_add_system(World* world, const char* name, SimSystemFn fn, void* user_ctx = nullptr);

BodyPresetId world_register_body_preset(World* world,
                                        const char* name,
                                        const JPH::BodyCreationSettings& settings);
BodyPresetId world_find_body_preset(const World* world, const char* name) noexcept;

/// Finalizes the schema, allocates per-frame storage, and starts the session.
/// In Offline mode the match begins immediately at tick 0; in Online/Spectator mode
/// the GNS handshake starts automatically during world_step.
bool world_start(World* world);

/// Queues a sparse local player command for the next outgoing input tick (`current_tick + 1 + input_delay`).
bool world_submit_cmd(World* world, CmdPacket cmd);

/// Polls GNS, reconciles confirmed TickBundles (rolling back and re-simulating on misprediction),
/// and advances fixed-timestep ticks according to `real_dt`.
void world_step(World* world, double real_dt);

/// Forces a single fixed-timestep tick (useful for deterministic headless stepping).
bool world_step_one_tick(World* world);

/// Steps one Offline tick directly with `cmds`, preserving each packet's `player_id`
/// and bypassing the per-client `kMaxCmdsPerTickMessage` submission cap.
bool world_step_offline_cmds(World* world, std::span<const CmdPacket> cmds);

/// Serializes the latest relay-verified Frame (ECS + FrameHeap + Jolt state) into `out_bytes`.
bool world_save_snapshot(const World* world,
                         std::vector<std::uint8_t>* out_bytes,
                         Tick* out_tick = nullptr);

/// Restores the World and live Jolt Physics from a serialized snapshot blob, jumping directly
/// to that snapshot's tick without replaying from tick 0.
bool world_load_snapshot(World* world, std::span<const std::uint8_t> bytes);

// -----------------------------------------------------------------------------
// Read-Only Frame Access for Rendering & Interpolation
// -----------------------------------------------------------------------------

const Frame* world_current_frame(const World* world) noexcept;
const Frame* world_previous_frame(const World* world) noexcept;
const Frame* world_verified_frame(const World* world) noexcept;
double world_render_alpha(const World* world) noexcept;
WorldStats world_stats(const World* world) noexcept;

// -----------------------------------------------------------------------------
// Typed Declarative Schema Wrappers on World
// -----------------------------------------------------------------------------

template <typename T>
inline ComponentId world_register_component(World* world,
                                            const char* name,
                                            ComponentDestroyFn on_destroy = nullptr,
                                            ComponentSetFn on_set = nullptr) {
    if (!world || !world->initialized || world->started) {
        return kInvalidComponentId;
    }
    return schema_register_component<T>(&world->schema, name, on_destroy, on_set);
}

template <typename T>
inline SingletonId world_register_singleton(World* world,
                                            const char* name,
                                            const T& initial = T{}) {
    if (!world || !world->initialized || world->started) {
        return kInvalidSingletonId;
    }
    return schema_register_singleton<T>(&world->schema, name, initial);
}

inline PrototypeId world_begin_prototype(World* world, const char* name) {
    if (!world || !world->initialized || world->started) {
        return kInvalidPrototypeId;
    }
    return schema_begin_prototype(&world->schema, name);
}

template <typename T>
inline bool world_prototype_set(World* world, PrototypeId proto_id, const T& value) {
    if (!world || !world->initialized || world->started) {
        return false;
    }
    return schema_prototype_set<T>(&world->schema, proto_id, value);
}

inline PrototypeId world_find_prototype(const World* world, const char* name) noexcept {
    if (!world) {
        return kInvalidPrototypeId;
    }
    return schema_find_prototype(&world->schema, name);
}

} // namespace lockstep
