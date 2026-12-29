#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace lockstep {

using Tick = std::uint32_t;
using PlayerId = std::uint8_t;
using ClientId = std::uint32_t;
using ComponentId = std::uint16_t;
using SingletonId = std::uint16_t;
using PrototypeId = std::uint16_t;
using HeapOffset = std::uint32_t;

inline constexpr Tick kInvalidTick = 0;
inline constexpr PlayerId kInvalidPlayerId = 0xFFu;
inline constexpr ClientId kInvalidClientId = 0;
inline constexpr ComponentId kInvalidComponentId = 0xFFFFu;
inline constexpr SingletonId kInvalidSingletonId = 0xFFFFu;
inline constexpr PrototypeId kInvalidPrototypeId = 0xFFFFu;
inline constexpr HeapOffset kNullHeapOffset = 0;

inline constexpr std::uint8_t kMaxPlayers = 16;
inline constexpr std::size_t kMaxCmdBytes = 128;
inline constexpr std::uint32_t kMaxEntityIndex = (1u << 20) - 1u; // 1,048,575 simultaneous slots

/// Generational 32-bit entity handle: low 20 bits = slot index, high 12 bits = generation.
struct Entity {
    std::uint32_t raw = 0;

    constexpr bool operator==(const Entity& other) const noexcept = default;
    constexpr bool operator!=(const Entity& other) const noexcept = default;
    constexpr bool operator<(const Entity& other) const noexcept { return raw < other.raw; }
};

inline constexpr Entity kInvalidEntity{0};

constexpr std::uint32_t entity_index(Entity e) noexcept {
    return e.raw & 0x000FFFFFu;
}

constexpr std::uint16_t entity_generation(Entity e) noexcept {
    return static_cast<std::uint16_t>((e.raw >> 20) & 0x0FFFu);
}

constexpr Entity entity_make(std::uint32_t index, std::uint16_t generation) noexcept {
    return Entity{(index & 0x000FFFFFu) | (static_cast<std::uint32_t>(generation & 0x0FFFu) << 20)};
}

constexpr bool entity_is_valid(Entity e) noexcept {
    return e.raw != 0 && entity_index(e) != 0;
}

enum class SendMode : std::uint8_t {
    Unreliable = 0,
    Reliable = 1,
};

enum class SessionMode : std::uint8_t {
    Offline = 0,   // Local deterministic simulation without network transport
    Online = 1,    // Host-relayed lockstep with speculative rollback over GNS
    Spectator = 2, // Live confirmed TickBundle playback without local input
};

/// Deterministic PCG32 pseudo-random state stored inside every Frame.
struct PrngState {
    std::uint64_t state = 0x853C49E6748FEA9Bull;
    std::uint64_t inc = 0xDA3E39CB94B95BDBull;
};

inline void prng_seed(PrngState* rng, std::uint64_t seed, std::uint64_t stream = 1u) noexcept {
    if (!rng) {
        return;
    }
    rng->state = 0u;
    rng->inc = (stream << 1u) | 1u;
    rng->state = rng->state * 6364136223846793005ull + rng->inc;
    rng->state += seed;
    rng->state = rng->state * 6364136223846793005ull + rng->inc;
}

inline std::uint32_t prng_next_u32(PrngState* rng) noexcept {
    if (!rng) {
        return 0;
    }
    const std::uint64_t old_state = rng->state;
    rng->state = old_state * 6364136223846793005ull + rng->inc;
    const auto xorshifted = static_cast<std::uint32_t>(((old_state >> 18u) ^ old_state) >> 27u);
    const auto rot = static_cast<std::uint32_t>(old_state >> 59u);
    return (xorshifted >> rot) | (xorshifted << ((0u - rot) & 31u));
}

inline std::uint32_t prng_range_u32(PrngState* rng, std::uint32_t bound) noexcept {
    if (!rng || bound == 0) {
        return 0;
    }
    const std::uint32_t threshold = (0u - bound) % bound;
    for (;;) {
        const std::uint32_t r = prng_next_u32(rng);
        if (r >= threshold) {
            return r % bound;
        }
    }
}

inline float prng_unit_f32(PrngState* rng) noexcept {
    return static_cast<float>(prng_next_u32(rng) >> 8u) * (1.0f / 16777216.0f);
}

struct SimConfig {
    std::uint32_t tick_rate_hz = 20;
    std::uint32_t max_entities = 65536;
    std::uint32_t frame_heap_bytes = 4u * 1024u * 1024u;
    std::uint8_t max_players = 8;
    std::uint8_t input_delay_ticks = 2;
    std::uint8_t max_rollback_ticks = 16;
    std::uint16_t checksum_interval_ticks = 30;
    std::uint64_t initial_seed = 0x9E3779B97F4A7C15ull;
};

constexpr double fixed_dt(SimConfig cfg) noexcept {
    return 1.0 / static_cast<double>(cfg.tick_rate_hz == 0 ? 1u : cfg.tick_rate_hz);
}

/// Sparse player command packet exchanged over the lockstep relay.
struct CmdPacket {
    Tick tick = kInvalidTick;
    PlayerId player_id = kInvalidPlayerId;
    std::uint16_t cmd_type = 0;
    std::uint16_t byte_len = 0;
    std::uint8_t bytes[kMaxCmdBytes] = {};
};

inline bool cmd_packet_equal(const CmdPacket& a, const CmdPacket& b) noexcept {
    if (a.tick != b.tick || a.player_id != b.player_id || a.cmd_type != b.cmd_type ||
        a.byte_len != b.byte_len || a.byte_len > kMaxCmdBytes) {
        return false;
    }
    if (a.byte_len == 0) {
        return true;
    }
    return std::memcmp(a.bytes, b.bytes, a.byte_len) == 0;
}

template <typename T>
inline CmdPacket cmd_pack(std::uint16_t cmd_type, const T& value) noexcept {
    static_assert(std::is_trivially_copyable_v<T>, "CmdPacket payload must be trivially copyable");
    static_assert(sizeof(T) <= kMaxCmdBytes, "CmdPacket payload exceeds kMaxCmdBytes");
    CmdPacket pkt{};
    pkt.cmd_type = cmd_type;
    pkt.byte_len = static_cast<std::uint16_t>(sizeof(T));
    std::memcpy(pkt.bytes, &value, sizeof(T));
    return pkt;
}

template <typename T>
inline bool cmd_unpack(const CmdPacket& pkt, T* out) noexcept {
    static_assert(std::is_trivially_copyable_v<T>, "CmdPacket payload must be trivially copyable");
    if (!out || pkt.byte_len != sizeof(T)) {
        return false;
    }
    std::memcpy(out, pkt.bytes, sizeof(T));
    return true;
}

/// 64-bit FNV-1a streaming hash helpers for deterministic state checksums.
inline constexpr std::uint64_t kFnv64OffsetBasis = 14695981039346656037ull;
inline constexpr std::uint64_t kFnv64Prime = 1099511628211ull;

inline std::uint64_t hash_bytes(std::uint64_t h, const void* data, std::size_t len) noexcept {
    if (!data || len == 0) {
        return h;
    }
    const auto* p = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < len; ++i) {
        h ^= static_cast<std::uint64_t>(p[i]);
        h *= kFnv64Prime;
    }
    return h;
}

template <typename T>
inline std::uint64_t hash_pod(std::uint64_t h, const T& value) noexcept {
    static_assert(std::is_trivially_copyable_v<T>, "hash_pod requires trivially copyable type");
    return hash_bytes(h, &value, sizeof(T));
}

} // namespace lockstep
