cbuffer TerrainCB {
    row_major float4x4 g_view_proj;
    row_major float4x4 g_light_vp;
    float4             g_light_dir;     // xyz = sun dir, w = vol_shadow_on
    float4             g_height_rel;    // x = h_min - cam_y, y = h_max - h_min, z = 0, w = 0
    float4             g_map_res;       // x = tex_w, y = tex_h, z = cell_x_m, w = cell_z_m
    float4             g_params;        // x = shade_mode (0=clay_pbr, 1=heightmap), y = shadow_mode (0..2), z = ssao_on, w = vsm_virtual_pages
    float4             g_screen_params; // x = 1/fb_w, y = 1/fb_h, z = shadow_texel, w = 0
};

struct HeightPatch {
    float4 rel_origin_size; // xy = patch min XZ relative to camera (m), zw = patch size XZ (m)
    float4 uv_origin_size;  // xy = patch min UV [0..1], zw = patch span UV
    float4 morph_lod;       // x = morph_start, y = morph_end, z = lod_level, w = grid_dim
};

StructuredBuffer<HeightPatch> g_patches;
Texture2D<float>              g_heightmap;
Texture2D                     g_shadow_map;
Texture2D                     g_vol_shadow_map;
Texture2D<float>              g_ssao_map;
StructuredBuffer<uint>        g_vsm_page_table;
SamplerState                  g_linear_clamp;
SamplerComparisonState        g_shadow_cmp;

struct VSInput {
    float2 grid_uv : ATTRIB0;
};

struct PSInput {
    float4 sv_pos  : SV_POSITION;
    float3 rel_pos : TEXCOORD0;
    float2 map_uv  : TEXCOORD1;
    float  elev_01 : TEXCOORD2;
};

static const float PI = 3.14159265359;

float sample_h01(float2 uv) {
    float2 dim = g_map_res.xy;
    float2 suv = (uv * (dim - 1.0) + 0.5) / dim;
    return g_heightmap.SampleLevel(g_linear_clamp, suv, 0.0);
}

void VSMain(in VSInput vin, uint inst_id : SV_InstanceID, out PSInput vout) {
    HeightPatch p = g_patches[inst_id];
    float grid_dim = p.morph_lod.w;

    float2 rxz0 = p.rel_origin_size.xy + vin.grid_uv * p.rel_origin_size.zw;
    float2 uv0  = p.uv_origin_size.xy  + vin.grid_uv * p.uv_origin_size.zw;
    float  h01  = sample_h01(uv0);
    float  ry0  = g_height_rel.x + h01 * g_height_rel.y;

    float dist    = length(float3(rxz0.x, ry0, rxz0.y));
    float morph_k = saturate((dist - p.morph_lod.x) / max(p.morph_lod.y - p.morph_lod.x, 1.0));

    float2 gpos = vin.grid_uv * grid_dim;
    float2 odd  = frac(gpos * 0.5) * 2.0;
    float2 muv  = (gpos - odd * morph_k) / grid_dim;

    float2 rxz = p.rel_origin_size.xy + muv * p.rel_origin_size.zw;
    float2 uv  = p.uv_origin_size.xy  + muv * p.uv_origin_size.zw;
    float  hm  = sample_h01(uv);
    float3 rel = float3(rxz.x, g_height_rel.x + hm * g_height_rel.y, rxz.y);

    vout.sv_pos  = mul(float4(rel, 1.0), g_view_proj);
    vout.rel_pos = rel;
    vout.map_uv  = uv;
    vout.elev_01 = hm;
}

float3 sample_normal(float2 uv, out float hC) {
    float2 step_uv = 1.0 / max(g_map_res.xy - 1.0, float2(1.0, 1.0));
    float hL = sample_h01(uv + float2(-step_uv.x, 0.0));
    float hR = sample_h01(uv + float2( step_uv.x, 0.0));
    float hD = sample_h01(uv + float2(0.0, -step_uv.y));
    float hU = sample_h01(uv + float2(0.0,  step_uv.y));
    hC = sample_h01(uv);
    float gx = (hR - hL) * g_height_rel.y / max(2.0 * g_map_res.z, 1e-4);
    float gz = (hU - hD) * g_height_rel.y / max(2.0 * g_map_res.w, 1e-4);
    return normalize(float3(-gx, 1.0, -gz));
}

float sample_shadow_classic(float3 pos_rel, float3 N, float3 L) {
    float  ndotl = saturate(dot(N, L));
    float4 lp    = mul(float4(pos_rel + N * (0.35 * (1.0 - ndotl) + 0.08), 1.0), g_light_vp);
    float3 ndc   = lp.xyz / lp.w;
    float2 uv    = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;

    float depth = ndc.z - max(0.0014 * (1.0 - ndotl), 0.0005);
    float texel = g_screen_params.z;
    float sum   = 0.0;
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
    float2 in_page = clamp(frac(vp_f), 0.5 / 128.0, 127.5 / 128.0);
    float2 auv     = (float2(pt) + in_page) / float(pside);
    return g_shadow_map.SampleCmpLevelZero(g_shadow_cmp, auv, depth);
}

