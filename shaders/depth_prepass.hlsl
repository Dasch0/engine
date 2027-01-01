cbuffer PrepassCB {
    row_major float4x4 g_vp;
    float4             g_prepass_params; // x = alpha_cutoff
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
    float4 mvp0    : ATTRIB8;
    float4 mvp1    : ATTRIB9;
    float4 mvp2    : ATTRIB10;
    float4 mvp3    : ATTRIB11;
};

struct PSInput {
    float4 sv_pos : SV_POSITION;
    float2 uv     : TEXCOORD0;
};

void VSMain(in VSInput vin, out PSInput vout) {
    float4x4 mvp = float4x4(vin.mvp0, vin.mvp1, vin.mvp2, vin.mvp3);
    vout.sv_pos  = mul(float4(vin.pos, 1.0), mvp);
    vout.uv      = vin.uv;
}

void PSMain(in PSInput pin) {
    if (g_prepass_params.x > 0.0) {
        float a = g_albedo_alpha.Sample(g_sampler, pin.uv).a;
        if (a < g_prepass_params.x) discard;
    }
}
