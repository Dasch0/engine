#include "lockstep/heap.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace lockstep {
namespace {

struct BlockHeader {
    std::uint32_t block_size = 0;      // Total block size including header, 16-byte aligned
    std::uint32_t prev_block_size = 0; // Physical predecessor size, 0 if first block
    std::uint32_t is_free = 0;         // 1 = free, 0 = allocated
    std::uint32_t payload_bytes = 0;   // Requested payload size for realloc copy
};
static_assert(sizeof(BlockHeader) == 16, "BlockHeader must be 16 bytes");

struct FreeNode {
    HeapOffset next = kNullHeapOffset;
    HeapOffset prev = kNullHeapOffset;
};
static_assert(sizeof(FreeNode) <= 16, "FreeNode must fit in minimum 16-byte payload");

constexpr std::uint32_t kMinPayloadBytes = 16;
constexpr std::uint32_t kMinBlockSize = sizeof(BlockHeader) + kMinPayloadBytes;

constexpr std::array<std::uint32_t, kHeapBinCount - 1> kBinUpperBounds = {
    32u,  48u,   64u,   96u,   128u,  192u,  256u, 384u,
    512u, 768u, 1024u, 2048u, 4096u, 8192u, 16384u,
};

std::atomic<std::uint64_t> g_heap_version_counter{1};

std::uint64_t next_heap_version() noexcept {
    return g_heap_version_counter.fetch_add(1, std::memory_order_relaxed);
}

constexpr std::uint32_t align_up_16(std::uint32_t n) noexcept {
    return (n + (kHeapAlignment - 1u)) & ~(kHeapAlignment - 1u);
}

std::size_t bin_for_size(std::uint32_t block_size) noexcept {
    for (std::size_t i = 0; i < kBinUpperBounds.size(); ++i) {
        if (block_size <= kBinUpperBounds[i]) {
            return i;
        }
    }
    return kHeapBinCount - 1u;
}

BlockHeader* header_at(FrameHeap* heap, HeapOffset blk) noexcept {
    return reinterpret_cast<BlockHeader*>(heap->bytes.data() + blk);
}

FreeNode* free_node_at(FrameHeap* heap, HeapOffset blk) noexcept {
    return reinterpret_cast<FreeNode*>(heap->bytes.data() + blk + sizeof(BlockHeader));
}

void set_next_prev_size(FrameHeap* heap, HeapOffset blk, std::uint32_t block_size) noexcept {
    const HeapOffset next_blk = blk + block_size;
    if (next_blk < heap->high_water) {
        header_at(heap, next_blk)->prev_block_size = block_size;
    } else {
        heap->last_block_size = block_size;
    }
}

void free_list_insert(FrameHeap* heap, HeapOffset blk) noexcept {
    BlockHeader* hdr = header_at(heap, blk);
    const std::size_t bin = bin_for_size(hdr->block_size);
    const HeapOffset head = heap->free_heads[bin];

    FreeNode* node = free_node_at(heap, blk);
    node->prev = kNullHeapOffset;
    node->next = head;

    if (head != kNullHeapOffset) {
        free_node_at(heap, head)->prev = blk;
    }
    heap->free_heads[bin] = blk;
}

void free_list_remove(FrameHeap* heap, HeapOffset blk) noexcept {
    BlockHeader* hdr = header_at(heap, blk);
    const std::size_t bin = bin_for_size(hdr->block_size);
    FreeNode* node = free_node_at(heap, blk);

    if (node->prev != kNullHeapOffset) {
        free_node_at(heap, node->prev)->next = node->next;
    } else {
        heap->free_heads[bin] = node->next;
    }
    if (node->next != kNullHeapOffset) {
        free_node_at(heap, node->next)->prev = node->prev;
    }
    node->prev = kNullHeapOffset;
    node->next = kNullHeapOffset;
}

HeapOffset find_free_block(FrameHeap* heap, std::uint32_t req_size) noexcept {
    const std::size_t start_bin = bin_for_size(req_size);
    for (std::size_t bin = start_bin; bin < kHeapBinCount; ++bin) {
        HeapOffset cur = heap->free_heads[bin];
        HeapOffset best = kNullHeapOffset;
        std::uint32_t best_size = 0xFFFFFFFFu;
        int steps_after_fit = 0;

        while (cur != kNullHeapOffset) {
            const BlockHeader* hdr = header_at(heap, cur);
            if (hdr->block_size >= req_size && hdr->block_size < best_size) {
                best = cur;
                best_size = hdr->block_size;
                if (best_size == req_size) {
                    return best;
                }
            }
            if (best != kNullHeapOffset && ++steps_after_fit >= 8) {
                break;
            }
            cur = free_node_at(heap, cur)->next;
        }
        if (best != kNullHeapOffset) {
            return best;
        }
    }
    return kNullHeapOffset;
}

} // namespace

