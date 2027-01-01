cbuffer TerrainCB {
    row_major float4x4 g_view_proj;
    row_major float4x4 g_light_vp;
    float4             g_light_dir;     // xyz = sun dir, w = vol_shadow_on
    float4             g_height_rel;    // x = h_min - cam_y, y = h_max - h_min, z = world_width_m, w = world_depth_m
    float4             g_map_res;       // x = tex_w, y = tex_h, z = cell_x_m, w = cell_z_m
    float4             g_params;        // x = shade_mode (0=clay_pbr, 1=heightmap), y = shadow_mode (0..2), z = ssao_on, w = vsm_virtual_pages
    float4             g_screen_params; // x = 1/fb_w, y = 1/fb_h, z = shadow_texel, w = inset_count
    float4             g_bc4_params;    // x = grid_x, y = grid_z, z = tile_size, w = gutter
    float4             g_bc4_info;      // x = enabled (0/1), y = eff_cell_m, z = max_mip, w = pom_enabled (0/1)
    float4             g_fbm_phase[24];    // xy = frac(rot(cam)/L), zw = floor(rot(cam)/L) mod 4096
    float4             g_fbm_basis[24];    // xy = (cos, sin), z = L_m, w = 1/L_m
    float4             g_crater_phase[7];  // xy = frac(rot(cam)/L), zw = floor(rot(cam)/L) mod 4096
    float4             g_crater_basis[7];  // xy = (cos, sin), z = L_m, w = 1/L_m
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

uint hash_cell_u32(int2 cell, uint seed) {
    uint x = uint(cell.x & 4095);
    uint y = uint(cell.y & 4095);
    uint h = x * 374761393u + y * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

float4 hash_cell_f4(int2 cell, uint seed) {
    uint h0 = hash_cell_u32(cell, seed);
    uint h1 = hash_cell_u32(cell, seed + 1013u);
    return float4(
        float(h0 & 65535u) * (1.0 / 65536.0),
        float(h0 >> 16u)   * (1.0 / 65536.0),
        float(h1 & 65535u) * (1.0 / 65536.0),
        float(h1 >> 16u)   * (1.0 / 65536.0)
    );
}

static const float2 kGrad16[16] = {
    float2( 1.000000,  0.000000), float2( 0.923880,  0.382683),
    float2( 0.707107,  0.707107), float2( 0.382683,  0.923880),
    float2( 0.000000,  1.000000), float2(-0.382683,  0.923880),
    float2(-0.707107,  0.707107), float2(-0.923880,  0.382683),
    float2(-1.000000,  0.000000), float2(-0.923880, -0.382683),
    float2(-0.707107, -0.707107), float2(-0.382683, -0.923880),
    float2( 0.000000, -1.000000), float2( 0.382683, -0.923880),
    float2( 0.707107, -0.707107), float2( 0.923880, -0.382683),
};

float2 hash_grad2(int2 cell, uint seed) {
    return kGrad16[hash_cell_u32(cell, seed) & 15u];
}

// Analytical C2 Perlin gradient noise: returns (value, dval/du, dval/dv)
float3 grad_noise_2d(int2 cell, float2 f, uint seed) {
    float2 g00 = hash_grad2(cell + int2(0, 0), seed);
    float2 g10 = hash_grad2(cell + int2(1, 0), seed);
    float2 g01 = hash_grad2(cell + int2(0, 1), seed);
    float2 g11 = hash_grad2(cell + int2(1, 1), seed);

    float v00 = dot(g00, f - float2(0.0, 0.0));
    float v10 = dot(g10, f - float2(1.0, 0.0));
    float v01 = dot(g01, f - float2(0.0, 1.0));
    float v11 = dot(g11, f - float2(1.0, 1.0));

    float2 u  = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);

    float  k0  = v10 - v00;
    float  k1  = v01 - v00;
    float  k2  = v00 - v10 - v01 + v11;
    float  val = v00 + k0 * u.x + k1 * u.y + k2 * u.x * u.y;

    float2 g_lerp = g00 + (g10 - g00) * u.x + (g01 - g00) * u.y + (g00 - g10 - g01 + g11) * (u.x * u.y);
    float2 dval   = g_lerp + du * float2(k0 + k2 * u.y, k1 + k2 * u.x);
    return float3(val, dval.x, dval.y);
}

// 24-octave multi-scale FBM (~4.1 km down to ~0.9 mm) with Nyquist band-limiting and slope-aware rock shaping
void eval_fbm24_detail(
    float2 rel_xz, float foot_m, float base_slope,
    out float2 out_grad, out float out_val)
{
    float2 grad_sum  = float2(0.0, 0.0);
    float  val_sum   = 0.0;
    float  rock_mask = smoothstep(0.14, 0.58, base_slope);

    for (int k = 0; k < 24; ++k) {
        float4 basis = g_fbm_basis[k];
        float  L     = basis.z;
        // Band-limit both fine Nyquist cutoff and redundant macro octaves (>128 px wavelength) smoothly
        if (L <= foot_m * 2.0) break;
        if (L >= foot_m * 128.0) continue;
        float nyq   = smoothstep(0.0, 1.0, log2(L / (foot_m * 2.0)) * 0.50);
        float macro = 1.0 - smoothstep(0.0, 1.0, log2(L / (foot_m * 48.0)) * 0.707);
        nyq *= macro;

        float2 cs      = basis.xy;
        float2 rot_rel = float2(rel_xz.x * cs.x - rel_xz.y * cs.y,
                                rel_xz.x * cs.y + rel_xz.y * cs.x);
        float2 p       = rot_rel * basis.w + g_fbm_phase[k].xy;
        float2 pi      = floor(p);
        float2 f       = p - pi;
        int2   cell    = (int2(pi) + int2(g_fbm_phase[k].zw)) & 4095;

        float3 nd = grad_noise_2d(cell, f, uint(k * 73 + 17));
        float  n  = nd.x;
        float2 dg = nd.yz;

        // Zero-mean ridged rock fracture blend on steeper slopes so octave drop-out never shifts brightness
        float  r_val  = 1.0 - sqrt(n * n + 0.03);
        float2 r_grad = -(n / sqrt(n * n + 0.03)) * dg;
        float  r_mix  = rock_mask * 0.42;
        float  s_val  = lerp(n, (r_val - 0.69) * 1.4, r_mix);
        float2 s_grad = lerp(dg, r_grad, r_mix);

        // Restrain macro octaves so real heightmap topography stays dominant; ramp micro-relief into meso/mm scales
        float fine_t    = saturate(float(k) / 14.0);
        float slope_amp = lerp(0.032, 0.135, fine_t) * lerp(0.85, 1.35, rock_mask);

        // Multifractal damping: calm dusty hollows, crisp rocky ridges
        float erode = 1.0 / (1.0 + 0.55 * dot(grad_sum, grad_sum));
        float w     = nyq * slope_amp * erode;

        float2 wgrad = float2(s_grad.x * cs.x + s_grad.y * cs.y,
                             -s_grad.x * cs.y + s_grad.y * cs.x);
        grad_sum += wgrad * w;

        // Fixed per-octave tonal weight (no /wsum renormalization) prevents screen-space brightness bands
        val_sum  += s_val * nyq * lerp(0.10, 0.16, fine_t);
    }

    out_grad = grad_sum;
    out_val  = clamp(val_sum, -1.0, 1.0);
}

// Small/micro analytic impact craters (~14 m cells down to ~8 cm cells) with bowl cavity + raised rim derivatives
void eval_analytic_craters(
    float2 rel_xz, float foot_m, float base_slope,
    out float2 out_grad, out float out_tone)
{
    float2 grad_sum  = float2(0.0, 0.0);
    float  tone_sum  = 0.0;
    // Craters slump away on steep cliffs, staying crisp on plains and gentle slopes
    float  flat_mask = 1.0 / (1.0 + 1.8 * base_slope * base_slope);

    for (int s = 0; s < 7; ++s) {
        float4 basis = g_crater_basis[s];
        float  L     = basis.z;
        if (L <= foot_m * 4.0) break;

        float nyq = smoothstep(0.0, 1.0, log2(L / (foot_m * 4.0)) * 0.55);

        float2 cs      = basis.xy;
        float2 rot_rel = float2(rel_xz.x * cs.x - rel_xz.y * cs.y,
                                rel_xz.x * cs.y + rel_xz.y * cs.x);
        float2 p       = rot_rel * basis.w + g_crater_phase[s].xy;
        float2 pi      = floor(p);
        float2 f       = p - pi;
        int2   bcell   = int2(pi) + int2(g_crater_phase[s].zw);

        float scale_amp = lerp(0.55, 0.90, saturate(float(s) / 5.0)) * nyq * flat_mask;

        float2 s_grad = float2(0.0, 0.0);
        float  s_tone = 0.0;

        // Since jitter is in [0.16, 0.84] and max_r <= 0.62 < 0.66, only the 2x2 nearest cells can overlap f
        int ox0 = (f.x < 0.5) ? -1 : 0;
        int oz0 = (f.y < 0.5) ? -1 : 0;

        for (int dz = 0; dz <= 1; ++dz) {
            int oz = oz0 + dz;
            for (int dx = 0; dx <= 1; ++dx) {
                int    ox = ox0 + dx;
                int2   c  = bcell + int2(ox, oz);
                float4 r0 = hash_cell_f4(c, uint(s * 131 + 31));
                if (r0.z > 0.46) continue; // ~46% cell occupancy for irregular scatter

                float2 center = float2(float(ox), float(oz)) + float2(0.16, 0.16) + r0.xy * 0.68;
                float  rad    = lerp(0.16, 0.42, r0.w);
                float2 d      = f - center;
                float  r2     = dot(d, d);
                float  max_r  = rad * 1.48;
                if (r2 >= max_r * max_r) continue;

                float  fresh  = 0.45 + 0.55 * float(hash_cell_u32(c, uint(s * 131 + 97)) & 65535u) * (1.0 / 65536.0);
                float  r      = sqrt(max(r2, 1e-8));
                float  u      = r / rad;

                float h_bowl  = 0.24 * rad * fresh;
                float h_rim   = 0.075 * rad * fresh;
                float w_rim   = 0.20;

                float dh_du = 0.0;
                if (u < 1.0) {
                    float om = 1.0 - u * u;
                    dh_du += 4.0 * h_bowl * u * om;
                }

                float tr   = (u - 1.0) / w_rim;
                float rim  = h_rim * exp(-tr * tr);
                float drim = (-2.0 * tr / w_rim) * rim;

                float env  = 1.0 - smoothstep(1.16, 1.48, u);
                float denv = (u > 1.16 && u < 1.48)
                    ? (-6.0 * ((u - 1.16) / 0.32) * (1.0 - (u - 1.16) / 0.32) / 0.32)
                    : 0.0;
                dh_du += drim * env + rim * denv;

                float2 dg = (dh_du / rad) * (d / r);
                s_grad += dg;

                float bowl_dark = (u < 0.92) ? (-0.10 * fresh * (1.0 - u * u)) : 0.0;
                float rim_light = 0.14 * fresh * exp(-tr * tr) * env;
                s_tone += (bowl_dark + rim_light) * nyq * flat_mask;
            }
        }

        float2 wgrad = float2(s_grad.x * cs.x + s_grad.y * cs.y,
                             -s_grad.x * cs.y + s_grad.y * cs.x);
        grad_sum += wgrad * scale_amp;
        tone_sum += s_tone;
    }

    out_grad = grad_sum;
    out_tone = clamp(tone_sum, -0.18, 0.18);
}

// Lightweight scalar crater heightfield in meters (2x2 exact window, top 3 visible scales) for fast POM & self-shadowing
float eval_pom_crater_height_m(float2 rel_xz, float foot_m, float flat_mask) {
    float h = 0.0;
    int   active = 0;

    for (int s = 0; s < 6; ++s) {
        float4 basis = g_crater_basis[s];
        float  L     = basis.z;
        if (L < foot_m * 5.0) break;
        if (active >= 3) break;
        ++active;

        float  nyq   = smoothstep(foot_m * 5.0, foot_m * 11.0, L);
        float2 cs    = basis.xy;
        float2 rr    = float2(rel_xz.x * cs.x - rel_xz.y * cs.y, rel_xz.x * cs.y + rel_xz.y * cs.x);
        float2 p     = rr * basis.w + g_crater_phase[s].xy;
        float2 pi    = floor(p);
        float2 f     = p - pi;
        int2   bcell = int2(pi) + int2(g_crater_phase[s].zw);

        int ox0 = (f.x < 0.5) ? -1 : 0;
        int oz0 = (f.y < 0.5) ? -1 : 0;
        for (int dz = 0; dz <= 1; ++dz) {
            int oz = oz0 + dz;
            for (int dx = 0; dx <= 1; ++dx) {
                int    ox = ox0 + dx;
                int2   c  = bcell + int2(ox, oz);
                float4 r0 = hash_cell_f4(c, uint(s * 131 + 31));
                if (r0.z > 0.46) continue;

                float2 center = float2(float(ox), float(oz)) + float2(0.16, 0.16) + r0.xy * 0.68;
                float  rad    = lerp(0.16, 0.42, r0.w);
                float2 d      = f - center;
                float  r2     = dot(d, d);
                float  max_r  = rad * 1.48;
                if (r2 >= max_r * max_r) continue;

                float fresh = 0.45 + 0.55 * float(hash_cell_u32(c, uint(s * 131 + 97)) & 65535u) * (1.0 / 65536.0);
                float u     = sqrt(max(r2, 1e-8)) / rad;
                float sc_m  = min(rad * L, 0.75) * fresh * nyq * flat_mask;

                float bowl  = (u < 1.0) ? (-0.24 * (1.0 - u * u) * (1.0 - u * u)) : 0.0;
                float tr    = (u - 1.0) / 0.20;
                float env   = 1.0 - smoothstep(1.16, 1.48, u);
                float rim   = 0.075 * exp(-tr * tr) * env;
                h += (bowl + rim) * sc_m;
            }
        }
    }

    return clamp(h, -0.22, 0.10);
}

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
    float  dist_m   = length(pin.rel_pos);
    float2 ddx_xz   = ddx(pin.rel_pos.xz);
    float2 ddy_xz   = ddy(pin.rel_pos.xz);
    float  foot_ddx = max(length(ddx_xz), length(ddy_xz)) * 0.85;
    // Analytic pixel footprint avoids 2x2 quad stepping and triangle-edge jumps in procedural band-limiting
    float  foot_iso = max(dist_m * g_screen_params.y * 0.9326, 1e-4);
    float  foot_m   = lerp(foot_iso, clamp(foot_ddx, foot_iso, foot_iso * 2.5), 0.35);

    float2 grad;
    float  ry = eval_base_ry(pin.map_uv, foot_m, true, grad);
    if (g_screen_params.w > 0.5) {
        eval_inset_regions(pin.rel_pos.xz, ry, grad, foot_m, true, ry, grad);
    }

    float  hC     = saturate((ry - g_height_rel.x) / max(g_height_rel.y, 1.0));
    int    mode   = (int)(g_params.x + 0.5);

    float3 N_geo  = normalize(float3(-grad.x, 1.0, -grad.y));
    float3 V      = normalize(-pin.rel_pos);
    float3 L      = normalize(g_light_dir.xyz);
    float3 L_fill = normalize(float3(-L.x, 0.45, -L.z));

    float2 det_grad     = float2(0.0, 0.0);
    float  det_val      = 0.0;
    float  cr_tone      = 0.0;
    float  micro_shadow = 1.0;
    float  micro_ao     = 1.0;

    if (mode == 0) {
        float  foot_safe  = max(foot_iso, 1e-4);
        float  base_slope = length(grad);
        float  flat_mask  = 1.0 / (1.0 + 1.8 * base_slope * base_slope);
        float2 sample_xz  = pin.rel_pos.xz;

        // Close-range world-space crater POM + rim self-shadowing (zero cost when disabled or beyond 52 m)
        if (g_bc4_info.w > 0.5) {
            float pom_w = (1.0 - smoothstep(16.0, 52.0, dist_m)) * smoothstep(0.14, 0.40, saturate(dot(N_geo, V))) * flat_mask;
            if (pom_w > 0.02) {
                float  h_top =  0.10 * pom_w;
                float  h_bot = -0.22 * pom_w;
                float3 D     = -V;
                float  denom = max(dot(grad, D.xz) - D.y, 0.28);
                float2 step_xz_per_m = D.xz / denom;

                int    n_steps  = clamp((int)lerp(4.0, 8.0, pom_w), 4, 8);
                float  dh       = (h_top - h_bot) / float(n_steps);
                float  h_cur    = h_top;
                float2 xz_cur   = pin.rel_pos.xz - step_xz_per_m * h_top;
                float  h_prev   = h_cur;
                float2 xz_prev  = xz_cur;
                float  hit_h    = 0.0;
                bool   hit      = false;

                for (int i = 0; i <= n_steps; ++i) {
                    float hm = eval_pom_crater_height_m(xz_cur, foot_safe, flat_mask) * pom_w;
                    if (hm >= h_cur) {
                        hit   = true;
                        hit_h = hm;
                        break;
                    }
                    h_prev  = h_cur;
                    xz_prev = xz_cur;
                    h_cur  -= dh;
                    xz_cur += step_xz_per_m * dh;
                }

                if (hit) {
                    float2 lo_xz = xz_prev, hi_xz = xz_cur;
                    float  lo_h  = h_prev,  hi_h  = h_cur;
                    [unroll]
                    for (int b = 0; b < 3; ++b) {
                        float2 mid_xz = 0.5 * (lo_xz + hi_xz);
                        float  mid_h  = 0.5 * (lo_h + hi_h);
                        float  hm     = eval_pom_crater_height_m(mid_xz, foot_safe, flat_mask) * pom_w;
                        if (hm >= mid_h) { hi_xz = mid_xz; hi_h = mid_h; hit_h = hm; }
                        else             { lo_xz = mid_xz; lo_h = mid_h; }
                    }
                    sample_xz = 0.5 * (lo_xz + hi_xz);
                } else {
                    hit_h = eval_pom_crater_height_m(sample_xz, foot_safe, flat_mask) * pom_w;
                }

                micro_ao = lerp(1.0, clamp(1.0 + hit_h * 1.6, 0.72, 1.06), pom_w);

                // Fast 3-step self-shadow march toward the sun so crater rims cast crisp bowl shadows
                float sun_rise = L.y - dot(grad, L.xz);
                if (sun_rise > 0.04) {
                    float2 sun_xz_per_m = L.xz / max(sun_rise, 0.18);
                    static const float kShDh[3] = { 0.035, 0.10, 0.21 };
                    float sh = 1.0;
                    [unroll]
                    for (int si = 0; si < 3; ++si) {
                        float sdh = kShDh[si] * pom_w;
                        float hm  = eval_pom_crater_height_m(sample_xz + sun_xz_per_m * sdh, foot_safe, flat_mask) * pom_w;
                        float occ = hm - (hit_h + sdh);
                        sh = min(sh, 1.0 - saturate(occ * 16.0));
                    }
                    micro_shadow = lerp(1.0, lerp(0.24, 1.0, sh), pom_w);
                }
            }
        }

        float2 fbm_grad, cr_grad;
        eval_fbm24_detail(sample_xz, foot_safe, base_slope, fbm_grad, det_val);
        eval_analytic_craters(sample_xz, foot_safe, base_slope, cr_grad, cr_tone);
        det_grad = fbm_grad + cr_grad;
    }

    float3 N    = normalize(float3(-(grad.x + det_grad.x), 1.0, -(grad.y + det_grad.y)));
    float  hemi = N.y * 0.5 + 0.5;

    int smode = (int)(g_params.y + 0.5);
    float shadow = 1.0;
    if (smode == 1)      shadow = sample_shadow_classic(pin.rel_pos, N_geo, L);
    else if (smode == 2) shadow = sample_shadow_vsm(pin.rel_pos, N_geo, L);
    if (g_light_dir.w > 0.5) shadow *= sample_shadow_volumetric(pin.rel_pos);
    shadow *= micro_shadow;

    float ao = (g_params.z > 0.5)
        ? g_ssao_map.SampleLevel(g_linear_clamp, pin.sv_pos.xy * g_screen_params.xy, 0.0)
        : 1.0;
    ao *= micro_ao;

    float3 color;

    if (mode == 1) {
        float3 ramp  = hypsometric_ramp(hC);
        float  ndotl = saturate(dot(N_geo, L));
        float  fill  = saturate(dot(N_geo, L_fill));
        color = ramp * ((0.18 + 1.45 * ndotl * shadow + 0.08 * fill) * ao);
    } else {
        float  tone  = (mode == 0) ? clamp(1.0 + det_val * 0.20 + cr_tone, 0.74, 1.26) : 1.0;
        float  rough = (mode == 0) ? clamp(0.89 - det_val * 0.08, 0.78, 0.96) : 0.88;
        float3 clay  = lerp(float3(0.18, 0.17, 0.16), float3(0.44, 0.41, 0.38), hC) * tone;
        float3 key   = eval_clay_pbr(N, V, L, clay, rough) * float3(3.6, 3.4, 3.1) * shadow;
        float3 fill  = eval_clay_pbr(N, V, L_fill, clay, rough) * float3(0.42, 0.52, 0.68) * ao;
        float3 amb   = lerp(float3(0.035, 0.038, 0.048), float3(0.10, 0.115, 0.14), hemi) * clay * ao;
        color = key + fill + amb;
    }

    return float4(color, 1.0);
}
