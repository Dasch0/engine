cbuffer VsmAllocCB {
    uint4 g_vsm_cfg; // x = virtual_pages (64), y = phys_pages_per_side (16), z = max_phys_pages (256), w = base_index_count
};

struct PageReq     { uint v; };
struct PageEntry   { uint v; };
struct AllocCnt    { uint v; };
struct IndirectArg { uint v; };

RWStructuredBuffer<PageReq>     g_page_request;
RWStructuredBuffer<PageEntry>   g_page_table;
RWStructuredBuffer<AllocCnt>    g_alloc_counter;
RWStructuredBuffer<IndirectArg> g_indirect_args;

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
        g_indirect_args[0].v = g_vsm_cfg.w;
        g_indirect_args[1].v = 0u;
        g_indirect_args[2].v = 0u;
        g_indirect_args[3].v = 0u;
        g_indirect_args[4].v = 0u;
    }
}
