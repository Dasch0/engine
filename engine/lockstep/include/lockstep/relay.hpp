#pragma once

#include "lockstep/gns.hpp"
#include "lockstep/protocol.hpp"
#include "lockstep/types.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace lockstep {

struct RelayHooks {
    void* user_ctx = nullptr;

    void (*on_player_connected)(void* user_ctx, PlayerId player_id, ClientId client_id) = nullptr;
    void (*on_player_disconnected)(void* user_ctx, PlayerId player_id, ClientId client_id) = nullptr;
    void (*on_match_started)(void* user_ctx, const MatchStartMsg* msg) = nullptr;
    void (*on_tick_confirmed)(void* user_ctx, Tick tick, std::span<const CmdPacket> cmds) = nullptr;
    void (*on_desync)(void* user_ctx, const ServerDesyncMsg* msg) = nullptr;
};

struct RelayConfig {
    SimConfig sim = {};
    GnsServerConfig net = {};
    RelayHooks hooks = {};
    std::uint64_t expected_schema_hash = 0; // 0 = adopt schema hash of first accepted client
    std::uint8_t expected_players = 2;
    std::uint32_t max_spectators = 16;
    bool auto_start = true;
};

struct RelayPlayerSlot {
    ClientId client_id = kInvalidClientId;
    PlayerId player_id = kInvalidPlayerId;
    bool active = false;
    bool handshake_complete = false;
};

struct RelaySpectatorSlot {
    ClientId client_id = kInvalidClientId;
    bool active = false;
    bool waiting_for_snapshot = false;
};

struct RelaySnapshotTransfer {
    bool in_flight = false;
    std::uint32_t request_id = 0;
    PlayerId provider_player = kInvalidPlayerId;
    Tick snapshot_tick = kInvalidTick;
    std::uint32_t total_bytes = 0;
    std::uint32_t received_bytes = 0;
    std::vector<std::uint8_t> buffer;
    std::vector<ServerTickBundleMsg> buffered_bundles;
};

struct RelayPendingTick {
    std::uint32_t received_mask = 0;
    std::array<std::vector<CmdPacket>, kMaxPlayers> per_player_cmds;
};

struct RelayChecksumEntry {
    PlayerId reference_player = kInvalidPlayerId;
    std::uint64_t reference_hash = 0;
    bool has_reference = false;
    bool desync_reported = false;
};

/// Star/host-relayed lockstep server over GameNetworkingSockets.
/// Owns its GnsServer transport, collects sparse per-player tick commands, emits
/// deterministically ordered TickBundles, and cross-checks peer state hashes.
struct RelayServer {
    RelayServer() = default;
    RelayServer(const RelayServer&) = delete;
    RelayServer& operator=(const RelayServer&) = delete;
    RelayServer(RelayServer&&) = delete;
    RelayServer& operator=(RelayServer&&) = delete;

    RelayConfig config = {};
    GnsServer gns = {};
    std::uint64_t schema_hash = 0;
    bool initialized = false;
    bool match_started = false;
    Tick next_confirm_tick = 1;
    std::uint32_t active_player_mask = 0;
    std::uint8_t connected_players = 0;

    std::array<RelayPlayerSlot, kMaxPlayers> players = {};
    std::vector<RelaySpectatorSlot> spectators;
    std::map<Tick, RelayPendingTick> pending_ticks;
    std::map<Tick, RelayChecksumEntry> checksum_table;
    std::uint32_t next_snapshot_request_id = 1;
    RelaySnapshotTransfer snapshot_transfer = {};
    std::vector<GnsPacket> rx_scratch;
    std::vector<std::uint8_t> tx_scratch;
    std::vector<CmdPacket> bundle_scratch;
};

bool relay_init(RelayServer* relay, RelayConfig config, std::string* error_out = nullptr);
void relay_shutdown(RelayServer* relay);

/// Polls GNS, processes handshakes/inputs/checksums, and emits confirmed TickBundles.
void relay_poll(RelayServer* relay);

/// Manually starts the match and broadcasts MatchStart to all connected peers.
bool relay_start_match(RelayServer* relay);

} // namespace lockstep