void frame_heap_init(FrameHeap* heap, std::uint32_t capacity_bytes) {
    if (!heap) {
        return;
    }
    const std::uint32_t cap = std::max<std::uint32_t>(align_up_16(capacity_bytes), kHeapBaseOffset + kMinBlockSize);
    heap->bytes.assign(cap, 0);
    heap->free_heads.fill(kNullHeapOffset);
    heap->high_water = kHeapBaseOffset;
    heap->last_block_size = 0;
    heap->live_bytes = 0;
    heap->live_allocs = 0;
    heap->version = next_heap_version();
}

void frame_heap_reset(FrameHeap* heap) {
    if (!heap) {
        return;
    }
    if (heap->high_water > kHeapBaseOffset && !heap->bytes.empty()) {
        std::memset(heap->bytes.data(), 0, heap->high_water);
    }
    heap->free_heads.fill(kNullHeapOffset);
    heap->high_water = kHeapBaseOffset;
    heap->last_block_size = 0;
    heap->live_bytes = 0;
    heap->live_allocs = 0;
    heap->version = next_heap_version();
}

void frame_heap_copy(FrameHeap* dst, const FrameHeap* src) {
    if (!dst || !src || dst == src) {
        return;
    }
    if (dst->version != 0 && dst->version == src->version &&
        dst->bytes.size() == src->bytes.size()) {
        return;
    }

    if (dst->bytes.size() != src->bytes.size()) {
        dst->bytes.assign(src->bytes.size(), 0);
    } else if (dst->high_water > src->high_water) {
        std::memset(dst->bytes.data() + src->high_water, 0, dst->high_water - src->high_water);
    }

    if (src->high_water > 0 && !src->bytes.empty()) {
        std::memcpy(dst->bytes.data(), src->bytes.data(), src->high_water);
    }

    dst->free_heads = src->free_heads;
    dst->high_water = src->high_water;
    dst->last_block_size = src->last_block_size;
    dst->live_bytes = src->live_bytes;
    dst->live_allocs = src->live_allocs;
    dst->version = src->version;
}

