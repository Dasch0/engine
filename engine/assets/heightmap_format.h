#pragma once

#include <cstdint>

namespace rts {

inline constexpr uint32_t kHeightMapMagic   = 0x50414D48; // "HMAP"
inline constexpr uint32_t kHeightMapVersion = 1;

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

} // namespace rts
