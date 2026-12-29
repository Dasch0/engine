// Minimal offline SVG polygon -> MTSDF (RGB multi-channel SDF + A true SDF) baker.
// Uses msdf-atlas-gen's exact distance encoding (val = 0.5 + d / px_range) so swapping
// in msdf-atlas-gen later for curved/font atlases requires zero runtime shader changes.

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

struct Vec2 {
    float x, y;
    Vec2 operator+(Vec2 o) const { return {x + o.x, y + o.y}; }
    Vec2 operator-(Vec2 o) const { return {x - o.x, y - o.y}; }
    Vec2 operator*(float s) const { return {x * s, y * s}; }
};

static float dot2(Vec2 a, Vec2 b)   { return a.x * b.x + a.y * b.y; }
static float cross2(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }
static float len2(Vec2 v)           { return std::sqrt(dot2(v, v)); }

static bool parse_svg_polygon(const std::string& path, std::vector<Vec2>& pts, float& vb_w, float& vb_h) {
    std::ifstream in(path);
    if (!in) return false;
    std::stringstream ss;
    ss << in.rdbuf();
    std::string xml = ss.str();

    vb_w = 64.0f; vb_h = 64.0f;
    if (auto p = xml.find("viewBox=\""); p != std::string::npos) {
        float x0 = 0, y0 = 0, w = 64, h = 64;
        if (std::sscanf(xml.c_str() + p + 9, "%f %f %f %f", &x0, &y0, &w, &h) == 4) {
            vb_w = w; vb_h = h;
        }
    }

    auto p = xml.find("points=\"");
    if (p == std::string::npos) return false;
    p += 8;
    auto e = xml.find('"', p);
    if (e == std::string::npos) return false;

    std::string raw = xml.substr(p, e - p);
    for (char& ch : raw) if (ch == ',') ch = ' ';
    std::istringstream ps(raw);
    float x, y;
    while (ps >> x >> y) pts.push_back({x, y});
    return pts.size() >= 3;
}

static bool point_in_poly(Vec2 p, const std::vector<Vec2>& pts) {
    bool inside = false;
    size_t n = pts.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        Vec2 a = pts[i], b = pts[j];
        if (((a.y > p.y) != (b.y > p.y)) &&
            (p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x))
            inside = !inside;
    }
    return inside;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: cook_msdf <in.svg> <out.png> [size=64] [px_range=8]\n");
        return 1;
    }
    const char* in_svg  = argv[1];
    const char* out_png = argv[2];
    int   size     = (argc >= 4) ? std::max(16, std::atoi(argv[3])) : 64;
    float px_range = (argc >= 5) ? std::max(2.0f, std::strtof(argv[4], nullptr)) : 8.0f;

    std::vector<Vec2> pts;
    float vb_w = 64.0f, vb_h = 64.0f;
    if (!parse_svg_polygon(in_svg, pts, vb_w, vb_h)) {
        std::fprintf(stderr, "failed to parse <polygon> from %s\n", in_svg);
        return 1;
    }

    // Ensure clockwise winding in SVG Y-down space so cross2(ab, ap) > 0 is inside
    float area2 = 0.0f;
    for (size_t i = 0; i < pts.size(); ++i) {
        Vec2 a = pts[i], b = pts[(i + 1) % pts.size()];
        area2 += (b.x - a.x) * (b.y + a.y);
    }
    if (area2 > 0.0f) std::reverse(pts.begin(), pts.end());

    // Scale polygon from SVG viewBox to output texel coordinates
    float sx = static_cast<float>(size) / vb_w;
    float sy = static_cast<float>(size) / vb_h;
    for (auto& v : pts) { v.x *= sx; v.y *= sy; }

    // 3-color cyclic edge coloring (Yellow=3, Cyan=6, Magenta=5) so adjacent edges share 1 channel
    const uint8_t palette[3] = {0b011, 0b110, 0b101};
    size_t n = pts.size();
    std::vector<uint8_t> edge_col(n);
    for (size_t i = 0; i < n; ++i) edge_col[i] = palette[i % 3];
    if (n > 2 && edge_col[n - 1] == edge_col[0]) edge_col[n - 1] = palette[1];

    std::vector<uint8_t> rgba(static_cast<size_t>(size) * size * 4, 0);
    auto encode = [&](float d) -> uint8_t {
        float v = std::clamp(0.5f + d / px_range, 0.0f, 1.0f);
        return static_cast<uint8_t>(std::lround(v * 255.0f));
    };

    for (int py = 0; py < size; ++py) {
        for (int px = 0; px < size; ++px) {
            Vec2 p{px + 0.5f, py + 0.5f};

            float best_dist[3]   = {1e9f, 1e9f, 1e9f};
            float best_ortho[3]  = {-1.0f, -1.0f, -1.0f};
            float best_pseudo[3] = {-1e9f, -1e9f, -1e9f};
            float min_true_d     = 1e9f;

            for (size_t i = 0; i < n; ++i) {
                Vec2 a   = pts[i];
                Vec2 b   = pts[(i + 1) % n];
                Vec2 ab  = b - a;
                float l  = len2(ab);
                if (l < 1e-6f) continue;
                Vec2 dir = ab * (1.0f / l);
                Vec2 ap  = p - a;

                float t  = std::clamp(dot2(ap, dir) / l, 0.0f, 1.0f);
                Vec2  q  = a + ab * t;
                Vec2  df = p - q;
                float d  = len2(df);
                min_true_d = std::min(min_true_d, d);

                float ortho  = (d > 1e-6f) ? std::fabs(cross2(dir, df * (1.0f / d))) : 1.0f;
                float pseudo = cross2(dir, ap); // signed perpendicular distance to supporting line

                uint8_t mask = edge_col[i];
                for (int c = 0; c < 3; ++c) {
                    if (!(mask & (1u << c))) continue;
                    bool closer = (d < best_dist[c] - 1e-5f) ||
                                  (std::fabs(d - best_dist[c]) <= 1e-5f && ortho > best_ortho[c]);
                    if (closer) {
                        best_dist[c]   = d;
                        best_ortho[c]  = ortho;
                        best_pseudo[c] = pseudo;
                    }
                }
            }

            float true_signed = point_in_poly(p, pts) ? min_true_d : -min_true_d;
            size_t idx = (static_cast<size_t>(py) * size + px) * 4;
            rgba[idx + 0] = encode(best_pseudo[0]);
            rgba[idx + 1] = encode(best_pseudo[1]);
            rgba[idx + 2] = encode(best_pseudo[2]);
            rgba[idx + 3] = encode(true_signed);
        }
    }

    if (!stbi_write_png(out_png, size, size, 4, rgba.data(), size * 4)) {
        std::fprintf(stderr, "stbi_write_png failed: %s\n", out_png);
        return 1;
    }
    std::printf("baked MTSDF: %s (%dx%d, px_range=%.1f, %zu edges)\n", out_png, size, size, px_range, n);
    return 0;
}
