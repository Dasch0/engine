#include "heightmap_format.h"
using namespace rts;

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

uint16_t bswap16(uint16_t v) { return static_cast<uint16_t>((v >> 8) | (v << 8)); }
uint32_t bswap32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
}

// Minimal baseline uncompressed TIFF/GeoTIFF reader (supports uint16, int16, float32 single-channel DEMs)
bool load_uncompressed_tiff(const std::string& path, uint32_t& out_w, uint32_t& out_h, std::vector<float>& out_vals) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;

    uint8_t hdr[8];
    if (std::fread(hdr, 1, 8, f) != 8) { std::fclose(f); return false; }

    bool big_endian = false;
    if (hdr[0] == 'I' && hdr[1] == 'I') big_endian = false;
    else if (hdr[0] == 'M' && hdr[1] == 'M') big_endian = true;
    else { std::fclose(f); return false; }

    auto rd16 = [&](const uint8_t* p) -> uint16_t {
        uint16_t v; std::memcpy(&v, p, 2);
        return big_endian ? bswap16(v) : v;
    };
    auto rd32 = [&](const uint8_t* p) -> uint32_t {
        uint32_t v; std::memcpy(&v, p, 4);
        return big_endian ? bswap32(v) : v;
    };

    uint16_t magic = rd16(hdr + 2);
    if (magic != 42) {
        std::fprintf(stderr, "TIFF: BigTIFF (magic=%u) not supported directly; export standard TIFF or 16-bit PNG.\n", magic);
        std::fclose(f);
        return false;
    }

    uint32_t ifd_off = rd32(hdr + 4);
    std::fseek(f, static_cast<long>(ifd_off), SEEK_SET);
    uint8_t cnt_buf[2];
    if (std::fread(cnt_buf, 1, 2, f) != 2) { std::fclose(f); return false; }
    uint16_t num_entries = rd16(cnt_buf);

    uint32_t width = 0, height = 0, bps = 0, compression = 1, sample_fmt = 1, spp = 1;
    std::vector<uint32_t> strip_offsets, strip_byte_counts;

    auto read_u32_array = [&](uint16_t type, uint32_t count, uint32_t val_or_off, std::vector<uint32_t>& dst) {
        dst.clear();
        if (count == 1) {
            if (type == 3) dst.push_back(big_endian ? (val_or_off >> 16) : (val_or_off & 0xFFFFu));
            else dst.push_back(val_or_off);
            return;
        }
        long save = std::ftell(f);
        std::fseek(f, static_cast<long>(val_or_off), SEEK_SET);
        dst.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            if (type == 3) {
                uint8_t b[2]; std::fread(b, 1, 2, f);
                dst[i] = rd16(b);
            } else {
                uint8_t b[4]; std::fread(b, 1, 4, f);
                dst[i] = rd32(b);
            }
        }
        std::fseek(f, save, SEEK_SET);
    };

    for (uint16_t i = 0; i < num_entries; ++i) {
        uint8_t e[12];
        if (std::fread(e, 1, 12, f) != 12) break;
        uint16_t tag   = rd16(e + 0);
        uint16_t type  = rd16(e + 2);
        uint32_t count = rd32(e + 4);
        uint32_t val_u32 = rd32(e + 8);
        uint32_t scalar = (type == 3 && count == 1) ? rd16(e + 8) : val_u32;

        if (tag == 256) width = scalar;
        else if (tag == 257) height = scalar;
        else if (tag == 258) bps = scalar;
        else if (tag == 259) compression = scalar;
        else if (tag == 273) read_u32_array(type, count, val_u32, strip_offsets);
        else if (tag == 277) spp = scalar;
        else if (tag == 279) read_u32_array(type, count, val_u32, strip_byte_counts);
        else if (tag == 339) sample_fmt = scalar; // 1=uint, 2=int, 3=ieee float
    }

    if (compression != 1) {
        std::fprintf(stderr, "TIFF: compressed TIFF (compression=%u) not supported directly. Export uncompressed TIFF, 16-bit PNG, or raw .r16/.img.\n", compression);
        std::fclose(f);
        return false;
    }
    if (width == 0 || height == 0 || strip_offsets.empty() || (bps != 8 && bps != 16 && bps != 32)) {
        std::fprintf(stderr, "TIFF: unsupported layout (%ux%u, bps=%u, spp=%u, strips=%zu).\n",
                     width, height, bps, spp, strip_offsets.size());
        std::fclose(f);
        return false;
    }

    const size_t total = static_cast<size_t>(width) * height;
    out_vals.assign(total, 0.0f);
    std::vector<uint8_t> buf;
    size_t px_written = 0;
    const size_t bytes_per_px = (bps / 8) * spp;

    for (size_t si = 0; si < strip_offsets.size() && px_written < total; ++si) {
        uint32_t bcount = (si < strip_byte_counts.size())
            ? strip_byte_counts[si]
            : static_cast<uint32_t>((total - px_written) * bytes_per_px);
        buf.resize(bcount);
        std::fseek(f, static_cast<long>(strip_offsets[si]), SEEK_SET);
        size_t got = std::fread(buf.data(), 1, bcount, f);
        size_t n_px = std::min(got / bytes_per_px, total - px_written);

        for (size_t k = 0; k < n_px; ++k) {
            const uint8_t* p = buf.data() + k * bytes_per_px;
            float val = 0.0f;
            if (bps == 8) {
                val = static_cast<float>(p[0]) / 255.0f;
            } else if (bps == 16) {
                uint16_t raw = rd16(p);
                if (sample_fmt == 2) val = static_cast<float>(static_cast<int16_t>(raw));
                else val = static_cast<float>(raw);
            } else if (bps == 32) {
                uint32_t raw = rd32(p);
                if (sample_fmt == 3) {
                    std::memcpy(&val, &raw, 4);
                    if (!std::isfinite(val) || std::fabs(val) > 1e8f) val = 0.0f; // handle NODATA
                } else if (sample_fmt == 2) {
                    val = static_cast<float>(static_cast<int32_t>(raw));
                } else {
                    val = static_cast<float>(raw);
                }
            }
            out_vals[px_written++] = val;
        }
    }

    std::fclose(f);
    out_w = width;
    out_h = height;
    return true;
}

