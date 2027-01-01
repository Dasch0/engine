#include "lockstep/world.hpp"

#include <algorithm>

namespace lockstep {
namespace {

bool cmd_list_equal(const std::vector<CmdPacket>& a, const std::vector<CmdPacket>& b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!cmd_packet_equal(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

Frame* ring_slot_mut(World* world, Tick tick) noexcept {
    if (!world || world->frame_ring.empty()) {
        return nullptr;
    }
    return &world->frame_ring[tick % world->frame_ring.size()];
}

const Frame* ring_slot_const(const World* world, Tick tick) noexcept {
    if (!world || world->frame_ring.empty()) {
        return nullptr;
    }
    const Frame& f = world->frame_ring[tick % world->frame_ring.size()];
    return (f.tick == tick) ? &f : nullptr;
}

const Frame* find_saved_frame_const(const World* world, Tick tick) noexcept {
    if (!world) {
        return nullptr;
    }
    if (tick == world->verified_tick && world->verified_frame.tick == tick) {
        return &world->verified_frame;
    }
    return ring_slot_const(world, tick);
}

void bind_live_physics_slot(World* world, Frame* live_slot) noexcept {
    for (Frame& f : world->frame_ring) {
        f.physics = nullptr;
    }
    world->verified_frame.physics = nullptr;
    if (live_slot) {
        live_slot->physics = &world->physics;
    }
}

void execute_systems(World* world,
                     Frame* frame,
                     std::span<const CmdPacket> cmds,
                     bool is_resimulating) {
    const double dt = fixed_dt(world->config.sim);
    for (const SimSystem& sys : world->systems) {
        if (sys.fn) {
            sys.fn(sys.user_ctx, frame, cmds, dt, is_resimulating);
        }
    }
    physics_step_and_sync(&world->physics, frame, dt);
}

void upload_verified_snapshot(World* world, std::uint32_t request_id) {
    if (!world || world->config.mode != SessionMode::Online) {
        return;
    }

    std::vector<std::uint8_t> blob;
    Tick snap_tick = 0;
    if (!world_save_snapshot(world, &blob, &snap_tick) || blob.empty() ||
        blob.size() > kMaxSnapshotBytes) {
        return;
    }

    const auto total_bytes = static_cast<std::uint32_t>(blob.size());
    std::uint32_t offset = 0;
    while (offset < total_bytes) {
        const std::uint32_t chunk_len =
            std::min<std::uint32_t>(kSnapshotChunkBytes, total_bytes - offset);
        wire_write_snapshot_chunk(
            &world->tx_scratch,
            PacketKind::ClientSnapshotChunk,
            request_id,
            snap_tick,
            total_bytes,
            offset,
            std::span<const std::uint8_t>(blob.data() + offset, chunk_len));
        gns_client_send(&world->gns, world->tx_scratch, SendMode::Reliable);
        offset += chunk_len;
    }
}

void finalize_verified_tick(World* world, Tick tick) {
    const Frame* slot = ring_slot_const(world, tick);
    if (!slot) {
        return;
    }

    world->verified_tick = tick;
    frame_copy(&world->verified_frame, slot);

    const std::uint64_t h = frame_hash(&world->verified_frame);
    world->stats.last_checksum = h;

    if (world->config.mode == SessionMode::Online &&
        world->config.sim.checksum_interval_ticks > 0 &&
        (tick % world->config.sim.checksum_interval_ticks) == 0) {
        ClientChecksumMsg chk{};
        chk.player_id = world->local_player_id;
        chk.tick = tick;
        chk.state_hash = h;
        wire_write_client_checksum(&world->tx_scratch, chk);
        gns_client_send(&world->gns, world->tx_scratch, SendMode::Unreliable);
    }

    if (world->config.hooks.on_tick_verified) {
        world->config.hooks.on_tick_verified(world->config.hooks.user_ctx, &world->verified_frame);
    }

    while (!world->confirmed_cmds.empty() && world->confirmed_cmds.begin()->first <= tick) {
        world->confirmed_cmds.erase(world->confirmed_cmds.begin());
    }
    while (!world->simulated_cmds.empty() && world->simulated_cmds.begin()->first <= tick) {
        world->simulated_cmds.erase(world->simulated_cmds.begin());
    }
    while (!world->local_cmds.empty() && world->local_cmds.begin()->first <= tick) {
        world->local_cmds.erase(world->local_cmds.begin());
    }

    if (world->has_pending_snapshot_request && tick >= world->pending_snapshot_request.min_tick) {
        const std::uint32_t req_id = world->pending_snapshot_request.request_id;
        world->has_pending_snapshot_request = false;
        upload_verified_snapshot(world, req_id);
    }
}

void initialize_match_tick_zero(World* world, std::uint64_t seed) {
    world->current_tick = 0;
    world->verified_tick = 0;
    world->last_sent_input_tick = world->config.sim.input_delay_ticks;
    world->accumulator = 0.0;
    world->queued_local_cmds.clear();
    world->local_cmds.clear();
    world->simulated_cmds.clear();
    world->confirmed_cmds.clear();
    world->stats = {};

    physics_clear_bodies(&world->physics);

    Frame* base = ring_slot_mut(world, 0);
    frame_reset(base, seed);
    base->tick = 0;
    bind_live_physics_slot(world, base);

    if (world->config.hooks.on_init_frame) {
        world->config.hooks.on_init_frame(world->config.hooks.user_ctx, base);
    }

    physics_save_to_frame(&world->physics, base);
    frame_copy(&world->verified_frame, base);
}

void rollback_and_resimulate(World* world, Tick first_mismatch_tick) {
    if (!world || first_mismatch_tick == 0 || first_mismatch_tick > world->current_tick) {
        return;
    }

    const Tick base_tick = first_mismatch_tick - 1u;
    const Frame* base_frame = find_saved_frame_const(world, base_tick);
    if (!base_frame) {
        return;
    }

    Frame* base_slot = ring_slot_mut(world, base_tick);
    if (base_slot != base_frame) {
        frame_copy(base_slot, base_frame);
    }

    if (!physics_restore_from_frame(&world->physics, base_slot)) {
        world->stats.desync_detected = true;
        return;
    }

    world->stats.rollback_count += 1u;
    world->stats.misprediction_count += 1u;
    world->stats.last_rollback_depth = world->current_tick - base_tick;

    const std::vector<CmdPacket> empty_cmds;
    for (Tick s = first_mismatch_tick; s <= world->current_tick; ++s) {
        const Frame* prev = ring_slot_const(world, s - 1u);
        Frame* dst = ring_slot_mut(world, s);
        frame_copy(dst, prev);
        dst->tick = s;
        bind_live_physics_slot(world, dst);

        const auto conf_it = world->confirmed_cmds.find(s);
        const bool is_confirmed = (conf_it != world->confirmed_cmds.end());

        const std::vector<CmdPacket>* cmds_to_run = &empty_cmds;
        if (is_confirmed) {
            cmds_to_run = &conf_it->second;
        } else if (const auto loc_it = world->local_cmds.find(s); loc_it != world->local_cmds.end()) {
            cmds_to_run = &loc_it->second;
        }

        world->simulated_cmds[s] = *cmds_to_run;
        execute_systems(world, dst, *cmds_to_run, true);

        if (is_confirmed && s == world->verified_tick + 1u) {
            finalize_verified_tick(world, s);
        }
    }
}

void reconcile_confirmed_ticks(World* world) {
    if (!world || !world->match_started || world->config.mode == SessionMode::Offline) {
        return;
    }

    while (true) {
        const Tick next_verify = world->verified_tick + 1u;
        if (next_verify > world->current_tick) {
            break;
        }
        const auto conf_it = world->confirmed_cmds.find(next_verify);
        if (conf_it == world->confirmed_cmds.end()) {
            break;
        }

        const auto sim_it = world->simulated_cmds.find(next_verify);
        const bool matched =
            (sim_it != world->simulated_cmds.end()) && cmd_list_equal(sim_it->second, conf_it->second);

        if (matched) {
            finalize_verified_tick(world, next_verify);
        } else {
            rollback_and_resimulate(world, next_verify);
            break;
        }
    }
}

void poll_network(World* world) {
    if (!world || world->config.mode == SessionMode::Offline) {
        return;
    }

    gns_client_poll(&world->gns);
    if (world->gns.disconnected) {
        world->gns.disconnected = false;
        world->handshake_sent = false;
        world->handshake_accepted = false;
        world->handshake_rejected = false;
        world->match_started = false;
        world->awaiting_snapshot = false;
        world->has_pending_snapshot_request = false;
        world->incoming_snapshot = {};
        if (world->config.hooks.on_disconnected) {
            world->config.hooks.on_disconnected(world->config.hooks.user_ctx);
        }
        return;
    }

    if (world->gns.connected && !world->handshake_sent) {
        ClientHelloMsg hello{};
        hello.protocol_version = kProtocolVersion;
        hello.schema_hash = world->schema.schema_hash;
        hello.is_spectator = (world->config.mode == SessionMode::Spectator);
        wire_write_client_hello(&world->tx_scratch, hello);
        if (gns_client_send(&world->gns, world->tx_scratch, SendMode::Reliable)) {
            world->handshake_sent = true;
        }
    }

    world->rx_scratch.clear();
    gns_client_receive(&world->gns, &world->rx_scratch, 256);

    for (const GnsPacket& pkt : world->rx_scratch) {
        switch (wire_peek_kind(pkt.payload.data(), pkt.payload.size())) {
        case PacketKind::ServerHello: {
            ServerHelloMsg msg{};
            if (wire_read_server_hello(pkt.payload.data(), pkt.payload.size(), &msg)) {
                if (msg.accepted) {
                    world->handshake_accepted = true;
                    world->handshake_rejected = false;
                    world->local_player_id = msg.assigned_player_id;
                    world->config.sim.tick_rate_hz = msg.tick_rate_hz;
                    world->config.sim.input_delay_ticks = msg.input_delay_ticks;
                    world->config.sim.max_rollback_ticks = msg.max_rollback_ticks;
                    world->config.sim.checksum_interval_ticks = msg.checksum_interval_ticks;
                    world->config.sim.initial_seed = msg.initial_seed;

                    const std::size_t required_ring =
                        static_cast<std::size_t>(world->config.sim.max_rollback_ticks) + 4u;
                    if (world->frame_ring.size() < required_ring) {
                        world->frame_ring.resize(required_ring);
                        for (Frame& f : world->frame_ring) {
                            frame_init(&f, &world->schema, world->config.sim);
                        }
                    }

                    if (world->config.hooks.on_connected) {
                        world->config.hooks.on_connected(world->config.hooks.user_ctx,
                                                         world->local_player_id);
                    }
                } else {
                    world->handshake_accepted = false;
                    world->handshake_rejected = true;
                    if (world->config.hooks.on_handshake_rejected) {
                        world->config.hooks.on_handshake_rejected(world->config.hooks.user_ctx, &msg);
                    }
                }
            }
            break;
        }
        case PacketKind::MatchStart: {
            MatchStartMsg msg{};
            if (wire_read_match_start(pkt.payload.data(), pkt.payload.size(), &msg)) {
                world->active_player_mask = msg.active_player_mask;
                world->config.sim.initial_seed = msg.initial_seed;
                if (msg.start_tick == 0) {
                    initialize_match_tick_zero(world, msg.initial_seed);
                    world->awaiting_snapshot = false;
                    world->match_started = true;
                    if (world->config.hooks.on_match_started) {
                        world->config.hooks.on_match_started(world->config.hooks.user_ctx, &msg);
                    }
                } else {
                    world->pending_match_start = msg;
                    world->awaiting_snapshot = true;
                    world->incoming_snapshot = {};
                    world->match_started = false;
                }
            }
            break;
        }
        case PacketKind::ServerTickBundle: {
            ServerTickBundleMsg msg{};
            if (wire_read_server_tick_bundle(pkt.payload.data(), pkt.payload.size(), &msg)) {
                world->active_player_mask = msg.active_player_mask;
                if (world->awaiting_snapshot || msg.tick > world->verified_tick) {
                    world->confirmed_cmds[msg.tick] = std::move(msg.cmds);
                }
            }
            break;
        }
        case PacketKind::ServerSnapshotRequest: {
            ServerSnapshotRequestMsg req{};
            if (wire_read_server_snapshot_request(pkt.payload.data(), pkt.payload.size(), &req)) {
                if (world->match_started && world->verified_tick >= req.min_tick) {
                    upload_verified_snapshot(world, req.request_id);
                } else {
                    world->pending_snapshot_request = req;
                    world->has_pending_snapshot_request = true;
                }
            }
            break;
        }
        case PacketKind::ServerSnapshotChunk: {
            SnapshotChunkMsg chunk{};
            if (wire_read_snapshot_chunk(
                    pkt.payload.data(), pkt.payload.size(), PacketKind::ServerSnapshotChunk, &chunk)) {
                PendingSnapshotDownload& dl = world->incoming_snapshot;
                if (!dl.active || dl.snapshot_tick != chunk.snapshot_tick ||
                    dl.total_bytes != chunk.total_bytes) {
                    dl.active = true;
                    dl.snapshot_tick = chunk.snapshot_tick;
                    dl.total_bytes = chunk.total_bytes;
                    dl.received_bytes = 0;
                    dl.buffer.assign(chunk.total_bytes, 0u);
                }
                if (!chunk.data.empty()) {
                    std::memcpy(dl.buffer.data() + chunk.chunk_offset,
                                chunk.data.data(),
                                chunk.data.size());
                    dl.received_bytes += static_cast<std::uint32_t>(chunk.data.size());
                }
                if (dl.received_bytes >= dl.total_bytes) {
                    const bool was_awaiting = world->awaiting_snapshot;
                    if (world_load_snapshot(world, dl.buffer)) {
                        world->awaiting_snapshot = false;
                        if (was_awaiting && world->config.hooks.on_match_started) {
                            world->config.hooks.on_match_started(
                                world->config.hooks.user_ctx, &world->pending_match_start);
                        }
                    }
                    dl = {};
                }
            }
            break;
        }
        case PacketKind::ServerDesync: {
            ServerDesyncMsg msg{};
            if (wire_read_server_desync(pkt.payload.data(), pkt.payload.size(), &msg)) {
                world->stats.desync_detected = true;
                if (world->config.hooks.on_desync) {
                    world->config.hooks.on_desync(world->config.hooks.user_ctx, &msg);
                }
            }
            break;
        }
        default:
            break;
        }
    }
}

void send_local_input_for_tick(World* world, Tick target_tick) {
    if (!world || world->config.mode != SessionMode::Online) {
        return;
    }
    if (target_tick <= world->last_sent_input_tick) {
        return;
    }

    std::vector<CmdPacket> batch;
    batch.swap(world->queued_local_cmds);
    for (CmdPacket& cmd : batch) {
        cmd.tick = target_tick;
        cmd.player_id = world->local_player_id;
    }

    wire_write_client_tick_cmds(&world->tx_scratch, world->local_player_id, target_tick, batch);
    gns_client_send(&world->gns, world->tx_scratch, SendMode::Reliable);

    world->local_cmds[target_tick] = std::move(batch);
    world->last_sent_input_tick = target_tick;
}

void update_telemetry(World* world) noexcept {
    if (!world) {
        return;
    }
    world->stats.current_tick = world->current_tick;
    world->stats.verified_tick = world->verified_tick;
    if (const Frame* cur = world_current_frame(world)) {
        world->stats.heap_used_bytes = cur->heap.live_bytes;
    }
}

} // namespace

bool world_init(World* world, WorldConfig config, std::string* error_out) {
    if (!world) {
        return false;
    }

    const std::uint32_t clamped_entities =
        std::clamp<std::uint32_t>(config.sim.max_entities, 64u, kMaxEntityIndex);
    config.physics.max_bodies = std::max(config.physics.max_bodies, clamped_entities);

    if (!physics_world_init(&world->physics, config.physics)) {
        if (error_out) {
            *error_out = "physics_world_init failed";
        }
        return false;
    }

    GnsClientConfig gns_cfg = config.net;
    if (config.mode == SessionMode::Offline) {
        gns_cfg.server_address = nullptr;
        gns_cfg.server_port = 0;
    }
    if (!gns_client_init(&world->gns, gns_cfg, error_out)) {
        physics_world_shutdown(&world->physics);
        return false;
    }

    world->config = config;
    if (world->config.max_steps_per_update == 0) {
        world->config.max_steps_per_update = 8;
    }

    schema_init(&world->schema);
    // Built-in physics components: SimTransform registered first so prototypes apply it before SimBody.
    schema_register_component<SimTransform>(&world->schema, "lockstep::SimTransform");
    schema_register_component<SimBody>(
        &world->schema, "lockstep::SimBody", &physics_on_sim_body_destroy, &physics_on_sim_body_set);
    world->systems.clear();

    world->started = false;
    world->handshake_sent = false;
    world->handshake_accepted = false;
    world->handshake_rejected = false;
    world->match_started = false;
    world->awaiting_snapshot = false;
    world->has_pending_snapshot_request = false;
    world->pending_snapshot_request = {};
    world->incoming_snapshot = {};
    world->pending_match_start = {};
    world->local_player_id = kInvalidPlayerId;
    world->active_player_mask = 0;
    world->current_tick = 0;
    world->verified_tick = 0;
    world->last_sent_input_tick = 0;
    world->accumulator = 0.0;

    world->frame_ring.clear();
    world->queued_local_cmds.clear();
    world->local_cmds.clear();
    world->simulated_cmds.clear();
    world->confirmed_cmds.clear();
    world->rx_scratch.clear();
    world->tx_scratch.clear();
    world->stats = {};

    world->initialized = true;
    return true;
}

void world_shutdown(World* world) {
    if (!world || !world->initialized) {
        return;
    }
    gns_client_shutdown(&world->gns);
    physics_world_shutdown(&world->physics);
    world->systems.clear();
    world->frame_ring.clear();
    world->verified_frame = {};
    world->queued_local_cmds.clear();
    world->local_cmds.clear();
    world->simulated_cmds.clear();
    world->confirmed_cmds.clear();
    world->rx_scratch.clear();
    world->tx_scratch.clear();
    schema_reset(&world->schema);
    world->started = false;
    world->match_started = false;
    world->awaiting_snapshot = false;
    world->has_pending_snapshot_request = false;
    world->incoming_snapshot = {};
    world->initialized = false;
}

bool world_add_system(World* world, const char* name, SimSystemFn fn, void* user_ctx) {
    if (!world || !world->initialized || !name || !fn) {
        return false;
    }
    SimSystem sys{};
    sys.name = name;
    sys.fn = fn;
    sys.user_ctx = user_ctx;
    world->systems.push_back(std::move(sys));
    return true;
}

BodyPresetId world_register_body_preset(World* world,
                                        const char* name,
                                        const JPH::BodyCreationSettings& settings) {
    if (!world || !world->initialized || world->started) {
        return kInvalidBodyPresetId;
    }
    return physics_register_body_preset(&world->physics, name, settings);
}

BodyPresetId world_find_body_preset(const World* world, const char* name) noexcept {
    if (!world || !world->initialized) {
        return kInvalidBodyPresetId;
    }
    return physics_find_body_preset(&world->physics, name);
}

bool world_start(World* world) {
    if (!world || !world->initialized) {
        return false;
    }
    if (world->started) {
        return true;
    }
    if (!schema_finalize(&world->schema)) {
        return false;
    }

    const std::size_t ring_size = static_cast<std::size_t>(world->config.sim.max_rollback_ticks) + 4u;
    if (!frame_init(&world->verified_frame, &world->schema, world->config.sim)) {
        return false;
    }
    world->frame_ring.clear();
    world->frame_ring.resize(ring_size);
    for (Frame& f : world->frame_ring) {
        if (!frame_init(&f, &world->schema, world->config.sim)) {
            return false;
        }
    }

    world->started = true;

    if (world->config.mode == SessionMode::Offline) {
        world->local_player_id = 0;
        world->active_player_mask = 1u;
        world->handshake_accepted = true;
        initialize_match_tick_zero(world, world->config.sim.initial_seed);
        world->match_started = true;

        if (world->config.hooks.on_match_started) {
            MatchStartMsg start{};
            start.start_tick = 0;
            start.player_count = 1;
            start.active_player_mask = 1u;
            start.initial_seed = world->config.sim.initial_seed;
            world->config.hooks.on_match_started(world->config.hooks.user_ctx, &start);
        }
    }

    update_telemetry(world);
    return true;
}

bool world_submit_cmd(World* world, CmdPacket cmd) {
    if (!world || !world->initialized || world->config.mode == SessionMode::Spectator) {
        return false;
    }
    if (cmd.byte_len > kMaxCmdBytes || world->queued_local_cmds.size() >= kMaxCmdsPerTickMessage) {
        return false;
    }
    world->queued_local_cmds.push_back(cmd);
    return true;
}

bool world_step_one_tick(World* world) {
    if (!world || !world->started || !world->match_started) {
        return false;
    }

    const Tick next_tick = world->current_tick + 1u;

    if (world->config.mode == SessionMode::Spectator) {
        const auto conf_it = world->confirmed_cmds.find(next_tick);
        if (conf_it == world->confirmed_cmds.end()) {
            world->stats.stalled = true;
            update_telemetry(world);
            return false;
        }
        world->stats.stalled = false;

        const Frame* prev = ring_slot_const(world, world->current_tick);
        Frame* dst = ring_slot_mut(world, next_tick);
        frame_copy(dst, prev);
        dst->tick = next_tick;
        bind_live_physics_slot(world, dst);

        execute_systems(world, dst, conf_it->second, false);
        world->current_tick = next_tick;
        finalize_verified_tick(world, next_tick);
        update_telemetry(world);
        return true;
    }

    if (world->config.mode == SessionMode::Online) {
        const Tick target_input_tick = next_tick + world->config.sim.input_delay_ticks;
        send_local_input_for_tick(world, target_input_tick);

        const auto conf_it = world->confirmed_cmds.find(next_tick);
        const bool is_confirmed = (conf_it != world->confirmed_cmds.end());
        const Tick rollback_depth = world->current_tick - world->verified_tick;
        if (!is_confirmed && rollback_depth >= world->config.sim.max_rollback_ticks) {
            world->stats.stalled = true;
            update_telemetry(world);
            return false;
        }
        world->stats.stalled = false;

        const Frame* prev = ring_slot_const(world, world->current_tick);
        Frame* dst = ring_slot_mut(world, next_tick);
        frame_copy(dst, prev);
        dst->tick = next_tick;
        bind_live_physics_slot(world, dst);

        const std::vector<CmdPacket> empty_cmds;
        const std::vector<CmdPacket>* cmds_to_run = &empty_cmds;
        if (is_confirmed) {
            cmds_to_run = &conf_it->second;
        } else if (const auto loc_it = world->local_cmds.find(next_tick);
                   loc_it != world->local_cmds.end()) {
            cmds_to_run = &loc_it->second;
        }

        world->simulated_cmds[next_tick] = *cmds_to_run;
        execute_systems(world, dst, *cmds_to_run, false);
        world->current_tick = next_tick;

        if (is_confirmed && next_tick == world->verified_tick + 1u) {
            finalize_verified_tick(world, next_tick);
        }
        update_telemetry(world);
        return true;
    }

    world->stats.stalled = false;
    std::vector<CmdPacket> batch;
    batch.swap(world->queued_local_cmds);
    for (CmdPacket& cmd : batch) {
        cmd.tick = next_tick;
        cmd.player_id = world->local_player_id;
    }

    const Frame* prev = ring_slot_const(world, world->current_tick);
    Frame* dst = ring_slot_mut(world, next_tick);
    frame_copy(dst, prev);
    dst->tick = next_tick;
    bind_live_physics_slot(world, dst);

    execute_systems(world, dst, batch, false);
    world->current_tick = next_tick;
    finalize_verified_tick(world, next_tick);
    update_telemetry(world);
    return true;
}

bool world_step_offline_cmds(World* world, std::span<const CmdPacket> cmds) {
    if (!world || !world->started || !world->match_started ||
        world->config.mode != SessionMode::Offline) {
        return false;
    }

    const Tick next_tick = world->current_tick + 1u;
    world->stats.stalled = false;

    std::vector<CmdPacket> batch;
    batch.reserve(cmds.size());
    for (CmdPacket cmd : cmds) {
        if (cmd.byte_len > kMaxCmdBytes) {
            continue;
        }
        cmd.tick = next_tick;
        batch.push_back(cmd);
    }

    const Frame* prev = ring_slot_const(world, world->current_tick);
    Frame* dst = ring_slot_mut(world, next_tick);
    frame_copy(dst, prev);
    dst->tick = next_tick;
    bind_live_physics_slot(world, dst);

    execute_systems(world, dst, batch, false);
    world->current_tick = next_tick;
    finalize_verified_tick(world, next_tick);
    update_telemetry(world);
    return true;
}

void world_step(World* world, double real_dt) {
    if (!world || !world->started) {
        return;
    }

    poll_network(world);
    if (!world->match_started) {
        return;
    }

    reconcile_confirmed_ticks(world);

    const double dt = fixed_dt(world->config.sim);
    if (real_dt > 0.0) {
        const double max_frame_dt = dt * static_cast<double>(world->config.max_steps_per_update);
        world->accumulator += std::min(real_dt, max_frame_dt);
    }

    std::uint32_t steps = 0;
    while (world->accumulator >= dt && steps < world->config.max_steps_per_update) {
        if (!world_step_one_tick(world)) {
            world->accumulator = std::min(world->accumulator, dt * 0.99);
            break;
        }
        world->accumulator -= dt;
        ++steps;
    }

    update_telemetry(world);
}

bool world_save_snapshot(const World* world,
                         std::vector<std::uint8_t>* out_bytes,
                         Tick* out_tick) {
    if (!world || !world->started || !world->match_started || !out_bytes) {
        return false;
    }
    if (!frame_serialize(&world->verified_frame, out_bytes)) {
        return false;
    }
    if (out_tick) {
        *out_tick = world->verified_frame.tick;
    }
    return true;
}

bool world_load_snapshot(World* world, std::span<const std::uint8_t> bytes) {
    if (!world || !world->started || bytes.empty()) {
        return false;
    }

    Frame temp{};
    if (!frame_init(&temp, &world->schema, world->config.sim)) {
        return false;
    }
    if (!frame_deserialize(&temp, bytes)) {
        return false;
    }

    const Tick snap_tick = temp.tick;
    Frame* target_slot = ring_slot_mut(world, snap_tick);
    frame_copy(target_slot, &temp);
    frame_copy(&world->verified_frame, &temp);

    if (!physics_restore_from_frame(&world->physics, target_slot)) {
        return false;
    }
    bind_live_physics_slot(world, target_slot);

    world->current_tick = snap_tick;
    world->verified_tick = snap_tick;
    world->last_sent_input_tick = snap_tick + world->config.sim.input_delay_ticks;
    world->accumulator = 0.0;
    world->queued_local_cmds.clear();
    world->local_cmds.clear();
    world->simulated_cmds.clear();
    while (!world->confirmed_cmds.empty() && world->confirmed_cmds.begin()->first <= snap_tick) {
        world->confirmed_cmds.erase(world->confirmed_cmds.begin());
    }

    world->match_started = true;
    world->stats.last_checksum = frame_hash(&world->verified_frame);
    update_telemetry(world);

    if (world->config.hooks.on_snapshot_loaded) {
        world->config.hooks.on_snapshot_loaded(world->config.hooks.user_ctx, snap_tick);
    }
    return true;
}

const Frame* world_current_frame(const World* world) noexcept {
    if (!world || !world->started) {
        return nullptr;
    }
    return ring_slot_const(world, world->current_tick);
}

const Frame* world_previous_frame(const World* world) noexcept {
    if (!world || !world->started) {
        return nullptr;
    }
    const Tick prev_tick = (world->current_tick > 0) ? (world->current_tick - 1u) : 0u;
    const Frame* f = find_saved_frame_const(world, prev_tick);
    return f ? f : world_current_frame(world);
}

const Frame* world_verified_frame(const World* world) noexcept {
    if (!world || !world->started) {
        return nullptr;
    }
    return &world->verified_frame;
}

double world_render_alpha(const World* world) noexcept {
    if (!world || !world->started) {
        return 0.0;
    }
    const double dt = fixed_dt(world->config.sim);
    if (dt <= 0.0) {
        return 0.0;
    }
    return std::clamp(world->accumulator / dt, 0.0, 1.0);
}

WorldStats world_stats(const World* world) noexcept {
    return world ? world->stats : WorldStats{};
}

} // namespace lockstep
