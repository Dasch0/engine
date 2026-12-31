cbuffer VsmAllocCB {
    uint4 g_vsm_cfg; // x = virtual_pages, y = phys_pages_per_side, z = max_phys_pages, w = num_draws
};

struct PageReq     { uint v; };
struct PageEntry   { uint v; };
struct AllocCnt    { uint v; };
struct IndirectArg { uint v; };
struct DrawItem    { uint index_count; uint first_index; };

RWStructuredBuffer<PageReq>     g_page_request;
StructuredBuffer<DrawItem>      g_draw_list;     // (index_count, first_index) per draw
RWStructuredBuffer<PageEntry>   g_page_table;
RWStructuredBuffer<uint4>       g_active_pages;  // (vx, vy, px, py)
RWStructuredBuffer<AllocCnt>    g_alloc_counter; // [0] = allocated_pages, [1] = requested_pages
RWStructuredBuffer<IndirectArg> g_indirect_args; // VkDrawIndexedIndirectCommand[num_draws]

groupshared uint gs_scan[256];

[numthreads(256, 1, 1)]
void CSMain(uint gtid : SV_GroupIndex) {
    uint pages     = g_vsm_cfg.x;
    uint pside     = g_vsm_cfg.y;
    uint max_phys  = g_vsm_cfg.z;
    uint num_draws = g_vsm_cfg.w;
    uint half_p    = pages >> 1u;

    uint running_alloc = 0u;
    uint running_req   = 0u;

    // Deterministic center-out Chebyshev ring scan prevents GPU atomic race flicker on overflow
    for (uint r = 0u; r < half_p; ++r) {
        uint lo    = half_p - 1u - r;
        uint hi    = half_p + r;
        uint len   = 2u * r + 1u;
        uint perim = 4u * len;

        for (uint base = 0u; base < perim; base += 256u) {
            uint k     = base + gtid;
            uint vx    = 0u;
            uint vy    = 0u;
            uint idx   = 0u;
            uint req   = 0u;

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

    for (uint d = gtid; d < num_draws; d += 256u) {
        DrawItem item = g_draw_list[d];
        uint     off  = d * 5u;
        g_indirect_args[off + 0u].v = item.index_count;
        g_indirect_args[off + 1u].v = running_alloc;
        g_indirect_args[off + 2u].v = item.first_index;
        g_indirect_args[off + 3u].v = 0u;
        g_indirect_args[off + 4u].v = 0u;
    }
}
