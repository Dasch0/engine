cbuffer VsmAllocCB {
    uint4 g_vsm_cfg; // x = virtual_pages (64), y = phys_pages_per_side (16), z = max_phys_pages (256), w = base_index_count
};

struct PageReq     { uint v; };
struct PageEntry   { uint v; };
struct AllocCnt    { uint v; };
struct IndirectArg { uint v; };

RWStructuredBuffer<PageReq>     g_page_request;
RWStructuredBuffer<PageEntry>   g_page_table;
RWStructuredBuffer<uint4>       g_active_pages;  // (vx, vy, px, py)
RWStructuredBuffer<AllocCnt>    g_alloc_counter; // [0] = allocated_pages, [1] = requested_pages
RWStructuredBuffer<IndirectArg> g_indirect_args; // VkDrawIndexedIndirectCommand (5 uints)

[numthreads(64, 1, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID) {
    uint pages = g_vsm_cfg.x;
    uint total = pages * pages;
    if (tid.x >= total) return;
    if (g_page_request[tid.x].v == 0u) return;

    uint req_idx;
    InterlockedAdd(g_alloc_counter[1].v, 1u, req_idx);

    uint slot;
    InterlockedAdd(g_alloc_counter[0].v, 1u, slot);
    if (slot >= g_vsm_cfg.z) {
        g_page_table[tid.x].v = 0x40000000u; // overflow flag
        return;
    }

    uint vx = tid.x % pages;
    uint vy = tid.x / pages;
    uint px = slot % g_vsm_cfg.y;
    uint py = slot / g_vsm_cfg.y;

    g_page_table[tid.x].v = 0x80000000u | slot;
    g_active_pages[slot]  = uint4(vx, vy, px, py);

    uint prev_inst;
    InterlockedMax(g_indirect_args[1].v, slot + 1u, prev_inst);
}
