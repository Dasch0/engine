#pragma once

#include "lockstep/types.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace lockstep {

inline constexpr std::uint16_t kProtocolVersion = 1;
inline constexpr std::uint16_t kMaxCmdsPerTickMessage = 64;
inline constexpr std::uint32_t kSnapshotChunkBytes = 32u * 1024u;
inline constexpr std::uint32_t kMaxSnapshotBytes = 64u * 1024u * 1024u;

enum class PacketKind : std::uint8_t {
    Invalid = 0,
    ClientHello = 1,           // Reliable: client -> relay (schema_hash + spectator flag)
    ServerHello = 2,           // Reliable: relay -> client (accept + assigned PlayerId + sim config)
    MatchStart = 3,            // Reliable: relay -> all (start_tick + active_player_mask + seed)
    ClientTickCmds = 4,        // Reliable: client -> relay (sparse commands for one tick)
    ServerTickBundle = 5,      // Reliable: relay -> all (confirmed commands for all players on one tick)
    ClientChecksum = 6,        // Unreliable/Reliable: client -> relay (periodic verified frame hash)
    ServerDesync = 7,          // Reliable: relay -> all (desync notification)
    ServerSnapshotRequest = 8, // Reliable: relay -> active peer (request verified Frame snapshot)
    ClientSnapshotChunk = 9,   // Reliable: active peer -> relay (chunked serialized Frame)
    ServerSnapshotChunk = 10,  // Reliable: relay -> late spectator/peer (chunked serialized Frame)
};

struct ClientHelloMsg {
    std::uint16_t protocol_version = kProtocolVersion;
    std::uint64_t schema_hash = 0;
    bool is_spectator = false;
};

struct ServerHelloMsg {
    bool accepted = false;
    PlayerId assigned_player_id = kInvalidPlayerId;
    std::uint8_t max_players = 0;
    std::uint32_t tick_rate_hz = 20;
    std::uint8_t input_delay_ticks = 2;
    std::uint8_t max_rollback_ticks = 16;
    std::uint16_t checksum_interval_ticks = 30;
    std::uint64_t initial_seed = 0;
    std::uint64_t schema_hash = 0;
};

struct MatchStartMsg {
    Tick start_tick = 0;
    std::uint8_t player_count = 0;
    std::uint32_t active_player_mask = 0;
    std::uint64_t initial_seed = 0;
};

struct ClientTickCmdsMsg {
    PlayerId player_id = kInvalidPlayerId;
    Tick tick = kInvalidTick;
    std::vector<CmdPacket> cmds;
};

struct ServerTickBundleMsg {
    Tick tick = kInvalidTick;
    std::uint32_t active_player_mask = 0;
    std::vector<CmdPacket> cmds;
};

struct ClientChecksumMsg {
    PlayerId player_id = kInvalidPlayerId;
    Tick tick = kInvalidTick;
    std::uint64_t state_hash = 0;
};

struct ServerDesyncMsg {
    Tick tick = kInvalidTick;
    PlayerId reference_player = kInvalidPlayerId;
    PlayerId offending_player = kInvalidPlayerId;
    std::uint64_t expected_hash = 0;
    std::uint64_t actual_hash = 0;
};

struct ServerSnapshotRequestMsg {
    std::uint32_t request_id = 0;
    Tick min_tick = 0;
};

struct SnapshotChunkMsg {
    std::uint32_t request_id = 0; // Used on ClientSnapshotChunk; 0 on ServerSnapshotChunk
    Tick snapshot_tick = 0;
    std::uint32_t total_bytes = 0;
    std::uint32_t chunk_offset = 0;
    std::vector<std::uint8_t> data;
};

PacketKind wire_peek_kind(const std::uint8_t* data, std::size_t len) noexcept;

void wire_write_client_hello(std::vector<std::uint8_t>* out, const ClientHelloMsg& msg);
bool wire_read_client_hello(const std::uint8_t* data, std::size_t len, ClientHelloMsg* out) noexcept;

void wire_write_server_hello(std::vector<std::uint8_t>* out, const ServerHelloMsg& msg);
bool wire_read_server_hello(const std::uint8_t* data, std::size_t len, ServerHelloMsg* out) noexcept;

void wire_write_match_start(std::vector<std::uint8_t>* out, const MatchStartMsg& msg);
bool wire_read_match_start(const std::uint8_t* data, std::size_t len, MatchStartMsg* out) noexcept;

void wire_write_client_tick_cmds(std::vector<std::uint8_t>* out,
                                 PlayerId player_id,
                                 Tick tick,
                                 std::span<const CmdPacket> cmds);
bool wire_read_client_tick_cmds(const std::uint8_t* data,
                                std::size_t len,
                                ClientTickCmdsMsg* out);

void wire_write_server_tick_bundle(std::vector<std::uint8_t>* out,
                                   Tick tick,
                                   std::uint32_t active_player_mask,
                                   std::span<const CmdPacket> cmds);
bool wire_read_server_tick_bundle(const std::uint8_t* data,
                                  std::size_t len,
                                  ServerTickBundleMsg* out);

void wire_write_client_checksum(std::vector<std::uint8_t>* out, const ClientChecksumMsg& msg);
bool wire_read_client_checksum(const std::uint8_t* data,
                               std::size_t len,
                               ClientChecksumMsg* out) noexcept;

void wire_write_server_desync(std::vector<std::uint8_t>* out, const ServerDesyncMsg& msg);
bool wire_read_server_desync(const std::uint8_t* data,
                             std::size_t len,
                             ServerDesyncMsg* out) noexcept;

void wire_write_server_snapshot_request(std::vector<std::uint8_t>* out,
                                        const ServerSnapshotRequestMsg& msg);
bool wire_read_server_snapshot_request(const std::uint8_t* data,
                                       std::size_t len,
                                       ServerSnapshotRequestMsg* out) noexcept;

void wire_write_snapshot_chunk(std::vector<std::uint8_t>* out,
                               PacketKind kind,
                               std::uint32_t request_id,
                               Tick snapshot_tick,
                               std::uint32_t total_bytes,
                               std::uint32_t chunk_offset,
                               std::span<const std::uint8_t> chunk_data);
bool wire_read_snapshot_chunk(const std::uint8_t* data,
                              std::size_t len,
                              PacketKind expected_kind,
                              SnapshotChunkMsg* out);

} // namespace lockstep
