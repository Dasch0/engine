cbuffer SsaoBlurCB {
    float4 g_blur_params; // x = 1/ao_w, y = 1/ao_h, z = znear, w = zfar
};

Texture2D<float> g_ssao_raw;
Texture2D<float> g_depth;
SamplerState     g_linear_clamp;
SamplerState     g_point_clamp;

struct PSInput {
    float4 sv_pos : SV_POSITION;
    float2 uv     : TEXCOORD0;
};

void VSMain(uint id : SV_VertexID, out PSInput vout) {
    float2 uv   = float2((id << 1) & 2, id & 2);
    vout.sv_pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    vout.uv     = uv;
}

float linearize_depth(float d, float zn, float zf) {
    return (zn * zf) / max(zf - d * (zf - zn), 1e-5);
}

float PSMain(in PSInput pin) : SV_Target {
    float dC = g_depth.SampleLevel(g_point_clamp, pin.uv, 0.0);
    if (dC >= 0.99999) return 1.0;

    float  zC    = linearize_depth(dC, g_blur_params.z, g_blur_params.w);
    float2 texel = g_blur_params.xy;
    float  sigma = max(zC * 0.035, 0.35);

    float sum = 0.0;
    float wsum = 0.0;
    [unroll]
    for (int y = -2; y <= 2; ++y) {
        [unroll]
        for (int x = -2; x <= 2; ++x) {
            float2 suv = pin.uv + float2(x, y) * texel;
            float  dS  = g_depth.SampleLevel(g_point_clamp, suv, 0.0);
            float  zS  = linearize_depth(dS, g_blur_params.z, g_blur_params.w);
            float  ws  = exp(-0.18 * float(x * x + y * y));
            float  wd  = exp(-abs(zS - zC) / sigma);
            float  w   = ws * wd;
            sum  += g_ssao_raw.SampleLevel(g_linear_clamp, suv, 0.0) * w;
            wsum += w;
        }
    }
    return sum / max(wsum, 1e-5);
}
