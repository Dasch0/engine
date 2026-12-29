cbuffer VolShadowCB {
    row_major float4x4 g_light_ndc_to_cone; // inv(light_vp) * inv(cone_model)
    float4             g_vol_params;        // x = shadow_density (1/m), y = axial_pow, z = r0 (0.16), w = light_ray_len (519m)
};

struct PSInput {
    float4 sv_pos : SV_POSITION;
    float2 uv     : TEXCOORD0;
};

void VSMain(uint id : SV_VertexID, out PSInput vout) {
    float2 uv   = float2((id << 1) & 2, id & 2);
    vout.sv_pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    vout.uv     = uv;
}

float4 PSMain(in PSInput pin) : SV_Target {
    float2 ndc_xy = float2(pin.uv.x * 2.0 - 1.0, 1.0 - pin.uv.y * 2.0);
    float3 p0     = mul(float4(ndc_xy, 0.0, 1.0), g_light_ndc_to_cone).xyz;
    float3 p1     = mul(float4(ndc_xy, 1.0, 1.0), g_light_ndc_to_cone).xyz;
    float3 rd     = p1 - p0; // parameterized by light NDC depth t in [0, 1]

    // Clip ray to local cone slab z in [0, 1]
    float t_min = 0.0;
    float t_max = 1.0;
    if (abs(rd.z) > 1e-6) {
        float tz0 = (0.0 - p0.z) / rd.z;
        float tz1 = (1.0 - p0.z) / rd.z;
        t_min = max(t_min, min(tz0, tz1));
        t_max = min(t_max, max(tz0, tz1));
    } else if (p0.z < 0.0 || p0.z > 1.0) {
        discard;
    }
    if (t_min >= t_max) discard;

    // Intersect ray with convex frustum x^2 + y^2 <= (r0 + s * z)^2
    float r0  = g_vol_params.z;
    float s   = 1.0 - r0;
    float or0 = r0 + s * p0.z;
    float dr  = s * rd.z;

    float A = rd.x * rd.x + rd.y * rd.y - dr * dr;
    float B = 2.0 * (p0.x * rd.x + p0.y * rd.y - or0 * dr);
    float C = p0.x * p0.x + p0.y * p0.y - or0 * or0;

    if (A > 1e-7) {
        float disc = B * B - 4.0 * A * C;
        if (disc <= 0.0) discard;
        float sd = sqrt(disc);
        t_min = max(t_min, (-B - sd) / (2.0 * A));
        t_max = min(t_max, (-B + sd) / (2.0 * A));
    } else if (A < -1e-7) {
        float disc = B * B - 4.0 * A * C;
        if (disc > 0.0) {
            float sd = sqrt(disc);
            float r1 = (-B + sd) / (2.0 * A);
            float r2 = (-B - sd) / (2.0 * A);
            if (t_min >= r1 && t_max <= r2) discard;
            else if (t_min < r1)            t_max = min(t_max, r1);
            else                            t_min = max(t_min, r2);
        }
    } else {
        if (abs(B) > 1e-7) {
            float rt = -C / B;
            if (B > 0.0) t_max = min(t_max, rt);
            else         t_min = max(t_min, rt);
        } else if (C > 0.0) {
            discard;
        }
    }
    if (t_min >= t_max) discard;

    // Integrate optical depth along the chord [t_min, t_max]
    const int kSteps = 6;
    float dt        = (t_max - t_min) / float(kSteps);
    float ds_world  = dt * g_vol_params.w;
    float density   = g_vol_params.x;
    float axial_pow = g_vol_params.y;

    float tau   = 0.0;
    float z_sum = 0.0;
    [unroll]
    for (int i = 0; i < kSteps; ++i) {
        float  t   = t_min + (float(i) + 0.5) * dt;
        float3 p   = p0 + t * rd;
        float  R   = r0 + s * p.z;
        float  rn  = saturate(length(p.xy) / max(R, 1e-4));
        float  rad = pow(saturate(1.0 - rn * rn), 1.35);
        float  ax  = smoothstep(0.0, 0.08, p.z) * pow(saturate(1.0 - p.z), axial_pow);
        float  dtau = density * rad * ax * ds_world;
        tau   += dtau;
        z_sum += dtau * t;
    }

    if (tau < 1e-5) discard;
    float z_half = 0.5 * (t_max - t_min);
    // Additive transmittance moments: R = optical depth, G = depth-weighted mean, B = depth-weighted half-extent
    return float4(tau, z_sum, tau * z_half, 1.0);
}
