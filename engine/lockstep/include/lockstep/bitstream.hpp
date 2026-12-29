#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lockstep {

struct BitWriter {
    std::vector<std::uint8_t>* buf = nullptr;
    std::uint64_t scratch = 0;
    std::uint32_t scratch_bits = 0;
    std::size_t total_bits = 0;
    std::size_t max_bytes = 0; // 0 = unbounded
    bool overflow = false;
};

struct BitReader {
    const std::uint8_t* data = nullptr;
    std::size_t size_bytes = 0;
    std::size_t byte_pos = 0;
    std::uint64_t scratch = 0;
    std::uint32_t scratch_bits = 0;
    bool underflow = false;
};

void bit_writer_init(BitWriter* w, std::vector<std::uint8_t>* buf, std::size_t max_bytes = 0) noexcept;
void bit_write_u32(BitWriter* w, std::uint32_t value, std::uint32_t num_bits);
void bit_write_u64(BitWriter* w, std::uint64_t value, std::uint32_t num_bits);
void bit_write_i32(BitWriter* w, std::int32_t value, std::uint32_t num_bits);
void bit_write_f32(BitWriter* w, float value);
void bit_write_f64(BitWriter* w, double value);
void bit_write_bytes(BitWriter* w, const void* src, std::size_t len);
void bit_writer_flush(BitWriter* w);
std::size_t bit_writer_bytes_used(const BitWriter* w) noexcept;

void bit_reader_init(BitReader* r, const std::uint8_t* data, std::size_t size_bytes) noexcept;
std::uint32_t bit_read_u32(BitReader* r, std::uint32_t num_bits) noexcept;
std::uint64_t bit_read_u64(BitReader* r, std::uint32_t num_bits) noexcept;
std::int32_t bit_read_i32(BitReader* r, std::uint32_t num_bits) noexcept;
float bit_read_f32(BitReader* r) noexcept;
double bit_read_f64(BitReader* r) noexcept;
void bit_read_bytes(BitReader* r, void* dst, std::size_t len) noexcept;

} // namespace lockstep
