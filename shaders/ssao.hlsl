cbuffer SsaoCB {
    row_major float4x4 g_inv_proj;
    row_major float4x4 g_proj;
    float4             g_ssao_params; // x = radius_m, y = ndotv_bias, z = power, w = strength
    float4             g_screen_info; // x = full_w, y = full_h, z = 1/full_w, w = 1/full_h
};

Texture2D<float> g_depth;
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

float3 reconstruct_view_pos(float2 uv, float depth) {
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 vp  = mul(float4(ndc, depth, 1.0), g_inv_proj);
    return vp.xyz / max(vp.w, 1e-6);
}

float load_depth(int2 px) {
    int2 max_px = int2(g_screen_info.xy) - int2(1, 1);
    return g_depth.Load(int3(clamp(px, int2(0, 0), max_px), 0));
}

float PSMain(in PSInput pin) : SV_Target {
    int2  px = int2(pin.uv * g_screen_info.xy);
    float dC = load_depth(px);
    if (dC >= 0.99999) return 1.0;

    float2 texel = g_screen_info.zw;
    float3 P     = reconstruct_view_pos(pin.uv, dC);

    // Edge-preserving view-space normal reconstruction from min-delta depth neighbors
    float dL = load_depth(px + int2(-1,  0));
    float dR = load_depth(px + int2( 1,  0));
    float dU = load_depth(px + int2( 0, -1));
    float dD = load_depth(px + int2( 0,  1));

    float3 PL = reconstruct_view_pos(pin.uv - float2(texel.x, 0.0), dL);
    float3 PR = reconstruct_view_pos(pin.uv + float2(texel.x, 0.0), dR);
    float3 PU = reconstruct_view_pos(pin.uv - float2(0.0, texel.y), dU);
    float3 PD = reconstruct_view_pos(pin.uv + float2(0.0, texel.y), dD);

    float3 dPdx = (abs(dR - dC) < abs(dL - dC)) ? (PR - P) : (P - PL);
    float3 dPdy = (abs(dD - dC) < abs(dU - dC)) ? (PD - P) : (P - PU);
    float3 N    = normalize(cross(dPdy, dPdx));
    if (dot(N, -P) < 0.0) N = -N;

    float3 up = (abs(N.z) < 0.99) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 T  = normalize(cross(up, N));
    float3 B  = cross(N, T);

    float  z_dist    = -P.z;
    float  dist_fade = (1.0 - smoothstep(180.0, 420.0, z_dist)) * (1.0 - smoothstep(0.965, 0.992, dC));
    if (dist_fade <= 0.001) return 1.0;

    // Per-pixel Interleaved Gradient Noise rotation (eliminates banding)
    float rot    = 6.2831853 * frac(52.9829189 * frac(dot(pin.sv_pos.xy, float2(0.06711056, 0.00583715))));
    float radius = g_ssao_params.x * clamp(z_dist / 95.0, 0.35, 1.8);
    float bias   = g_ssao_params.y + z_dist * 0.00035;

    const int kSamples = 16;
    float occ = 0.0;
    [unroll]
    for (int i = 0; i < kSamples; ++i) {
        float  f     = (float(i) + 0.5) / float(kSamples);
        float  theta = rot + float(i) * 2.3999632;
        float  r_xy  = sqrt(f);
        float  z_h   = sqrt(max(1.0 - f, 0.04));
        float  scale = lerp(0.14, 1.0, f * f);

        float3 sdir  = T * (cos(theta) * r_xy) + B * (sin(theta) * r_xy) + N * z_h;
        float3 S     = P + sdir * (radius * scale);

        float4 clip  = mul(float4(S, 1.0), g_proj);
        float2 suv   = float2((clip.x / clip.w) * 0.5 + 0.5, 0.5 - (clip.y / clip.w) * 0.5);
        if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0) continue;

        float dS = g_depth.SampleLevel(g_point_clamp, suv, 0.0);
        if (dS >= 0.99999) continue;

        float3 Q     = reconstruct_view_pos(suv, dS);
        float3 v     = Q - P;
        float  dist  = length(v);
        if (dist < 1e-4) continue;

        float ndotv   = dot(N, v / dist);
        float horizon = saturate((ndotv - bias) / max(1.0 - bias, 1e-3));
        float falloff = smoothstep(radius * 1.35, radius * 0.12, dist);
        occ += horizon * falloff;
    }

    float ao = saturate(1.0 - (occ / float(kSamples)) * g_ssao_params.w);
    return lerp(1.0, pow(ao, g_ssao_params.z), dist_fade);
}
