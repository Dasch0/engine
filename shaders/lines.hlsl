cbuffer ShapesCB {
    row_major float4x4 g_vp;          // unjittered view * proj for 3D world shapes
    float4             g_screen;      // x = fb_w, y = fb_h, z = dpi_scale, w = 1/dpi_scale
    float4             g_atlas;       // x = atlas_w, y = atlas_h, z = px_range, w = 0
    float4             g_depth_scale; // xy = depth_size / fb_size
};

Texture2D<float> g_depth;
Texture2D        g_icon_atlas;
SamplerState     g_icon_sampler;

static const int SHAPE_LINE      = 0;
static const int SHAPE_RING      = 1;
static const int SHAPE_RECT      = 2;
static const int SHAPE_BRACKET   = 3;
static const int SHAPE_POLY      = 4;
static const int SHAPE_MSDF_ICON = 5;

static const uint FLAG_WORLD       = 1u;
static const uint FLAG_ROUND_CAPS  = 2u;
static const uint FLAG_WORLD_THICK = 4u;
static const uint FLAG_DEPTH_TEST  = 8u;
static const uint FLAG_FILLED_BG   = 16u;
static const uint FLAG_PROGRESS    = 32u;

static const float PI  = 3.14159265359;
static const float TAU = 6.28318530718;

static const float2 kQuad[6] = {
    float2(-1.0, -1.0), float2( 1.0, -1.0), float2( 1.0,  1.0),
    float2(-1.0, -1.0), float2( 1.0,  1.0), float2(-1.0,  1.0)
};

struct VSInput {
    uint   vid    : SV_VertexID;
    float4 p0     : ATTRIB0;
    float4 p1     : ATTRIB1;
    float4 p2     : ATTRIB2;
    float4 dash   : ATTRIB3;
    float4 color0 : ATTRIB4;
    float4 color1 : ATTRIB5;
    float4 meta   : ATTRIB6;
};

struct PSInput {
    float4 sv_pos  : SV_POSITION;
    float2 local   : TEXCOORD0;
    float4 params0 : TEXCOORD1; // Line: (seg_len, half_w, t0, t1) | Ring: (radius, half_w, ang_start, ang_span) | Rect/Bracket: (hx, hy, cr, half_w) | Poly: (radius, half_w, sides, rot)
    float4 params1 : TEXCOORD2; // Line/Ring: (dash_period, dash_ratio, dash_phase, alpha_scale) | Rect: (fill_frac, 0, 0, 1) | Bracket: (arm_len, 0, 0, 1) | Poly: (cr, 0, 0, 1)
    float4 color0  : COLOR0;
    float4 color1  : COLOR1;
    nointerpolation float4 meta : TEXCOORD3; // x = kind, y = flags, z = occlude_alpha, w = soft_feather
};

float2 clip_to_px(float4 c, float2 fb) {
    float2 ndc = c.xy / c.w;
    return float2((ndc.x * 0.5 + 0.5) * fb.x, (0.5 - ndc.y * 0.5) * fb.y);
}

float2 px_to_ndc(float2 px, float2 fb) {
    return float2((px.x / fb.x) * 2.0 - 1.0, 1.0 - (px.y / fb.y) * 2.0);
}

