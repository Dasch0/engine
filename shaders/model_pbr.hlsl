cbuffer ModelFrameCB {
    row_major float4x4 g_vp;
    row_major float4x4 g_light_vp;
    float4             g_light_dir;     // xyz = sun dir, w = vol_shadow_on
    float4             g_params;        // x = alpha_cutoff, y = flip_normal_y, z = shadow_mode (0=off,1=classic,2=vsm), w = ssao_on
    float4             g_pbr_params;    // x = emissive_scale, y = rim_scale, z = shadow_texel, w = vsm_virtual_pages
    float4             g_screen_params; // x = 1/fb_w, y = 1/fb_h, z = 0, w = 0
};

Texture2D              g_albedo_alpha;
Texture2D              g_normal;
Texture2D              g_mr;
Texture2D              g_emissive;
Texture2D              g_shadow_map;
Texture2D              g_vol_shadow_map;
Texture2D<float>       g_ssao_map;
StructuredBuffer<uint> g_vsm_page_table;
SamplerState           g_sampler;
SamplerComparisonState g_shadow_cmp;
SamplerState           g_linear_clamp;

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
    float4 sv_pos  : SV_POSITION;
    float3 rel_pos : TEXCOORD0;
    float3 normal  : TEXCOORD1;
    float4 tangent : TEXCOORD2;
    float2 uv      : TEXCOORD3;
};

static const float PI = 3.14159265359;

void VSMain(in VSInput vin, out PSInput vout) {
    float4x4 model = float4x4(vin.m0, vin.m1, vin.m2, vin.m3);
    float4x4 mvp   = float4x4(vin.mvp0, vin.mvp1, vin.mvp2, vin.mvp3);
    float4   rel   = mul(float4(vin.pos, 1.0), model);
    vout.sv_pos    = mul(float4(vin.pos, 1.0), mvp);
    vout.rel_pos   = rel.xyz;
    vout.normal    = normalize(mul(float4(vin.normal, 0.0), model).xyz);
    vout.tangent   = float4(normalize(mul(float4(vin.tangent.xyz, 0.0), model).xyz), vin.tangent.w);
    vout.uv        = vin.uv;
}

float D_GGX(float NdotH, float rough) {
    float a  = rough * rough;
    float a2 = a * a;
    float d  = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-6);
}

float G_SchlickGGX(float NdotV, float rough) {
    float k = (rough + 1.0);
    k = (k * k) * 0.125;
    return NdotV / max(NdotV * (1.0 - k) + k, 1e-6);
}

float3 F_Schlick(float cosTheta, float3 F0) {
    return F0 + (1.0 - F0) * pow(saturate(1.0 - cosTheta), 5.0);
}

float3 F_SchlickRoughness(float cosTheta, float3 F0, float rough) {
    float3 max_r = max(float3(1.0 - rough, 1.0 - rough, 1.0 - rough), F0);
    return F0 + (max_r - F0) * pow(saturate(1.0 - cosTheta), 5.0);
}

float3 eval_light(float3 N, float3 V, float3 L, float3 radiance, float3 albedo, float rough, float metal) {
    float NdotL = saturate(dot(N, L));
    if (NdotL <= 0.0) return float3(0.0, 0.0, 0.0);

    float3 H     = normalize(V + L);
    float  NdotV = max(dot(N, V), 1e-4);
    float  NdotH = saturate(dot(N, H));
    float  HdotV = saturate(dot(H, V));

    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metal);
    float  D  = D_GGX(NdotH, rough);
    float  G  = G_SchlickGGX(NdotV, rough) * G_SchlickGGX(NdotL, rough);
    float3 F  = F_Schlick(HdotV, F0);

    float3 spec = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-4);
    float3 kd   = (1.0 - F) * (1.0 - metal);
    return (kd * albedo / PI + spec) * radiance * NdotL;
}

float sample_shadow_classic(float3 pos_rel, float3 geom_nrm, float3 L) {
    float  ndotl      = saturate(dot(geom_nrm, L));
    float3 biased_pos = pos_rel + geom_nrm * (0.35 * (1.0 - ndotl) + 0.08);
    float4 lp         = mul(float4(biased_pos, 1.0), g_light_vp);
    float3 ndc        = lp.xyz / lp.w;
    float2 uv         = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;

    float bias  = max(0.0014 * (1.0 - ndotl), 0.0005);
    float depth = ndc.z - bias;
    float texel = g_pbr_params.z;

    float sum = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y) {
        [unroll]
        for (int x = -1; x <= 1; ++x) {
            sum += g_shadow_map.SampleCmpLevelZero(g_shadow_cmp, uv + float2(x, y) * texel, depth);
        }
    }
    return sum * (1.0 / 9.0);
}

float sample_vsm_tap(float2 luv, float depth, uint vpages, uint pside) {
    if (luv.x < 0.0 || luv.x >= 1.0 || luv.y < 0.0 || luv.y >= 1.0) return 1.0;
    float2 vp_f = luv * float(vpages);
    uint2  vp   = min(uint2(floor(vp_f)), uint2(vpages - 1, vpages - 1));
    uint   ent  = g_vsm_page_table[vp.y * vpages + vp.x];
    if ((ent & 0x80000000u) == 0u) return 1.0;

    uint   slot    = ent & 0xFFFFu;
    uint2  pt      = uint2(slot % pside, slot / pside);
    float2 in_page = clamp(vp_f - float2(vp), 0.5 / 128.0, 127.5 / 128.0);
    float2 auv     = (float2(pt) + in_page) / float(pside);
    return g_shadow_map.SampleCmpLevelZero(g_shadow_cmp, auv, depth);
}

