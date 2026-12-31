cbuffer TerrainCB {
    row_major float4x4 g_view_proj;
    row_major float4x4 g_light_vp;
    float4             g_light_dir;     // xyz = sun dir, w = vol_shadow_on
    float4             g_height_rel;    // x = h_min - cam_y, y = h_max - h_min, z = world_width_m, w = world_depth_m
    float4             g_map_res;       // x = tex_w, y = tex_h, z = cell_x_m, w = cell_z_m
    float4             g_params;        // x = shade_mode (0=clay_pbr, 1=heightmap), y = shadow_mode (0..2), z = ssao_on, w = vsm_virtual_pages
    float4             g_screen_params; // x = 1/fb_w, y = 1/fb_h, z = shadow_texel, w = inset_count
    float4             g_bc4_params;    // x = grid_x, y = grid_z, z = tile_size, w = gutter
    float4             g_bc4_info;      // x = enabled (0/1), y = eff_cell_m, z = max_mip, w = 0
};

struct HeightPatch {
    float4 rel_origin_size; // xy = patch min XZ relative to camera (m), zw = patch size XZ (m)
    float4 uv_origin_size;  // xy = patch min UV [0..1], zw = patch span UV
    float4 morph_lod;       // x = morph_start, y = morph_end, z = lod_level, w = grid_dim
};

struct Bc4TileMeta {
    float4 v; // x = res_min_m, y = res_scale_m, z = slice_idx (<0 = unmapped), w = flags
};

struct InsetRegionGPU {
    float4 rel_min_size; // xy = (world_min_xz - cam_eye_xz), zw = (world_width_m, world_depth_m)
    float4 elev_params;  // x = (h_min - cam_eye_y), y = (h_max - h_min), z = skirt_m, w = page_cell_m
    float4 page_info;    // x = base_slice, y = cols, z = rows, w = usable_px
    float4 extra_info;   // x = native_res_m, y = gutter_px, z = page_size_px, w = max_mip
};

StructuredBuffer<HeightPatch>    g_patches;
Texture2D<float>                 g_heightmap;
Texture2DArray<float>            g_bc4_tiles;
StructuredBuffer<Bc4TileMeta>    g_bc4_meta;
Texture2DArray<float>            g_inset_pages;
Texture2DArray<float>            g_inset_lowpass;
StructuredBuffer<InsetRegionGPU> g_inset_regions;
Texture2D                        g_shadow_map;
Texture2D                        g_vol_shadow_map;
Texture2D<float>                 g_ssao_map;
StructuredBuffer<uint>           g_vsm_page_table;
SamplerState                     g_linear_clamp;
SamplerComparisonState           g_shadow_cmp;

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

float sample_base_h01(float2 uv) {
    float2 dim = g_map_res.xy;
    float2 suv = (saturate(uv) * (dim - 1.0) + 0.5) / dim;
    return g_heightmap.SampleLevel(g_linear_clamp, suv, 0.0);
}

float sample_bc4_residual_m(float2 map_uv, float mip_lod) {
    float2 grid   = g_bc4_params.xy;
    float  tsize  = g_bc4_params.z;
    float  gutter = g_bc4_params.w;
    float  usable = max(tsize - 2.0 * gutter, 1.0);

    float2 tc  = saturate(map_uv) * grid;
    int2   ti  = clamp(int2(floor(tc)), int2(0, 0), int2(grid) - int2(1, 1));
    float2 fuv = tc - float2(ti);

    uint   idx  = uint(ti.y) * uint(grid.x) + uint(ti.x);
    float4 meta = g_bc4_meta[idx].v;
    if (meta.z < -0.5) return 0.0;

    float2 puv = (gutter + fuv * usable) / tsize;
    float  r01 = g_bc4_tiles.SampleLevel(g_linear_clamp, float3(puv, meta.z), mip_lod);
    return meta.x + r01 * meta.y;
}

