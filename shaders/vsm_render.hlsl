cbuffer VsmRenderCB {
    row_major float4x4 g_light_vp;
    float4             g_vsm_params;       // x = virtual_pages, y = phys_per_side, z = alpha_cutoff, w = unused
    float4             g_caster_page_rect; // x = min_vx, y = min_vy, z = max_vx, w = max_vy
};

StructuredBuffer<uint4> g_active_pages; // (vx, vy, px, py)
Texture2D               g_albedo_alpha;
SamplerState            g_sampler;

struct VSInput {
    float3 pos     : ATTRIB0;
    float3 normal  : ATTRIB1;
    float4 tangent : ATTRIB2;
    float2 uv      : ATTRIB3;
    uint   inst_id : SV_InstanceID;
};

struct PSInput {
    float4 sv_pos  : SV_POSITION;
    float2 uv      : TEXCOORD0;
    float2 in_page : TEXCOORD1;
};

void VSMain(in VSInput vin, out PSInput vout) {
    uint4 page = g_active_pages[vin.inst_id];
    if (float(page.x) < g_caster_page_rect.x || float(page.x) > g_caster_page_rect.z ||
        float(page.y) < g_caster_page_rect.y || float(page.y) > g_caster_page_rect.w) {
        vout.sv_pos  = float4(2.0, 2.0, 2.0, 1.0);
        vout.uv      = float2(0.0, 0.0);
        vout.in_page = float2(-1.0, -1.0);
        return;
    }

    float vpages = g_vsm_params.x;
    float pside  = g_vsm_params.y;

    float4 lp   = mul(float4(vin.pos, 1.0), g_light_vp);
    float3 lndc = lp.xyz / lp.w;
    float2 luv  = float2(lndc.x * 0.5 + 0.5, 0.5 - lndc.y * 0.5);

    // Map virtual light UV into [0, 1] inside virtual page (vx, vy), then into physical tile (px, py)
    float2 in_page  = luv * vpages - float2(page.xy);
    float2 atlas_uv = (float2(page.zw) + in_page) / pside;

    vout.sv_pos  = float4(atlas_uv.x * 2.0 - 1.0, 1.0 - atlas_uv.y * 2.0, lndc.z, 1.0);
    vout.uv      = vin.uv;
    vout.in_page = in_page;
}

void PSMain(in PSInput pin) {
    // Clip strictly to the allocated 128x128 physical tile
    if (pin.in_page.x < 0.0 || pin.in_page.x > 1.0 || pin.in_page.y < 0.0 || pin.in_page.y > 1.0) {
        discard;
    }
    if (g_vsm_params.z > 0.0) {
        float a = g_albedo_alpha.Sample(g_sampler, pin.uv).a;
        if (a < g_vsm_params.z) discard;
    }
}
