#include "sim/sensors.h"
#include "sim/movement.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace rts {

namespace {

constexpr double   kMinRayStepM       = 16.0;
constexpr double   kMaxRayStepM       = 128.0;
constexpr double   kSlopeFactor       = 0.50;
constexpr float    kMaxSigRadiusScale = 1.35f;
constexpr uint32_t kLosCacheSize      = 4096u;
constexpr uint32_t kLosCacheMask      = kLosCacheSize - 1u;
constexpr uint32_t kMaxSpatialGridDim = 128u;
constexpr double   kMinSpatialCellM   = 512.0;

uint32_t clamp_pow2(uint32_t v, uint32_t lo, uint32_t hi) {
    uint32_t p = lo;
    while (p < v && (p << 1) <= hi) p <<= 1;
    return p;
}

uint16_t quantize_down(double h, double h_min, double inv_span) {
    double n = std::clamp((h - h_min) * inv_span, 0.0, 1.0) * 65535.0;
    return static_cast<uint16_t>(std::floor(n));
}

uint16_t quantize_up(double h, double h_min, double inv_span) {
    double n = std::clamp((h - h_min) * inv_span, 0.0, 1.0) * 65535.0;
    return static_cast<uint16_t>(std::ceil(n));
}

void pyramid_build_mips(LosPyramid* p) {
    if (!p || p->dim == 0) return;
    uint32_t level = 0;
    uint32_t d     = p->dim;
    uint32_t off   = 0;
    while (d >= 1 && level < kLosMaxMips) {
        p->mip_offset[level] = off;
        off += d * d;
        ++level;
        if (d == 1) break;
        d >>= 1;
    }
    p->mip_count = level;
    p->mips.resize(off);

    for (uint32_t m = 1; m < p->mip_count; ++m) {
        const uint32_t pd  = p->dim >> (m - 1u);
        const uint32_t cd  = p->dim >> m;
        const LosMinMax* src = p->mips.data() + p->mip_offset[m - 1u];
        LosMinMax*       dst = p->mips.data() + p->mip_offset[m];
        for (uint32_t z = 0; z < cd; ++z) {
            const LosMinMax* r0 = src + static_cast<size_t>(z * 2u) * pd;
            const LosMinMax* r1 = src + static_cast<size_t>(z * 2u + 1u) * pd;
            LosMinMax*       dr = dst + static_cast<size_t>(z) * cd;
            for (uint32_t x = 0; x < cd; ++x) {
                const uint32_t x0 = x * 2u;
                const uint32_t x1 = x0 + 1u;
                uint16_t mn = std::min(std::min(r0[x0].min_q, r0[x1].min_q), std::min(r1[x0].min_q, r1[x1].min_q));
                uint16_t mx = std::max(std::max(r0[x0].max_q, r0[x1].max_q), std::max(r1[x0].max_q, r1[x1].max_q));
                dr[x] = {mn, mx};
            }
        }
    }
}

bool pyramid_contains_ray(const LosPyramid& p, double ax, double az, double bx, double bz) {
    if (p.dim == 0 || p.mip_count == 0) return false;
    return ax >= p.min_x && ax <= p.min_x + p.size_x &&
           az >= p.min_z && az <= p.min_z + p.size_z &&
           bx >= p.min_x && bx <= p.min_x + p.size_x &&
           bz >= p.min_z && bz <= p.min_z + p.size_z;
}

// Hierarchical Min/Max Quadtree DDA traversal over a power-of-two LosPyramid.
// Returns true if clear, false if blocked; only samples heightmap_sample_m at grazing mip-0 cells.
bool pyramid_los_trace(
    const HeightMapAsset* terrain,
    const LosPyramid& p,
    double ax, double ay, double az,
    double bx, double by, double bz,
    double* out_hit_t,
    uint64_t* out_samples,
    bool* out_coarse_only)
{
    const double dim_d    = static_cast<double>(p.dim);
    const double inv_sx   = dim_d / std::max(p.size_x, 1.0);
    const double inv_sz   = dim_d / std::max(p.size_z, 1.0);
    const double inv_h    = 65535.0 / std::max(p.h_max_m - p.h_min_m, 1e-3);

    const double u0  = std::clamp((ax - p.min_x) * inv_sx, 0.0, dim_d - 1e-6);
    const double v0  = std::clamp((az - p.min_z) * inv_sz, 0.0, dim_d - 1e-6);
    const double u1  = std::clamp((bx - p.min_x) * inv_sx, 0.0, dim_d - 1e-6);
    const double v1  = std::clamp((bz - p.min_z) * inv_sz, 0.0, dim_d - 1e-6);
    const double du  = u1 - u0;
    const double dv  = v1 - v0;
    const double dxy = std::hypot(du, dv);
    if (dxy < 1e-4) return true;

    const double qy0 = (ay - p.h_min_m) * inv_h;
    const double qy1 = (by - p.h_min_m) * inv_h;
    const double dqy = qy1 - qy0;

    const double dx = bx - ax;
    const double dy = by - ay;
    const double dz = bz - az;

    // Pick initial coarse mip proportional to ray length in mip-0 cells
    uint32_t max_mip = (p.mip_count > 1u) ? (p.mip_count - 1u) : 0u;
    uint32_t level   = 0;
    while (level < max_mip && static_cast<double>(1u << (level + 2u)) < dxy) ++level;

    bool     touched_fine = false;
    double   t            = std::min(0.01, 0.5 / dxy);
    double   prev_t       = 0.0;
    const int dim_i       = static_cast<int>(p.dim);

    for (int iter = 0; iter < 512 && t < 1.0; ++iter) {
        const double t_probe = std::min(1.0, t + 1e-7);
        const double u       = u0 + du * t_probe;
        const double v       = v0 + dv * t_probe;
        const int    ix      = std::clamp(static_cast<int>(std::floor(u)), 0, dim_i - 1);
        const int    iz      = std::clamp(static_cast<int>(std::floor(v)), 0, dim_i - 1);
        const uint32_t cx    = static_cast<uint32_t>(ix) >> level;
        const uint32_t cz    = static_cast<uint32_t>(iz) >> level;
        const uint32_t ld    = p.dim >> level;

        const double x_lo = static_cast<double>(cx << level);
        const double x_hi = static_cast<double>((cx + 1u) << level);
        const double z_lo = static_cast<double>(cz << level);
        const double z_hi = static_cast<double>((cz + 1u) << level);

        const double tx = (du >  1e-9) ? ((x_hi - u0) / du)
                        : (du < -1e-9) ? ((x_lo - u0) / du) : 1e30;
        const double tz = (dv >  1e-9) ? ((z_hi - v0) / dv)
                        : (dv < -1e-9) ? ((z_lo - v0) / dv) : 1e30;
        const double t_exit = std::min(1.0, std::min(tx, tz));
        const double t_next = std::max(t_exit, t + 1e-6);

        const double qa    = qy0 + dqy * t;
        const double qb    = qy0 + dqy * t_exit;
        const double qy_lo = std::min(qa, qb);
        const double qy_hi = std::max(qa, qb);

        const LosMinMax cell = p.mips[p.mip_offset[level] + static_cast<size_t>(cz) * ld + cx];

        if (qy_lo > static_cast<double>(cell.max_q)) {
            prev_t = t_exit;
            t      = t_next;
            if (level < max_mip) ++level;
            continue;
        }

        if (qy_hi < static_cast<double>(cell.min_q)) {
            if (!out_hit_t) {
                if (out_coarse_only && !touched_fine) *out_coarse_only = true;
                return false;
            }
            if (level > 0) {
                --level;
                continue;
            }
            // Refine hit_t inside mip-0 cell
            double lo = prev_t;
            double hi = t_exit;
            for (int r = 0; r < 4; ++r) {
                const double mid = 0.5 * (lo + hi);
                const double my  = ay + dy * mid;
                const double mg  = heightmap_sample_m(terrain, ax + dx * mid, az + dz * mid);
                if (out_samples) *out_samples += 1;
                if (my - mg <= 0.0) hi = mid;
                else                lo = mid;
            }
            *out_hit_t = hi;
            return false;
        }

        if (level > 0) {
            --level;
            continue;
        }

        // Grazing mip-0 cell: verify against exact heightmap at cell midpoint
        touched_fine = true;
        const double tm  = 0.5 * (t + t_exit);
        const double my  = ay + dy * tm;
        const double gnd = heightmap_sample_m(terrain, ax + dx * tm, az + dz * tm);
        if (out_samples) *out_samples += 1;
        if (my <= gnd) {
            if (out_hit_t) {
                double lo = prev_t;
                double hi = tm;
                for (int r = 0; r < 4; ++r) {
                    const double mid = 0.5 * (lo + hi);
                    const double ry  = ay + dy * mid;
                    const double rg  = heightmap_sample_m(terrain, ax + dx * mid, az + dz * mid);
                    if (out_samples) *out_samples += 1;
                    if (ry - rg <= 0.0) hi = mid;
                    else                lo = mid;
                }
                *out_hit_t = hi;
            }
            return false;
        }

        prev_t = tm;
        t      = t_next;
    }

    if (out_coarse_only && !touched_fine) *out_coarse_only = true;
    return true;
}

void unit_forward_xz(const lockstep::SimTransform& xf, const AirMoverComp* air, double* out_fx, double* out_fz) {
    if (air) {
        *out_fx = std::sin(air->yaw);
        *out_fz = std::cos(air->yaw);
        return;
    }
    double fx = 2.0 * (static_cast<double>(xf.qx) * xf.qz + static_cast<double>(xf.qw) * xf.qy);
    double fz = 1.0 - 2.0 * (static_cast<double>(xf.qx) * xf.qx + static_cast<double>(xf.qy) * xf.qy);
    double l  = std::hypot(fx, fz);
    if (l > 1e-6) { *out_fx = fx / l; *out_fz = fz / l; }
    else          { *out_fx = 0.0;    *out_fz = 1.0;    }
}

TrackQuality evaluate_non_rwr_slot(
    const SensorSlot& slot,
    bool obs_radar_on,
    double dist_m,
    double cos_angle,
    const SensorScratch::UnitSnap& tgt)
{
    if (slot.enabled == 0 || slot.kind == SensorKind::PassiveRwr) return TrackQuality::None;
    if (slot.max_range_m <= 0.0f || slot.sensitivity <= 0.0f) return TrackQuality::None;
    if (slot.kind == SensorKind::ActiveRadar && !obs_radar_on) return TrackQuality::None;
    if (slot.cos_half_fov > -0.999f && cos_angle < static_cast<double>(slot.cos_half_fov)) {
        return TrackQuality::None;
    }

    double eff_sig = 0.0;
    switch (slot.kind) {
        case SensorKind::Optical:
            eff_sig = static_cast<double>(tgt.optical) * (tgt.low_alt ? 0.78 : 1.0);
            break;
        case SensorKind::Thermal:
            eff_sig = static_cast<double>(tgt.thermal) * (0.85 + 0.35 * static_cast<double>(tgt.spool));
            break;
        case SensorKind::ActiveRadar:
            eff_sig = static_cast<double>(tgt.radar_rcs) * (tgt.low_alt ? 0.45 : 1.0);
            break;
        default:
            return TrackQuality::None;
    }
    if (eff_sig <= 0.0) return TrackQuality::None;

    const double eff_range = static_cast<double>(slot.max_range_m) * static_cast<double>(slot.sensitivity) * std::sqrt(eff_sig);
    if (dist_m > eff_range) return TrackQuality::None;

    const double frac = dist_m / std::max(eff_range, 1.0);
    if (slot.kind == SensorKind::Optical)     return (frac <= 0.78) ? TrackQuality::Identified : TrackQuality::Detected;
    if (slot.kind == SensorKind::Thermal)     return (frac <= 0.65) ? TrackQuality::Identified : TrackQuality::Detected;
    if (slot.kind == SensorKind::ActiveRadar) return (frac <= 0.45) ? TrackQuality::Identified : TrackQuality::Detected;
    return TrackQuality::None;
}

uint64_t los_pair_key(lockstep::Entity a, lockstep::Entity b) {
    const uint32_t lo = std::min(a.raw, b.raw);
    const uint32_t hi = std::max(a.raw, b.raw);
    return (static_cast<uint64_t>(lo) << 32) | static_cast<uint64_t>(hi);
}

uint32_t los_pair_slot(uint64_t key) {
    uint64_t h = key * 0x9e3779b97f4a7c15ull;
    return static_cast<uint32_t>((h ^ (h >> 32)) & kLosCacheMask);
}

void upsert_track_indexed(
    TeamTrackTable* table,
    uint8_t* team_live_q,
    int32_t* team_slots,
    uint16_t* team_rem_unspotted,
    uint32_t entity_stride,
    uint32_t tgt_cell_idx,
    lockstep::Entity tgt_e,
    uint32_t tick,
    double x, double y, double z,
    TrackQuality quality,
    SensorKind kind)
{
    const uint32_t idx   = lockstep::entity_index(tgt_e);
    const uint8_t  q     = static_cast<uint8_t>(quality);
    const uint8_t  prevq = (idx < entity_stride) ? team_live_q[idx] : 0u;

    if (q == static_cast<uint8_t>(TrackQuality::Identified) &&
        prevq < static_cast<uint8_t>(TrackQuality::Identified) &&
        team_rem_unspotted && team_rem_unspotted[tgt_cell_idx] > 0) {
        team_rem_unspotted[tgt_cell_idx] -= 1;
    }

    int32_t slot = (idx < entity_stride) ? team_slots[idx] : -1;
    if (slot >= 0 && static_cast<uint32_t>(slot) < table->count &&
        table->entries[slot].target_raw == tgt_e.raw) {
        TrackEntry& e = table->entries[slot];
        if (e.last_seen_tick != tick || q > e.quality) {
            e.last_seen_tick = tick;
            e.last_x         = x;
            e.last_y         = y;
            e.last_z         = z;
            e.quality        = q;
            e.source_kind    = static_cast<uint8_t>(kind);
        }
        if (idx < entity_stride && q > team_live_q[idx]) team_live_q[idx] = q;
        return;
    }

    uint32_t dst = table->count;
    if (dst >= kSensorMaxTracksPerTeam) {
        uint32_t oldest_idx  = 0;
        uint32_t oldest_tick = table->entries[0].last_seen_tick;
        for (uint32_t i = 1; i < kSensorMaxTracksPerTeam; ++i) {
            if (table->entries[i].last_seen_tick < oldest_tick) {
                oldest_tick = table->entries[i].last_seen_tick;
                oldest_idx  = i;
            }
        }
        const uint32_t evicted_idx = lockstep::entity_index(lockstep::Entity{table->entries[oldest_idx].target_raw});
        if (evicted_idx < entity_stride) {
            team_slots[evicted_idx]  = -1;
            team_live_q[evicted_idx] = 0;
        }
        dst = oldest_idx;
    } else {
        table->count += 1;
    }

    TrackEntry& e    = table->entries[dst];
    e                = {};
    e.target_raw     = tgt_e.raw;
    e.last_seen_tick = tick;
    e.last_x         = x;
    e.last_y         = y;
    e.last_z         = z;
    e.quality        = q;
    e.source_kind    = static_cast<uint8_t>(kind);
    if (idx < entity_stride) {
        team_slots[idx]  = static_cast<int32_t>(dst);
        team_live_q[idx] = q;
    }
}

bool terrain_los_trace_internal(
    const HeightMapAsset* terrain,
    const TerrainLosIndex* idx,
    double ax, double ay, double az,
    double bx, double by, double bz,
    double* out_hit_t,
    uint64_t* out_samples,
    bool* out_coarse_skip)
{
    if (out_hit_t) *out_hit_t = 1.0;
    if (!terrain || terrain->samples.empty()) return true;

    const double dx      = bx - ax;
    const double dy      = by - ay;
    const double dz      = bz - az;
    const double dist_xz = std::hypot(dx, dz);
    if (dist_xz < 1.0) return true;

    if (idx) {
        if (std::min(ay, by) > idx->global_max_m) {
            if (out_coarse_skip) *out_coarse_skip = true;
            return true;
        }
        for (int i = static_cast<int>(idx->insets.size()) - 1; i >= 0; --i) {
            const LosPyramid& p = idx->insets[static_cast<size_t>(i)];
            if (pyramid_contains_ray(p, ax, az, bx, bz)) {
                return pyramid_los_trace(terrain, p, ax, ay, az, bx, by, bz, out_hit_t, out_samples, out_coarse_skip);
            }
        }
        if (pyramid_contains_ray(idx->base, ax, az, bx, bz)) {
            return pyramid_los_trace(terrain, idx->base, ax, ay, az, bx, by, bz, out_hit_t, out_samples, out_coarse_skip);
        }
    }

    // Fallback when no TerrainLosIndex is provided
    double dist   = kMinRayStepM;
    double prev_t = 0.0;
    while (dist < dist_xz) {
        const double t     = dist / dist_xz;
        const double py    = ay + dy * t;
        const double gnd   = heightmap_sample_m(terrain, ax + dx * t, az + dz * t);
        if (out_samples) *out_samples += 1;
        const double clear = py - gnd;
        if (clear <= 0.0) {
            if (out_hit_t) {
                double lo = prev_t, hi = t;
                for (int i = 0; i < 4; ++i) {
                    const double mid = 0.5 * (lo + hi);
                    const double my  = ay + dy * mid;
                    const double mg  = heightmap_sample_m(terrain, ax + dx * mid, az + dz * mid);
                    if (out_samples) *out_samples += 1;
                    if (my - mg <= 0.0) hi = mid;
                    else                lo = mid;
                }
                *out_hit_t = hi;
            }
            return false;
        }
        prev_t = t;
        dist  += std::clamp(clear * kSlopeFactor, kMinRayStepM, kMaxRayStepM);
    }
    return true;
}

} // namespace

