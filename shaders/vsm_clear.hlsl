cbuffer VsmAllocCB {
    uint4 g_vsm_cfg; // x = virtual_pages, y = phys_pages_per_side, z = max_phys_pages, w = num_draws
};

struct PageReq   { uint v; };
struct PageEntry { uint v; };
struct AllocCnt  { uint v; };

RWStructuredBuffer<PageReq>   g_page_request;
RWStructuredBuffer<PageEntry> g_page_table;
RWStructuredBuffer<AllocCnt>  g_alloc_counter;

[numthreads(64, 1, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID) {
    uint total = g_vsm_cfg.x * g_vsm_cfg.x;
    if (tid.x < total) {
        g_page_request[tid.x].v = 0u;
        g_page_table[tid.x].v   = 0u;
    }
    if (tid.x == 0u) {
        g_alloc_counter[0].v = 0u;
        g_alloc_counter[1].v = 0u;
    }
}
