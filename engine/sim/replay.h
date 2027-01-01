#pragma once

#include "lockstep/types.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rts {

inline constexpr uint32_t kReplayMagic          = 0x594C5052u; // "RPLY"
inline constexpr uint32_t kReplayVersion        = 1u;
inline constexpr uint32_t kReplayMaxBatches     = 1000000u;
inline constexpr uint16_t kReplayMaxCmdsPerTick = 4096u;

struct ReplayHeader {
    char           map_name[64] = {};
    uint64_t       initial_seed = 0;
    uint32_t       tick_rate_hz = 20;
    lockstep::Tick total_ticks  = 0;
    uint64_t       schema_hash  = 0;
    uint8_t        player_count = 1;
    uint8_t        pad[7]       = {};
};
static_assert(sizeof(ReplayHeader) == 96 && std::is_trivially_copyable_v<ReplayHeader>);

struct ReplayTickBatch {
    lockstep::Tick                   tick = 0;
    std::vector<lockstep::CmdPacket> cmds;
};

struct ReplayData {
    ReplayHeader                 header;
    std::vector<ReplayTickBatch> batches;
};

struct ReplayRecorder {
    ReplayData     data;
    lockstep::Tick last_tick    = 0;
    bool           has_recorded = false;
    bool           active       = false;
};

struct ReplayPlayer {
    ReplayData data;
    size_t     cursor   = 0;
    bool       finished = false;
};

void replay_header_set_map(ReplayHeader* header, std::string_view map_name);

void replay_recorder_begin(ReplayRecorder* rec, const ReplayHeader& header);
void replay_recorder_record_tick(
    ReplayRecorder* rec,
    lockstep::Tick tick,
    std::span<const lockstep::CmdPacket> cmds);

bool replay_save(const ReplayData& data, const std::string& path);
bool replay_load(const std::string& path, ReplayData* out);

// Returns sorted full paths to ".replay" files inside replays_dir.
std::vector<std::string> replay_list_files(const std::string& replays_dir);

void replay_player_init(ReplayPlayer* player, const ReplayData& data);
void replay_player_reset(ReplayPlayer* player);
std::span<const lockstep::CmdPacket> replay_player_cmds_for_tick(
    ReplayPlayer* player,
    lockstep::Tick tick);

} // namespace rts