void terrain_los_build(TerrainLosIndex* idx, const HeightMapAsset* terrain, uint32_t grid_dim) {
    if (!idx) return;
    *idx = {};
    if (!terrain || terrain->samples.empty() || terrain->header.width < 2 || terrain->header.height < 2) {
        return;
    }

    const auto&    hdr = terrain->header;
    const uint32_t dim = clamp_pow2(grid_dim, 32u, 1024u);

    double bc4_min_res = 0.0;
    double bc4_max_res = 0.0;
    for (const auto& m : terrain->bc4.meta) {
        if (m.slice_idx >= 0.0f) {
            bc4_min_res = std::min(bc4_min_res, static_cast<double>(m.res_min_m));
            bc4_max_res = std::max(bc4_max_res, static_cast<double>(m.res_min_m + m.res_scale_m));
        }
    }

    LosPyramid& bp = idx->base;
    bp.min_x   = -hdr.world_width_m * 0.5;
    bp.min_z   = -hdr.world_depth_m * 0.5;
    bp.size_x  = hdr.world_width_m;
    bp.size_z  = hdr.world_depth_m;
    bp.h_min_m = hdr.height_min_m + bc4_min_res - 2.0;
    bp.h_max_m = hdr.height_max_m + bc4_max_res + 2.0;
    bp.dim     = dim;

    const size_t n0 = static_cast<size_t>(dim) * dim;
    bp.mips.assign(n0, LosMinMax{65535u, 0u});

    const double h_span   = hdr.height_max_m - hdr.height_min_m;
    const double inv_span = 1.0 / std::max(bp.h_max_m - bp.h_min_m, 1e-3);
    const double sx       = static_cast<double>(dim) / static_cast<double>(hdr.width);
    const double sz       = static_cast<double>(dim) / static_cast<double>(hdr.height);
    double       gmax     = bp.h_max_m;

    for (uint32_t y = 0; y < hdr.height; ++y) {
        const uint32_t  cz  = std::min(static_cast<uint32_t>(static_cast<double>(y) * sz), dim - 1u);
        LosMinMax*      row = bp.mips.data() + static_cast<size_t>(cz) * dim;
        const uint16_t* s   = terrain->samples.data() + static_cast<size_t>(y) * hdr.width;
        for (uint32_t x = 0; x < hdr.width; ++x) {
            const uint32_t cx  = std::min(static_cast<uint32_t>(static_cast<double>(x) * sx), dim - 1u);
            const double   h   = hdr.height_min_m + (static_cast<double>(s[x]) / 65535.0) * h_span;
            const uint16_t qmn = quantize_down(h + bc4_min_res - 1.5, bp.h_min_m, inv_span);
            const uint16_t qmx = quantize_up(h + bc4_max_res + 1.5, bp.h_min_m, inv_span);
            if (qmn < row[cx].min_q) row[cx].min_q = qmn;
            if (qmx > row[cx].max_q) row[cx].max_q = qmx;
        }
    }
    // Fill any empty cells if heightmap resolution < dim
    for (size_t i = 0; i < n0; ++i) {
        if (bp.mips[i].min_q > bp.mips[i].max_q) {
            const uint32_t cx = static_cast<uint32_t>(i % dim);
            const uint32_t cz = static_cast<uint32_t>(i / dim);
            const double   wx = bp.min_x + (static_cast<double>(cx) + 0.5) / dim * bp.size_x;
            const double   wz = bp.min_z + (static_cast<double>(cz) + 0.5) / dim * bp.size_z;
            const double   h  = heightmap_sample_m(terrain, wx, wz);
            bp.mips[i] = {quantize_down(h - 2.0, bp.h_min_m, inv_span), quantize_up(h + 2.0, bp.h_min_m, inv_span)};
        }
    }
    pyramid_build_mips(&bp);

    const auto& ins = terrain->insets;
    if (!ins.pages_cpu.empty() && !ins.regions.empty()) {
        const uint32_t ps     = ins.header.page_size;
        const uint32_t gut    = ins.header.gutter;
        const uint32_t usable = ps - 2u * gut;
        idx->insets.reserve(ins.regions.size());

        for (const auto& r : ins.regions) {
            LosPyramid ip{};
            ip.min_x   = r.world_min_x_m;
            ip.min_z   = r.world_min_z_m;
            ip.size_x  = r.world_width_m;
            ip.size_z  = r.world_depth_m;
            ip.h_min_m = r.height_min_m - 1.5;
            ip.h_max_m = r.height_max_m + 1.5;
            ip.dim     = dim;
            ip.mips.assign(n0, LosMinMax{65535u, 0u});

            if (ip.h_max_m > gmax) gmax = ip.h_max_m;

            const uint32_t tot_x  = std::max(1u, r.cols * usable);
            const uint32_t tot_z  = std::max(1u, r.rows * usable);
            const double   rh_sp  = r.height_max_m - r.height_min_m;
            const double   inv_rs = 1.0 / std::max(ip.h_max_m - ip.h_min_m, 1e-3);

            for (uint32_t pz = 0; pz < r.rows; ++pz) {
                for (uint32_t px = 0; px < r.cols; ++px) {
                    const uint32_t  slice = r.base_slice + pz * r.cols + px;
                    const uint16_t* page  = ins.pages_cpu.data() + static_cast<size_t>(slice) * ps * ps;
                    for (uint32_t ly = 0; ly < usable; ++ly) {
                        const uint32_t  gy  = pz * usable + ly;
                        const uint32_t  cz  = std::min(static_cast<uint32_t>((static_cast<uint64_t>(gy) * dim) / tot_z), dim - 1u);
                        LosMinMax*      dst = ip.mips.data() + static_cast<size_t>(cz) * dim;
                        const uint16_t* src = page + static_cast<size_t>(ly + gut) * ps + gut;
                        for (uint32_t lx = 0; lx < usable; ++lx) {
                            const uint32_t gx  = px * usable + lx;
                            const uint32_t cx  = std::min(static_cast<uint32_t>((static_cast<uint64_t>(gx) * dim) / tot_x), dim - 1u);
                            const double   h   = r.height_min_m + (static_cast<double>(src[lx]) / 65535.0) * rh_sp;
                            const uint16_t qmn = quantize_down(h - 1.0, ip.h_min_m, inv_rs);
                            const uint16_t qmx = quantize_up(h + 1.0, ip.h_min_m, inv_rs);
                            if (qmn < dst[cx].min_q) dst[cx].min_q = qmn;
                            if (qmx > dst[cx].max_q) dst[cx].max_q = qmx;
                        }
                    }
                }
            }
            for (size_t i = 0; i < n0; ++i) {
                if (ip.mips[i].min_q > ip.mips[i].max_q) {
                    const uint32_t cx = static_cast<uint32_t>(i % dim);
                    const uint32_t cz = static_cast<uint32_t>(i / dim);
                    const double   wx = ip.min_x + (static_cast<double>(cx) + 0.5) / dim * ip.size_x;
                    const double   wz = ip.min_z + (static_cast<double>(cz) + 0.5) / dim * ip.size_z;
                    const double   h  = heightmap_sample_m(terrain, wx, wz);
                    ip.mips[i] = {quantize_down(h - 1.0, ip.h_min_m, inv_rs), quantize_up(h + 1.0, ip.h_min_m, inv_rs)};
                }
            }
            pyramid_build_mips(&ip);
            idx->insets.push_back(std::move(ip));
        }
    }

    idx->global_max_m = gmax;
}

