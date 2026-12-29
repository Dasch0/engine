#pragma once

#include "lockstep/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>
#include <vector>

namespace lockstep {

inline constexpr std::size_t kHeapBinCount = 16;
inline constexpr std::uint32_t kHeapAlignment = 16;
inline constexpr std::uint32_t kHeapBaseOffset = 16; // offset 0..15 reserved as null sentinel

/// Deterministic, rollback-safe offset-based heap owned by a single Frame.
/// All references into the heap are relative 32-bit byte offsets (never raw pointers),
/// so frame copies and rollbacks reduce to a contiguous memcpy of `[0, high_water)`.
struct FrameHeap {
    std::vector<std::uint8_t> bytes;
    std::array<HeapOffset, kHeapBinCount> free_heads = {};
    std::uint32_t high_water = kHeapBaseOffset;
    std::uint32_t last_block_size = 0;
    std::uint32_t live_bytes = 0;
    std::uint32_t live_allocs = 0;
    std::uint64_t version = 0;
};

/// Offset-based typed handle safe to embed directly inside POD ECS components.
template <typename T>
struct HeapPtr {
    static_assert(std::is_trivially_copyable_v<T>, "HeapPtr element type must be trivially copyable");
    HeapOffset offset = kNullHeapOffset;

    constexpr bool is_null() const noexcept { return offset == kNullHeapOffset; }
    constexpr explicit operator bool() const noexcept { return offset != kNullHeapOffset; }
    constexpr bool operator==(const HeapPtr& other) const noexcept = default;
};

/// Rollback-safe dynamic array handle (12 bytes, trivially copyable) backed by a FrameHeap.
template <typename T>
struct HeapList {
    static_assert(std::is_trivially_copyable_v<T>, "HeapList element type must be trivially copyable");
    HeapPtr<T> data = {};
    std::uint32_t count = 0;
    std::uint32_t capacity = 0;
};

void frame_heap_init(FrameHeap* heap, std::uint32_t capacity_bytes);
void frame_heap_reset(FrameHeap* heap);
void frame_heap_copy(FrameHeap* dst, const FrameHeap* src);

HeapOffset frame_heap_alloc_raw(FrameHeap* heap, std::uint32_t byte_size);
HeapOffset frame_heap_realloc_raw(FrameHeap* heap, HeapOffset ptr, std::uint32_t new_byte_size);
void frame_heap_free_raw(FrameHeap* heap, HeapOffset ptr);

void* frame_heap_resolve_raw(FrameHeap* heap, HeapOffset ptr) noexcept;
const void* frame_heap_resolve_const_raw(const FrameHeap* heap, HeapOffset ptr) noexcept;

/// Bumps heap mutation version when mutating resolved payload bytes in place.
void frame_heap_mark_dirty(FrameHeap* heap) noexcept;

std::uint64_t frame_heap_hash(const FrameHeap* heap, std::uint64_t seed = kFnv64OffsetBasis) noexcept;

// -----------------------------------------------------------------------------
// Typed Helpers
// -----------------------------------------------------------------------------

template <typename T>
inline HeapPtr<T> heap_alloc(FrameHeap* heap, std::uint32_t count = 1) {
    static_assert(std::is_trivially_copyable_v<T>, "heap_alloc requires trivially copyable type");
    if (!heap || count == 0) {
        return {};
    }
    const std::uint64_t total = static_cast<std::uint64_t>(sizeof(T)) * static_cast<std::uint64_t>(count);
    if (total > 0xFFFFFFFFull) {
        return {};
    }
    return HeapPtr<T>{frame_heap_alloc_raw(heap, static_cast<std::uint32_t>(total))};
}

template <typename T>
inline void heap_free(FrameHeap* heap, HeapPtr<T>* ptr) {
    if (!heap || !ptr || ptr->is_null()) {
        return;
    }
    frame_heap_free_raw(heap, ptr->offset);
    ptr->offset = kNullHeapOffset;
}

template <typename T>
inline T* heap_resolve(FrameHeap* heap, HeapPtr<T> ptr) noexcept {
    void* raw = frame_heap_resolve_raw(heap, ptr.offset);
    if (raw) {
        frame_heap_mark_dirty(heap);
    }
    return static_cast<T*>(raw);
}

template <typename T>
inline const T* heap_resolve_const(const FrameHeap* heap, HeapPtr<T> ptr) noexcept {
    return static_cast<const T*>(frame_heap_resolve_const_raw(heap, ptr.offset));
}

template <typename T>
inline bool heap_list_reserve(FrameHeap* heap, HeapList<T>* list, std::uint32_t min_capacity) {
    if (!heap || !list) {
        return false;
    }
    if (min_capacity <= list->capacity) {
        return true;
    }
    std::uint32_t new_cap = (list->capacity == 0) ? 4u : list->capacity;
    while (new_cap < min_capacity) {
        if (new_cap > 0x7FFFFFFFu) {
            new_cap = min_capacity;
            break;
        }
        new_cap *= 2u;
    }
    const std::uint64_t new_bytes =
        static_cast<std::uint64_t>(sizeof(T)) * static_cast<std::uint64_t>(new_cap);
    if (new_bytes > 0xFFFFFFFFull) {
        return false;
    }
    const HeapOffset next_off =
        frame_heap_realloc_raw(heap, list->data.offset, static_cast<std::uint32_t>(new_bytes));
    if (next_off == kNullHeapOffset) {
        return false;
    }
    list->data.offset = next_off;
    list->capacity = new_cap;
    return true;
}

template <typename T>
inline bool heap_list_push(FrameHeap* heap, HeapList<T>* list, const T& value) {
    if (!heap || !list) {
        return false;
    }
    if (list->count >= list->capacity) {
        if (!heap_list_reserve(heap, list, list->count + 1u)) {
            return false;
        }
    }
    T* elems = heap_resolve(heap, list->data);
    if (!elems) {
        return false;
    }
    std::memcpy(&elems[list->count], &value, sizeof(T));
    list->count += 1u;
    return true;
}

template <typename T>
inline bool heap_list_pop(FrameHeap* heap, HeapList<T>* list, T* out = nullptr) noexcept {
    if (!heap || !list || list->count == 0) {
        return false;
    }
    T* elems = heap_resolve(heap, list->data);
    if (!elems) {
        return false;
    }
    list->count -= 1u;
    if (out) {
        std::memcpy(out, &elems[list->count], sizeof(T));
    }
    std::memset(&elems[list->count], 0, sizeof(T));
    return true;
}

template <typename T>
inline bool heap_list_remove_swap(FrameHeap* heap, HeapList<T>* list, std::uint32_t index) noexcept {
    if (!heap || !list || index >= list->count) {
        return false;
    }
    T* elems = heap_resolve(heap, list->data);
    if (!elems) {
        return false;
    }
    const std::uint32_t last = list->count - 1u;
    if (index != last) {
        std::memcpy(&elems[index], &elems[last], sizeof(T));
    }
    std::memset(&elems[last], 0, sizeof(T));
    list->count = last;
    return true;
}

template <typename T>
inline void heap_list_clear(FrameHeap* heap, HeapList<T>* list) noexcept {
    if (!heap || !list || list->count == 0) {
        return;
    }
    if (T* elems = heap_resolve(heap, list->data)) {
        std::memset(elems, 0, static_cast<std::size_t>(list->count) * sizeof(T));
    }
    list->count = 0;
}

template <typename T>
inline void heap_list_free(FrameHeap* heap, HeapList<T>* list) {
    if (!heap || !list) {
        return;
    }
    heap_free(heap, &list->data);
    list->count = 0;
    list->capacity = 0;
}

template <typename T>
inline std::span<T> heap_list_span(FrameHeap* heap, const HeapList<T>& list) noexcept {
    if (!heap || list.count == 0 || list.data.is_null()) {
        return {};
    }
    T* elems = heap_resolve(heap, list.data);
    return elems ? std::span<T>(elems, list.count) : std::span<T>{};
}

template <typename T>
inline std::span<const T> heap_list_span_const(const FrameHeap* heap,
                                               const HeapList<T>& list) noexcept {
    if (!heap || list.count == 0 || list.data.is_null()) {
        return {};
    }
    const T* elems = heap_resolve_const(heap, list.data);
    return elems ? std::span<const T>(elems, list.count) : std::span<const T>{};
}

} // namespace lockstep
