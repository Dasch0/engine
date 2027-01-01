cbuffer VsmAllocCB {
    uint4 g_vsm_cfg; // x = virtual_pages, y = phys_pages_per_side, z = max_phys_pages, w = num_batches
    uint4 g_vsm_lim; // x = max_pairs
};

struct PageReq     { uint v; };
struct PageEntry   { uint v; };
struct AllocCnt    { uint v; };
struct IndirectArg { uint v; };
struct BatchBase   { uint v; };

struct CasterGPU {
    row_major float4x4 mvp_light;
    uint4              page_rect; // x = min_vx, y = min_vy, z = max_vx, w = max_vy
};

struct BatchDesc {
    uint index_count;
    uint first_index;
    uint caster_start;
    uint caster_count;
};

RWStructuredBuffer<PageReq>     g_page_request;
StructuredBuffer<CasterGPU>     g_casters;
StructuredBuffer<BatchDesc>     g_batches;
RWStructuredBuffer<PageEntry>   g_page_table;
RWStructuredBuffer<uint4>       g_active_pages;   // (vx, vy, px, py)
RWStructuredBuffer<AllocCnt>    g_alloc_counter;  // [0] = allocated_pages, [1] = requested_pages
RWStructuredBuffer<uint2>       g_vsm_pairs;      // (caster_idx, phys_slot)
RWStructuredBuffer<BatchBase>   g_batch_bases;    // pair buffer offset per batch
RWStructuredBuffer<IndirectArg> g_indirect_args;  // VkDrawIndexedIndirectCommand[num_batches]

groupshared uint gs_scan[256];
groupshared uint gs_batch_cnt;

[numthreads(256, 1, 1)]
void CSMain(uint gtid : SV_GroupIndex) {
    uint pages       = g_vsm_cfg.x;
    uint pside       = g_vsm_cfg.y;
    uint max_phys    = g_vsm_cfg.z;
    uint num_batches = g_vsm_cfg.w;
    uint max_pairs   = g_vsm_lim.x;
    uint half_p      = pages >> 1u;

    uint running_alloc = 0u;
    uint running_req   = 0u;

    // 1. Deterministic center-out Chebyshev ring page allocation
    for (uint r = 0u; r < half_p; ++r) {
        uint lo    = half_p - 1u - r;
        uint hi    = half_p + r;
        uint len   = 2u * r + 1u;
        uint perim = 4u * len;

        for (uint base = 0u; base < perim; base += 256u) {
            uint k   = base + gtid;
            uint vx  = 0u;
            uint vy  = 0u;
            uint idx = 0u;
            uint req = 0u;

            if (k < perim) {
                if (k < len) {
                    vx = lo + k;
                    vy = lo;
                } else if (k < 2u * len) {
                    vx = hi;
                    vy = lo + (k - len);
                } else if (k < 3u * len) {
                    vx = hi - (k - 2u * len);
                    vy = hi;
                } else {
                    vx = lo;
                    vy = hi - (k - 3u * len);
                }
                idx = vy * pages + vx;
                req = (g_page_request[idx].v != 0u) ? 1u : 0u;
            }

            gs_scan[gtid] = req;
            GroupMemoryBarrierWithGroupSync();

            [unroll]
            for (uint bit = 0u; bit < 8u; ++bit) {
                uint stride = 1u << bit;
                uint val = (gtid >= stride) ? gs_scan[gtid - stride] : 0u;
                GroupMemoryBarrierWithGroupSync();
                gs_scan[gtid] += val;
                GroupMemoryBarrierWithGroupSync();
            }

            if (req != 0u) {
                uint slot = running_alloc + gs_scan[gtid] - 1u;
                if (slot < max_phys) {
                    g_page_table[idx].v  = 0x80000000u | slot;
                    g_active_pages[slot] = uint4(vx, vy, slot % pside, slot / pside);
                } else {
                    g_page_table[idx].v = 0x40000000u;
                }
            }

            uint chunk_cnt = gs_scan[255];
            running_req   += chunk_cnt;
            running_alloc  = min(running_alloc + chunk_cnt, max_phys);
            GroupMemoryBarrierWithGroupSync();
        }
    }

    if (gtid == 0u) {
        g_alloc_counter[0].v = running_alloc;
        g_alloc_counter[1].v = running_req;
    }
    // Device memory barrier is required so Step 2 threads read Step 1's RWStructuredBuffer page_table writes coherently.
    AllMemoryBarrierWithGroupSync();

    // 2. Emit compact overlapping (caster_idx, phys_slot) pairs per mesh/trim batch
    uint pair_cursor = 0u;
    for (uint b = 0u; b < num_batches; ++b) {
        BatchDesc bd = g_batches[b];
        if (gtid == 0u) gs_batch_cnt = 0u;
        GroupMemoryBarrierWithGroupSync();

        if (running_alloc > 0u) {
            for (uint i = gtid; i < bd.caster_count; i += 256u) {
                uint  c_idx = bd.caster_start + i;
                uint4 rect  = g_casters[c_idx].page_rect;
                for (uint vy = rect.y; vy <= rect.w; ++vy) {
                    uint row = vy * pages;
                    for (uint vx = rect.x; vx <= rect.z; ++vx) {
                        uint ent = g_page_table[row + vx].v;
                        if ((ent & 0x80000000u) != 0u) {
                            uint local_i;
                            InterlockedAdd(gs_batch_cnt, 1u, local_i);
                            uint dst = pair_cursor + local_i;
                            if (dst < max_pairs) {
                                g_vsm_pairs[dst] = uint2(c_idx, ent & 0xFFFFu);
                            }
                        }
                    }
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();

        uint avail = (pair_cursor < max_pairs) ? (max_pairs - pair_cursor) : 0u;
        uint cnt   = min(gs_batch_cnt, avail);
        if (gtid == 0u) {
            g_batch_bases[b].v = pair_cursor;
            uint off = b * 5u;
            g_indirect_args[off + 0u].v = bd.index_count;
            g_indirect_args[off + 1u].v = cnt;
            g_indirect_args[off + 2u].v = bd.first_index;
            g_indirect_args[off + 3u].v = 0u;
            g_indirect_args[off + 4u].v = 0u;
        }
        pair_cursor += cnt;
        GroupMemoryBarrierWithGroupSync();
    }
}
