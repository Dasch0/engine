cbuffer VsmRenderCB {
    float4 g_vsm_params; // x = virtual_pages, y = phys_per_side, z = alpha_cutoff, w = batch_idx
};

struct CasterGPU {
    row_major float4x4 mvp_light;
    uint4              page_rect;
};

struct BatchBase { uint v; };

StructuredBuffer<uint4>     g_active_pages; // (vx, vy, px, py)
StructuredBuffer<CasterGPU> g_casters;
StructuredBuffer<uint2>     g_vsm_pairs;    // (caster_idx, phys_slot)
StructuredBuffer<BatchBase> g_batch_bases;
Texture2D                   g_albedo_alpha;
SamplerState                g_sampler;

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
    uint  batch_idx = (uint)(g_vsm_params.w + 0.5);
    uint  pair_idx  = g_batch_bases[batch_idx].v + vin.inst_id;
    uint2 pair      = g_vsm_pairs[pair_idx];
    uint4 page      = g_active_pages[pair.y];

    float vpages = g_vsm_params.x;
    float pside  = g_vsm_params.y;

    float4 lp   = mul(float4(vin.pos, 1.0), g_casters[pair.x].mvp_light);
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
