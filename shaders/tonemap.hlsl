cbuffer TonemapCB {
    row_major float4x4 g_inv_vp;
    float4             g_light_dir; // xyz = sun dir, w = exposure
};

Texture2D        g_hdr_color;
Texture2D<float> g_scene_depth;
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

float3 aces_filmic(float3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float4 PSMain(in PSInput pin) : SV_Target0 {
    float  depth = g_scene_depth.SampleLevel(g_point_clamp, pin.uv, 0.0);
    float3 hdr   = g_hdr_color.SampleLevel(g_linear_clamp, pin.uv, 0.0).rgb;

    if (depth >= 0.99999) {
        float2 ndc = float2(pin.uv.x * 2.0 - 1.0, 1.0 - pin.uv.y * 2.0);
        float4 p0  = mul(float4(ndc, 0.0, 1.0), g_inv_vp);
        float4 p1  = mul(float4(ndc, 1.0, 1.0), g_inv_vp);
        float3 dir = normalize(p1.xyz / max(p1.w, 1e-6) - p0.xyz / max(p0.w, 1e-6));
        float  h   = saturate(dir.y * 0.5 + 0.5);
        float3 sky = lerp(float3(0.055, 0.075, 0.115), float3(0.014, 0.022, 0.042), pow(h, 0.75));
        float  sun = pow(saturate(dot(dir, normalize(g_light_dir.xyz))), 96.0);
        hdr += sky + float3(1.2, 1.05, 0.88) * sun;
    }

    float3 ldr = aces_filmic(hdr * g_light_dir.w);
    // Triangular IGN dither eliminates 8-bit swapchain contour banding on smooth regolith/sky gradients
    float  ign = frac(52.9829189 * frac(dot(pin.sv_pos.xy, float2(0.06711056, 0.00583715))));
    float  tri = (ign < 0.5) ? (sqrt(2.0 * ign) - 1.0) : (1.0 - sqrt(2.0 - 2.0 * ign));
    return float4(saturate(ldr + tri * (0.75 / 255.0)), 1.0);
}
