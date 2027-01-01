cbuffer ShadowCB {
    row_major float4x4 g_light_vp;
    float4             g_shadow_params; // x = alpha_cutoff
};

Texture2D    g_albedo_alpha;
SamplerState g_sampler;

struct VSInput {
    float3 pos     : ATTRIB0;
    float3 normal  : ATTRIB1;
    float4 tangent : ATTRIB2;
    float2 uv      : ATTRIB3;
    float4 m0      : ATTRIB4;
    float4 m1      : ATTRIB5;
    float4 m2      : ATTRIB6;
    float4 m3      : ATTRIB7;
};

struct PSInput {
    float4 sv_pos : SV_POSITION;
    float2 uv     : TEXCOORD0;
};

void VSMain(in VSInput vin, out PSInput vout) {
    float4x4 model = float4x4(vin.m0, vin.m1, vin.m2, vin.m3);
    float4   rel   = mul(float4(vin.pos, 1.0), model);
    vout.sv_pos    = mul(rel, g_light_vp);
    vout.uv        = vin.uv;
}

void PSMain(in PSInput pin) {
    if (g_shadow_params.x > 0.0) {
        float a = g_albedo_alpha.Sample(g_sampler, pin.uv).a;
        if (a < g_shadow_params.x) discard;
    }
}
