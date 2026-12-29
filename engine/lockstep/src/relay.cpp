#include "lockstep/relay.hpp"

#include <algorithm>

namespace lockstep {
namespace {

RelayPlayerSlot* find_player_by_client(RelayServer* relay, ClientId client_id) noexcept {
    if (!relay || client_id == kInvalidClientId) {
        return nullptr;
    }
    for (RelayPlayerSlot& slot : relay->players) {
        if (slot.active && slot.client_id == client_id) {
            return &slot;
        }
    }
    return nullptr;
}

RelayPlayerSlot* allocate_player_slot(RelayServer* relay, ClientId client_id) noexcept {
    if (!relay) {
        return nullptr;
    }
    const std::uint8_t limit = std::min<std::uint8_t>(relay->config.sim.max_players, kMaxPlayers);
    for (std::uint8_t i = 0; i < limit; ++i) {
        RelayPlayerSlot& slot = relay->players[i];
        if (!slot.active) {
            slot.active = true;
            slot.handshake_complete = true;
            slot.client_id = client_id;
            slot.player_id = i;
            return &slot;
        }
    }
    return nullptr;
}

RelaySpectatorSlot* add_spectator(RelayServer* relay, ClientId client_id) {
    if (!relay) {
        return nullptr;
    }
    for (RelaySpectatorSlot& s : relay->spectators) {
        if (s.active && s.client_id == client_id) {
            return &s;
        }
    }
    for (RelaySpectatorSlot& s : relay->spectators) {
        if (!s.active) {
            s.active = true;
            s.waiting_for_snapshot = false;
            s.client_id = client_id;
            return &s;
        }
    }
    return nullptr;
}

void reset_snapshot_transfer(RelayServer* relay) {
    if (!relay) {
        return;
    }
    relay->snapshot_transfer.in_flight = false;
    relay->snapshot_transfer.request_id = 0;
    relay->snapshot_transfer.provider_player = kInvalidPlayerId;
    relay->snapshot_transfer.snapshot_tick = kInvalidTick;
    relay->snapshot_transfer.total_bytes = 0;
    relay->snapshot_transfer.received_bytes = 0;
    relay->snapshot_transfer.buffer.clear();
    relay->snapshot_transfer.buffered_bundles.clear();
}

bool has_waiting_spectators(const RelayServer* relay) noexcept {
    if (!relay) {
        return false;
    }
    for (const RelaySpectatorSlot& spec : relay->spectators) {
        if (spec.active && spec.waiting_for_snapshot) {
            return true;
        }
    }
    return false;
}

void request_snapshot_if_needed(RelayServer* relay) {
    if (!relay || !relay->match_started || relay->snapshot_transfer.in_flight ||
        !has_waiting_spectators(relay)) {
        return;
    }

    for (const RelayPlayerSlot& slot : relay->players) {
        if (slot.active && slot.handshake_complete) {
            RelaySnapshotTransfer& xfer = relay->snapshot_transfer;
            xfer.in_flight = true;
            xfer.request_id = relay->next_snapshot_request_id++;
            xfer.provider_player = slot.player_id;
            xfer.snapshot_tick = kInvalidTick;
            xfer.total_bytes = 0;
            xfer.received_bytes = 0;
            xfer.buffer.clear();
            xfer.buffered_bundles.clear();

            ServerSnapshotRequestMsg req{};
            req.request_id = xfer.request_id;
            req.min_tick = (relay->next_confirm_tick > 1) ? (relay->next_confirm_tick - 1u) : 0u;
            wire_write_server_snapshot_request(&relay->tx_scratch, req);
            gns_server_send(&relay->gns, slot.client_id, relay->tx_scratch, SendMode::Reliable);
            return;
        }
    }
}

void broadcast_to_all(RelayServer* relay, std::span<const std::uint8_t> payload, SendMode mode) {
    if (!relay || payload.empty()) {
        return;
    }
    for (const RelayPlayerSlot& slot : relay->players) {
        if (slot.active && slot.handshake_complete) {
            gns_server_send(&relay->gns, slot.client_id, payload, mode);
        }
    }
    for (const RelaySpectatorSlot& spec : relay->spectators) {
        if (spec.active && !spec.waiting_for_snapshot) {
            gns_server_send(&relay->gns, spec.client_id, payload, mode);
        }
    }
}

void flush_ready_ticks(RelayServer* relay) {
    if (!relay || !relay->match_started || relay->active_player_mask == 0) {
        return;
    }

    while (true) {
        auto it = relay->pending_ticks.find(relay->next_confirm_tick);
        if (it == relay->pending_ticks.end()) {
            break;
        }
        RelayPendingTick& entry = it->second;
        if ((entry.received_mask & relay->active_player_mask) != relay->active_player_mask) {
            break;
        }

        relay->bundle_scratch.clear();
        for (std::uint8_t p = 0; p < kMaxPlayers; ++p) {
            if ((relay->active_player_mask & (1u << p)) == 0) {
                continue;
            }
            for (const CmdPacket& cmd : entry.per_player_cmds[p]) {
                relay->bundle_scratch.push_back(cmd);
            }
        }

        const Tick confirmed_tick = relay->next_confirm_tick;
        wire_write_server_tick_bundle(
            &relay->tx_scratch, confirmed_tick, relay->active_player_mask, relay->bundle_scratch);
        broadcast_to_all(relay, relay->tx_scratch, SendMode::Reliable);

        if (relay->snapshot_transfer.in_flight) {
            ServerTickBundleMsg buffered{};
            buffered.tick = confirmed_tick;
            buffered.active_player_mask = relay->active_player_mask;
            buffered.cmds = relay->bundle_scratch;
            relay->snapshot_transfer.buffered_bundles.push_back(std::move(buffered));
        }

        if (relay->config.hooks.on_tick_confirmed) {
            relay->config.hooks.on_tick_confirmed(
                relay->config.hooks.user_ctx, confirmed_tick, relay->bundle_scratch);
        }

        relay->pending_ticks.erase(it);
        relay->next_confirm_tick += 1u;
    }
}

void handle_client_hello(RelayServer* relay, ClientId sender, const GnsPacket& pkt) {
    ClientHelloMsg hello{};
    if (!wire_read_client_hello(pkt.payload.data(), pkt.payload.size(), &hello)) {
        return;
    }

    ServerHelloMsg reply{};
    reply.max_players = std::min<std::uint8_t>(relay->config.sim.max_players, kMaxPlayers);
    reply.tick_rate_hz = relay->config.sim.tick_rate_hz;
    reply.input_delay_ticks = relay->config.sim.input_delay_ticks;
    reply.max_rollback_ticks = relay->config.sim.max_rollback_ticks;
    reply.checksum_interval_ticks = relay->config.sim.checksum_interval_ticks;
    reply.initial_seed = relay->config.sim.initial_seed;

    bool ok = (hello.protocol_version == kProtocolVersion);
    if (ok) {
        if (relay->schema_hash == 0) {
            relay->schema_hash = hello.schema_hash;
        } else if (hello.schema_hash != relay->schema_hash) {
            ok = false;
        }
    }
    reply.schema_hash = relay->schema_hash;

    RelaySpectatorSlot* joined_spec = nullptr;
    if (ok && hello.is_spectator) {
        joined_spec = add_spectator(relay, sender);
        if (joined_spec) {
            reply.accepted = true;
            reply.assigned_player_id = kInvalidPlayerId;
        } else {
            ok = false;
        }
    } else if (ok) {
        if (RelayPlayerSlot* existing = find_player_by_client(relay, sender)) {
            reply.accepted = true;
            reply.assigned_player_id = existing->player_id;
        } else if (!relay->match_started) {
            if (RelayPlayerSlot* slot = allocate_player_slot(relay, sender)) {
                reply.accepted = true;
                reply.assigned_player_id = slot->player_id;
                relay->active_player_mask |= (1u << slot->player_id);
                relay->connected_players += 1u;

                if (relay->config.hooks.on_player_connected) {
                    relay->config.hooks.on_player_connected(
                        relay->config.hooks.user_ctx, slot->player_id, sender);
                }
            }
        }
    }

    wire_write_server_hello(&relay->tx_scratch, reply);
    gns_server_send(&relay->gns, sender, relay->tx_scratch, SendMode::Reliable);

    if (reply.accepted && joined_spec && relay->match_started) {
        if (relay->next_confirm_tick == 1) {
            MatchStartMsg start{};
            start.start_tick = 0;
            start.player_count = relay->connected_players;
            start.active_player_mask = relay->active_player_mask;
            start.initial_seed = relay->config.sim.initial_seed;
            wire_write_match_start(&relay->tx_scratch, start);
            gns_server_send(&relay->gns, sender, relay->tx_scratch, SendMode::Reliable);
        } else {
            joined_spec->waiting_for_snapshot = true;
            request_snapshot_if_needed(relay);
        }
    }

    if (reply.accepted && !hello.is_spectator && !relay->match_started &&
        relay->config.auto_start && relay->connected_players >= relay->config.expected_players) {
        relay_start_match(relay);
    }
}

void handle_client_tick_cmds(RelayServer* relay, ClientId sender, const GnsPacket& pkt) {
    RelayPlayerSlot* slot = find_player_by_client(relay, sender);
    if (!slot || !relay->match_started) {
        return;
    }

    ClientTickCmdsMsg msg{};
    if (!wire_read_client_tick_cmds(pkt.payload.data(), pkt.payload.size(), &msg)) {
        return;
    }
    const Tick max_future_window =
        static_cast<Tick>(relay->config.sim.max_rollback_ticks) +
        static_cast<Tick>(relay->config.sim.input_delay_ticks) + 64u;
    if (msg.tick < relay->next_confirm_tick ||
        msg.tick >= relay->next_confirm_tick + max_future_window) {
        return;
    }

    for (CmdPacket& cmd : msg.cmds) {
        cmd.player_id = slot->player_id;
        cmd.tick = msg.tick;
    }

    RelayPendingTick& entry = relay->pending_ticks[msg.tick];
    const std::uint32_t bit = (1u << slot->player_id);
    if ((entry.received_mask & bit) != 0) {
        return;
    }
    entry.received_mask |= bit;
    entry.per_player_cmds[slot->player_id] = std::move(msg.cmds);

    flush_ready_ticks(relay);
}

void handle_client_checksum(RelayServer* relay, ClientId sender, const GnsPacket& pkt) {
    RelayPlayerSlot* slot = find_player_by_client(relay, sender);
    if (!slot || !relay->match_started) {
        return;
    }

    ClientChecksumMsg msg{};
    if (!wire_read_client_checksum(pkt.payload.data(), pkt.payload.size(), &msg)) {
        return;
    }

    RelayChecksumEntry& entry = relay->checksum_table[msg.tick];
    if (!entry.has_reference) {
        entry.has_reference = true;
        entry.reference_player = slot->player_id;
        entry.reference_hash = msg.state_hash;
    } else if (entry.reference_hash != msg.state_hash && !entry.desync_reported) {
        entry.desync_reported = true;
        ServerDesyncMsg notice{};
        notice.tick = msg.tick;
        notice.reference_player = entry.reference_player;
        notice.offending_player = slot->player_id;
        notice.expected_hash = entry.reference_hash;
        notice.actual_hash = msg.state_hash;

        wire_write_server_desync(&relay->tx_scratch, notice);
        broadcast_to_all(relay, relay->tx_scratch, SendMode::Reliable);

        if (relay->config.hooks.on_desync) {
            relay->config.hooks.on_desync(relay->config.hooks.user_ctx, &notice);
        }
    }

    while (relay->checksum_table.size() > 64) {
        relay->checksum_table.erase(relay->checksum_table.begin());
    }
}

void handle_client_snapshot_chunk(RelayServer* relay, ClientId sender, const GnsPacket& pkt) {
    RelayPlayerSlot* slot = find_player_by_client(relay, sender);
    RelaySnapshotTransfer& xfer = relay->snapshot_transfer;
    if (!slot || !xfer.in_flight || slot->player_id != xfer.provider_player) {
        return;
    }

    SnapshotChunkMsg msg{};
    if (!wire_read_snapshot_chunk(
            pkt.payload.data(), pkt.payload.size(), PacketKind::ClientSnapshotChunk, &msg)) {
        return;
    }
    if (msg.request_id != xfer.request_id) {
        return;
    }

    if (xfer.buffer.empty()) {
        xfer.snapshot_tick = msg.snapshot_tick;
        xfer.total_bytes = msg.total_bytes;
        xfer.received_bytes = 0;
        xfer.buffer.assign(msg.total_bytes, 0u);
    } else if (msg.snapshot_tick != xfer.snapshot_tick || msg.total_bytes != xfer.total_bytes) {
        return;
    }

    if (!msg.data.empty()) {
        std::memcpy(xfer.buffer.data() + msg.chunk_offset, msg.data.data(), msg.data.size());
        xfer.received_bytes += static_cast<std::uint32_t>(msg.data.size());
    }

    if (xfer.received_bytes < xfer.total_bytes) {
        return;
    }

    MatchStartMsg start{};
    start.start_tick = xfer.snapshot_tick;
    start.player_count = relay->connected_players;
    start.active_player_mask = relay->active_player_mask;
    start.initial_seed = relay->config.sim.initial_seed;

    for (RelaySpectatorSlot& spec : relay->spectators) {
        if (!spec.active || !spec.waiting_for_snapshot) {
            continue;
        }

        wire_write_match_start(&relay->tx_scratch, start);
        gns_server_send(&relay->gns, spec.client_id, relay->tx_scratch, SendMode::Reliable);

        std::uint32_t offset = 0;
        while (offset < xfer.total_bytes) {
            const std::uint32_t chunk_len =
                std::min<std::uint32_t>(kSnapshotChunkBytes, xfer.total_bytes - offset);
            wire_write_snapshot_chunk(
                &relay->tx_scratch,
                PacketKind::ServerSnapshotChunk,
                0,
                xfer.snapshot_tick,
                xfer.total_bytes,
                offset,
                std::span<const std::uint8_t>(xfer.buffer.data() + offset, chunk_len));
            gns_server_send(&relay->gns, spec.client_id, relay->tx_scratch, SendMode::Reliable);
            offset += chunk_len;
        }

        for (const ServerTickBundleMsg& bundle : xfer.buffered_bundles) {
            if (bundle.tick > xfer.snapshot_tick) {
                wire_write_server_tick_bundle(
                    &relay->tx_scratch, bundle.tick, bundle.active_player_mask, bundle.cmds);
                gns_server_send(&relay->gns, spec.client_id, relay->tx_scratch, SendMode::Reliable);
            }
        }

        spec.waiting_for_snapshot = false;
    }

    reset_snapshot_transfer(relay);
}

void handle_disconnects(RelayServer* relay) {
    if (!relay) {
        return;
    }
    for (ClientId disc_id : relay->gns.disconnected_clients) {
        if (RelayPlayerSlot* slot = find_player_by_client(relay, disc_id)) {
            const PlayerId pid = slot->player_id;
            slot->active = false;
            slot->handshake_complete = false;
            slot->client_id = kInvalidClientId;
            relay->active_player_mask &= ~(1u << pid);
            if (relay->connected_players > 0) {
                relay->connected_players -= 1u;
            }
            if (relay->snapshot_transfer.in_flight &&
                relay->snapshot_transfer.provider_player == pid) {
                reset_snapshot_transfer(relay);
            }
            if (relay->config.hooks.on_player_disconnected) {
                relay->config.hooks.on_player_disconnected(relay->config.hooks.user_ctx, pid, disc_id);
            }
        }
        for (RelaySpectatorSlot& spec : relay->spectators) {
            if (spec.active && spec.client_id == disc_id) {
                spec.active = false;
                spec.waiting_for_snapshot = false;
                spec.client_id = kInvalidClientId;
            }
        }
    }
    relay->gns.disconnected_clients.clear();

    if (relay->match_started && relay->connected_players == 0 && relay->active_player_mask == 0) {
        relay->match_started = false;
        relay->next_confirm_tick = 1;
        relay->pending_ticks.clear();
        relay->checksum_table.clear();
        reset_snapshot_transfer(relay);
        relay->schema_hash = relay->config.expected_schema_hash;
        return;
    }

    request_snapshot_if_needed(relay);
    flush_ready_ticks(relay);
}

} // namespace

bool relay_init(RelayServer* relay, RelayConfig config, std::string* error_out) {
    if (!relay) {
        return false;
    }
    if (!gns_server_init(&relay->gns, config.net, error_out)) {
        return false;
    }

    relay->config = config;
    relay->schema_hash = config.expected_schema_hash;
    relay->match_started = false;
    relay->next_confirm_tick = 1;
    relay->active_player_mask = 0;
    relay->connected_players = 0;
    for (std::uint8_t i = 0; i < kMaxPlayers; ++i) {
        relay->players[i] = {};
        relay->players[i].player_id = i;
    }
    relay->spectators.clear();
    relay->spectators.resize(config.max_spectators);
    relay->pending_ticks.clear();
    relay->checksum_table.clear();
    relay->next_snapshot_request_id = 1;
    reset_snapshot_transfer(relay);
    relay->rx_scratch.clear();
    relay->tx_scratch.clear();
    relay->bundle_scratch.clear();
    relay->initialized = true;
    return true;
}

void relay_shutdown(RelayServer* relay) {
    if (!relay || !relay->initialized) {
        return;
    }
    gns_server_shutdown(&relay->gns);
    relay->spectators.clear();
    relay->pending_ticks.clear();
    relay->checksum_table.clear();
    reset_snapshot_transfer(relay);
    relay->rx_scratch.clear();
    relay->tx_scratch.clear();
    relay->bundle_scratch.clear();
    relay->match_started = false;
    relay->initialized = false;
}

bool relay_start_match(RelayServer* relay) {
    if (!relay || !relay->initialized || relay->match_started || relay->active_player_mask == 0) {
        return false;
    }
    relay->match_started = true;
    relay->next_confirm_tick = 1;

    // Pre-populate empty inputs for initial input-delay ticks [1 .. input_delay_ticks]
    // so peers can immediately confirm lead-in ticks without waiting for a round-trip.
    const std::uint8_t delay = relay->config.sim.input_delay_ticks;
    for (Tick t = 1; t <= delay; ++t) {
        RelayPendingTick& entry = relay->pending_ticks[t];
        entry.received_mask = relay->active_player_mask;
    }

    MatchStartMsg msg{};
    msg.start_tick = 0;
    msg.player_count = relay->connected_players;
    msg.active_player_mask = relay->active_player_mask;
    msg.initial_seed = relay->config.sim.initial_seed;

    wire_write_match_start(&relay->tx_scratch, msg);
    broadcast_to_all(relay, relay->tx_scratch, SendMode::Reliable);

    if (relay->config.hooks.on_match_started) {
        relay->config.hooks.on_match_started(relay->config.hooks.user_ctx, &msg);
    }

    flush_ready_ticks(relay);
    return true;
}

void relay_poll(RelayServer* relay) {
    if (!relay || !relay->initialized) {
        return;
    }

    gns_server_poll(&relay->gns);
    handle_disconnects(relay);

    relay->rx_scratch.clear();
    gns_server_receive(&relay->gns, &relay->rx_scratch, 256);
    for (const GnsPacket& pkt : relay->rx_scratch) {
        switch (wire_peek_kind(pkt.payload.data(), pkt.payload.size())) {
        case PacketKind::ClientHello:
            handle_client_hello(relay, pkt.sender, pkt);
            break;
        case PacketKind::ClientTickCmds:
            handle_client_tick_cmds(relay, pkt.sender, pkt);
            break;
        case PacketKind::ClientChecksum:
            handle_client_checksum(relay, pkt.sender, pkt);
            break;
        case PacketKind::ClientSnapshotChunk:
            handle_client_snapshot_chunk(relay, pkt.sender, pkt);
            break;
        default:
            break;
        }
    }
}

} // namespace lockstep