void VSMain(in VSInput vin, out PSInput vout) {
    float2 fb    = g_screen.xy;
    float  dpi   = g_screen.z;
    float2 qc    = kQuad[vin.vid];
    int    kind  = (int)(vin.meta.x + 0.5);
    uint   flags = (uint)(vin.meta.y + 0.5);
    bool   is_world = (flags & FLAG_WORLD) != 0u;

    vout.sv_pos  = float4(0.0, 0.0, 2.0, 1.0); // collapsed off-clip if culled
    vout.local   = float2(0.0, 0.0);
    vout.params0 = float4(0.0, 0.0, 0.0, 0.0);
    vout.params1 = float4(0.0, 0.0, 0.0, 1.0);
    vout.color0  = vin.color0;
    vout.color1  = vin.color1;
    vout.meta    = vin.meta;

    if (kind == SHAPE_LINE) {
        float2 s0, s1;
        float  z0 = 0.0, z1 = 0.0;
        float  t0 = 0.0, t1 = 1.0;

        if (is_world) {
            float4 c0 = mul(float4(vin.p0.xyz, 1.0), g_vp);
            float4 c1 = mul(float4(vin.p1.xyz, 1.0), g_vp);
            const float kNearW = 0.05;
            if (c0.w < kNearW && c1.w < kNearW) return;
            if (c0.w < kNearW) {
                float f = (kNearW - c0.w) / (c1.w - c0.w);
                c0 = lerp(c0, c1, f);
                t0 = f;
            } else if (c1.w < kNearW) {
                float f = (kNearW - c1.w) / (c0.w - c1.w);
                c1 = lerp(c1, c0, f);
                t1 = 1.0 - f;
            }
            s0 = clip_to_px(c0, fb);
            s1 = clip_to_px(c1, fb);
            z0 = c0.z / c0.w;
            z1 = c1.z / c1.w;
        } else {
            s0 = vin.p0.xy * dpi;
            s1 = vin.p1.xy * dpi;
        }

        float2 seg     = s1 - s0;
        float  seg_len = length(seg);
        float2 dir     = (seg_len > 1e-4) ? (seg / seg_len) : float2(1.0, 0.0);
        float2 nrm     = float2(-dir.y, dir.x);

        float thick_px    = max(vin.p2.w * dpi, 0.05);
        float alpha_scale = saturate(thick_px); // sub-pixel thin-line AA compensation
        float eff_thick   = max(thick_px, 1.0);
        float half_w      = eff_thick * 0.5;
        float pad         = half_w + 2.0 + vin.meta.w * dpi;

        float along = (qc.x < 0.0) ? -pad : (seg_len + pad);
        float perp  = qc.y * pad;
        float2 px   = s0 + dir * along + nrm * perp;
        float  z    = lerp(z0, z1, saturate(along / max(seg_len, 1e-4)));

        vout.sv_pos  = float4(px_to_ndc(px, fb), z, 1.0);
        vout.local   = float2(along, perp);
        vout.params0 = float4(seg_len, half_w, t0, t1);
        vout.params1 = float4(vin.dash.x * dpi, vin.dash.y, vin.dash.z * dpi, alpha_scale);
        return;
    }

    if (kind == SHAPE_RING) {
        if (is_world) {
            float  radius      = vin.p0.w;
            bool   world_thick = (flags & FLAG_WORLD_THICK) != 0u;
            float  thick_in    = vin.p2.w;
            float  margin      = world_thick ? (thick_in * 0.5 + radius * 0.08 + 0.5) : (radius * 0.14 + 2.5);
            float  bound       = radius + margin;
            float3 wpos        = vin.p0.xyz + (qc.x * vin.p1.xyz + qc.y * vin.p2.xyz) * bound;

            vout.sv_pos  = mul(float4(wpos, 1.0), g_vp);
            vout.local   = qc * bound;
            vout.params0 = float4(radius, world_thick ? (thick_in * 0.5) : (thick_in * dpi * 0.5), vin.p1.w, vin.dash.w);
            vout.params1 = float4(vin.dash.x, vin.dash.y, vin.dash.z, 1.0);
        } else {
            float  radius      = vin.p0.w * dpi;
            float  thick_px    = vin.p2.w * dpi;
            float  alpha_scale = (thick_px > 0.0) ? saturate(thick_px) : 1.0;
            float  half_w      = (thick_px > 0.0) ? (max(thick_px, 1.0) * 0.5) : 0.0;
            float  bound       = radius + half_w + 2.5 + vin.meta.w * dpi;
            float2 px          = vin.p0.xy * dpi + qc * bound;

            vout.sv_pos  = float4(px_to_ndc(px, fb), 0.0, 1.0);
            vout.local   = qc * bound;
            vout.params0 = float4(radius, half_w, vin.p1.x, vin.p1.y);
            vout.params1 = float4(vin.dash.x, vin.dash.y, vin.dash.z, alpha_scale);
        }
        return;
    }

    if (kind == SHAPE_RECT || kind == SHAPE_BRACKET) {
        float2 hs          = float2(vin.p0.w, vin.p1.x) * dpi;
        float  cr          = vin.p1.y * dpi;
        float  thick_px    = vin.p2.w * dpi;
        float  alpha_scale = (thick_px > 0.0) ? saturate(thick_px) : 1.0;
        float  half_w      = (thick_px > 0.0) ? (max(thick_px, 1.0) * 0.5) : 0.0;
        float  pad         = 2.5 + vin.meta.w * dpi;
        float2 bound       = hs + float2(pad, pad);
        float2 px          = vin.p0.xy * dpi + qc * bound;

        vout.sv_pos  = float4(px_to_ndc(px, fb), 0.0, 1.0);
        vout.local   = qc * bound;
        vout.params0 = float4(hs.x, hs.y, cr, half_w);
        vout.params1 = float4((kind == SHAPE_BRACKET) ? (vin.p1.z * dpi) : vin.p1.w, vin.dash.w * dpi, 0.0, alpha_scale);
        return;
    }

    if (kind == SHAPE_POLY) {
        if (is_world) {
            float  radius      = vin.p0.w;
            bool   world_thick = (flags & FLAG_WORLD_THICK) != 0u;
            float  thick_in    = vin.p2.w;
            float  margin      = world_thick ? (thick_in * 0.5 + radius * 0.1 + 0.5) : (radius * 0.18 + 2.0);
            float  bound       = radius + margin;
            float3 wpos        = vin.p0.xyz + (qc.x * vin.p1.xyz + qc.y * vin.p2.xyz) * bound;

            vout.sv_pos  = mul(float4(wpos, 1.0), g_vp);
            vout.local   = qc * bound;
            vout.params0 = float4(radius, world_thick ? (thick_in * 0.5) : (thick_in * dpi * 0.5), vin.dash.w, vin.p1.w);
            vout.params1 = float4(vin.dash.x, 0.0, 0.0, 1.0);
        } else {
            float  radius      = vin.p0.w * dpi;
            float  thick_px    = vin.p2.w * dpi;
            float  alpha_scale = (thick_px > 0.0) ? saturate(thick_px) : 1.0;
            float  half_w      = (thick_px > 0.0) ? (max(thick_px, 1.0) * 0.5) : 0.0;
            float  bound       = radius + half_w + 2.5 + vin.meta.w * dpi;
            float2 px          = vin.p0.xy * dpi + qc * bound;

            vout.sv_pos  = float4(px_to_ndc(px, fb), 0.0, 1.0);
            vout.local   = qc * bound;
            vout.params0 = float4(radius, half_w, vin.p1.w, vin.p1.z);
            vout.params1 = float4(vin.p1.y * dpi, 0.0, 0.0, alpha_scale);
        }
        return;
    }

    if (kind == SHAPE_MSDF_ICON) {
        float2 hs  = float2(vin.p0.w, vin.p1.x) * dpi;
        float  rot = vin.p1.y;
        float  c   = cos(rot), s = sin(rot);
        float2 off = qc * hs;
        float2 ro  = float2(off.x * c - off.y * s, off.x * s + off.y * c);
        float2 px  = vin.p0.xy * dpi + ro;

        vout.sv_pos  = float4(px_to_ndc(px, fb), 0.0, 1.0);
        vout.local   = lerp(vin.p2.xy, vin.p2.zw, qc * 0.5 + 0.5); // atlas UV
        vout.params0 = float4(vin.p1.z * dpi, vin.p1.w * dpi, 0.0, 0.0); // outline_px, glow_px
        return;
    }
}

