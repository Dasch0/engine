#pragma once

#include <cstdint>

namespace rts {

inline constexpr uint32_t kHeightMapMagic     = 0x50414D48; // "HMAP"
inline constexpr uint32_t kHeightMapVersion   = 1;
inline constexpr uint32_t kHeightBc4Magic     = 0x34434248; // "HBC4"
inline constexpr uint32_t kHeightBc4Version   = 1;
inline constexpr uint32_t kHeightInsetMagic   = 0x534E4948; // "HINS"
inline constexpr uint32_t kHeightInsetVersion = 2;

struct HeightMapHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    double   world_width_m;
    double   world_depth_m;
    double   height_min_m;
    double   height_max_m;
    uint32_t flags;
    uint32_t reserved;
    char     source_name[128];
};

struct HeightBc4Header {
    uint32_t magic;
    uint32_t version;
    uint32_t grid_x;
    uint32_t grid_z;
    uint32_t tile_size;
    uint32_t gutter;
    uint32_t mip_levels;
    uint32_t num_tiles;
    double   world_width_m;
    double   world_depth_m;
    float    eff_cell_m;
    float    reserved[3];
};

struct HeightBc4TileMeta {
    float res_min_m;
    float res_scale_m;
    float slice_idx;
    float flags;
};

struct HeightInsetHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t page_size;
    uint32_t gutter;
    uint32_t num_regions;
    uint32_t num_pages;
    float    cell_m;
    uint32_t lowpass_size;
};

struct HeightInsetRegion {
    char     name[32];
    double   world_min_x_m;
    double   world_min_z_m;
    double   world_width_m;
    double   world_depth_m;
    double   height_min_m;
    double   height_max_m;
    uint32_t base_slice;
    uint32_t cols;
    uint32_t rows;
    float    default_skirt_m;
    float    native_res_m;
    uint32_t pad[3];
};

static_assert(sizeof(HeightBc4Header)   == 64,  "HeightBc4Header must be 64 bytes");
static_assert(sizeof(HeightBc4TileMeta) == 16,  "HeightBc4TileMeta must be 16 bytes");
static_assert(sizeof(HeightInsetHeader) == 32,  "HeightInsetHeader must be 32 bytes");
static_assert(sizeof(HeightInsetRegion) == 112, "HeightInsetRegion must be 112 bytes");

} // namespace rts
