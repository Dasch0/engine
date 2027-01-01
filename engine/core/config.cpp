#include "core/config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>

namespace rts {

namespace {

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

} // namespace

float detail_clod_error_px(RenderDetail detail) {
    switch (detail) {
        case RenderDetail::Low:    return 2.6f;
        case RenderDetail::Medium: return 1.6f;
        case RenderDetail::High:   return 1.05f;
        case RenderDetail::Ultra:  return 0.65f;
    }
    return 1.05f;
}

float detail_terrain_split_mult(RenderDetail detail) {
    switch (detail) {
        case RenderDetail::Low:    return 0.95f;
        case RenderDetail::Medium: return 1.15f;
        case RenderDetail::High:   return 1.35f;
        case RenderDetail::Ultra:  return 1.75f;
    }
    return 1.35f;
}

uint32_t shadow_vsm_virtual_pages(ShadowQuality q) {
    return (q == ShadowQuality::Vsm16K) ? 128u : 64u;
}

bool settings_load(const std::string& path, GraphicsSettings* out) {
    if (!out) return false;
    std::ifstream f(path);
    if (!f) return false;

    std::string line;
    while (std::getline(f, line)) {
        if (auto hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq));
        std::string v = trim(line.substr(eq + 1));

        if (k == "width")              out->width = std::clamp(static_cast<uint32_t>(std::atoi(v.c_str())), 640u, 7680u);
        else if (k == "height")        out->height = std::clamp(static_cast<uint32_t>(std::atoi(v.c_str())), 360u, 4320u);
        else if (k == "window_mode")   out->window_mode = static_cast<WindowMode>(std::clamp(std::atoi(v.c_str()), 0, 2));
        else if (k == "shadows")       out->shadows = static_cast<ShadowQuality>(std::clamp(std::atoi(v.c_str()), 0, 3));
        else if (k == "render_detail") out->render_detail = static_cast<RenderDetail>(std::clamp(std::atoi(v.c_str()), 0, 3));
        else if (k == "ao_enabled")     out->ao_enabled = (std::atoi(v.c_str()) != 0);
        else if (k == "terrain_pom")    out->terrain_pom = (std::atoi(v.c_str()) != 0);
        else if (k == "terrain_mode")   out->terrain_mode = static_cast<TerrainShadeMode>(std::clamp(std::atoi(v.c_str()), 0, 2));
    }
    return true;
}

bool settings_save(const std::string& path, const GraphicsSettings& s) {
    std::ofstream f(path);
    if (!f) return false;
    f << "width = "         << s.width << "\n";
    f << "height = "        << s.height << "\n";
    f << "window_mode = "   << static_cast<int>(s.window_mode) << "\n";
    f << "shadows = "       << static_cast<int>(s.shadows) << "\n";
    f << "render_detail = " << static_cast<int>(s.render_detail) << "\n";
    f << "ao_enabled = "    << (s.ao_enabled ? 1 : 0) << "\n";
    f << "terrain_pom = "   << (s.terrain_pom ? 1 : 0) << "\n";
    f << "terrain_mode = "  << static_cast<int>(s.terrain_mode) << "\n";
    return true;
}

} // namespace rts
