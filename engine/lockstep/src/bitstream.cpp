#include "lockstep/bitstream.hpp"

#include <cstring>

namespace lockstep {
namespace {

void flush_full_bytes(BitWriter* w) {
    while (w->scratch_bits >= 8) {
        if (w->max_bytes > 0 && w->buf->size() >= w->max_bytes) {
            w->overflow = true;
            return;
        }
        w->buf->push_back(static_cast<std::uint8_t>(w->scratch & 0xFFu));
        w->scratch >>= 8;
        w->scratch_bits -= 8;
    }
}

void refill_scratch(BitReader* r, std::uint32_t needed_bits) noexcept {
    while (r->scratch_bits < needed_bits && r->byte_pos < r->size_bytes) {
        r->scratch |= static_cast<std::uint64_t>(r->data[r->byte_pos++]) << r->scratch_bits;
        r->scratch_bits += 8;
    }
}

} // namespace

void bit_writer_init(BitWriter* w, std::vector<std::uint8_t>* buf, std::size_t max_bytes) noexcept {
    if (!w) {
        return;
    }
    w->buf = buf;
    w->scratch = 0;
    w->scratch_bits = 0;
    w->total_bits = 0;
    w->max_bytes = max_bytes;
    w->overflow = false;
}

void bit_write_u32(BitWriter* w, std::uint32_t value, std::uint32_t num_bits) {
    if (!w || !w->buf || w->overflow || num_bits == 0 || num_bits > 32) {
        return;
    }
    const std::uint64_t mask = (num_bits == 32) ? 0xFFFFFFFFull : ((1ull << num_bits) - 1ull);
    w->scratch |= (static_cast<std::uint64_t>(value) & mask) << w->scratch_bits;
    w->scratch_bits += num_bits;
    w->total_bits += num_bits;
    flush_full_bytes(w);
}

void bit_write_u64(BitWriter* w, std::uint64_t value, std::uint32_t num_bits) {
    if (num_bits <= 32) {
        bit_write_u32(w, static_cast<std::uint32_t>(value), num_bits);
        return;
    }
    if (num_bits > 64) {
        return;
    }
    bit_write_u32(w, static_cast<std::uint32_t>(value & 0xFFFFFFFFull), 32);
    bit_write_u32(w, static_cast<std::uint32_t>(value >> 32), num_bits - 32);
}

void bit_write_i32(BitWriter* w, std::int32_t value, std::uint32_t num_bits) {
    bit_write_u32(w, static_cast<std::uint32_t>(value), num_bits);
}

void bit_write_f32(BitWriter* w, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    bit_write_u32(w, bits, 32);
}

void bit_write_f64(BitWriter* w, double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    bit_write_u64(w, bits, 64);
}

void bit_write_bytes(BitWriter* w, const void* src, std::size_t len) {
    if (!w || !src) {
        return;
    }
    const auto* p = static_cast<const std::uint8_t*>(src);
    for (std::size_t i = 0; i < len && !w->overflow; ++i) {
        bit_write_u32(w, p[i], 8);
    }
}

void bit_writer_flush(BitWriter* w) {
    if (!w || !w->buf || w->overflow) {
        return;
    }
    flush_full_bytes(w);
    if (w->scratch_bits > 0) {
        if (w->max_bytes > 0 && w->buf->size() >= w->max_bytes) {
            w->overflow = true;
            return;
        }
        w->buf->push_back(static_cast<std::uint8_t>(w->scratch & 0xFFu));
        w->scratch = 0;
        w->scratch_bits = 0;
    }
}

std::size_t bit_writer_bytes_used(const BitWriter* w) noexcept {
    if (!w) {
        return 0;
    }
    return (w->total_bits + 7u) / 8u;
}

void bit_reader_init(BitReader* r, const std::uint8_t* data, std::size_t size_bytes) noexcept {
    if (!r) {
        return;
    }
    r->data = data;
    r->size_bytes = size_bytes;
    r->byte_pos = 0;
    r->scratch = 0;
    r->scratch_bits = 0;
    r->underflow = false;
}

std::uint32_t bit_read_u32(BitReader* r, std::uint32_t num_bits) noexcept {
    if (!r || r->underflow || num_bits == 0 || num_bits > 32) {
        return 0;
    }
    refill_scratch(r, num_bits);
    if (r->scratch_bits < num_bits) {
        r->underflow = true;
        return 0;
    }
    const std::uint64_t mask = (num_bits == 32) ? 0xFFFFFFFFull : ((1ull << num_bits) - 1ull);
    const auto value = static_cast<std::uint32_t>(r->scratch & mask);
    r->scratch >>= num_bits;
    r->scratch_bits -= num_bits;
    return value;
}

std::uint64_t bit_read_u64(BitReader* r, std::uint32_t num_bits) noexcept {
    if (num_bits <= 32) {
        return static_cast<std::uint64_t>(bit_read_u32(r, num_bits));
    }
    if (num_bits > 64) {
        return 0;
    }
    const std::uint64_t lo = bit_read_u32(r, 32);
    const std::uint64_t hi = bit_read_u32(r, num_bits - 32);
    return lo | (hi << 32);
}

std::int32_t bit_read_i32(BitReader* r, std::uint32_t num_bits) noexcept {
    if (num_bits == 0 || num_bits > 32) {
        return 0;
    }
    const std::uint32_t raw = bit_read_u32(r, num_bits);
    if (num_bits < 32 && (raw & (1u << (num_bits - 1u)))) {
        const std::uint32_t sign_ext = ~((1u << num_bits) - 1u);
        return static_cast<std::int32_t>(raw | sign_ext);
    }
    return static_cast<std::int32_t>(raw);
}

float bit_read_f32(BitReader* r) noexcept {
    const std::uint32_t bits = bit_read_u32(r, 32);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

double bit_read_f64(BitReader* r) noexcept {
    const std::uint64_t bits = bit_read_u64(r, 64);
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void bit_read_bytes(BitReader* r, void* dst, std::size_t len) noexcept {
    if (!r || !dst) {
        return;
    }
    auto* p = static_cast<std::uint8_t*>(dst);
    for (std::size_t i = 0; i < len && !r->underflow; ++i) {
        p[i] = static_cast<std::uint8_t>(bit_read_u32(r, 8));
    }
}

} // namespace lockstep
