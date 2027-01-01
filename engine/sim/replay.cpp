#include "sim/replay.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace rts {

namespace {

template <typename T>
bool write_pod(std::ostream& os, const T& val) {
    static_assert(std::is_trivially_copyable_v<T>);
    os.write(reinterpret_cast<const char*>(&val), static_cast<std::streamsize>(sizeof(T)));
    return static_cast<bool>(os);
}

template <typename T>
bool read_pod(std::istream& is, T* out) {
    static_assert(std::is_trivially_copyable_v<T>);
    is.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(sizeof(T)));
    return static_cast<bool>(is);
}

} // namespace

void replay_header_set_map(ReplayHeader* header, std::string_view map_name) {
    if (!header) return;
    std::memset(header->map_name, 0, sizeof(header->map_name));
    const size_t n = std::min(map_name.size(), sizeof(header->map_name) - 1);
    if (n > 0) {
        std::memcpy(header->map_name, map_name.data(), n);
    }
}

void replay_recorder_begin(ReplayRecorder* rec, const ReplayHeader& header) {
    if (!rec) return;
    rec->data.header = header;
    rec->data.header.map_name[sizeof(rec->data.header.map_name) - 1] = '\0';
    rec->data.batches.clear();
    rec->last_tick    = 0;
    rec->has_recorded = false;
    rec->active       = true;
}

void replay_recorder_record_tick(
    ReplayRecorder* rec,
    lockstep::Tick tick,
    std::span<const lockstep::CmdPacket> cmds)
{
    if (!rec || !rec->active) return;
    if (rec->has_recorded && tick <= rec->last_tick) return;

    rec->last_tick               = tick;
    rec->has_recorded            = true;
    rec->data.header.total_ticks = tick;

    if (!cmds.empty()) {
        ReplayTickBatch batch{};
        batch.tick = tick;
        batch.cmds.assign(cmds.begin(), cmds.end());
        rec->data.batches.push_back(std::move(batch));
    }
}

bool replay_save(const ReplayData& data, const std::string& path) {
    namespace fs = std::filesystem;
    if (path.empty() || data.batches.size() > kReplayMaxBatches) return false;

    const fs::path fpath(path);
    if (fpath.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(fpath.parent_path(), ec);
    }

    std::ofstream os(fpath, std::ios::binary | std::ios::trunc);
    if (!os) return false;

    if (!write_pod(os, kReplayMagic)) return false;
    if (!write_pod(os, kReplayVersion)) return false;

    ReplayHeader hdr = data.header;
    hdr.map_name[sizeof(hdr.map_name) - 1] = '\0';
    if (!write_pod(os, hdr)) return false;

    const uint32_t batch_count = static_cast<uint32_t>(data.batches.size());
    if (!write_pod(os, batch_count)) return false;

    for (const ReplayTickBatch& batch : data.batches) {
        if (batch.cmds.size() > kReplayMaxCmdsPerTick) return false;
        if (!write_pod(os, batch.tick)) return false;
        const uint16_t cmd_count = static_cast<uint16_t>(batch.cmds.size());
        if (!write_pod(os, cmd_count)) return false;

        for (const lockstep::CmdPacket& pkt : batch.cmds) {
            if (pkt.byte_len > lockstep::kMaxCmdBytes) return false;
            if (!write_pod(os, pkt.player_id)) return false;
            if (!write_pod(os, pkt.cmd_type)) return false;
            if (!write_pod(os, pkt.byte_len)) return false;
            if (pkt.byte_len > 0) {
                os.write(reinterpret_cast<const char*>(pkt.bytes),
                         static_cast<std::streamsize>(pkt.byte_len));
                if (!os) return false;
            }
        }
    }

    return static_cast<bool>(os);
}

bool replay_load(const std::string& path, ReplayData* out) {
    if (!out || path.empty()) return false;

    std::ifstream is(path, std::ios::binary);
    if (!is) return false;

    uint32_t magic   = 0;
    uint32_t version = 0;
    if (!read_pod(is, &magic) || !read_pod(is, &version)) return false;
    if (magic != kReplayMagic || version != kReplayVersion) return false;

    ReplayData loaded{};
    if (!read_pod(is, &loaded.header)) return false;
    loaded.header.map_name[sizeof(loaded.header.map_name) - 1] = '\0';

    uint32_t batch_count = 0;
    if (!read_pod(is, &batch_count) || batch_count > kReplayMaxBatches) return false;

    loaded.batches.reserve(batch_count);
    lockstep::Tick prev_tick = 0;
    for (uint32_t bi = 0; bi < batch_count; ++bi) {
        ReplayTickBatch batch{};
        uint16_t cmd_count = 0;
        if (!read_pod(is, &batch.tick) || !read_pod(is, &cmd_count)) return false;
        if (batch.tick == 0 || batch.tick <= prev_tick) return false;
        if (cmd_count > kReplayMaxCmdsPerTick) return false;
        prev_tick = batch.tick;

        batch.cmds.reserve(cmd_count);
        for (uint16_t ci = 0; ci < cmd_count; ++ci) {
            lockstep::CmdPacket pkt{};
            pkt.tick = batch.tick;
            if (!read_pod(is, &pkt.player_id)) return false;
            if (!read_pod(is, &pkt.cmd_type)) return false;
            if (!read_pod(is, &pkt.byte_len)) return false;
            if (pkt.byte_len > lockstep::kMaxCmdBytes) return false;
            if (pkt.byte_len > 0) {
                is.read(reinterpret_cast<char*>(pkt.bytes),
                        static_cast<std::streamsize>(pkt.byte_len));
                if (!is) return false;
            }
            batch.cmds.push_back(pkt);
        }
        loaded.batches.push_back(std::move(batch));
    }

    *out = std::move(loaded);
    return true;
}

std::vector<std::string> replay_list_files(const std::string& replays_dir) {
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    if (replays_dir.empty()) return out;

    std::error_code ec;
    if (!fs::is_directory(replays_dir, ec)) return out;

    for (const auto& entry : fs::directory_iterator(replays_dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (entry.path().extension() == ".replay") {
            out.push_back(entry.path().string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

void replay_player_init(ReplayPlayer* player, const ReplayData& data) {
    if (!player) return;
    player->data     = data;
    player->cursor   = 0;
    player->finished = (data.header.total_ticks == 0);
}

void replay_player_reset(ReplayPlayer* player) {
    if (!player) return;
    player->cursor   = 0;
    player->finished = (player->data.header.total_ticks == 0);
}

std::span<const lockstep::CmdPacket> replay_player_cmds_for_tick(
    ReplayPlayer* player,
    lockstep::Tick tick)
{
    if (!player) return {};

    const auto& batches = player->data.batches;
    while (player->cursor < batches.size() && batches[player->cursor].tick < tick) {
        ++player->cursor;
    }

    std::span<const lockstep::CmdPacket> result{};
    if (player->cursor < batches.size() && batches[player->cursor].tick == tick) {
        result = batches[player->cursor].cmds;
    }

    if (tick >= player->data.header.total_ticks) {
        player->finished = true;
    }
    return result;
}

} // namespace rts