float median3(float r, float g, float b) {
    return max(min(r, g), min(max(r, g), b));
}

float3 srgb_to_linear(float3 c) {
    return (c <= 0.04045) ? (c / 12.92) : pow((c + 0.055) / 1.055, 2.4);
}

float4 premul_linear(float4 srgb_col, float cov) {
    float a = saturate(srgb_col.a * cov);
    return float4(srgb_to_linear(saturate(srgb_col.rgb)) * a, a);
}

float4 over_premul(float4 fg, float4 bg) {
    return fg + bg * (1.0 - fg.a);
}

float aa_cov(float d, float px_grad) {
    return saturate(0.5 - d / max(px_grad, 1e-5));
}

float sd_round_box(float2 p, float2 hs, float cr) {
    float r = min(cr, min(hs.x, hs.y));
    float2 q = abs(p) - (hs - float2(r, r));
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

float sd_regular_poly(float2 p, float radius, float sides, float rot, float cr) {
    float c = cos(-rot), s = sin(-rot);
    float2 pr = float2(p.x * c - p.y * s, p.x * s + p.y * c);
    float n  = max(sides, 3.0);
    float an = TAU / n;
    float r_eff = max(radius - cr, 0.001);
    float he = r_eff * cos(an * 0.5);
    float hs = r_eff * sin(an * 0.5);
    float a  = atan2(pr.y, pr.x);
    float bn = an * floor((a + an * 0.5) / an);
    float2 cs = float2(cos(bn), sin(bn));
    float2 q  = float2(dot(pr, cs), abs(dot(pr, float2(-cs.y, cs.x))));
    float2 e  = float2(q.x - he, max(q.y - hs, 0.0));
    float  d  = (q.x > he) ? length(e) : (q.x - he);
    return d - cr;
}

float4 PSMain(in PSInput pin) : SV_Target {
    int  kind     = (int)(pin.meta.x + 0.5);
    uint flags    = (uint)(pin.meta.y + 0.5);
    bool is_world = (flags & FLAG_WORLD) != 0u;

    // Optional soft/hard occlusion against scene depth buffer (Homeworld/BAR style)
    float depth_vis = 1.0;
    if ((flags & FLAG_DEPTH_TEST) != 0u) {
        float scene_z = g_depth.Load(int3(int2(pin.sv_pos.xy * g_depth_scale.xy), 0));
        if (pin.sv_pos.z > scene_z + 0.00018) {
            depth_vis = pin.meta.z;
            if (depth_vis <= 0.001) discard;
        }
    }

    float4 out_col = float4(0.0, 0.0, 0.0, 0.0);

    if (kind == SHAPE_LINE) {
        float seg_len    = pin.params0.x;
        float half_w     = pin.params0.y;
        float along      = pin.local.x;
        float perp       = pin.local.y;
        bool  round_caps = (flags & FLAG_ROUND_CAPS) != 0u;

        float d;
        if (round_caps) {
            float2 q = float2(max(0.0, max(-along, along - seg_len)), abs(perp));
            d = length(q) - half_w;
        } else {
            d = max(abs(perp) - half_w, max(-along, along - seg_len));
        }

        float cov = aa_cov(d, 1.0) * pin.params1.w;

        // Analytic anti-aliased dashes
        float period = pin.params1.x;
        if (period > 1e-3) {
            float ratio    = saturate(pin.params1.y);
            float u        = along + pin.params1.z;
            float cell     = u - period * floor(u / period);
            float dash_len = period * ratio;
            float d_dash   = abs(cell - dash_len * 0.5) - dash_len * 0.5;
            cov *= aa_cov(d_dash, 1.0);
        }

        if (cov <= 0.001) discard;
        float t = lerp(pin.params0.z, pin.params0.w, saturate(along / max(seg_len, 1e-4)));
        float4 c = lerp(pin.color0, pin.color1, t);
        out_col = premul_linear(c, cov * depth_vis);
        return out_col;
    }

    if (kind == SHAPE_RING) {
        float radius      = pin.params0.x;
        float half_w_in   = pin.params0.y;
        float ang_start   = pin.params0.z;
        float ang_span    = pin.params0.w;
        bool  round_caps  = (flags & FLAG_ROUND_CAPS) != 0u;
        bool  world_thick = (flags & FLAG_WORLD_THICK) != 0u;
        bool  filled_bg   = (flags & FLAG_FILLED_BG) != 0u;

        float r      = length(pin.local);
        float grad_r = max(fwidth(r), 1e-5);

        float alpha_scale = pin.params1.w;
        float half_w;
        if (half_w_in <= 0.0) {
            half_w = 0.0; // solid disc / pie
        } else if (is_world && !world_thick) {
            // Constant screen-space pixel width even at grazing 3D angles
            float eff_hw = max(half_w_in, 0.5);
            alpha_scale *= saturate(half_w_in * 2.0);
            half_w = eff_hw * grad_r;
        } else {
            half_w = half_w_in;
        }

        float d_rad = (half_w > 0.0) ? (abs(r - radius) - half_w) : (r - radius);

        // Background full-ring track (for radial gauges / shields)
        float4 bg_col = float4(0.0, 0.0, 0.0, 0.0);
        if (filled_bg && half_w > 0.0) {
            float bg_cov = aa_cov(d_rad, grad_r) * alpha_scale;
            bg_col = premul_linear(pin.color1, bg_cov * depth_vis);
        }

        float ang = atan2(pin.local.y, pin.local.x);
        float d   = d_rad;
        float t_arc = 0.0;

        if (ang_span < TAU - 1e-3) {
            float rel = ang - ang_start;
            rel = rel - TAU * floor(rel / TAU);
            t_arc = saturate(rel / max(ang_span, 1e-4));

            float mid   = ang_span * 0.5;
            float rel_c = rel - mid;
            rel_c = rel_c - TAU * floor((rel_c + PI) / TAU);
            float ang_out = abs(rel_c) - mid;

            if (round_caps && half_w > 0.0 && ang_out > 0.0) {
                float a_end = (rel_c >= 0.0) ? (ang_start + ang_span) : ang_start;
                float2 p_end = radius * float2(cos(a_end), sin(a_end));
                d = length(pin.local - p_end) - half_w;
            } else {
                float d_ang = ang_out * max(r, 1e-4);
                d = max(d_rad, d_ang);
            }
        } else {
            float rel = ang - ang_start;
            rel = rel - TAU * floor(rel / TAU);
            t_arc = rel / TAU;
        }

        float cov = aa_cov(d, grad_r) * alpha_scale;

        // Polar dashes / compass ticks
        float dash_cnt = pin.params1.x;
        if (dash_cnt > 0.5) {
            float period   = TAU / dash_cnt;
            float u        = ang + pin.params1.z;
            float cell     = u - period * floor(u / period);
            float dash_ang = period * saturate(pin.params1.y);
            float d_dash   = (abs(cell - dash_ang * 0.5) - dash_ang * 0.5) * max(r, 1e-4);
            cov *= aa_cov(d_dash, max(fwidth(d_dash), grad_r));
        }

        float4 fg_c   = filled_bg ? pin.color0 : lerp(pin.color0, pin.color1, t_arc);
        float4 fg_col = premul_linear(fg_c, cov * depth_vis);
        out_col = over_premul(fg_col, bg_col);
        if (out_col.a <= 0.001) discard;
        return out_col;
    }

    if (kind == SHAPE_RECT) {
        float2 hs        = pin.params0.xy;
        float  cr        = pin.params0.z;
        float  half_w    = pin.params0.w;
        bool   filled_bg = (flags & FLAG_FILLED_BG) != 0u;
        bool   is_prog   = (flags & FLAG_PROGRESS) != 0u;

        float d_fill = sd_round_box(pin.local, hs, cr);

        if (is_prog) {
            float fill_frac = saturate(pin.params1.x);
            float border_px = max(pin.params1.y, 1.0);
            float inner_cov = aa_cov(d_fill, 1.0);
            if (inner_cov <= 0.001) discard;

            // Translucent dark track + clipped progress fill + crisp outer rim
            float4 bg = premul_linear(pin.color1, inner_cov);

            float d_inner = sd_round_box(pin.local, max(hs - float2(border_px, border_px), float2(0.5, 0.5)), max(cr - border_px, 0.0));
            float split_x = -hs.x + border_px + (hs.x - border_px) * 2.0 * fill_frac;
            float d_bar   = max(d_inner, pin.local.x - split_x);
            float bar_cov = aa_cov(d_bar, 1.0);
            float4 fill_c = pin.color0;
            // Subtle vertical highlight across the bar
            float sheen = lerp(1.12, 0.86, saturate((pin.local.y / max(hs.y, 1.0)) * 0.5 + 0.5));
            fill_c.rgb *= sheen;
            float4 fg = premul_linear(fill_c, bar_cov);

            // Crisp 1px outer frame using primary hue
            float d_rim = abs(d_fill + border_px * 0.5) - border_px * 0.5;
            float rim_cov = aa_cov(d_rim, 1.0);
            float4 rim = premul_linear(float4(pin.color0.rgb, pin.color0.a * 0.55), rim_cov);

            return over_premul(rim, over_premul(fg, bg));
        }

        if (half_w <= 0.0) {
            float cov = aa_cov(d_fill, 1.0);
            if (cov <= 0.001) discard;
            return premul_linear(pin.color0, cov);
        } else {
            float4 bg = float4(0.0, 0.0, 0.0, 0.0);
            if (filled_bg) {
                bg = premul_linear(pin.color1, aa_cov(d_fill, 1.0));
            }
            float d_stroke = abs(d_fill + half_w) - half_w;
            float cov      = aa_cov(d_stroke, 1.0) * pin.params1.w;
            float4 fg      = premul_linear(pin.color0, cov);
            out_col        = over_premul(fg, bg);
            if (out_col.a <= 0.001) discard;
            return out_col;
        }
    }

    if (kind == SHAPE_BRACKET) {
        float2 hs        = pin.params0.xy;
        float  cr        = pin.params0.z;
        float  half_w    = max(pin.params0.w, 0.5);
        float  arm_len   = pin.params1.x;
        bool   filled_bg = (flags & FLAG_FILLED_BG) != 0u;

        float d_fill   = sd_round_box(pin.local, hs, cr);
        float d_stroke = abs(d_fill + half_w) - half_w;
        float d_arm    = max((hs.x - arm_len) - abs(pin.local.x), (hs.y - arm_len) - abs(pin.local.y));
        float d_brack  = max(d_stroke, d_arm);

        float4 bg = filled_bg ? premul_linear(pin.color1, aa_cov(d_fill, 1.0)) : float4(0.0, 0.0, 0.0, 0.0);
        float  cov = aa_cov(d_brack, 1.0) * pin.params1.w;
        float4 fg  = premul_linear(pin.color0, cov);
        out_col    = over_premul(fg, bg);
        if (out_col.a <= 0.001) discard;
        return out_col;
    }

    if (kind == SHAPE_POLY) {
        float radius      = pin.params0.x;
        float half_w_in   = pin.params0.y;
        float sides       = pin.params0.z;
        float rot         = pin.params0.w;
        float cr          = pin.params1.x;
        bool  world_thick = (flags & FLAG_WORLD_THICK) != 0u;
        bool  filled_bg   = (flags & FLAG_FILLED_BG) != 0u;

        float d_fill = sd_regular_poly(pin.local, radius, sides, rot, cr);
        float grad   = max(fwidth(d_fill), 1e-5);
        float alpha_scale = pin.params1.w;

        float half_w = 0.0;
        if (half_w_in > 0.0) {
            if (is_world && !world_thick) {
                half_w = max(half_w_in, 0.5) * grad;
                alpha_scale *= saturate(half_w_in * 2.0);
            } else {
                half_w = half_w_in;
            }
        }

        if (half_w <= 0.0) {
            float cov = aa_cov(d_fill, grad) * alpha_scale;
            if (cov <= 0.001) discard;
            return premul_linear(pin.color0, cov * depth_vis);
        } else {
            float4 bg = filled_bg ? premul_linear(pin.color1, aa_cov(d_fill, grad) * depth_vis) : float4(0.0, 0.0, 0.0, 0.0);
            float d_stroke = abs(d_fill + half_w) - half_w;
            float cov      = aa_cov(d_stroke, grad) * alpha_scale;
            float4 fg      = premul_linear(pin.color0, cov * depth_vis);
            out_col        = over_premul(fg, bg);
            if (out_col.a <= 0.001) discard;
            return out_col;
        }
    }

    if (kind == SHAPE_MSDF_ICON) {
        float4 msdf = g_icon_atlas.Sample(g_icon_sampler, pin.local);
        float  sd_sharp = median3(msdf.r, msdf.g, msdf.b) - 0.5;
        float  sd_true  = msdf.a - 0.5;

        float2 unit_range = g_atlas.zz / max(g_atlas.xy, float2(1.0, 1.0));
        float2 screen_tex = 1.0 / max(fwidth(pin.local), float2(1e-5, 1e-5));
        float  scr_px_rng = max(0.5 * dot(unit_range, screen_tex), 1.0);

        float  px_dist  = sd_sharp * scr_px_rng;
        float  fill_cov = saturate(px_dist + 0.5);
        float4 res      = premul_linear(pin.color0, fill_cov);

        float outline_px = pin.params0.x;
        if (outline_px > 0.01 && pin.color1.a > 0.001) {
            // Keep outline strictly inside the encoded MSDF half-range so downscaled icons never box out
            float  eff_out = min(outline_px, max(scr_px_rng * 0.42 - 0.5, 0.0));
            float  out_cov = saturate(px_dist + eff_out + 0.5) * smoothstep(-0.495, -0.45, sd_true);
            float4 out_c   = premul_linear(pin.color1, out_cov);
            res = over_premul(res, out_c);
        }

        float glow_px = pin.params0.y;
        if (glow_px > 0.01) {
            float  eff_glow = min(glow_px, max(scr_px_rng * 0.46, 0.5));
            float  glow_cov = smoothstep(-eff_glow, 0.5, sd_true * scr_px_rng) * smoothstep(-0.495, -0.44, sd_true) * 0.40;
            float4 glow_c   = premul_linear(float4(pin.color0.rgb, pin.color0.a * glow_cov), 1.0);
            res = over_premul(res, glow_c);
        }

        if (res.a <= 0.001) discard;
        return res;
    }

    discard;
    return float4(0.0, 0.0, 0.0, 0.0);
}
