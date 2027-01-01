#pragma once

#include "assets/asset_loader.h"
#include "lockstep/frame.hpp"
#include "lockstep/physics.hpp"

#include <cstdint>
#include <type_traits>
#include <vector>

namespace rts {

inline constexpr uint32_t kSensorMaxSlots         = 4;
inline constexpr uint32_t kSensorMaxTeams         = 4;
inline constexpr uint32_t kSensorMaxTracksPerTeam = 512;
inline constexpr uint32_t kLosMaxMips             = 12;

enum class SensorKind : uint8_t {
    Optical     = 0,
    Thermal     = 1,
    ActiveRadar = 2,
    PassiveRwr  = 3,
};

enum class TrackQuality : uint8_t {
    None         = 0,
    EmissionPing = 1,
    Detected     = 2,
    Identified   = 3,
};

struct SignatureComp {
    float optical     = 1.0f;
    float thermal     = 1.0f;
    float radar_rcs   = 1.0f;
    float em_emission = 1.0f;
};
static_assert(sizeof(SignatureComp) == 16 && std::is_trivially_copyable_v<SignatureComp>);

struct SensorSlot {
    SensorKind kind         = SensorKind::Optical;
    uint8_t    enabled      = 1;
    uint8_t    pad[2]       = {};
    float      max_range_m  = 1200.0f;
    float      cos_half_fov = 0.5f; // <= -1.0f for 360-deg omni
    float      sensitivity  = 1.0f;
};
static_assert(sizeof(SensorSlot) == 16 && std::is_trivially_copyable_v<SensorSlot>);

struct SensorComp {
    SensorSlot slots[kSensorMaxSlots] = {};
    uint8_t    slot_count             = 0;
    uint8_t    team                   = 0;
    uint8_t    active_radar_on        = 0;
    uint8_t    pad                    = 0;
};
static_assert(sizeof(SensorComp) == 68 && std::is_trivially_copyable_v<SensorComp>);

struct TrackEntry {
    uint32_t target_raw     = 0;
    uint32_t last_seen_tick = 0;
    double   last_x         = 0.0;
    double   last_y         = 0.0;
    double   last_z         = 0.0;
    uint8_t  quality        = 0;
    uint8_t  source_kind    = 0;
    uint8_t  pad[6]         = {};
};
static_assert(sizeof(TrackEntry) == 40 && std::is_trivially_copyable_v<TrackEntry>);

struct TeamTrackTable {
    TrackEntry entries[kSensorMaxTracksPerTeam] = {};
    uint32_t   count                            = 0;
    uint32_t   pad                              = 0;
};
static_assert(sizeof(TeamTrackTable) == 20488 && std::is_trivially_copyable_v<TeamTrackTable>);

struct TeamIntelState {
    TeamTrackTable teams[kSensorMaxTeams] = {};
};
static_assert(std::is_trivially_copyable_v<TeamIntelState>);

// Temporal ridge witness for fast repeated per-unit weapon fire-order LOS checks
struct LosWitness {
    double   hx         = 0.0;
    double   hz         = 0.0;
    float    terrain_y  = 0.0f;
    uint32_t target_raw = 0;
};
static_assert(sizeof(LosWitness) == 24 && std::is_trivially_copyable_v<LosWitness>);

struct LosMinMax {
    uint16_t min_q = 0;
    uint16_t max_q = 65535;
};
static_assert(sizeof(LosMinMax) == 4);

struct LosPyramid {
    double                 min_x       = 0.0;
    double                 min_z       = 0.0;
    double                 size_x      = 0.0;
    double                 size_z      = 0.0;
    double                 h_min_m     = 0.0;
    double                 h_max_m     = 1.0;
    uint32_t               dim         = 0; // Power-of-two mip-0 resolution
    uint32_t               mip_count   = 0;
    uint32_t               mip_offset[kLosMaxMips] = {};
    std::vector<LosMinMax> mips;
};

struct TerrainLosIndex {
    double                  global_max_m = 1e9;
    LosPyramid              base;
    std::vector<LosPyramid> insets;
};

struct SensorStepConfig {
    uint16_t query_layer_mask   = 0xFFFFu;
    uint16_t team_layer_base    = 0xFFFFu;
    uint32_t track_memory_ticks = 150;
    uint32_t stagger_ticks      = 4;
    double   eye_offset_m       = 2.0;
};

struct SensorProfileStats {
    uint64_t observers        = 0;
    uint64_t jolt_candidates  = 0; // Spatial candidates inspected after grid/cone culling
    uint64_t cone_sig_passed  = 0;
    uint64_t short_circuited  = 0;
    uint64_t los_cache_hits   = 0;
    uint64_t los_traces       = 0;
    uint64_t los_coarse_skips = 0; // Pyramid early clear or blocked without fine samples
    uint64_t los_ray_samples  = 0;
    uint64_t detections       = 0;
    double   jolt_query_us    = 0.0; // Grid build + spatial cell traversal time
    double   cone_eval_us     = 0.0;
    double   los_trace_us     = 0.0;
    double   track_update_us  = 0.0;
    double   total_us         = 0.0;
};

struct SensorScratch {
    struct UnitSnap {
        lockstep::Entity entity;
        double           x, y, z;
        double           fwd_x, fwd_z;
        float            optical, thermal, radar_rcs, em_emission;
        float            spool;
        uint32_t         cell_idx;
        uint8_t          team;
        uint8_t          low_alt;
        uint8_t          active_radar_on;
        uint8_t          pad;
    };
    struct EmitterInfo {
        lockstep::Entity entity;
        double           x, y, z;
        float            em_emission;
        uint32_t         cell_idx;
        uint8_t          team;
    };
    struct LosCacheSlot {
        uint64_t key   = 0;
        uint8_t  clear = 0;
    };

    std::vector<UnitSnap>     raw_units;
    std::vector<UnitSnap>     grid_units;
    std::vector<uint32_t>     bucket_counts;
    std::vector<uint32_t>     bucket_offsets; // [team * num_cells + cell] -> start in grid_units
    std::vector<uint16_t>     rem_unspotted;  // [viewer_team * num_cells + cell]
    std::vector<EmitterInfo>  emitters;
    std::vector<uint8_t>      live_q;         // [team * stride + entity_idx]
    std::vector<int32_t>      track_slot;     // [team * stride + entity_idx]
    std::vector<LosCacheSlot> los_cache;
    uint32_t                  entity_stride = 0;
};

void terrain_los_build(TerrainLosIndex* idx, const HeightMapAsset* terrain, uint32_t grid_dim = 512);

bool terrain_los_trace(
    const HeightMapAsset* terrain,
    const TerrainLosIndex* idx,
    double ax, double ay, double az,
    double bx, double by, double bz,
    double* out_hit_t = nullptr);

// Exact per-unit LOS query for weapon fire orders; pass persistent LosWitness for temporal ridge caching
bool sensors_has_los(
    const lockstep::Frame* frame,
    const HeightMapAsset* terrain,
    const TerrainLosIndex* los_idx,
    lockstep::Entity a,
    lockstep::Entity b,
    double eye_offset_m = 2.0,
    LosWitness* witness = nullptr);

void sensors_step_frame(
    lockstep::Frame* frame,
    const HeightMapAsset* terrain,
    const TerrainLosIndex* los_idx,
    const SensorStepConfig& cfg,
    SensorScratch* scratch = nullptr,
    SensorProfileStats* stats = nullptr);

const TrackEntry* team_intel_find(const TeamIntelState* intel, uint8_t team, lockstep::Entity target);

} // namespace rts
