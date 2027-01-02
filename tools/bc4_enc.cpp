#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

inline void encode_bc4_block(const float* src, int stride, uint8_t* dst) {
    float vmin = 1.0f, vmax = 0.0f;
    float px[16];
    for (int y = 0; y < 4; ++y) {
        const float* row = src + y * stride;
        for (int x = 0; x < 4; ++x) {
            float v = std::clamp(row[x], 0.0f, 1.0f);
            px[y * 4 + x] = v;
            vmin = std::min(vmin, v);
            vmax = std::max(vmax, v);
        }
    }

    int e0 = std::clamp(static_cast<int>(std::lround(vmax * 255.0f)), 0, 255);
    int e1 = std::clamp(static_cast<int>(std::lround(vmin * 255.0f)), 0, 255);
    if (e0 <= e1) {
        dst[0] = static_cast<uint8_t>(e0);
        dst[1] = static_cast<uint8_t>(e0);
        std::memset(dst + 2, 0, 6);
        return;
    }

    static const uint8_t kRampToIdx[8] = {1, 7, 6, 5, 4, 3, 2, 0};
    const float f0 = static_cast<float>(e0) / 255.0f;
    const float f1 = static_cast<float>(e1) / 255.0f;
    const float inv_span = 7.0f / std::max(f0 - f1, 1e-6f);

    uint64_t bits = 0;
    for (int i = 0; i < 16; ++i) {
        int q = std::clamp(static_cast<int>(std::lround((px[i] - f1) * inv_span)), 0, 7);
        bits |= static_cast<uint64_t>(kRampToIdx[q]) << (3 * i);
    }

    dst[0] = static_cast<uint8_t>(e0);
    dst[1] = static_cast<uint8_t>(e1);
    for (int b = 0; b < 6; ++b) {
        dst[2 + b] = static_cast<uint8_t>((bits >> (8 * b)) & 0xFFu);
    }
}

} // namespace

#ifdef _WIN32
#define BC4_ENC_EXPORT __declspec(dllexport)
#else
#define BC4_ENC_EXPORT
#endif

extern "C" {

BC4_ENC_EXPORT void encode_bc4_image(const float* src, int width, int height, uint8_t* dst) {
    const int bx = width >> 2;
    const int by = height >> 2;
    for (int y = 0; y < by; ++y) {
        for (int x = 0; x < bx; ++x) {
            encode_bc4_block(src + (y * 4) * width + (x * 4), width, dst + (y * bx + x) * 8);
        }
    }
}

} // extern "C"