bool load_raw_binary(
    const std::string& path, uint32_t w, uint32_t /*h*/, const std::string& fmt,
    uint32_t crop_x, uint32_t crop_y, uint32_t crop_w, uint32_t crop_h,
    std::vector<float>& out_vals)
{
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { std::fprintf(stderr, "Failed to open raw file: %s\n", path.c_str()); return false; }

    const size_t elem_bytes = (fmt == "f32le" || fmt == "f32be") ? 4 : 2;
    out_vals.resize(static_cast<size_t>(crop_w) * crop_h);
    std::vector<uint8_t> row_buf(static_cast<size_t>(crop_w) * elem_bytes);

    for (uint32_t r = 0; r < crop_h; ++r) {
        uint64_t off = (static_cast<uint64_t>(crop_y + r) * w + crop_x) * elem_bytes;
        if (std::fseek(f, static_cast<long>(off), SEEK_SET) != 0 ||
            std::fread(row_buf.data(), elem_bytes, crop_w, f) != crop_w) {
            std::fprintf(stderr, "Unexpected EOF reading raw heightmap row %u\n", r);
            std::fclose(f);
            return false;
        }
        for (uint32_t c = 0; c < crop_w; ++c) {
            const uint8_t* p = row_buf.data() + static_cast<size_t>(c) * elem_bytes;
            float val = 0.0f;
            if (fmt == "s16be") {
                uint16_t u; std::memcpy(&u, p, 2);
                val = static_cast<float>(static_cast<int16_t>(bswap16(u)));
            } else if (fmt == "s16le") {
                int16_t s; std::memcpy(&s, p, 2);
                val = static_cast<float>(s);
            } else if (fmt == "u16be") {
                uint16_t u; std::memcpy(&u, p, 2);
                val = static_cast<float>(bswap16(u));
            } else if (fmt == "u16le") {
                uint16_t u; std::memcpy(&u, p, 2);
                val = static_cast<float>(u);
            } else if (fmt == "f32le") {
                std::memcpy(&val, p, 4);
                if (!std::isfinite(val)) val = 0.0f;
            } else if (fmt == "f32be") {
                uint32_t u; std::memcpy(&u, p, 4); u = bswap32(u);
                std::memcpy(&val, &u, 4);
                if (!std::isfinite(val)) val = 0.0f;
            }
            out_vals[static_cast<size_t>(r) * crop_w + c] = val;
        }
    }
    std::fclose(f);
    return true;
}

