#include "lockstep/protocol.hpp"

#include "lockstep/bitstream.hpp"

#include <algorithm>

namespace lockstep {

PacketKind wire_peek_kind(const std::uint8_t* data, std::size_t len) noexcept {
    if (!data || len < 1) {
        return PacketKind::Invalid;
    }
    const auto raw = data[0];
    if (raw < static_cast<std::uint8_t>(PacketKind::ClientHello) ||
        raw > static_cast<std::uint8_t>(PacketKind::ServerSnapshotChunk)) {
        return PacketKind::Invalid;
    }
    return static_cast<PacketKind>(raw);
}

void wire_write_client_hello(std::vector<std::uint8_t>* out, const ClientHelloMsg& msg) {
    if (!out) {
        return;
    }
    out->clear();
    BitWriter w{};
    bit_writer_init(&w, out, 0);
    bit_write_u32(&w, static_cast<std::uint32_t>(PacketKind::ClientHello), 8);
    bit_write_u32(&w, msg.protocol_version, 16);
    bit_write_u64(&w, msg.schema_hash, 64);
    bit_write_u32(&w, msg.is_spectator ? 1u : 0u, 8);
    bit_writer_flush(&w);
}

bool wire_read_client_hello(const std::uint8_t* data, std::size_t len, ClientHelloMsg* out) noexcept {
    if (!data || !out || wire_peek_kind(data, len) != PacketKind::ClientHello) {
        return false;
    }
    BitReader r{};
    bit_reader_init(&r, data, len);
    (void)bit_read_u32(&r, 8);
    out->protocol_version = static_cast<std::uint16_t>(bit_read_u32(&r, 16));
    out->schema_hash = bit_read_u64(&r, 64);
    out->is_spectator = (bit_read_u32(&r, 8) != 0);
    return !r.underflow;
}

void wire_write_server_hello(std::vector<std::uint8_t>* out, const ServerHelloMsg& msg) {
    if (!out) {
        return;
    }
    out->clear();
    BitWriter w{};
    bit_writer_init(&w, out, 0);
    bit_write_u32(&w, static_cast<std::uint32_t>(PacketKind::ServerHello), 8);
    bit_write_u32(&w, msg.accepted ? 1u : 0u, 8);
    bit_write_u32(&w, msg.assigned_player_id, 8);
    bit_write_u32(&w, msg.max_players, 8);
    bit_write_u32(&w, msg.tick_rate_hz, 32);
    bit_write_u32(&w, msg.input_delay_ticks, 8);
    bit_write_u32(&w, msg.max_rollback_ticks, 8);
    bit_write_u32(&w, msg.checksum_interval_ticks, 16);
    bit_write_u64(&w, msg.initial_seed, 64);
    bit_write_u64(&w, msg.schema_hash, 64);
    bit_writer_flush(&w);
}

bool wire_read_server_hello(const std::uint8_t* data, std::size_t len, ServerHelloMsg* out) noexcept {
    if (!data || !out || wire_peek_kind(data, len) != PacketKind::ServerHello) {
        return false;
    }
    BitReader r{};
    bit_reader_init(&r, data, len);
    (void)bit_read_u32(&r, 8);
    out->accepted = (bit_read_u32(&r, 8) != 0);
    out->assigned_player_id = static_cast<PlayerId>(bit_read_u32(&r, 8));
    out->max_players = static_cast<std::uint8_t>(bit_read_u32(&r, 8));
    out->tick_rate_hz = bit_read_u32(&r, 32);
    out->input_delay_ticks = static_cast<std::uint8_t>(bit_read_u32(&r, 8));
    out->max_rollback_ticks = static_cast<std::uint8_t>(bit_read_u32(&r, 8));
    out->checksum_interval_ticks = static_cast<std::uint16_t>(bit_read_u32(&r, 16));
    out->initial_seed = bit_read_u64(&r, 64);
    out->schema_hash = bit_read_u64(&r, 64);
    return !r.underflow;
}

void wire_write_match_start(std::vector<std::uint8_t>* out, const MatchStartMsg& msg) {
    if (!out) {
        return;
    }
    out->clear();
    BitWriter w{};
    bit_writer_init(&w, out, 0);
    bit_write_u32(&w, static_cast<std::uint32_t>(PacketKind::MatchStart), 8);
    bit_write_u32(&w, msg.start_tick, 32);
    bit_write_u32(&w, msg.player_count, 8);
    bit_write_u32(&w, msg.active_player_mask, 32);
    bit_write_u64(&w, msg.initial_seed, 64);
    bit_writer_flush(&w);
}

bool wire_read_match_start(const std::uint8_t* data, std::size_t len, MatchStartMsg* out) noexcept {
    if (!data || !out || wire_peek_kind(data, len) != PacketKind::MatchStart) {
        return false;
    }
    BitReader r{};
    bit_reader_init(&r, data, len);
    (void)bit_read_u32(&r, 8);
    out->start_tick = bit_read_u32(&r, 32);
    out->player_count = static_cast<std::uint8_t>(bit_read_u32(&r, 8));
    out->active_player_mask = bit_read_u32(&r, 32);
    out->initial_seed = bit_read_u64(&r, 64);
    return !r.underflow;
}

void wire_write_client_tick_cmds(std::vector<std::uint8_t>* out,
                                 PlayerId player_id,
                                 Tick tick,
                                 std::span<const CmdPacket> cmds) {
    if (!out) {
        return;
    }
    out->clear();
    const auto count = static_cast<std::uint16_t>(
        std::min<std::size_t>(cmds.size(), kMaxCmdsPerTickMessage));

    BitWriter w{};
    bit_writer_init(&w, out, 0);
    bit_write_u32(&w, static_cast<std::uint32_t>(PacketKind::ClientTickCmds), 8);
    bit_write_u32(&w, player_id, 8);
    bit_write_u32(&w, tick, 32);
    bit_write_u32(&w, count, 16);
    for (std::uint16_t i = 0; i < count; ++i) {
        const CmdPacket& cmd = cmds[i];
        const auto clen = static_cast<std::uint16_t>(
            std::min<std::size_t>(cmd.byte_len, kMaxCmdBytes));
        bit_write_u32(&w, cmd.cmd_type, 16);
        bit_write_u32(&w, clen, 16);
        if (clen > 0) {
            bit_write_bytes(&w, cmd.bytes, clen);
        }
    }
    bit_writer_flush(&w);
}

bool wire_read_client_tick_cmds(const std::uint8_t* data,
                                std::size_t len,
                                ClientTickCmdsMsg* out) {
    if (!data || !out || wire_peek_kind(data, len) != PacketKind::ClientTickCmds) {
        return false;
    }
    out->cmds.clear();

    BitReader r{};
    bit_reader_init(&r, data, len);
    (void)bit_read_u32(&r, 8);
    out->player_id = static_cast<PlayerId>(bit_read_u32(&r, 8));
    out->tick = bit_read_u32(&r, 32);
    const auto count = static_cast<std::uint16_t>(bit_read_u32(&r, 16));
    if (count > kMaxCmdsPerTickMessage) {
        return false;
    }
    out->cmds.reserve(count);
    for (std::uint16_t i = 0; i < count; ++i) {
        CmdPacket cmd{};
        cmd.tick = out->tick;
        cmd.player_id = out->player_id;
        cmd.cmd_type = static_cast<std::uint16_t>(bit_read_u32(&r, 16));
        cmd.byte_len = static_cast<std::uint16_t>(bit_read_u32(&r, 16));
        if (cmd.byte_len > kMaxCmdBytes) {
            return false;
        }
        if (cmd.byte_len > 0) {
            bit_read_bytes(&r, cmd.bytes, cmd.byte_len);
        }
        if (r.underflow) {
            return false;
        }
        out->cmds.push_back(cmd);
    }
    return !r.underflow;
}

void wire_write_server_tick_bundle(std::vector<std::uint8_t>* out,
                                   Tick tick,
                                   std::uint32_t active_player_mask,
                                   std::span<const CmdPacket> cmds) {
    if (!out) {
        return;
    }
    out->clear();
    const auto count = static_cast<std::uint16_t>(
        std::min<std::size_t>(cmds.size(), static_cast<std::size_t>(kMaxCmdsPerTickMessage) * kMaxPlayers));

    BitWriter w{};
    bit_writer_init(&w, out, 0);
    bit_write_u32(&w, static_cast<std::uint32_t>(PacketKind::ServerTickBundle), 8);
    bit_write_u32(&w, tick, 32);
    bit_write_u32(&w, active_player_mask, 32);
    bit_write_u32(&w, count, 16);
    for (std::uint16_t i = 0; i < count; ++i) {
        const CmdPacket& cmd = cmds[i];
        const auto clen = static_cast<std::uint16_t>(
            std::min<std::size_t>(cmd.byte_len, kMaxCmdBytes));
        bit_write_u32(&w, cmd.player_id, 8);
        bit_write_u32(&w, cmd.cmd_type, 16);
        bit_write_u32(&w, clen, 16);
        if (clen > 0) {
            bit_write_bytes(&w, cmd.bytes, clen);
        }
    }
    bit_writer_flush(&w);
}

bool wire_read_server_tick_bundle(const std::uint8_t* data,
                                  std::size_t len,
                                  ServerTickBundleMsg* out) {
    if (!data || !out || wire_peek_kind(data, len) != PacketKind::ServerTickBundle) {
        return false;
    }
    out->cmds.clear();

    BitReader r{};
    bit_reader_init(&r, data, len);
    (void)bit_read_u32(&r, 8);
    out->tick = bit_read_u32(&r, 32);
    out->active_player_mask = bit_read_u32(&r, 32);
    const auto count = static_cast<std::uint16_t>(bit_read_u32(&r, 16));
    const std::size_t max_total = static_cast<std::size_t>(kMaxCmdsPerTickMessage) * kMaxPlayers;
    if (count > max_total) {
        return false;
    }
    out->cmds.reserve(count);
    for (std::uint16_t i = 0; i < count; ++i) {
        CmdPacket cmd{};
        cmd.tick = out->tick;
        cmd.player_id = static_cast<PlayerId>(bit_read_u32(&r, 8));
        cmd.cmd_type = static_cast<std::uint16_t>(bit_read_u32(&r, 16));
        cmd.byte_len = static_cast<std::uint16_t>(bit_read_u32(&r, 16));
        if (cmd.byte_len > kMaxCmdBytes) {
            return false;
        }
        if (cmd.byte_len > 0) {
            bit_read_bytes(&r, cmd.bytes, cmd.byte_len);
        }
        if (r.underflow) {
            return false;
        }
        out->cmds.push_back(cmd);
    }
    return !r.underflow;
}

void wire_write_client_checksum(std::vector<std::uint8_t>* out, const ClientChecksumMsg& msg) {
    if (!out) {
        return;
    }
    out->clear();
    BitWriter w{};
    bit_writer_init(&w, out, 0);
    bit_write_u32(&w, static_cast<std::uint32_t>(PacketKind::ClientChecksum), 8);
    bit_write_u32(&w, msg.player_id, 8);
    bit_write_u32(&w, msg.tick, 32);
    bit_write_u64(&w, msg.state_hash, 64);
    bit_writer_flush(&w);
}

bool wire_read_client_checksum(const std::uint8_t* data,
                               std::size_t len,
                               ClientChecksumMsg* out) noexcept {
    if (!data || !out || wire_peek_kind(data, len) != PacketKind::ClientChecksum) {
        return false;
    }
    BitReader r{};
    bit_reader_init(&r, data, len);
    (void)bit_read_u32(&r, 8);
    out->player_id = static_cast<PlayerId>(bit_read_u32(&r, 8));
    out->tick = bit_read_u32(&r, 32);
    out->state_hash = bit_read_u64(&r, 64);
    return !r.underflow;
}

void wire_write_server_desync(std::vector<std::uint8_t>* out, const ServerDesyncMsg& msg) {
    if (!out) {
        return;
    }
    out->clear();
    BitWriter w{};
    bit_writer_init(&w, out, 0);
    bit_write_u32(&w, static_cast<std::uint32_t>(PacketKind::ServerDesync), 8);
    bit_write_u32(&w, msg.tick, 32);
    bit_write_u32(&w, msg.reference_player, 8);
    bit_write_u32(&w, msg.offending_player, 8);
    bit_write_u64(&w, msg.expected_hash, 64);
    bit_write_u64(&w, msg.actual_hash, 64);
    bit_writer_flush(&w);
}

bool wire_read_server_desync(const std::uint8_t* data,
                             std::size_t len,
                             ServerDesyncMsg* out) noexcept {
    if (!data || !out || wire_peek_kind(data, len) != PacketKind::ServerDesync) {
        return false;
    }
    BitReader r{};
    bit_reader_init(&r, data, len);
    (void)bit_read_u32(&r, 8);
    out->tick = bit_read_u32(&r, 32);
    out->reference_player = static_cast<PlayerId>(bit_read_u32(&r, 8));
    out->offending_player = static_cast<PlayerId>(bit_read_u32(&r, 8));
    out->expected_hash = bit_read_u64(&r, 64);
    out->actual_hash = bit_read_u64(&r, 64);
    return !r.underflow;
}

void wire_write_server_snapshot_request(std::vector<std::uint8_t>* out,
                                        const ServerSnapshotRequestMsg& msg) {
    if (!out) {
        return;
    }
    out->clear();
    BitWriter w{};
    bit_writer_init(&w, out, 0);
    bit_write_u32(&w, static_cast<std::uint32_t>(PacketKind::ServerSnapshotRequest), 8);
    bit_write_u32(&w, msg.request_id, 32);
    bit_write_u32(&w, msg.min_tick, 32);
    bit_writer_flush(&w);
}

bool wire_read_server_snapshot_request(const std::uint8_t* data,
                                       std::size_t len,
                                       ServerSnapshotRequestMsg* out) noexcept {
    if (!data || !out || wire_peek_kind(data, len) != PacketKind::ServerSnapshotRequest) {
        return false;
    }
    BitReader r{};
    bit_reader_init(&r, data, len);
    (void)bit_read_u32(&r, 8);
    out->request_id = bit_read_u32(&r, 32);
    out->min_tick = bit_read_u32(&r, 32);
    return !r.underflow;
}

void wire_write_snapshot_chunk(std::vector<std::uint8_t>* out,
                               PacketKind kind,
                               std::uint32_t request_id,
                               Tick snapshot_tick,
                               std::uint32_t total_bytes,
                               std::uint32_t chunk_offset,
                               std::span<const std::uint8_t> chunk_data) {
    if (!out) {
        return;
    }
    out->clear();
    const auto clen = static_cast<std::uint32_t>(
        std::min<std::size_t>(chunk_data.size(), kSnapshotChunkBytes));

    BitWriter w{};
    bit_writer_init(&w, out, 0);
    bit_write_u32(&w, static_cast<std::uint32_t>(kind), 8);
    bit_write_u32(&w, request_id, 32);
    bit_write_u32(&w, snapshot_tick, 32);
    bit_write_u32(&w, total_bytes, 32);
    bit_write_u32(&w, chunk_offset, 32);
    bit_write_u32(&w, clen, 32);
    if (clen > 0) {
        bit_write_bytes(&w, chunk_data.data(), clen);
    }
    bit_writer_flush(&w);
}

bool wire_read_snapshot_chunk(const std::uint8_t* data,
                              std::size_t len,
                              PacketKind expected_kind,
                              SnapshotChunkMsg* out) {
    if (!data || !out || wire_peek_kind(data, len) != expected_kind) {
        return false;
    }
    out->data.clear();

    BitReader r{};
    bit_reader_init(&r, data, len);
    (void)bit_read_u32(&r, 8);
    out->request_id = bit_read_u32(&r, 32);
    out->snapshot_tick = bit_read_u32(&r, 32);
    out->total_bytes = bit_read_u32(&r, 32);
    out->chunk_offset = bit_read_u32(&r, 32);
    const std::uint32_t clen = bit_read_u32(&r, 32);
    if (out->total_bytes == 0 || out->total_bytes > kMaxSnapshotBytes ||
        clen > kSnapshotChunkBytes || out->chunk_offset > out->total_bytes ||
        clen > out->total_bytes - out->chunk_offset) {
        return false;
    }
    out->data.resize(clen);
    if (clen > 0) {
        bit_read_bytes(&r, out->data.data(), clen);
    }
    return !r.underflow;
}

} // namespace lockstep