float sample_shadow_vsm(float3 pos_rel, float3 N, float3 L) {
    float  ndotl = saturate(dot(N, L));
    float4 lp    = mul(float4(pos_rel + N * (0.12 * (1.0 - ndotl) + 0.03), 1.0), g_light_vp);
    float3 ndc   = lp.xyz / lp.w;
    float2 uv    = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (uv.x < 0.0 || uv.x >= 1.0 || uv.y < 0.0 || uv.y >= 1.0 || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;

    uint  vpages = (uint)(g_params.w + 0.5);
    uint  pside  = 32u;
    float vtexel = 1.0 / (float(vpages) * 128.0);
    float depth  = ndc.z - max(0.0007 * (1.0 - ndotl), 0.00025);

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

float3 hypsometric_ramp(float t) {
    t = saturate(t);
    float3 c0 = float3(0.05, 0.08, 0.24);
    float3 c1 = float3(0.08, 0.24, 0.38);
    float3 c2 = float3(0.24, 0.36, 0.22);
    float3 c3 = float3(0.54, 0.38, 0.18);
    float3 c4 = float3(0.56, 0.22, 0.12);
    float3 c5 = float3(0.76, 0.64, 0.54);
    if (t < 0.20) return lerp(c0, c1, t / 0.20);
    if (t < 0.40) return lerp(c1, c2, (t - 0.20) / 0.20);
    if (t < 0.60) return lerp(c2, c3, (t - 0.40) / 0.20);
    if (t < 0.80) return lerp(c3, c4, (t - 0.60) / 0.20);
    return lerp(c4, c5, (t - 0.80) / 0.20);
}

float3 eval_clay_pbr(float3 N, float3 V, float3 L, float3 albedo, float rough) {
    float NdotL = saturate(dot(N, L));
    if (NdotL <= 0.0) return float3(0.0, 0.0, 0.0);

    float3 H     = normalize(V + L);
    float  NdotV = max(dot(N, V), 1e-4);
    float  NdotH = saturate(dot(N, H));
    float  HdotV = saturate(dot(H, V));

    float  a  = rough * rough;
    float  a2 = a * a;
    float  d  = NdotH * NdotH * (a2 - 1.0) + 1.0;
    float  D  = a2 / max(PI * d * d, 1e-6);
    float  k  = (rough + 1.0);
    k = (k * k) * 0.125;
    float  G  = (NdotV / max(NdotV * (1.0 - k) + k, 1e-6)) * (NdotL / max(NdotL * (1.0 - k) + k, 1e-6));
    float3 F  = float3(0.04, 0.04, 0.04) + float3(0.96, 0.96, 0.96) * pow(saturate(1.0 - HdotV), 5.0);
    float3 sp = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-4);

    return ((1.0 - F) * albedo / PI + sp) * NdotL;
}

float4 PSMain(in PSInput pin) : SV_Target0 {
    float  hC     = 0.0;
    float3 N      = sample_normal(pin.map_uv, hC);
    float3 V      = normalize(-pin.rel_pos);
    float3 L      = normalize(g_light_dir.xyz);
    float3 L_fill = normalize(float3(-L.x, 0.45, -L.z));
    float  hemi   = N.y * 0.5 + 0.5;

    int smode = (int)(g_params.y + 0.5);
    float shadow = 1.0;
    if (smode == 1)      shadow = sample_shadow_classic(pin.rel_pos, N, L);
    else if (smode == 2) shadow = sample_shadow_vsm(pin.rel_pos, N, L);
    if (g_light_dir.w > 0.5) shadow *= sample_shadow_volumetric(pin.rel_pos);

    float ao = (g_params.z > 0.5)
        ? g_ssao_map.SampleLevel(g_linear_clamp, pin.sv_pos.xy * g_screen_params.xy, 0.0)
        : 1.0;

    int mode = (int)(g_params.x + 0.5);
    float3 color;

    if (mode == 1) {
        float3 ramp = hypsometric_ramp(hC);
        float  ndotl = saturate(dot(N, L));
        float  fill  = saturate(dot(N, L_fill));
        color = ramp * ((0.18 + 1.45 * ndotl * shadow + 0.08 * fill) * ao);
    } else {
        float3 clay = lerp(float3(0.18, 0.17, 0.16), float3(0.44, 0.41, 0.38), hC);
        float3 key  = eval_clay_pbr(N, V, L, clay, 0.88) * float3(3.6, 3.4, 3.1) * shadow;
        float3 fill = eval_clay_pbr(N, V, L_fill, clay, 0.88) * float3(0.42, 0.52, 0.68) * ao;
        float3 amb  = lerp(float3(0.035, 0.038, 0.048), float3(0.10, 0.115, 0.14), hemi) * clay * ao;
        color = key + fill + amb;
    }

    return float4(color, 1.0);
}
