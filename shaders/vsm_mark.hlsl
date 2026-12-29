cbuffer VsmMarkCB {
    row_major float4x4 g_inv_vp;
    row_major float4x4 g_light_vp;
    uint4              g_screen_vsm; // x = screen_w, y = screen_h, z = vsm_virtual_pages (64), w = stride (2)
    float4             g_caster_uv;  // (min_u, min_v, max_u, max_v) of shadow caster bounds in light UV space
};

Texture2D<float>         g_depth;
RWStructuredBuffer<uint> g_page_request;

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
    float2 luv  = float2(lndc.x * 0.5 + 0.5, 0.5 - lndc.y * 0.5);
    if (luv.x < g_caster_uv.x || luv.x > g_caster_uv.z || luv.y < g_caster_uv.y || luv.y > g_caster_uv.w) return;
    if (luv.x < 0.0 || luv.x >= 1.0 || luv.y < 0.0 || luv.y >= 1.0) return;

    uint pages = g_screen_vsm.z;
    uint2 vp   = min(uint2(floor(luv * float(pages))), uint2(pages - 1, pages - 1));
    uint idx   = vp.y * pages + vp.x;
    uint dummy;
    InterlockedOr(g_page_request[idx], 1u, dummy);
}