float eval_base_ry(float2 uv, float foot_m, bool need_grad, out float2 out_grad) {
    out_grad = float2(0.0, 0.0);

    if (g_bc4_info.x > 0.5) {
        float eff_cell = max(g_bc4_info.y, 1.0);
        float mip_lod  = clamp(log2(max(foot_m / eff_cell, 1.0)), 0.0, max(g_bc4_info.z, 0.0));
        float ry_c     = g_height_rel.x + sample_base_h01(uv) * g_height_rel.y + sample_bc4_residual_m(uv, mip_lod);

        if (need_grad) {
            float step_m = max(eff_cell * exp2(mip_lod) * 0.65, eff_cell * 0.5);
            float du     = step_m / max(g_height_rel.z, 1.0);
            float dv     = step_m / max(g_height_rel.w, 1.0);
            float hL     = sample_base_h01(uv + float2(-du, 0.0)) * g_height_rel.y + sample_bc4_residual_m(uv + float2(-du, 0.0), mip_lod);
            float hR     = sample_base_h01(uv + float2( du, 0.0)) * g_height_rel.y + sample_bc4_residual_m(uv + float2( du, 0.0), mip_lod);
            float hD     = sample_base_h01(uv + float2(0.0, -dv)) * g_height_rel.y + sample_bc4_residual_m(uv + float2(0.0, -dv), mip_lod);
            float hU     = sample_base_h01(uv + float2(0.0,  dv)) * g_height_rel.y + sample_bc4_residual_m(uv + float2(0.0,  dv), mip_lod);
            out_grad     = float2((hR - hL) / (2.0 * step_m), (hU - hD) / (2.0 * step_m));
        }
        return ry_c;
    }

    float hC = sample_base_h01(uv);
    if (need_grad) {
        float2 step_uv = 1.0 / max(g_map_res.xy - 1.0, float2(1.0, 1.0));
        float  hL = sample_base_h01(uv + float2(-step_uv.x, 0.0));
        float  hR = sample_base_h01(uv + float2( step_uv.x, 0.0));
        float  hD = sample_base_h01(uv + float2(0.0, -step_uv.y));
        float  hU = sample_base_h01(uv + float2(0.0,  step_uv.y));
        out_grad = float2(
            (hR - hL) * g_height_rel.y / max(2.0 * g_map_res.z, 1e-4),
            (hU - hD) * g_height_rel.y / max(2.0 * g_map_res.w, 1e-4)
        );
    }
    return g_height_rel.x + hC * g_height_rel.y;
}

float inset_sample_page_h01(InsetRegionGPU reg, float2 local_m, float mip_lod) {
    float2 size_m = max(reg.rel_min_size.zw, float2(1.0, 1.0));
    float2 uv     = saturate(local_m / size_m);
    float2 pgrid  = reg.page_info.yz;
    float  usable = reg.page_info.w;
    float  gutter = reg.extra_info.y;
    float  psize  = max(reg.extra_info.z, 1.0);

    float2 tot = uv * pgrid * usable;
    int2   pg  = clamp(int2(floor(tot / usable)), int2(0, 0), int2(pgrid) - int2(1, 1));
    float2 loc = tot - float2(pg) * usable;
    float2 puv = (gutter + loc + 0.5) / psize;
    float  sl  = reg.page_info.x + float(pg.y * int(pgrid.x) + pg.x);
    return g_inset_pages.SampleLevel(g_linear_clamp, float3(puv, sl), mip_lod);
}

float inset_sample_detail_ry(InsetRegionGPU reg, float2 local_m, float mip_lod, bool need_grad, out float2 out_g) {
    float hC = inset_sample_page_h01(reg, local_m, mip_lod);
    out_g = float2(0.0, 0.0);
    if (need_grad) {
        float step_m = max(reg.elev_params.w * exp2(mip_lod) * 0.65, reg.elev_params.w * 0.5);
        float hL = inset_sample_page_h01(reg, local_m + float2(-step_m, 0.0), mip_lod);
        float hR = inset_sample_page_h01(reg, local_m + float2( step_m, 0.0), mip_lod);
        float hD = inset_sample_page_h01(reg, local_m + float2(0.0, -step_m), mip_lod);
        float hU = inset_sample_page_h01(reg, local_m + float2(0.0,  step_m), mip_lod);
        out_g = float2(hR - hL, hU - hD) * (reg.elev_params.y / (2.0 * step_m));
    }
    return reg.elev_params.x + hC * reg.elev_params.y;
}