bool terrain_los_trace(
    const HeightMapAsset* terrain,
    const TerrainLosIndex* idx,
    double ax, double ay, double az,
    double bx, double by, double bz,
    double* out_hit_t)
{
    return terrain_los_trace_internal(terrain, idx, ax, ay, az, bx, by, bz, out_hit_t, nullptr, nullptr);
}

bool sensors_has_los(
    const lockstep::Frame* frame,
    const HeightMapAsset* terrain,
    const TerrainLosIndex* los_idx,
    lockstep::Entity a,
    lockstep::Entity b,
    double eye_offset_m,
    LosWitness* witness)
{
    if (!frame) return false;
    const auto* xa = lockstep::frame_get_const<lockstep::SimTransform>(frame, a);
    const auto* xb = lockstep::frame_get_const<lockstep::SimTransform>(frame, b);
    if (!xa || !xb) return false;

    const double ax = xa->x, ay = xa->y + eye_offset_m, az = xa->z;
    const double bx = xb->x, by = xb->y + eye_offset_m, bz = xb->z;
    const double dx = bx - ax, dy = by - ay, dz = bz - az;

    // Temporal ridge witness: test the point on the new segment closest to last tick's blocking ridge
    if (witness && witness->target_raw == b.raw && terrain && !terrain->samples.empty()) {
        const double len2 = dx * dx + dz * dz;
        if (len2 > 1.0) {
            const double t = ((witness->hx - ax) * dx + (witness->hz - az) * dz) / len2;
            if (t > 0.02 && t < 0.98) {
                const double px  = ax + dx * t;
                const double pz  = az + dz * t;
                const double py  = ay + dy * t;
                const double gnd = heightmap_sample_m(terrain, px, pz);
                if (py <= gnd) {
                    witness->hx        = px;
                    witness->hz        = pz;
                    witness->terrain_y = static_cast<float>(gnd);
                    return false;
                }
            }
        }
    }

    double hit_t = 1.0;
    const bool clear = terrain_los_trace_internal(
        terrain, los_idx, ax, ay, az, bx, by, bz, witness ? &hit_t : nullptr, nullptr, nullptr);
    if (witness) {
        if (!clear) {
            const double px    = ax + dx * hit_t;
            const double pz    = az + dz * hit_t;
            witness->hx        = px;
            witness->hz        = pz;
            witness->terrain_y = static_cast<float>(ay + dy * hit_t);
            witness->target_raw = b.raw;
        } else {
            witness->target_raw = 0;
        }
    }
    return clear;
}

