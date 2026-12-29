cbuffer RmlCB {
    row_major float4x4 g_transform; // element transform * 2D ortho projection
    float4             g_translate; // xy = pixel translation, zw = unused
};

Texture2D    g_tex;
SamplerState g_sampler;

struct VSInput {
    float2 pos : ATTRIB0;
    float4 col : ATTRIB1; // premultiplied RGBA8_UNORM in sRGB space
    float2 uv  : ATTRIB2;
};

struct PSInput {
    float4 sv_pos : SV_POSITION;
    float4 col    : COLOR0;
    float2 uv     : TEXCOORD0;
};

void VSMain(in VSInput vin, out PSInput vout) {
    float2 p    = vin.pos + g_translate.xy;
    vout.sv_pos = mul(float4(p, 0.0, 1.0), g_transform);
    vout.col    = vin.col;
    vout.uv     = vin.uv;
}

float3 srgb_to_linear(float3 c) {
    return (c <= 0.04045) ? (c / 12.92) : pow((c + 0.055) / 1.055, 2.4);
}

float4 PSMain(in PSInput pin) : SV_Target {
    float4 tex = g_tex.Sample(g_sampler, pin.uv);
    float4 c   = pin.col * tex;
    // Un-premultiply -> convert sRGB CSS colors to linear for BGRA8_UNORM_SRGB backbuffer -> re-premultiply
    float  a   = c.a;
    float3 rgb = (a > 1e-4) ? srgb_to_linear(saturate(c.rgb / a)) * a : float3(0.0, 0.0, 0.0);
    return float4(rgb, a);
}