float inset_sample_lowpass_ry(InsetRegionGPU reg, uint reg_idx, float2 local_m, bool need_grad, out float2 out_g) {
    float2 size_m = max(reg.rel_min_size.zw, float2(1.0, 1.0));
    float2 uv     = saturate(local_m / size_m);
    float  hC     = g_inset_lowpass.SampleLevel(g_linear_clamp, float3(uv, float(reg_idx)), 0.0);
    out_g = float2(0.0, 0.0);
    if (need_grad) {
        float2 d_uv = float2(1.0 / 64.0, 1.0 / 64.0);
        float  hL   = g_inset_lowpass.SampleLevel(g_linear_clamp, float3(saturate(uv + float2(-d_uv.x, 0.0)), float(reg_idx)), 0.0);
        float  hR   = g_inset_lowpass.SampleLevel(g_linear_clamp, float3(saturate(uv + float2( d_uv.x, 0.0)), float(reg_idx)), 0.0);
        float  hD   = g_inset_lowpass.SampleLevel(g_linear_clamp, float3(saturate(uv + float2(0.0, -d_uv.y)), float(reg_idx)), 0.0);
        float  hU   = g_inset_lowpass.SampleLevel(g_linear_clamp, float3(saturate(uv + float2(0.0,  d_uv.y)), float(reg_idx)), 0.0);
        out_g = float2((hR - hL) * reg.elev_params.y / (2.0 * d_uv.x * size_m.x),
                       (hU - hD) * reg.elev_params.y / (2.0 * d_uv.y * size_m.y));
    }
    return reg.elev_params.x + hC * reg.elev_params.y;
}

void inset_box_weight_grad(float2 local_m, float2 size_m, float margin, float span, out float w, out float2 gw) {
    float inv_s = 1.0 / max(span, 1.0);
    float tx0 = saturate((local_m.x - margin) * inv_s);
    float tx1 = saturate(((size_m.x - local_m.x) - margin) * inv_s);
    float tz0 = saturate((local_m.y - margin) * inv_s);
    float tz1 = saturate(((size_m.y - local_m.y) - margin) * inv_s);

    float sx0 = tx0 * tx0 * (3.0 - 2.0 * tx0);
    float sx1 = tx1 * tx1 * (3.0 - 2.0 * tx1);
    float sz0 = tz0 * tz0 * (3.0 - 2.0 * tz0);
    float sz1 = tz1 * tz1 * (3.0 - 2.0 * tz1);

    float wx = sx0 * sx1;
    float wz = sz0 * sz1;
    w = wx * wz;

    float dsx0 = (tx0 > 0.0 && tx0 < 1.0) ? (6.0 * tx0 * (1.0 - tx0) * inv_s) : 0.0;
    float dsx1 = (tx1 > 0.0 && tx1 < 1.0) ? (-6.0 * tx1 * (1.0 - tx1) * inv_s) : 0.0;
    float dsz0 = (tz0 > 0.0 && tz0 < 1.0) ? (6.0 * tz0 * (1.0 - tz0) * inv_s) : 0.0;
    float dsz1 = (tz1 > 0.0 && tz1 < 1.0) ? (-6.0 * tz1 * (1.0 - tz1) * inv_s) : 0.0;
    gw = float2((dsx0 * sx1 + sx0 * dsx1) * wz, wx * (dsz0 * sz1 + sz0 * dsz1));
}

