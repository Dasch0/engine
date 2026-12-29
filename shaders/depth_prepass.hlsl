cbuffer PrepassCB {
    row_major float4x4 g_mvp;
    float4             g_prepass_params; // x = alpha_cutoff
};

Texture2D    g_albedo_alpha;
SamplerState g_sampler;

struct VSInput {
    float3 pos     : ATTRIB0;
    float3 normal  : ATTRIB1;
    float4 tangent : ATTRIB2;
    float2 uv      : ATTRIB3;
};

struct PSInput {
    float4 sv_pos : SV_POSITION;
    float2 uv     : TEXCOORD0;
};

void VSMain(in VSInput vin, out PSInput vout) {
    vout.sv_pos = mul(float4(vin.pos, 1.0), g_mvp);
    vout.uv     = vin.uv;
}

void PSMain(in PSInput pin) {
    if (g_prepass_params.x > 0.0) {
        float a = g_albedo_alpha.Sample(g_sampler, pin.uv).a;
        if (a < g_prepass_params.x) discard;
    }
}