void sensors_step_frame(
    lockstep::Frame* frame,
    const HeightMapAsset* terrain,
    const TerrainLosIndex* los_idx,
    const SensorStepConfig& cfg,
    SensorScratch* scratch_ptr,
    SensorProfileStats* stats)
{
    if (!frame) return;
    auto* intel = lockstep::frame_singleton<TeamIntelState>(frame);
    if (!intel) return;

    using Clock = std::chrono::steady_clock;
    auto us_since = [](Clock::time_point t0) -> double {
        return std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
    };
    const auto t_total = stats ? Clock::now() : Clock::time_point{};

    SensorScratch  local_scratch;
    SensorScratch& sc = scratch_ptr ? *scratch_ptr : local_scratch;

    const uint32_t cur_tick = static_cast<uint32_t>(frame->tick);
    const uint32_t stagger  = std::max<uint32_t>(1u, cfg.stagger_ticks);
    const uint32_t phase    = cur_tick % stagger;

    // 1. Rebuild O(1) transient per-team track lookup maps
    const uint32_t stride = std::max<uint32_t>(frame->max_entities, 64u);
    sc.entity_stride      = stride;
    sc.live_q.assign(static_cast<size_t>(kSensorMaxTeams) * stride, 0u);
    sc.track_slot.assign(static_cast<size_t>(kSensorMaxTeams) * stride, -1);
    sc.los_cache.assign(kLosCacheSize, SensorScratch::LosCacheSlot{0, 0});

    for (uint32_t t = 0; t < kSensorMaxTeams; ++t) {
        const TeamTrackTable& tbl = intel->teams[t];
        uint8_t* lq = sc.live_q.data()     + static_cast<size_t>(t) * stride;
        int32_t* ts = sc.track_slot.data() + static_cast<size_t>(t) * stride;
        for (uint32_t i = 0; i < tbl.count; ++i) {
            const TrackEntry& e   = tbl.entries[i];
            const uint32_t    idx = lockstep::entity_index(lockstep::Entity{e.target_raw});
            if (idx < stride) {
                ts[idx] = static_cast<int32_t>(i);
                const uint32_t age = (cur_tick >= e.last_seen_tick) ? (cur_tick - e.last_seen_tick) : 0u;
                if (age < stagger) lq[idx] = e.quality;
            }
        }
    }

    // 2. Pack alive units and build flat 2D counting-sort spatial grid
    const auto t_grid = stats ? Clock::now() : Clock::time_point{};
    sc.raw_units.clear();
    sc.emitters.clear();

    double min_x =  1e30, max_x = -1e30;
    double min_z =  1e30, max_z = -1e30;

    lockstep::frame_each_const<lockstep::SimTransform, SignatureComp>(
        frame, [&](lockstep::Entity e, const lockstep::SimTransform& xf, const SignatureComp& sig) {
            const auto* sen = lockstep::frame_get_const<SensorComp>(frame, e);
            const auto* air = lockstep::frame_get_const<AirMoverComp>(frame, e);
            const uint8_t team = sen ? sen->team : 0u;
            if (team >= kSensorMaxTeams) return;

            double fx = 0.0, fz = 1.0;
            unit_forward_xz(xf, air, &fx, &fz);

            SensorScratch::UnitSnap u{};
            u.entity          = e;
            u.x               = xf.x;
            u.y               = xf.y;
            u.z               = xf.z;
            u.fwd_x           = fx;
            u.fwd_z           = fz;
            u.optical         = sig.optical;
            u.thermal         = sig.thermal;
            u.radar_rcs       = sig.radar_rcs;
            u.em_emission     = sig.em_emission;
            u.spool           = air ? static_cast<float>(air->thrust_spool) : 0.0f;
            u.team            = team;
            u.low_alt         = (air && air->alt_blend < 0.35) ? 1u : 0u;
            u.active_radar_on = (sen && sen->active_radar_on != 0) ? 1u : 0u;
            sc.raw_units.push_back(u);

            if (xf.x < min_x) min_x = xf.x;
            if (xf.x > max_x) max_x = xf.x;
            if (xf.z < min_z) min_z = xf.z;
            if (xf.z > max_z) max_z = xf.z;
        });

    uint32_t grid_w    = 1;
    uint32_t grid_h    = 1;
    uint32_t num_cells = 1;
    double   cell_m    = kMinSpatialCellM;
    double   inv_cell  = 1.0 / cell_m;

    if (!sc.raw_units.empty()) {
        const double span_x = std::max(max_x - min_x, 1.0);
        const double span_z = std::max(max_z - min_z, 1.0);
        cell_m   = std::max(kMinSpatialCellM, std::max(span_x, span_z) / static_cast<double>(kMaxSpatialGridDim - 1u));
        inv_cell = 1.0 / cell_m;
        grid_w   = std::clamp(static_cast<uint32_t>(std::floor(span_x * inv_cell)) + 1u, 1u, kMaxSpatialGridDim);
        grid_h   = std::clamp(static_cast<uint32_t>(std::floor(span_z * inv_cell)) + 1u, 1u, kMaxSpatialGridDim);
        num_cells = grid_w * grid_h;

        const uint32_t num_buckets = kSensorMaxTeams * num_cells;
        sc.bucket_counts.assign(num_buckets, 0u);
        sc.rem_unspotted.assign(num_buckets, 0u);

        for (auto& u : sc.raw_units) {
            const uint32_t cx = std::min(static_cast<uint32_t>(std::max(0.0, (u.x - min_x) * inv_cell)), grid_w - 1u);
            const uint32_t cz = std::min(static_cast<uint32_t>(std::max(0.0, (u.z - min_z) * inv_cell)), grid_h - 1u);
            u.cell_idx        = cz * grid_w + cx;
            sc.bucket_counts[static_cast<size_t>(u.team) * num_cells + u.cell_idx] += 1u;

            if (u.active_radar_on != 0 && u.em_emission > 0.0f) {
                sc.emitters.push_back({u.entity, u.x, u.y, u.z, u.em_emission, u.cell_idx, u.team});
            }

            const uint32_t eidx = lockstep::entity_index(u.entity);
            for (uint32_t vt = 0; vt < kSensorMaxTeams; ++vt) {
                if (vt == u.team) continue;
                const uint8_t q = (eidx < stride) ? sc.live_q[static_cast<size_t>(vt) * stride + eidx] : 0u;
                if (q < static_cast<uint8_t>(TrackQuality::Identified)) {
                    sc.rem_unspotted[static_cast<size_t>(vt) * num_cells + u.cell_idx] += 1u;
                }
            }
        }

        sc.bucket_offsets.resize(static_cast<size_t>(num_buckets) + 1u);
        uint32_t sum = 0;
        for (uint32_t b = 0; b < num_buckets; ++b) {
            sc.bucket_offsets[b] = sum;
            sum += sc.bucket_counts[b];
        }
        sc.bucket_offsets[num_buckets] = sum;

        sc.grid_units.resize(sc.raw_units.size());
        std::vector<uint32_t>& write_pos = sc.bucket_counts; // Reuse buffer as write cursor
        for (uint32_t b = 0; b < num_buckets; ++b) write_pos[b] = sc.bucket_offsets[b];
        for (const auto& u : sc.raw_units) {
            const uint32_t b = static_cast<uint32_t>(u.team) * num_cells + u.cell_idx;
            sc.grid_units[write_pos[b]++] = u;
        }
    }
    if (stats) stats->jolt_query_us += us_since(t_grid);

    auto check_los_cached = [&](lockstep::Entity a, double ax, double ay, double az,
                                lockstep::Entity b, double bx, double by, double bz,
                                double* obs_los_us) -> bool {
        const uint64_t key  = los_pair_key(a, b);
        const uint32_t slot = los_pair_slot(key);
        if (sc.los_cache[slot].key == key) {
            if (stats) stats->los_cache_hits += 1;
            return sc.los_cache[slot].clear != 0;
        }
        if (stats) stats->los_traces += 1;
        const auto t_l = stats ? Clock::now() : Clock::time_point{};
        uint64_t ray_samples = 0;
        bool     coarse_skip = false;
        const bool clear = terrain_los_trace_internal(
            terrain, los_idx,
            ax, ay + cfg.eye_offset_m, az,
            bx, by + cfg.eye_offset_m, bz,
            nullptr,
            stats ? &ray_samples : nullptr,
            stats ? &coarse_skip : nullptr);
        if (stats) {
            *obs_los_us            += us_since(t_l);
            stats->los_ray_samples += ray_samples;
            if (coarse_skip) stats->los_coarse_skips += 1;
        }
        sc.los_cache[slot] = {key, clear ? uint8_t{1} : uint8_t{0}};
        return clear;
    };

    // 3. Sweep staggered observers using cone-culled flat 2D grid + unspotted cell skipping + separate RWR pass
    if (!sc.raw_units.empty()) {
        lockstep::frame_each_const<lockstep::SimTransform, SensorComp>(
            frame, [&](lockstep::Entity obs_e, const lockstep::SimTransform& obs_xf, const SensorComp& obs_sen) {
                if (obs_sen.team >= kSensorMaxTeams || obs_sen.slot_count == 0) return;
                if ((lockstep::entity_index(obs_e) % stagger) != phase) return;

                const uint8_t nslots = std::min<uint8_t>(obs_sen.slot_count, static_cast<uint8_t>(kSensorMaxSlots));
                float max_r       = 0.0f;
                float min_cos_fov = 1.0f;
                float rwr_range_m = 0.0f;
                for (uint8_t s = 0; s < nslots; ++s) {
                    const SensorSlot& slot = obs_sen.slots[s];
                    if (slot.enabled == 0) continue;
                    if (slot.kind == SensorKind::PassiveRwr) {
                        rwr_range_m = std::max(rwr_range_m, slot.max_range_m * slot.sensitivity);
                        continue;
                    }
                    if (slot.kind == SensorKind::ActiveRadar && obs_sen.active_radar_on == 0) continue;
                    max_r       = std::max(max_r, slot.max_range_m * slot.sensitivity * kMaxSigRadiusScale);
                    min_cos_fov = std::min(min_cos_fov, slot.cos_half_fov);
                }
                if (max_r <= 0.0f && rwr_range_m <= 0.0f) return;

                if (stats) stats->observers += 1;

                TeamTrackTable* team_table = &intel->teams[obs_sen.team];
                uint8_t*        team_lq    = sc.live_q.data()        + static_cast<size_t>(obs_sen.team) * stride;
                int32_t*        team_ts    = sc.track_slot.data()    + static_cast<size_t>(obs_sen.team) * stride;
                uint16_t*       team_rem   = sc.rem_unspotted.data() + static_cast<size_t>(obs_sen.team) * num_cells;

                double obs_los_us = 0.0;
                double obs_trk_us = 0.0;

                if (max_r > 0.0f) {
                    const auto t_cands = stats ? Clock::now() : Clock::time_point{};
                    double fwd_x = 0.0, fwd_z = 1.0;
                    unit_forward_xz(obs_xf, lockstep::frame_get_const<AirMoverComp>(frame, obs_e), &fwd_x, &fwd_z);

                    const double r    = static_cast<double>(max_r);
                    const double r_sq = r * r;
                    const bool   use_cone = (min_cos_fov > 0.01f); // Forward cone < ~89 deg

                    // Compute tight sector AABB for directional cones or circle AABB for wide/omni sensors
                    double q_min_x = obs_xf.x - r, q_max_x = obs_xf.x + r;
                    double q_min_z = obs_xf.z - r, q_max_z = obs_xf.z + r;
                    double nLx = 0.0, nLz = 0.0, nRx = 0.0, nRz = 0.0;

                    if (use_cone) {
                        const double cos_h = static_cast<double>(min_cos_fov);
                        const double sin_h = std::sqrt(std::max(0.0, 1.0 - cos_h * cos_h));
                        const double rgt_x =  fwd_z;
                        const double rgt_z = -fwd_x;

                        // Inward normals of the left and right cone half-planes
                        nRx = fwd_x * sin_h - rgt_x * cos_h;
                        nRz = fwd_z * sin_h - rgt_z * cos_h;
                        nLx = fwd_x * sin_h + rgt_x * cos_h;
                        nLz = fwd_z * sin_h + rgt_z * cos_h;

                        const double lx = obs_xf.x + (fwd_x * cos_h - rgt_x * sin_h) * r;
                        const double lz = obs_xf.z + (fwd_z * cos_h - rgt_z * sin_h) * r;
                        const double rx = obs_xf.x + (fwd_x * cos_h + rgt_x * sin_h) * r;
                        const double rz = obs_xf.z + (fwd_z * cos_h + rgt_z * sin_h) * r;

                        q_min_x = std::min(obs_xf.x, std::min(lx, rx));
                        q_max_x = std::max(obs_xf.x, std::max(lx, rx));
                        q_min_z = std::min(obs_xf.z, std::min(lz, rz));
                        q_max_z = std::max(obs_xf.z, std::max(lz, rz));
                        if ( fwd_x >= cos_h) q_max_x = std::max(q_max_x, obs_xf.x + r);
                        if (-fwd_x >= cos_h) q_min_x = std::min(q_min_x, obs_xf.x - r);
                        if ( fwd_z >= cos_h) q_max_z = std::max(q_max_z, obs_xf.z + r);
                        if (-fwd_z >= cos_h) q_min_z = std::min(q_min_z, obs_xf.z - r);
                    }

                    const int cx0 = std::clamp(static_cast<int>(std::floor((q_min_x - min_x) * inv_cell)), 0, static_cast<int>(grid_w) - 1);
                    const int cx1 = std::clamp(static_cast<int>(std::floor((q_max_x - min_x) * inv_cell)), 0, static_cast<int>(grid_w) - 1);
                    const int cz0 = std::clamp(static_cast<int>(std::floor((q_min_z - min_z) * inv_cell)), 0, static_cast<int>(grid_h) - 1);
                    const int cz1 = std::clamp(static_cast<int>(std::floor((q_max_z - min_z) * inv_cell)), 0, static_cast<int>(grid_h) - 1);

                    for (int cz = cz0; cz <= cz1; ++cz) {
                        const double cell_z0 = min_z + static_cast<double>(cz) * cell_m;
                        const double cell_z1 = cell_z0 + cell_m;
                        const double dz_cl   = (obs_xf.z < cell_z0) ? (cell_z0 - obs_xf.z)
                                             : (obs_xf.z > cell_z1) ? (obs_xf.z - cell_z1) : 0.0;
                        const double dz_cl2  = dz_cl * dz_cl;
                        if (dz_cl2 > r_sq) continue;

                        for (int cx = cx0; cx <= cx1; ++cx) {
                            const uint32_t cidx = static_cast<uint32_t>(cz) * grid_w + static_cast<uint32_t>(cx);
                            if (team_rem[cidx] == 0u) continue;

                            const double cell_x0 = min_x + static_cast<double>(cx) * cell_m;
                            const double cell_x1 = cell_x0 + cell_m;
                            const double dx_cl   = (obs_xf.x < cell_x0) ? (cell_x0 - obs_xf.x)
                                                 : (obs_xf.x > cell_x1) ? (obs_xf.x - cell_x1) : 0.0;
                            if (dx_cl * dx_cl + dz_cl2 > r_sq) continue;

                            if (use_cone) {
                                // P-vertex half-plane rejection (exact, zero false negatives)
                                const double pxF = (fwd_x >= 0.0) ? (cell_x1 - obs_xf.x) : (cell_x0 - obs_xf.x);
                                const double pzF = (fwd_z >= 0.0) ? (cell_z1 - obs_xf.z) : (cell_z0 - obs_xf.z);
                                if (fwd_x * pxF + fwd_z * pzF < 0.0) continue;

                                const double pxR = (nRx >= 0.0) ? (cell_x1 - obs_xf.x) : (cell_x0 - obs_xf.x);
                                const double pzR = (nRz >= 0.0) ? (cell_z1 - obs_xf.z) : (cell_z0 - obs_xf.z);
                                if (nRx * pxR + nRz * pzR < 0.0) continue;

                                const double pxL = (nLx >= 0.0) ? (cell_x1 - obs_xf.x) : (cell_x0 - obs_xf.x);
                                const double pzL = (nLz >= 0.0) ? (cell_z1 - obs_xf.z) : (cell_z0 - obs_xf.z);
                                if (nLx * pxL + nLz * pzL < 0.0) continue;
                            }

                            for (uint32_t tt = 0; tt < kSensorMaxTeams; ++tt) {
                                if (tt == obs_sen.team) continue;
                                const uint32_t b   = tt * num_cells + cidx;
                                const uint32_t beg = sc.bucket_offsets[b];
                                const uint32_t end = sc.bucket_offsets[b + 1u];
                                if (beg == end) continue;
                                if (stats) stats->jolt_candidates += (end - beg);

                                for (uint32_t i = beg; i < end; ++i) {
                                    const SensorScratch::UnitSnap& tgt = sc.grid_units[i];
                                    const uint32_t tidx  = lockstep::entity_index(tgt.entity);
                                    const uint8_t  cur_q = (tidx < stride) ? team_lq[tidx] : 0u;
                                    if (cur_q >= static_cast<uint8_t>(TrackQuality::Identified)) {
                                        if (stats) stats->short_circuited += 1;
                                        continue;
                                    }

                                    const double dx   = tgt.x - obs_xf.x;
                                    const double dy   = tgt.y - obs_xf.y;
                                    const double dz   = tgt.z - obs_xf.z;
                                    const double d2   = dx * dx + dy * dy + dz * dz;
                                    if (d2 > r_sq) continue;

                                    const double dist    = std::sqrt(d2);
                                    const double dist_xz = std::hypot(dx, dz);
                                    const double cos_ang = (dist_xz > 1e-6) ? ((dx * fwd_x + dz * fwd_z) / dist_xz) : 1.0;

                                    TrackQuality best_q    = TrackQuality::None;
                                    SensorKind   best_kind = SensorKind::Optical;
                                    for (uint8_t s = 0; s < nslots; ++s) {
                                        TrackQuality q = evaluate_non_rwr_slot(
                                            obs_sen.slots[s], obs_sen.active_radar_on != 0,
                                            dist, cos_ang, tgt);
                                        if (static_cast<uint8_t>(q) > static_cast<uint8_t>(best_q)) {
                                            best_q    = q;
                                            best_kind = obs_sen.slots[s].kind;
                                        }
                                    }
                                    if (best_q == TrackQuality::None) continue;
                                    if (static_cast<uint8_t>(best_q) <= cur_q) {
                                        if (stats) stats->short_circuited += 1;
                                        continue;
                                    }

                                    if (stats) stats->cone_sig_passed += 1;
                                    if (!check_los_cached(obs_e, obs_xf.x, obs_xf.y, obs_xf.z,
                                                          tgt.entity, tgt.x, tgt.y, tgt.z, &obs_los_us)) {
                                        continue;
                                    }

                                    const auto t_u = stats ? Clock::now() : Clock::time_point{};
                                    upsert_track_indexed(team_table, team_lq, team_ts, team_rem, stride, tgt.cell_idx,
                                                         tgt.entity, cur_tick, tgt.x, tgt.y, tgt.z, best_q, best_kind);
                                    if (stats) {
                                        obs_trk_us        += us_since(t_u);
                                        stats->detections += 1;
                                    }
                                }
                            }
                        }
                    }
                    if (stats) {
                        const double cands_us = us_since(t_cands);
                        stats->cone_eval_us  += std::max(0.0, cands_us - obs_los_us - obs_trk_us);
                    }
                }

                // Passive RWR checks pre-collected active enemy emitters
                if (rwr_range_m > 0.0f && !sc.emitters.empty()) {
                    const auto t_rwr = stats ? Clock::now() : Clock::time_point{};
                    double rwr_los_us = 0.0;
                    double rwr_trk_us = 0.0;
                    for (const auto& em : sc.emitters) {
                        if (em.team == obs_sen.team) continue;
                        const uint32_t tidx = lockstep::entity_index(em.entity);
                        if (tidx < stride && team_lq[tidx] >= static_cast<uint8_t>(TrackQuality::EmissionPing)) {
                            if (stats) stats->short_circuited += 1;
                            continue;
                        }
                        const double dx   = em.x - obs_xf.x;
                        const double dy   = em.y - obs_xf.y;
                        const double dz   = em.z - obs_xf.z;
                        const double r_sq = static_cast<double>(rwr_range_m) * static_cast<double>(rwr_range_m) * static_cast<double>(em.em_emission);
                        if (dx * dx + dy * dy + dz * dz > r_sq) continue;

                        if (stats) stats->cone_sig_passed += 1;
                        if (!check_los_cached(obs_e, obs_xf.x, obs_xf.y, obs_xf.z,
                                              em.entity, em.x, em.y, em.z, &rwr_los_us)) {
                            continue;
                        }
                        const auto t_u = stats ? Clock::now() : Clock::time_point{};
                        upsert_track_indexed(team_table, team_lq, team_ts, team_rem, stride, em.cell_idx,
                                             em.entity, cur_tick, em.x, em.y, em.z,
                                             TrackQuality::EmissionPing, SensorKind::PassiveRwr);
                        if (stats) {
                            rwr_trk_us        += us_since(t_u);
                            stats->detections += 1;
                        }
                    }
                    obs_los_us += rwr_los_us;
                    obs_trk_us += rwr_trk_us;
                    if (stats) {
                        const double rwr_us  = us_since(t_rwr);
                        stats->cone_eval_us += std::max(0.0, rwr_us - rwr_los_us - rwr_trk_us);
                    }
                }

                if (stats) {
                    stats->los_trace_us    += obs_los_us;
                    stats->track_update_us += obs_trk_us;
                }
            });
    }

    const auto t_decay = stats ? Clock::now() : Clock::time_point{};
    for (uint32_t t = 0; t < kSensorMaxTeams; ++t) {
        TeamTrackTable& tbl = intel->teams[t];
        uint32_t write = 0;
        for (uint32_t i = 0; i < tbl.count; ++i) {
            const TrackEntry& e = tbl.entries[i];
            const lockstep::Entity ent{e.target_raw};
            const uint32_t age = (cur_tick >= e.last_seen_tick) ? (cur_tick - e.last_seen_tick) : 0u;
            if (!lockstep::frame_is_alive(frame, ent) || age > cfg.track_memory_ticks) {
                continue;
            }
            if (write != i) tbl.entries[write] = e;
            ++write;
        }
        for (uint32_t i = write; i < tbl.count; ++i) tbl.entries[i] = {};
        tbl.count = write;
    }
    if (stats) {
        stats->track_update_us += us_since(t_decay);
        stats->total_us        += us_since(t_total);
    }
}

const TrackEntry* team_intel_find(const TeamIntelState* intel, uint8_t team, lockstep::Entity target) {
    if (!intel || team >= kSensorMaxTeams) return nullptr;
    const TeamTrackTable& tbl = intel->teams[team];
    for (uint32_t i = 0; i < tbl.count; ++i) {
        if (tbl.entries[i].target_raw == target.raw) return &tbl.entries[i];
    }
    return nullptr;
}

} // namespace rts
