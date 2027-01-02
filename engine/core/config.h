#pragma once

#include <cstdint>
#include <string>

namespace rts {

enum class WindowMode : uint8_t {
    Windowed   = 0,
    Borderless = 1,
    Fullscreen = 2,
};

enum class ShadowQuality : uint8_t {
    Off      = 0,
    Simple2K = 1,
    Vsm8K    = 2,
    Vsm16K   = 3,
};

enum class RenderDetail : uint8_t {
    Low    = 0,
    Medium = 1,
    High   = 2,
    Ultra  = 3,
};

enum class TerrainShadeMode : uint8_t {
    ClayPbr     = 0,
    Heightmap   = 1,
    ClayPbrFlat = 2,
};

struct GraphicsSettings {
    uint32_t         width         = 1280;
    uint32_t         height        = 720;
    WindowMode       window_mode   = WindowMode::Windowed;
    ShadowQuality    shadows       = ShadowQuality::Vsm8K;
    RenderDetail     render_detail = RenderDetail::High;
    bool             ao_enabled    = true;
    bool             terrain_pom   = true;
    TerrainShadeMode terrain_mode  = TerrainShadeMode::ClayPbr;
};

struct ResolutionPreset {
    uint32_t    width;
    uint32_t    height;
    const char* label;
};

inline constexpr ResolutionPreset kResolutionPresets[] = {
    {1280,  720, "1280x720"},
    {1600,  900, "1600x900"},
    {1920, 1080, "1920x1080"},
    {2560, 1440, "2560x1440"},
    {3840, 2160, "3840x2160"},
};
inline constexpr uint32_t kResolutionPresetCount =
    static_cast<uint32_t>(sizeof(kResolutionPresets) / sizeof(kResolutionPresets[0]));

float detail_clod_error_px(RenderDetail detail);
float detail_terrain_split_mult(RenderDetail detail);
uint32_t shadow_vsm_virtual_pages(ShadowQuality q);

bool settings_load(const std::string& path, GraphicsSettings* out);
bool settings_save(const std::string& path, const GraphicsSettings& s);

std::string resolve_runtime_dir(const char* subdir, const char* fallback);

} // namespace rts