HeapOffset frame_heap_alloc_raw(FrameHeap* heap, std::uint32_t byte_size) {
    if (!heap || heap->bytes.empty() || byte_size == 0) {
        return kNullHeapOffset;
    }

    const std::uint32_t aligned_payload =
        align_up_16(std::max<std::uint32_t>(byte_size, kMinPayloadBytes));
    const std::uint32_t req_size = static_cast<std::uint32_t>(sizeof(BlockHeader)) + aligned_payload;
    if (req_size < byte_size) {
        return kNullHeapOffset;
    }

    HeapOffset blk = find_free_block(heap, req_size);
    if (blk != kNullHeapOffset) {
        free_list_remove(heap, blk);
        BlockHeader* hdr = header_at(heap, blk);
        const std::uint32_t remaining = hdr->block_size - req_size;

        if (remaining >= kMinBlockSize) {
            hdr->block_size = req_size;
            const HeapOffset split_blk = blk + req_size;
            BlockHeader* split_hdr = header_at(heap, split_blk);
            split_hdr->block_size = remaining;
            split_hdr->prev_block_size = req_size;
            split_hdr->is_free = 1;
            split_hdr->payload_bytes = 0;
            std::memset(heap->bytes.data() + split_blk + sizeof(BlockHeader),
                        0,
                        remaining - sizeof(BlockHeader));
            set_next_prev_size(heap, split_blk, remaining);
            free_list_insert(heap, split_blk);
        }

        hdr->is_free = 0;
        hdr->payload_bytes = byte_size;
        std::memset(heap->bytes.data() + blk + sizeof(BlockHeader),
                    0,
                    hdr->block_size - sizeof(BlockHeader));
        heap->live_bytes += hdr->block_size;
        heap->live_allocs += 1u;
        heap->version = next_heap_version();
        return blk + static_cast<HeapOffset>(sizeof(BlockHeader));
    }

    if (heap->high_water > heap->bytes.size() ||
        req_size > static_cast<std::uint32_t>(heap->bytes.size()) - heap->high_water) {
        return kNullHeapOffset;
    }

    blk = heap->high_water;
    BlockHeader* hdr = header_at(heap, blk);
    hdr->block_size = req_size;
    hdr->prev_block_size = heap->last_block_size;
    hdr->is_free = 0;
    hdr->payload_bytes = byte_size;
    std::memset(heap->bytes.data() + blk + sizeof(BlockHeader), 0, aligned_payload);

    heap->high_water += req_size;
    heap->last_block_size = req_size;
    heap->live_bytes += req_size;
    heap->live_allocs += 1u;
    heap->version = next_heap_version();
    return blk + static_cast<HeapOffset>(sizeof(BlockHeader));
}

HeapOffset frame_heap_realloc_raw(FrameHeap* heap, HeapOffset ptr, std::uint32_t new_byte_size) {
    if (!heap) {
        return kNullHeapOffset;
    }
    if (ptr == kNullHeapOffset) {
        return frame_heap_alloc_raw(heap, new_byte_size);
    }
    if (new_byte_size == 0) {
        frame_heap_free_raw(heap, ptr);
        return kNullHeapOffset;
    }
    if (ptr < kHeapBaseOffset + sizeof(BlockHeader) || ptr >= heap->high_water) {
        return kNullHeapOffset;
    }

    const HeapOffset old_blk = ptr - static_cast<HeapOffset>(sizeof(BlockHeader));
    BlockHeader* old_hdr = header_at(heap, old_blk);
    if (old_hdr->is_free != 0) {
        return kNullHeapOffset;
    }

    const std::uint32_t avail_payload =
        old_hdr->block_size - static_cast<std::uint32_t>(sizeof(BlockHeader));
    if (new_byte_size <= avail_payload) {
        if (new_byte_size < old_hdr->payload_bytes) {
            std::memset(heap->bytes.data() + ptr + new_byte_size,
                        0,
                        old_hdr->payload_bytes - new_byte_size);
        }
        old_hdr->payload_bytes = new_byte_size;
        heap->version = next_heap_version();
        return ptr;
    }

    const std::uint32_t copy_len = std::min<std::uint32_t>(old_hdr->payload_bytes, new_byte_size);
    const HeapOffset new_ptr = frame_heap_alloc_raw(heap, new_byte_size);
    if (new_ptr == kNullHeapOffset) {
        return kNullHeapOffset;
    }
    if (copy_len > 0) {
        std::memcpy(heap->bytes.data() + new_ptr, heap->bytes.data() + ptr, copy_len);
    }
    frame_heap_free_raw(heap, ptr);
    return new_ptr;
}

