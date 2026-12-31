cbuffer VsmMarkCB {
    row_major float4x4 g_inv_vp;
    row_major float4x4 g_light_vp;
    uint4              g_screen_vsm; // x = screen_w, y = screen_h, z = vsm_virtual_pages, w = stride
    float4             g_caster_uv;  // (min_u, min_v, max_u, max_v) across in-frustum casters
};

Texture2D<float>         g_depth;
StructuredBuffer<uint>   g_caster_mask;
RWStructuredBuffer<uint> g_page_request;

void mark_page(uint2 vp, uint pages) {
    uint idx = vp.y * pages + vp.x;
    if ((g_caster_mask[idx >> 5u] & (1u << (idx & 31u))) == 0u) return;
    if (g_page_request[idx] == 0u) {
        uint dummy;
        InterlockedOr(g_page_request[idx], 1u, dummy);
    }
}

[numthreads(8, 8, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID) {
    uint2 px = tid.xy * g_screen_vsm.w;
    if (px.x >= g_screen_vsm.x || px.y >= g_screen_vsm.y) return;

    float depth = g_depth.Load(int3(px, 0));
    if (depth >= 0.99999) return;

    float2 uv  = (float2(px) + 0.5) / float2(g_screen_vsm.xy);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 wp  = mul(float4(ndc, depth, 1.0), g_inv_vp);
    wp.xyz /= max(wp.w, 1e-6);

    float4 lp   = mul(float4(wp.xyz, 1.0), g_light_vp);
    float3 lndc = lp.xyz / lp.w;
    if (lndc.z < 0.0 || lndc.z > 1.0) return;

    float2 luv = float2(lndc.x * 0.5 + 0.5, 0.5 - lndc.y * 0.5);
    if (luv.x < g_caster_uv.x || luv.x > g_caster_uv.z || luv.y < g_caster_uv.y || luv.y > g_caster_uv.w) return;
    if (luv.x < 0.0 || luv.x >= 1.0 || luv.y < 0.0 || luv.y >= 1.0) return;

    uint   pages = g_screen_vsm.z;
    float2 vp_f  = luv * float(pages);
    uint2  vp    = min(uint2(floor(vp_f)), uint2(pages - 1u, pages - 1u));
    float2 fp    = vp_f - float2(vp);

    mark_page(vp, pages);

    // Pad adjacent caster-occupied pages near borders for 3x3 PCF + normal bias
    const float kMargin = 4.0 / 128.0;
    int dx = (fp.x < kMargin && vp.x > 0u) ? -1 : ((fp.x > 1.0 - kMargin && vp.x + 1u < pages) ? 1 : 0);
    int dy = (fp.y < kMargin && vp.y > 0u) ? -1 : ((fp.y > 1.0 - kMargin && vp.y + 1u < pages) ? 1 : 0);
    if (dx != 0) mark_page(uint2(uint(int(vp.x) + dx), vp.y), pages);
    if (dy != 0) mark_page(uint2(vp.x, uint(int(vp.y) + dy)), pages);
    if (dx != 0 && dy != 0) mark_page(uint2(uint(int(vp.x) + dx), uint(int(vp.y) + dy)), pages);
}