// Synthetic MOLA-scale Mars reference fixture (4,000km x 4,000km Valles-like chasm + basins + shield volcano)
// Purely for testing 4,000km scale & RTS camera before dropping in a real MOLA .img / TerreSculptor PNG!
void generate_mola_scale_test_fixture(uint32_t N, std::vector<float>& out_m) {
    out_m.resize(static_cast<size_t>(N) * N);
    auto h32 = [](uint32_t x) {
        x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x;
    };
    auto h21 = [&](int ix, int iz, uint32_t s) {
        return static_cast<float>(h32(static_cast<uint32_t>(ix) * 374761393u + static_cast<uint32_t>(iz) * 668265263u + s * 1442695041u) & 0xFFFFFFu) / 16777216.0f;
    };
    auto vn = [&](float x, float z, uint32_t s) {
        int ix = static_cast<int>(std::floor(x)), iz = static_cast<int>(std::floor(z));
        float fx = x - ix, fz = z - iz;
        float ux = fx * fx * (3.0f - 2.0f * fx), uz = fz * fz * (3.0f - 2.0f * fz);
        float a = h21(ix, iz, s), b = h21(ix + 1, iz, s), c = h21(ix, iz + 1, s), d = h21(ix + 1, iz + 1, s);
        return (a + (b - a) * ux) + ((c + (d - c) * ux) - (a + (b - a) * ux)) * uz;
    };
    auto fbm = [&](float x, float z, int oct, uint32_t s) {
        float sum = 0.0f, amp = 0.5f, f = 1.0f;
        for (int i = 0; i < oct; ++i) {
            sum += amp * (vn(x * f, z * f, s + i * 37u) * 2.0f - 1.0f);
            float nx = x * 0.8f - z * 0.6f, nz = x * 0.6f + z * 0.8f;
            x = nx; z = nz; f *= 2.02f; amp *= 0.5f;
        }
        return sum;
    };
    auto clampf = [](float v, float lo, float hi) { return std::max(lo, std::min(hi, v)); };
    auto ss = [&](float e0, float e1, float x) {
        float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };

    struct Crater { float x, z, r, depth, rim; };
    static const Crater kCraters[] = {
        { -920.0f,  680.0f, 320.0f, 3600.0f, 1100.0f },
        {  880.0f, -740.0f, 260.0f, 3100.0f,  950.0f },
        {  420.0f,  860.0f, 195.0f, 2400.0f,  720.0f },
        { -480.0f, -820.0f, 175.0f, 2200.0f,  680.0f },
        { 1260.0f,  240.0f, 230.0f, 2700.0f,  820.0f },
        { -1340.0f,-260.0f, 290.0f, 3200.0f,  980.0f },
        {   160.0f, -210.0f, 82.0f, 1250.0f,  420.0f },
        {  -240.0f,  260.0f, 64.0f,  980.0f,  340.0f },
        {   540.0f,  280.0f, 95.0f, 1450.0f,  480.0f },
        {  -760.0f, -180.0f, 70.0f, 1100.0f,  370.0f },
        {   -40.0f,  520.0f, 45.0f,  760.0f,  260.0f },
        {   710.0f, -290.0f, 52.0f,  840.0f,  290.0f },
    };

    // Coordinate in km in [-2000, +2000]
    for (uint32_t iz = 0; iz < N; ++iz) {
        float z_km = (static_cast<float>(iz) / (N - 1) - 0.5f) * 4000.0f;
        for (uint32_t ix = 0; ix < N; ++ix) {
            float x_km = (static_cast<float>(ix) / (N - 1) - 0.5f) * 4000.0f;

            // Broad Tharsis-like highland slope from west (+4500m) to eastern northern lowlands (-2500m)
            float h = -800.0f + (-x_km * 0.85f + z_km * 0.45f) + fbm(x_km / 950.0f, z_km / 950.0f, 5, 17u) * 2400.0f;

            // Massive Valles Marineris-style tectonic rift canyon (~2,600 km long, 120-260 km wide, ~6 km deep!)
            float rift_center_z = std::sin(x_km / 620.0f) * 180.0f + fbm(x_km / 280.0f, z_km / 280.0f, 3, 73u) * 75.0f;
            float rift_dist     = std::fabs(z_km - rift_center_z);
            float rift_len_env  = 1.0f - ss(950.0f, 1650.0f, std::fabs(x_km));
            float rift_half_w   = 95.0f + 55.0f * (0.5f + 0.5f * std::cos(x_km / 260.0f));
            float rift_wall     = 1.0f - ss(rift_half_w * 0.55f, rift_half_w * 1.15f, rift_dist);
            h -= rift_wall * rift_len_env * 6200.0f;

            // Giant shield volcano (Tharsis-style, ~650 km base, +12 km peak with caldera) in NW quadrant
            float vx = x_km + 1150.0f, vz = z_km + 1080.0f;
            float vr = std::sqrt(vx * vx + vz * vz);
            if (vr < 720.0f) {
                float shield = (1.0f - ss(40.0f, 680.0f, vr));
                float caldera = (vr < 72.0f) ? (1.0f - ss(48.0f, 72.0f, vr)) * 2200.0f : 0.0f;
                h += std::pow(shield, 1.35f) * 12500.0f - caldera;
            }

            // Medium-scale MOLA topographic roughness (~10-80km features)
            h += fbm(x_km / 140.0f, z_km / 140.0f, 5, 193u) * 650.0f;

            // Impact craters
            for (const auto& c : kCraters) {
                float dx = x_km - c.x, dz = z_km - c.z;
                float r  = std::sqrt(dx * dx + dz * dz) / c.r;
                if (r > 2.2f) continue;
                float bowl = (r < 1.0f) ? (-c.depth * (1.0f - ss(0.55f, 1.0f, r))) : 0.0f;
                float dr   = std::fabs(r - 1.03f);
                float rim  = c.rim * std::exp(-(dr * dr) / (r < 1.03f ? 0.025f : 0.14f));
                h += bowl + rim;
            }

            out_m[static_cast<size_t>(iz) * N + ix] = h;
        }
    }
}