void eval_inset_regions(
    float2 rel_xz, float base_ry, float2 base_grad, float foot_m, bool need_grad,
    out float out_ry, out float2 out_grad)
{
    float  cur_ry   = base_ry;
    float2 cur_grad = base_grad;
    int    num_reg  = (int)(g_screen_params.w + 0.5);

    for (int i = 0; i < num_reg; ++i) {
        InsetRegionGPU reg = g_inset_regions[i];
        float2 local_m = rel_xz - reg.rel_min_size.xy;
        float2 size_m  = reg.rel_min_size.zw;
        if (local_m.x < 0.0 || local_m.y < 0.0 || local_m.x > size_m.x || local_m.y > size_m.y) {
            continue;
        }

        float skirt     = clamp(reg.elev_params.z, 20.0, min(size_m.x, size_m.y) * 0.48);
        float page_cell = max(reg.elev_params.w, 0.25);
        float max_mip   = max(reg.extra_info.w, 0.0);
        float reg_mip   = clamp(log2(max(foot_m / page_cell, 1.0)), 0.0, max_mip);

        float w_det, w_mac;
        float2 gw_det, gw_mac;
        inset_box_weight_grad(local_m, size_m, 0.0, skirt, w_det, gw_det);
        float mac_off  = skirt * 0.25;
        float mac_span = max(min(skirt * 1.45, min(size_m.x, size_m.y) * 0.48 - mac_off), 20.0);
        inset_box_weight_grad(local_m, size_m, mac_off, mac_span, w_mac, gw_mac);

        float ramp_mips = (i > 0) ? 2.4 : 3.2;
        float prog_mip  = clamp(max(reg_mip, (1.0 - w_det) * ramp_mips), 0.0, max_mip);

        float2 g1, g_lo;
        float h1   = inset_sample_detail_ry(reg, local_m, prog_mip, need_grad, g1);
        float h_lo = inset_sample_lowpass_ry(reg, (uint)i, local_m, need_grad, g_lo);
        float dh   = h1 - h_lo;

        float next_ry = lerp(cur_ry, h_lo, w_mac) + w_det * dh;
        if (need_grad) {
            cur_grad = lerp(cur_grad, g_lo, w_mac) + (h_lo - cur_ry) * gw_mac
                     + w_det * (g1 - g_lo) + dh * gw_det;
        }
        cur_ry = next_ry;
    }

    out_ry   = cur_ry;
    out_grad = cur_grad;
}

void VSMain(in VSInput vin, uint inst_id : SV_InstanceID, out PSInput vout) {
    HeightPatch p = g_patches[inst_id];
    float grid_dim = p.morph_lod.w;

    float2 rxz0 = p.rel_origin_size.xy + vin.grid_uv * p.rel_origin_size.zw;
    float2 uv0  = p.uv_origin_size.xy  + vin.grid_uv * p.uv_origin_size.zw;
    float  ry0  = g_height_rel.x + sample_base_h01(uv0) * g_height_rel.y;

    float dist    = length(float3(rxz0.x, ry0, rxz0.y));
    float morph_k = saturate((dist - p.morph_lod.x) / max(p.morph_lod.y - p.morph_lod.x, 1.0));

    float2 gpos = vin.grid_uv * grid_dim;
    float2 odd  = frac(gpos * 0.5) * 2.0;
    float2 muv  = (gpos - odd * morph_k) / grid_dim;

    float2 rxz     = p.rel_origin_size.xy + muv * p.rel_origin_size.zw;
    float2 uv      = p.uv_origin_size.xy  + muv * p.uv_origin_size.zw;
    float  vs_foot = max(dist * 0.0020, 0.5);

    float2 unused_g;
    float  ry = eval_base_ry(uv, vs_foot, false, unused_g);
    if (g_screen_params.w > 0.5) {
        eval_inset_regions(rxz, ry, float2(0.0, 0.0), vs_foot, false, ry, unused_g);
    }

    float3 rel   = float3(rxz.x, ry, rxz.y);
    vout.sv_pos  = mul(float4(rel, 1.0), g_view_proj);
    vout.rel_pos = rel;
    vout.map_uv  = uv;
    vout.elev_01 = saturate((ry - g_height_rel.x) / max(g_height_rel.y, 1.0));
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
    float2 in_page = clamp(vp_f - float2(vp), 0.5 / 128.0, 127.5 / 128.0);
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
    float2 ddx_xz = ddx(pin.rel_pos.xz);
    float2 ddy_xz = ddy(pin.rel_pos.xz);
    float  foot_m = max(length(ddx_xz), length(ddy_xz)) * 0.85;

    float2 grad;
    float  ry = eval_base_ry(pin.map_uv, foot_m, true, grad);
    if (g_screen_params.w > 0.5) {
        eval_inset_regions(pin.rel_pos.xz, ry, grad, foot_m, true, ry, grad);
    }

    float  hC     = saturate((ry - g_height_rel.x) / max(g_height_rel.y, 1.0));
    float3 N      = normalize(float3(-grad.x, 1.0, -grad.y));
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
        float3 ramp  = hypsometric_ramp(hC);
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