float sample_shadow_vsm(float3 pos_rel, float3 geom_nrm, float3 L) {
    float  ndotl      = saturate(dot(geom_nrm, L));
    float3 biased_pos = pos_rel + geom_nrm * (0.12 * (1.0 - ndotl) + 0.03);
    float4 lp         = mul(float4(biased_pos, 1.0), g_light_vp);
    float3 ndc        = lp.xyz / lp.w;
    float2 uv         = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (uv.x < 0.0 || uv.x >= 1.0 || uv.y < 0.0 || uv.y >= 1.0 || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;

    uint  vpages = (uint)(g_pbr_params.w + 0.5);
    uint  pside  = 32u;
    float vtexel = 1.0 / (float(vpages) * 128.0);
    float bias   = max(0.0007 * (1.0 - ndotl), 0.00025);
    float depth  = ndc.z - bias;

    float sum = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y) {
        [unroll]
        for (int x = -1; x <= 1; ++x) {
            sum += sample_vsm_tap(uv + float2(x, y) * vtexel, depth, vpages, pside);
        }
    }
    return sum * (1.0 / 9.0);
}

float sample_shadow_volumetric(float3 pos_rel) {
    float4 lp  = mul(float4(pos_rel, 1.0), g_light_vp);
    float3 ndc = lp.xyz / lp.w;
    float2 uv  = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;

    float4 vol = g_vol_shadow_map.SampleLevel(g_linear_clamp, uv, 0.0);
    if (vol.r < 1e-4) return 1.0;
    float z_mean = vol.g / vol.r;
    float z_half = max(vol.b / vol.r, 0.004);
    float behind = smoothstep(z_mean - z_half, z_mean + z_half, ndc.z);
    return exp(-vol.r * behind);
}

float4 PSMain(in PSInput pin) : SV_Target0 {
    float4 albedo_sample = g_albedo_alpha.Sample(g_sampler, pin.uv);
    if (g_params.x > 0.0 && albedo_sample.a < g_params.x) discard;

    float3 albedo   = albedo_sample.rgb;
    float4 mr       = g_mr.Sample(g_sampler, pin.uv);
    float  rough    = clamp(mr.g, 0.04, 1.0);
    float  metal    = saturate(mr.b);
    float3 emissive = g_emissive.Sample(g_sampler, pin.uv).rgb * g_pbr_params.x;

    float3 N0   = normalize(pin.normal);
    float3 T    = normalize(pin.tangent.xyz - N0 * dot(N0, pin.tangent.xyz));
    float3 B    = cross(N0, T) * pin.tangent.w;
    float3 n_ts = g_normal.Sample(g_sampler, pin.uv).xyz * 2.0 - 1.0;
    if (g_params.y > 0.5) n_ts.y = -n_ts.y;
    float3 N = normalize(T * n_ts.x + B * n_ts.y + N0 * n_ts.z);

    // Camera is at origin in camera-relative coordinates
    float3 V      = normalize(-pin.rel_pos);
    float3 L_key  = normalize(g_light_dir.xyz);
    float3 L_fill = normalize(float3(-L_key.x, 0.25, -L_key.z));

    int smode = (int)(g_params.z + 0.5);
    float shadow = 1.0;
    if (smode == 1)      shadow = sample_shadow_classic(pin.rel_pos, N0, L_key);
    else if (smode == 2) shadow = sample_shadow_vsm(pin.rel_pos, N0, L_key);
    if (g_light_dir.w > 0.5) shadow *= sample_shadow_volumetric(pin.rel_pos);

    float ao = (g_params.w > 0.5)
        ? g_ssao_map.SampleLevel(g_linear_clamp, pin.sv_pos.xy * g_screen_params.xy, 0.0)
        : 1.0;

    float3 color = float3(0.0, 0.0, 0.0);
    color += eval_light(N, V, L_key,  float3(3.8, 3.6, 3.25), albedo, rough, metal) * shadow;
    color += eval_light(N, V, L_fill, float3(0.45, 0.62, 0.92), albedo, rough, metal) * lerp(1.0, ao, 0.70);

    float  NdotV = saturate(dot(N, V));
    float  hemi  = N.y * 0.5 + 0.5;
    float3 env_d = lerp(float3(0.03, 0.04, 0.07), float3(0.14, 0.18, 0.26), hemi);
    float3 F0    = lerp(float3(0.04, 0.04, 0.04), albedo, metal);
    float3 F_env = F_SchlickRoughness(NdotV, F0, rough);
    float3 R     = reflect(-V, N);
    float  r_up  = R.y * 0.5 + 0.5;
    float3 env_s = lerp(float3(0.05, 0.08, 0.14), float3(0.38, 0.48, 0.68), r_up) * (1.0 - rough * 0.72);
    float3 rim_c = float3(0.42, 0.68, 1.0) * (pow(1.0 - NdotV, 4.0) * (1.0 - rough * 0.65) * g_pbr_params.y);

    color += env_d * albedo * (1.0 - metal) * ao
           + env_s * F_env * lerp(1.0, ao, 0.55)
           + rim_c * lerp(1.0, ao, 0.50)
           + emissive;

    return float4(color, 1.0);
}