void frame_heap_free_raw(FrameHeap* heap, HeapOffset ptr) {
    if (!heap || ptr == kNullHeapOffset) {
        return;
    }
    if (ptr < kHeapBaseOffset + sizeof(BlockHeader) || ptr >= heap->high_water) {
        return;
    }

    HeapOffset blk = ptr - static_cast<HeapOffset>(sizeof(BlockHeader));
    BlockHeader* hdr = header_at(heap, blk);
    if (hdr->is_free != 0 || hdr->block_size < kMinBlockSize) {
        return;
    }

    const std::uint32_t freed_size = hdr->block_size;
    if (heap->live_bytes >= freed_size) {
        heap->live_bytes -= freed_size;
    } else {
        heap->live_bytes = 0;
    }
    if (heap->live_allocs > 0) {
        heap->live_allocs -= 1u;
    }

    std::uint32_t merged_size = freed_size;
    std::uint32_t merged_prev_size = hdr->prev_block_size;

    // Coalesce with physical predecessor if free.
    if (merged_prev_size > 0 && blk >= kHeapBaseOffset + merged_prev_size) {
        const HeapOffset prev_blk = blk - merged_prev_size;
        BlockHeader* prev_hdr = header_at(heap, prev_blk);
        if (prev_hdr->is_free != 0) {
            free_list_remove(heap, prev_blk);
            blk = prev_blk;
            merged_size += prev_hdr->block_size;
            merged_prev_size = prev_hdr->prev_block_size;
        }
    }

    // Coalesce with physical successor if free.
    const HeapOffset next_blk = blk + merged_size;
    if (next_blk < heap->high_water) {
        BlockHeader* next_hdr = header_at(heap, next_blk);
        if (next_hdr->is_free != 0) {
            free_list_remove(heap, next_blk);
            merged_size += next_hdr->block_size;
        }
    }

    // Shrink high-water mark if this free block reaches the top of the heap.
    if (blk + merged_size == heap->high_water) {
        std::memset(heap->bytes.data() + blk, 0, merged_size);
        heap->high_water = blk;
        heap->last_block_size = merged_prev_size;
        heap->version = next_heap_version();
        return;
    }

    BlockHeader* merged_hdr = header_at(heap, blk);
    merged_hdr->block_size = merged_size;
    merged_hdr->prev_block_size = merged_prev_size;
    merged_hdr->is_free = 1;
    merged_hdr->payload_bytes = 0;
    std::memset(heap->bytes.data() + blk + sizeof(BlockHeader),
                0,
                merged_size - sizeof(BlockHeader));

    set_next_prev_size(heap, blk, merged_size);
    free_list_insert(heap, blk);
    heap->version = next_heap_version();
}

void* frame_heap_resolve_raw(FrameHeap* heap, HeapOffset ptr) noexcept {
    if (!heap || ptr < kHeapBaseOffset + sizeof(BlockHeader) || ptr >= heap->high_water) {
        return nullptr;
    }
    return heap->bytes.data() + ptr;
}

const void* frame_heap_resolve_const_raw(const FrameHeap* heap, HeapOffset ptr) noexcept {
    if (!heap || ptr < kHeapBaseOffset + sizeof(BlockHeader) || ptr >= heap->high_water) {
        return nullptr;
    }
    return heap->bytes.data() + ptr;
}

void frame_heap_mark_dirty(FrameHeap* heap) noexcept {
    if (heap) {
        heap->version = next_heap_version();
    }
}

std::uint64_t frame_heap_hash(const FrameHeap* heap, std::uint64_t seed) noexcept {
    if (!heap) {
        return seed;
    }
    std::uint64_t h = seed;
    h = hash_pod(h, heap->high_water);
    h = hash_pod(h, heap->live_bytes);
    h = hash_pod(h, heap->live_allocs);
    if (heap->high_water > kHeapBaseOffset && !heap->bytes.empty()) {
        h = hash_bytes(h, heap->bytes.data() + kHeapBaseOffset, heap->high_water - kHeapBaseOffset);
    }
    return h;
}

} // namespace lockstep