void print_usage() {
    std::printf(
        "usage: cook_heightmap <input.png|tif|img|raw | --test-mola-4000km> <output.hmap> [options]\n"
        "options:\n"
        "  --world-km <W> [D]          Physical extent in kilometers (default: 4000 x 4000)\n"
        "  --world-m  <W> [D]          Physical extent in meters\n"
        "  --elev-range <min_m> <max_m> Map normalized [0..1] PNG/uint16 to exact meters (auto for raw signed/float DEMs)\n"
        "  --raw-dims <W> <H>          Source dimensions for raw .img/.r16/.raw files\n"
        "  --raw-fmt  <fmt>            s16be (NASA MOLA MEGDR), s16le, u16le, u16be, f32le, f32be\n"
        "  --crop     <x> <y> <w> <h>  Crop sub-region from source before cooking\n"
        "  --downsample <factor>       Integer box-filter downsample factor (e.g. 2, 4)\n"
        "  --test-size <N>             Grid resolution for --test-mola-4000km (default: 2048)\n"
    );
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        print_usage();
        return 1;
    }

    std::string input_path;
    std::string out_path;
    bool test_mola = false;
    uint32_t test_size = 2048;

    double world_w_m = 4000000.0;
    double world_d_m = 4000000.0;
    bool   has_elev_override = false;
    double elev_min_override = 0.0;
    double elev_max_override = 10000.0;

    uint32_t raw_w = 0, raw_h = 0;
    std::string raw_fmt = "s16be";
    bool has_crop = false;
    uint32_t crop_x = 0, crop_y = 0, crop_w = 0, crop_h = 0;
    uint32_t downsample = 1;

    int pos = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--test-mola-4000km") == 0) {
            test_mola = true;
            pos = std::max(pos, 1);
        } else if (std::strcmp(argv[i], "--test-size") == 0 && i + 1 < argc) {
            test_size = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--world-km") == 0 && i + 1 < argc) {
            world_w_m = std::atof(argv[++i]) * 1000.0;
            world_d_m = world_w_m;
            if (i + 1 < argc && argv[i + 1][0] != '-') world_d_m = std::atof(argv[++i]) * 1000.0;
        } else if (std::strcmp(argv[i], "--world-m") == 0 && i + 1 < argc) {
            world_w_m = std::atof(argv[++i]);
            world_d_m = world_w_m;
            if (i + 1 < argc && argv[i + 1][0] != '-') world_d_m = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--elev-range") == 0 && i + 2 < argc) {
            has_elev_override = true;
            elev_min_override = std::atof(argv[++i]);
            elev_max_override = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--raw-dims") == 0 && i + 2 < argc) {
            raw_w = static_cast<uint32_t>(std::atoi(argv[++i]));
            raw_h = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--raw-fmt") == 0 && i + 1 < argc) {
            raw_fmt = argv[++i];
        } else if (std::strcmp(argv[i], "--crop") == 0 && i + 4 < argc) {
            has_crop = true;
            crop_x = static_cast<uint32_t>(std::atoi(argv[++i]));
            crop_y = static_cast<uint32_t>(std::atoi(argv[++i]));
            crop_w = static_cast<uint32_t>(std::atoi(argv[++i]));
            crop_h = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--downsample") == 0 && i + 1 < argc) {
            downsample = std::max(1u, static_cast<uint32_t>(std::atoi(argv[++i])));
        } else if (argv[i][0] != '-') {
            if (pos == 0) { input_path = argv[i]; pos++; }
            else if (pos == 1) { out_path = argv[i]; pos++; }
        }
    }

    if (out_path.empty() || (!test_mola && input_path.empty())) {
        print_usage();
        return 1;
    }

    uint32_t src_w = 0, src_h = 0;
    std::vector<float> vals;
    bool input_is_normalized_01 = false;
    std::string src_label;

    if (test_mola) {
        src_w = src_h = test_size;
        src_label = "synthetic_mola_4000km_fixture";
        std::printf("Generating %ux%u MOLA-scale 4,000km reference heightmap fixture...\n", src_w, src_h);
        generate_mola_scale_test_fixture(src_w, vals);
    } else {
        src_label = std::filesystem::path(input_path).filename().string();
        std::string ext;
        if (size_t dp = input_path.rfind('.'); dp != std::string::npos) {
            ext = input_path.substr(dp);
            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }

        if (ext == ".tif" || ext == ".tiff") {
            if (!load_uncompressed_tiff(input_path, src_w, src_h, vals)) return 1;
            std::printf("Loaded TIFF '%s' (%ux%u)\n", input_path.c_str(), src_w, src_h);
        } else if (ext == ".img" || ext == ".r16" || ext == ".raw" || ext == ".bil" || ext == ".dem") {
            if (raw_w == 0 || raw_h == 0) {
                std::fprintf(stderr, "Raw DEM '%s' requires --raw-dims <W> <H> (and optional --raw-fmt s16be|u16le|f32le)\n", input_path.c_str());
                return 1;
            }
            uint32_t cx = has_crop ? crop_x : 0;
            uint32_t cy = has_crop ? crop_y : 0;
            uint32_t cw = has_crop ? crop_w : raw_w;
            uint32_t ch = has_crop ? crop_h : raw_h;
            if (!load_raw_binary(input_path, raw_w, raw_h, raw_fmt, cx, cy, cw, ch, vals)) return 1;
            src_w = cw; src_h = ch;
            has_crop = false; // already cropped during streaming read
            std::printf("Loaded raw DEM '%s' (%ux%u, fmt=%s)\n", input_path.c_str(), src_w, src_h, raw_fmt.c_str());
        } else {
            // PNG / TGA / etc. via stb_image 16-bit loader (preserves full 16-bit precision!)
            int w = 0, h = 0, comp = 0;
            if (stbi_is_16_bit(input_path.c_str())) {
                uint16_t* px16 = stbi_load_16(input_path.c_str(), &w, &h, &comp, 1);
                if (!px16) { std::fprintf(stderr, "stbi_load_16 failed: %s\n", input_path.c_str()); return 1; }
                src_w = static_cast<uint32_t>(w); src_h = static_cast<uint32_t>(h);
                vals.resize(static_cast<size_t>(src_w) * src_h);
                for (size_t i = 0; i < vals.size(); ++i) vals[i] = static_cast<float>(px16[i]) / 65535.0f;
                stbi_image_free(px16);
                input_is_normalized_01 = true;
                std::printf("Loaded 16-bit image '%s' (%ux%u)\n", input_path.c_str(), src_w, src_h);
            } else {
                uint8_t* px8 = stbi_load(input_path.c_str(), &w, &h, &comp, 1);
                if (!px8) { std::fprintf(stderr, "stbi_load failed: %s\n", input_path.c_str()); return 1; }
                src_w = static_cast<uint32_t>(w); src_h = static_cast<uint32_t>(h);
                vals.resize(static_cast<size_t>(src_w) * src_h);
                for (size_t i = 0; i < vals.size(); ++i) vals[i] = static_cast<float>(px8[i]) / 255.0f;
                stbi_image_free(px8);
                input_is_normalized_01 = true;
                std::printf("Loaded 8-bit image '%s' (%ux%u) [note: 16-bit recommended for elevation]\n", input_path.c_str(), src_w, src_h);
            }
        }
    }

    // Optional in-memory crop for PNG/TIFF
    if (has_crop && crop_w > 0 && crop_h > 0 && crop_x + crop_w <= src_w && crop_y + crop_h <= src_h) {
        std::vector<float> cropped(static_cast<size_t>(crop_w) * crop_h);
        for (uint32_t r = 0; r < crop_h; ++r) {
            std::memcpy(&cropped[static_cast<size_t>(r) * crop_w],
                        &vals[static_cast<size_t>(crop_y + r) * src_w + crop_x],
                        crop_w * sizeof(float));
        }
        vals = std::move(cropped);
        src_w = crop_w;
        src_h = crop_h;
    }

    // Optional box-filter downsample
    if (downsample > 1) {
        uint32_t nw = std::max(2u, src_w / downsample);
        uint32_t nh = std::max(2u, src_h / downsample);
        std::vector<float> ds(static_cast<size_t>(nw) * nh, 0.0f);
        for (uint32_t y = 0; y < nh; ++y) {
            for (uint32_t x = 0; x < nw; ++x) {
                double sum = 0.0;
                uint32_t cnt = 0;
                for (uint32_t dy = 0; dy < downsample && y * downsample + dy < src_h; ++dy) {
                    for (uint32_t dx = 0; dx < downsample && x * downsample + dx < src_w; ++dx) {
                        sum += vals[static_cast<size_t>(y * downsample + dy) * src_w + (x * downsample + dx)];
                        cnt++;
                    }
                }
                ds[static_cast<size_t>(y) * nw + x] = static_cast<float>(sum / std::max(1u, cnt));
            }
        }
        vals = std::move(ds);
        src_w = nw;
        src_h = nh;
    }

    // Determine physical min/max elevation in meters
    double vmin =  1e30, vmax = -1e30;
    for (float v : vals) {
        vmin = std::min(vmin, static_cast<double>(v));
        vmax = std::max(vmax, static_cast<double>(v));
    }

    double h_min_m = vmin;
    double h_max_m = vmax;
    if (has_elev_override) {
        h_min_m = elev_min_override;
        h_max_m = elev_max_override;
    } else if (input_is_normalized_01) {
        // Default Mars-like elevation span when importing a normalized 16-bit PNG without --elev-range
        h_min_m = -4000.0;
        h_max_m =  8000.0;
        std::printf("  Note: normalized image without --elev-range; defaulting to [%.0fm, %.0fm]\n", h_min_m, h_max_m);
    }

    const double src_span = std::max(vmax - vmin, 1e-9);
    std::vector<uint16_t> out_u16(vals.size());
    for (size_t i = 0; i < vals.size(); ++i) {
        double t = input_is_normalized_01
            ? std::clamp(static_cast<double>(vals[i]), 0.0, 1.0)
            : std::clamp((static_cast<double>(vals[i]) - vmin) / src_span, 0.0, 1.0);
        out_u16[i] = static_cast<uint16_t>(std::lround(t * 65535.0));
    }

    HeightMapHeader hdr{};
    hdr.magic         = kHeightMapMagic;
    hdr.version       = kHeightMapVersion;
    hdr.width         = src_w;
    hdr.height        = src_h;
    hdr.world_width_m = world_w_m;
    hdr.world_depth_m = world_d_m;
    hdr.height_min_m  = h_min_m;
    hdr.height_max_m  = h_max_m;
    std::strncpy(hdr.source_name, src_label.c_str(), sizeof(hdr.source_name) - 1);

    std::filesystem::create_directories(std::filesystem::path(out_path).parent_path());
    FILE* f = std::fopen(out_path.c_str(), "wb");
    if (!f) { std::fprintf(stderr, "Failed to open output: %s\n", out_path.c_str()); return 1; }
    std::fwrite(&hdr, sizeof(hdr), 1, f);
    std::fwrite(out_u16.data(), sizeof(uint16_t), out_u16.size(), f);
    std::fclose(f);

    std::printf("Wrote %s (%ux%u, %.1fkm x %.1fkm, %.1fm/sample, elev [%.1fm, %.1fm])\n",
                out_path.c_str(), src_w, src_h,
                world_w_m * 0.001, world_d_m * 0.001,
                world_w_m / std::max(1u, src_w - 1),
                h_min_m, h_max_m);
    return 0;
}
