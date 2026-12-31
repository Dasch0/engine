cbuffer ConeCB {
    row_major float4x4 g_mvp;
    row_major float4x4 g_model;
    row_major float4x4 g_light_vp;
    float4             g_color_intensity; // rgb = linear color, w = HDR intensity
    float4             g_fade_params;     // x = fresnel_pow, y = axial_pow, z = soft_depth_scale, w = shadow_mode (0..2)
    float4             g_proj_params;     // x = znear, y = zfar, z = shadow_texel, w = vsm_virtual_pages
};

Texture2D<float>       g_scene_depth;
Texture2D              g_shadow_map;
StructuredBuffer<uint> g_vsm_page_table;
SamplerComparisonState g_shadow_cmp;

struct VSInput {
    float3 pos    : ATTRIB0;
    float3 normal : ATTRIB1;
    float2 uv     : ATTRIB2;
};

struct PSInput {
    float4 sv_pos  : SV_POSITION;
    float3 rel_pos : TEXCOORD0;
    float3 rel_nrm : TEXCOORD1;
    float2 uv      : TEXCOORD2;
};

void VSMain(in VSInput vin, out PSInput vout) {
    vout.sv_pos  = mul(float4(vin.pos, 1.0), g_mvp);
    vout.rel_pos = mul(float4(vin.pos, 1.0), g_model).xyz;
    vout.rel_nrm = normalize(mul(float4(vin.normal, 0.0), g_model).xyz);
    vout.uv      = vin.uv;
}

float linearize_depth(float d, float zn, float zf) {
    return (zn * zf) / max(zf - d * (zf - zn), 1e-5);
}

float sample_volume_shadow(float3 rel_pos) {
    int smode = (int)(g_fade_params.w + 0.5);
    if (smode == 0) return 1.0;

    float4 lp  = mul(float4(rel_pos, 1.0), g_light_vp);
    float3 ndc = lp.xyz / lp.w;
    float2 uv  = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (uv.x < 0.0 || uv.x >= 1.0 || uv.y < 0.0 || uv.y >= 1.0 || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;

    float depth = ndc.z - 0.001;
    if (smode == 1) {
        return g_shadow_map.SampleCmpLevelZero(g_shadow_cmp, uv, depth);
    }

    uint   vpages = (uint)(g_proj_params.w + 0.5);
    uint   pside  = 32u;
    float2 vp_f   = uv * float(vpages);
    uint2  vp     = min(uint2(floor(vp_f)), uint2(vpages - 1, vpages - 1));
    uint   ent    = g_vsm_page_table[vp.y * vpages + vp.x];
    if ((ent & 0x80000000u) == 0u) return 1.0;

    uint   slot    = ent & 0xFFFFu;
    uint2  pt      = uint2(slot % pside, slot / pside);
    float2 in_page = clamp(vp_f - float2(vp), 0.5 / 128.0, 127.5 / 128.0);
    float2 auv     = (float2(pt) + in_page) / float(pside);
    return g_shadow_map.SampleCmpLevelZero(g_shadow_cmp, auv, depth);
}

float4 PSMain(in PSInput pin) : SV_Target0 {
    float3 N = normalize(pin.rel_nrm);
    float3 V = normalize(-pin.rel_pos);

    float edge  = pow(saturate(abs(dot(N, V))), g_fade_params.x);
    float axial = smoothstep(0.0, 0.08, pin.uv.y) * pow(saturate(1.0 - pin.uv.y), g_fade_params.y);

    float scene_d = g_scene_depth.Load(int3(int2(pin.sv_pos.xy), 0));
    float z_scene = linearize_depth(scene_d, g_proj_params.x, g_proj_params.y);
    float z_cone  = linearize_depth(pin.sv_pos.z, g_proj_params.x, g_proj_params.y);
    float soft    = saturate((z_scene - z_cone) / max(g_fade_params.z, 0.1));

    // Partial shadow attenuation on the volume itself where occluded from the sun
    float lit   = lerp(0.32, 1.0, sample_volume_shadow(pin.rel_pos));
    float alpha = edge * axial * soft;
    return float4(g_color_intensity.rgb * (g_color_intensity.w * alpha * lit), alpha);
}
