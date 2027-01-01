#include "render/terrain.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rts {

using namespace Diligent;

namespace {

constexpr int    kTerrainFbmOctaves     = 24;
constexpr double kTerrainFbmBaseLen     = 4096.0; // ~4.1 km down to ~0.9 mm across 24 octaves
constexpr double kTerrainFbmLac         = 1.95;
constexpr double kTerrainFbmPeriod      = 4096.0;

constexpr int    kTerrainCraterScales   = 7;
constexpr double kTerrainCraterBaseLen  = 14.0;   // Small/micro craters (~14 m cells down to ~8 cm cells)
constexpr double kTerrainCraterLac      = 2.35;

struct TerrainCB {
    float4x4 view_proj;
    float4x4 light_vp;
    float4   light_dir;
    float4   height_rel;
    float4   map_res;
    float4   params;
    float4   screen_params;
    float4   bc4_params;
    float4   bc4_info;
    float4   fbm_phase[kTerrainFbmOctaves];       // xy = frac(rot(cam)/L), zw = floor(rot(cam)/L) mod 4096
    float4   fbm_basis[kTerrainFbmOctaves];       // xy = (cos, sin), z = L_m, w = 1/L_m
    float4   crater_phase[kTerrainCraterScales];  // xy = frac(rot(cam)/L), zw = floor(rot(cam)/L) mod 4096
    float4   crater_basis[kTerrainCraterScales];  // xy = (cos, sin), z = L_m, w = 1/L_m
};

struct Frustum {
    float4 planes[6];
};

Frustum extract_frustum_zo(const float4x4& m) {
    float4 c0{m.m00, m.m10, m.m20, m.m30};
    float4 c1{m.m01, m.m11, m.m21, m.m31};
    float4 c2{m.m02, m.m12, m.m22, m.m32};
    float4 c3{m.m03, m.m13, m.m23, m.m33};

    Frustum f{};
    f.planes[0] = c3 + c0;
    f.planes[1] = c3 - c0;
    f.planes[2] = c3 + c1;
    f.planes[3] = c3 - c1;
    f.planes[4] = c2;
    f.planes[5] = c3 - c2;
    for (int i = 0; i < 6; ++i) {
        float l = std::sqrt(f.planes[i].x * f.planes[i].x + f.planes[i].y * f.planes[i].y + f.planes[i].z * f.planes[i].z);
        if (l > 1e-6f) f.planes[i] = f.planes[i] * (1.0f / l);
    }
    return f;
}

bool frustum_intersects_aabb(const Frustum& f, float3 bmin, float3 bmax) {
    for (int i = 0; i < 6; ++i) {
        const float4& p = f.planes[i];
        float3 v{
            (p.x >= 0.0f) ? bmax.x : bmin.x,
            (p.y >= 0.0f) ? bmax.y : bmin.y,
            (p.z >= 0.0f) ? bmax.z : bmin.z
        };
        if (p.x * v.x + p.y * v.y + p.z * v.z + p.w < 0.0f) return false;
    }
    return true;
}

void build_bounds(TerrainBoundsPyramid* bp, const HeightMapAsset& map) {
    const uint32_t side = 1u << (TerrainBoundsPyramid::kDepth - 1);
    bp->min_y[0].assign(side * side,  1e9f);
    bp->max_y[0].assign(side * side, -1e9f);

    const double hmin = map.header.height_min_m;
    const double hrng = map.header.height_max_m - map.header.height_min_m;
    for (uint32_t z = 0; z < map.header.height; ++z) {
        uint32_t cz = std::min((z * side) / map.header.height, side - 1);
        for (uint32_t x = 0; x < map.header.width; ++x) {
            uint32_t cx = std::min((x * side) / map.header.width, side - 1);
            float h = static_cast<float>(hmin + (static_cast<double>(map.samples[static_cast<size_t>(z) * map.header.width + x]) / 65535.0) * hrng);
            size_t ci = static_cast<size_t>(cz) * side + cx;
            bp->min_y[0][ci] = std::min(bp->min_y[0][ci], h);
            bp->max_y[0][ci] = std::max(bp->max_y[0][ci], h);
        }
    }
    for (int lvl = 1; lvl < TerrainBoundsPyramid::kDepth; ++lvl) {
        uint32_t s  = side >> lvl;
        uint32_t cs = s << 1;
        bp->min_y[lvl].resize(s * s);
        bp->max_y[lvl].resize(s * s);
        for (uint32_t z = 0; z < s; ++z) {
            for (uint32_t x = 0; x < s; ++x) {
                float lo = 1e9f, hi = -1e9f;
                for (uint32_t dz = 0; dz < 2; ++dz) {
                    for (uint32_t dx = 0; dx < 2; ++dx) {
                        size_t c = static_cast<size_t>(z * 2 + dz) * cs + (x * 2 + dx);
                        lo = std::min(lo, bp->min_y[lvl - 1][c]);
                        hi = std::max(hi, bp->max_y[lvl - 1][c]);
                    }
                }
                bp->min_y[lvl][z * s + x] = lo;
                bp->max_y[lvl][z * s + x] = hi;
            }
        }
    }
}

void query_bounds(const TerrainBoundsPyramid& bp, int depth_from_root, uint32_t nx, uint32_t nz, float pad_m, float* out_lo, float* out_hi) {
    int b_depth   = std::min(depth_from_root, TerrainBoundsPyramid::kDepth - 1);
    int shift     = depth_from_root - b_depth;
    uint32_t side = 1u << b_depth;
    uint32_t bx   = std::min(nx >> shift, side - 1);
    uint32_t bz   = std::min(nz >> shift, side - 1);
    int lvl       = (TerrainBoundsPyramid::kDepth - 1) - b_depth;
    size_t idx    = static_cast<size_t>(bz) * side + bx;
    *out_lo       = bp.min_y[lvl][idx] - pad_m;
    *out_hi       = bp.max_y[lvl][idx] + pad_m;
}

void select_cdlod(
    int lod, int max_lod, uint32_t nx, uint32_t nz,
    const HeightMapAsset& map, const TerrainBoundsPyramid& bp, float pad_m,
    double cam_x, double cam_y, double cam_z, double split_mult,
    const Frustum& frustum, std::vector<HeightPatchGPU>* out)
{
    if (out->size() >= kTerrainMaxPatches) return;

    const int    depth    = max_lod - lod;
    const double inv_side = 1.0 / static_cast<double>(1u << depth);
    const double pw       = map.header.world_width_m * inv_side;
    const double pd       = map.header.world_depth_m * inv_side;
    const double min_x    = -map.header.world_width_m * 0.5 + nx * pw;
    const double min_z    = -map.header.world_depth_m * 0.5 + nz * pd;

    float y0 = 0.0f, y1 = 0.0f;
    query_bounds(bp, depth, nx, nz, pad_m, &y0, &y1);

    float3 bmin{static_cast<float>(min_x - cam_x), static_cast<float>(static_cast<double>(y0) - cam_y), static_cast<float>(min_z - cam_z)};
    float3 bmax{static_cast<float>(min_x + pw - cam_x), static_cast<float>(static_cast<double>(y1) - cam_y), static_cast<float>(min_z + pd - cam_z)};

    if (!frustum_intersects_aabb(frustum, bmin, bmax)) return;

    double cx = std::clamp(0.0, static_cast<double>(bmin.x), static_cast<double>(bmax.x));
    double cy = std::clamp(0.0, static_cast<double>(bmin.y), static_cast<double>(bmax.y));
    double cz = std::clamp(0.0, static_cast<double>(bmin.z), static_cast<double>(bmax.z));
    double dist = std::sqrt(cx * cx + cy * cy + cz * cz);

    const double patch_diag = std::max(pw, pd);
    const double split_dist = patch_diag * split_mult;

    if (lod > 0 && dist < split_dist) {
        for (uint32_t dz = 0; dz < 2; ++dz) {
            for (uint32_t dx = 0; dx < 2; ++dx) {
                select_cdlod(lod - 1, max_lod, nx * 2 + dx, nz * 2 + dz,
                             map, bp, pad_m, cam_x, cam_y, cam_z, split_mult, frustum, out);
            }
        }
        return;
    }

    HeightPatchGPU gp{};
    gp.rel_origin_size = float4{
        static_cast<float>(min_x - cam_x), static_cast<float>(min_z - cam_z),
        static_cast<float>(pw), static_cast<float>(pd)
    };
    gp.uv_origin_size = float4{
        static_cast<float>(nx * inv_side), static_cast<float>(nz * inv_side),
        static_cast<float>(inv_side), static_cast<float>(inv_side)
    };
    float range_end   = static_cast<float>(patch_diag * split_mult * 2.0);
    float range_start = static_cast<float>(patch_diag * split_mult * 1.44);
    gp.morph_lod      = float4{range_start, range_end, static_cast<float>(lod), static_cast<float>(kTerrainPatchGridDim)};
    out->push_back(gp);
}

} // namespace

bool terrain_init(TerrainRenderer* t, GpuContext* gpu, TEXTURE_FORMAT hdr_fmt) {
    GpuSamplers samp = gpu_default_samplers();

    std::vector<float2>   verts;
    std::vector<uint32_t> inds;
    verts.reserve((kTerrainPatchGridDim + 1) * (kTerrainPatchGridDim + 1));
    for (uint32_t z = 0; z <= kTerrainPatchGridDim; ++z) {
        for (uint32_t x = 0; x <= kTerrainPatchGridDim; ++x) {
            verts.push_back(float2{
                static_cast<float>(x) / static_cast<float>(kTerrainPatchGridDim),
                static_cast<float>(z) / static_cast<float>(kTerrainPatchGridDim)
            });
        }
    }
    uint32_t stride = kTerrainPatchGridDim + 1;
    for (uint32_t z = 0; z < kTerrainPatchGridDim; ++z) {
        for (uint32_t x = 0; x < kTerrainPatchGridDim; ++x) {
            uint32_t a = z * stride + x, b = a + 1, c = (z + 1) * stride + x, d = c + 1;
            inds.push_back(a); inds.push_back(c); inds.push_back(b);
            inds.push_back(b); inds.push_back(c); inds.push_back(d);
        }
    }
    t->patch_index_count = static_cast<uint32_t>(inds.size());
    t->patch_vb          = gpu_create_static_buffer(gpu, "Terrain Patch VB", verts.data(), verts.size() * sizeof(float2), BIND_VERTEX_BUFFER);
    t->patch_ib          = gpu_create_static_buffer(gpu, "Terrain Patch IB", inds.data(),  inds.size() * sizeof(uint32_t), BIND_INDEX_BUFFER);
    t->patch_buf         = gpu_create_structured_buffer(gpu, "Terrain Patches", kTerrainMaxPatches, sizeof(HeightPatchGPU),
                                                        BIND_SHADER_RESOURCE, USAGE_DYNAMIC, CPU_ACCESS_WRITE);
    t->inset_region_buf  = gpu_create_structured_buffer(gpu, "Terrain Insets", kTerrainMaxInsets, sizeof(InsetRegionGPU),
                                                        BIND_SHADER_RESOURCE, USAGE_DYNAMIC, CPU_ACCESS_WRITE);
    t->cb                = gpu_create_dynamic_buffer(gpu, "Terrain CB", sizeof(TerrainCB), BIND_UNIFORM_BUFFER);

    auto vs = gpu_load_shader(gpu, "terrain.hlsl", "VSMain", SHADER_TYPE_VERTEX);
    auto ps = gpu_load_shader(gpu, "terrain.hlsl", "PSMain", SHADER_TYPE_PIXEL);
    if (!vs || !ps) return false;

    // Neutral fallback bindings for maps loaded without .hbc4 or .hinset layers
    {
        const uint8_t zblk[8] = {0, 0, 0, 0, 0, 0, 0, 0};
        TextureDesc bd{};
        bd.Name = "Terrain Dummy BC4"; bd.Type = RESOURCE_DIM_TEX_2D_ARRAY;
        bd.Width = 4; bd.Height = 4; bd.ArraySize = 1; bd.MipLevels = 1;
        bd.Format = TEX_FORMAT_BC4_UNORM; bd.Usage = USAGE_IMMUTABLE; bd.BindFlags = BIND_SHADER_RESOURCE;
        TextureSubResData bsr{zblk, 8};
        TextureData btd{&bsr, 1};
        gpu->device->CreateTexture(bd, &btd, &t->dummy_bc4_tiles);

        HeightBc4TileMeta zm{0.0f, 1.0f, -1.0f, 0.0f};
        BufferDesc mbd{};
        mbd.Name = "Terrain Dummy BC4 Meta"; mbd.Size = sizeof(zm);
        mbd.Mode = BUFFER_MODE_STRUCTURED; mbd.ElementByteStride = sizeof(zm);
        mbd.Usage = USAGE_IMMUTABLE; mbd.BindFlags = BIND_SHADER_RESOURCE;
        BufferData mbi{&zm, sizeof(zm)};
        gpu->device->CreateBuffer(mbd, &mbi, &t->dummy_bc4_meta);

        const uint16_t zpx = 0;
        TextureDesc id{};
        id.Name = "Terrain Dummy Insets"; id.Type = RESOURCE_DIM_TEX_2D_ARRAY;
        id.Width = 1; id.Height = 1; id.ArraySize = 1; id.MipLevels = 1;
        id.Format = TEX_FORMAT_R16_UNORM; id.Usage = USAGE_IMMUTABLE; id.BindFlags = BIND_SHADER_RESOURCE;
        TextureSubResData isr{&zpx, sizeof(zpx)};
        TextureData itd{&isr, 1};
        gpu->device->CreateTexture(id, &itd, &t->dummy_inset_pages);
    }

    LayoutElement layout[] = {{0, 0, 2, VT_FLOAT32, false, 0, sizeof(float2)}};

    {
        ShaderResourceVariableDesc vars[] = {
            {SHADER_TYPE_VERTEX, "g_patches",       SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_heightmap",     SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_bc4_tiles",     SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_bc4_meta",      SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_inset_pages",   SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_inset_lowpass", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_inset_regions", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
        };
        ImmutableSamplerDesc isamp[] = {
            {SHADER_TYPE_VERTEX, "g_linear_clamp", samp.linear_clamp},
        };

        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "Terrain Depth PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.PSODesc.ResourceLayout.Variables = vars;
        ci.PSODesc.ResourceLayout.NumVariables = 7;
        ci.PSODesc.ResourceLayout.ImmutableSamplers = isamp;
        ci.PSODesc.ResourceLayout.NumImmutableSamplers = 1;
        ci.pVS = vs;
        ci.pPS = nullptr;
        ci.GraphicsPipeline.NumRenderTargets = 0;
        ci.GraphicsPipeline.DSVFormat = TEX_FORMAT_D32_FLOAT;
        ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_BACK;
        ci.GraphicsPipeline.RasterizerDesc.FrontCounterClockwise = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthWriteEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthFunc = COMPARISON_FUNC_LESS;
        ci.GraphicsPipeline.InputLayout.LayoutElements = layout;
        ci.GraphicsPipeline.InputLayout.NumElements = 1;
        gpu->device->CreateGraphicsPipelineState(ci, &t->depth_pso);
        if (!t->depth_pso) return false;
        t->depth_pso->GetStaticVariableByName(SHADER_TYPE_VERTEX, "TerrainCB")->Set(t->cb);
    }

    {
        ShaderResourceVariableDesc vars[] = {
            {SHADER_TYPE_VERTEX, "g_patches",        SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_heightmap",      SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_bc4_tiles",      SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_bc4_meta",       SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_inset_pages",    SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_inset_lowpass",  SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_VERTEX, "g_inset_regions",  SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_heightmap",      SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_bc4_tiles",      SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_bc4_meta",       SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_inset_pages",    SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_inset_lowpass",  SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_inset_regions",  SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_shadow_map",     SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_vol_shadow_map", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_ssao_map",       SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL,  "g_vsm_page_table", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
        };
        ImmutableSamplerDesc isamp[] = {
            {SHADER_TYPE_VERTEX, "g_linear_clamp", samp.linear_clamp},
            {SHADER_TYPE_PIXEL,  "g_linear_clamp", samp.linear_clamp},
            {SHADER_TYPE_PIXEL,  "g_shadow_cmp",   samp.shadow_cmp},
        };

        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "Terrain Color PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.PSODesc.ResourceLayout.Variables = vars;
        ci.PSODesc.ResourceLayout.NumVariables = 17;
        ci.PSODesc.ResourceLayout.ImmutableSamplers = isamp;
        ci.PSODesc.ResourceLayout.NumImmutableSamplers = 3;
        ci.pVS = vs; ci.pPS = ps;
        ci.GraphicsPipeline.NumRenderTargets = 1;
        ci.GraphicsPipeline.RTVFormats[0] = hdr_fmt;
        ci.GraphicsPipeline.DSVFormat = TEX_FORMAT_D32_FLOAT;
        ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_BACK;
        ci.GraphicsPipeline.RasterizerDesc.FrontCounterClockwise = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthWriteEnable = false;
        ci.GraphicsPipeline.DepthStencilDesc.DepthFunc = COMPARISON_FUNC_LESS_EQUAL;
        ci.GraphicsPipeline.InputLayout.LayoutElements = layout;
        ci.GraphicsPipeline.InputLayout.NumElements = 1;
        gpu->device->CreateGraphicsPipelineState(ci, &t->color_pso);
        if (!t->color_pso) return false;
        t->color_pso->GetStaticVariableByName(SHADER_TYPE_VERTEX, "TerrainCB")->Set(t->cb);
        t->color_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL,  "TerrainCB")->Set(t->cb);
    }

    t->patches.reserve(512);
    return true;
}

void terrain_shutdown(TerrainRenderer* t) {
    t->depth_srb.Release();
    t->srb_classic.Release();
    t->srb_vsm.Release();
    t->dummy_bc4_tiles.Release();
    t->dummy_bc4_meta.Release();
    t->dummy_inset_pages.Release();
    t->depth_pso.Release();
    t->color_pso.Release();
    t->cb.Release();
    t->inset_region_buf.Release();
    t->patch_buf.Release();
    t->patch_ib.Release();
    t->patch_vb.Release();
    t->map = nullptr;
}

void terrain_set_map(TerrainRenderer* t, const HeightMapAsset* map) {
    t->map = map;
    if (!map || !map->gpu_tex) {
        t->depth_srb.Release();
        t->srb_classic.Release();
        t->srb_vsm.Release();
        return;
    }
    build_bounds(&t->bounds, *map);

    double world_span = std::max(map->header.world_width_m, map->header.world_depth_m);
    double finest_m   = world_span / std::max(1.0, static_cast<double>(std::max(map->header.width, map->header.height) - 1));
    if (map->bc4.tiles_tex && map->bc4.header.eff_cell_m > 0.0f) {
        finest_m = std::min(finest_m, static_cast<double>(map->bc4.header.eff_cell_m));
    }
    if (map->insets.pages_tex && map->insets.header.cell_m > 0.0f) {
        finest_m = std::min(finest_m, static_cast<double>(map->insets.header.cell_m));
    }
    double leaf_span = std::max(finest_m * static_cast<double>(kTerrainPatchGridDim), 64.0);
    t->max_lod = std::clamp(static_cast<int>(std::ceil(std::log2(std::max(1.0, world_span / leaf_span)))), 1, 17);
}

void terrain_bind_resources(TerrainRenderer* t, const ShadowSystem* shadows, ITextureView* ao_view) {
    if (!t->map || !t->map->gpu_tex || !t->depth_pso || !t->color_pso || !shadows) return;

    ITextureView* hsrv    = t->map->gpu_tex->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
    IBufferView*  psrv    = t->patch_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE);
    bool          has_bc4 = t->map->bc4.tiles_tex && t->map->bc4.meta_buf;
    bool          has_ins = t->map->insets.pages_tex && t->map->insets.lowpass_tex;
    ITextureView* bc4_ts  = (has_bc4 ? t->map->bc4.tiles_tex : t->dummy_bc4_tiles)->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
    IBufferView*  bc4_ms  = (has_bc4 ? t->map->bc4.meta_buf  : t->dummy_bc4_meta)->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE);
    ITextureView* ins_ps  = (has_ins ? t->map->insets.pages_tex   : t->dummy_inset_pages)->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
    ITextureView* ins_ls  = (has_ins ? t->map->insets.lowpass_tex : t->dummy_inset_pages)->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
    IBufferView*  ins_rs  = t->inset_region_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE);

    t->depth_srb.Release();
    t->depth_pso->CreateShaderResourceBinding(&t->depth_srb, true);
    t->depth_srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_patches")->Set(psrv);
    t->depth_srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_heightmap")->Set(hsrv);
    t->depth_srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_bc4_tiles")->Set(bc4_ts);
    t->depth_srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_bc4_meta")->Set(bc4_ms);
    t->depth_srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_inset_pages")->Set(ins_ps);
    t->depth_srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_inset_lowpass")->Set(ins_ls);
    t->depth_srb->GetVariableByName(SHADER_TYPE_VERTEX, "g_inset_regions")->Set(ins_rs);

    auto build_color = [&](RefCntAutoPtr<IShaderResourceBinding>& out, ITextureView* shadow_srv) {
        out.Release();
        t->color_pso->CreateShaderResourceBinding(&out, true);
        out->GetVariableByName(SHADER_TYPE_VERTEX, "g_patches")->Set(psrv);
        out->GetVariableByName(SHADER_TYPE_VERTEX, "g_heightmap")->Set(hsrv);
        out->GetVariableByName(SHADER_TYPE_VERTEX, "g_bc4_tiles")->Set(bc4_ts);
        out->GetVariableByName(SHADER_TYPE_VERTEX, "g_bc4_meta")->Set(bc4_ms);
        out->GetVariableByName(SHADER_TYPE_VERTEX, "g_inset_pages")->Set(ins_ps);
        out->GetVariableByName(SHADER_TYPE_VERTEX, "g_inset_lowpass")->Set(ins_ls);
        out->GetVariableByName(SHADER_TYPE_VERTEX, "g_inset_regions")->Set(ins_rs);
        out->GetVariableByName(SHADER_TYPE_PIXEL,  "g_heightmap")->Set(hsrv);
        out->GetVariableByName(SHADER_TYPE_PIXEL,  "g_bc4_tiles")->Set(bc4_ts);
        out->GetVariableByName(SHADER_TYPE_PIXEL,  "g_bc4_meta")->Set(bc4_ms);
        out->GetVariableByName(SHADER_TYPE_PIXEL,  "g_inset_pages")->Set(ins_ps);
        out->GetVariableByName(SHADER_TYPE_PIXEL,  "g_inset_lowpass")->Set(ins_ls);
        out->GetVariableByName(SHADER_TYPE_PIXEL,  "g_inset_regions")->Set(ins_rs);
        out->GetVariableByName(SHADER_TYPE_PIXEL,  "g_shadow_map")->Set(shadow_srv);
        out->GetVariableByName(SHADER_TYPE_PIXEL,  "g_vol_shadow_map")->Set(shadows->vol_shadow_map->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
        out->GetVariableByName(SHADER_TYPE_PIXEL,  "g_ssao_map")->Set(ao_view);
        out->GetVariableByName(SHADER_TYPE_PIXEL,  "g_vsm_page_table")->Set(shadows->vsm_table_buf->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
    };
    build_color(t->srb_classic, shadows->shadow_map->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    build_color(t->srb_vsm,     shadows->vsm_pool->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
}

void terrain_prepare(
    TerrainRenderer* t, GpuContext* gpu,
    double cam_x, double cam_y, double cam_z,
    const float4x4& vp_rel, const float4x4& light_vp,
    float3 light_dir, bool vol_shadow_on,
    TerrainShadeMode shade_mode, ShadowQuality shadow_q, RenderDetail detail,
    bool ao_enabled, bool pom_enabled, uint32_t fb_w, uint32_t fb_h)
{
    t->patches.clear();
    if (!t->map || !t->map->gpu_tex) return;

    const bool has_bc4 = t->map->bc4.tiles_tex && t->map->bc4.meta_buf;
    const bool has_ins = t->map->insets.pages_tex && t->map->insets.lowpass_tex && !t->map->insets.regions.empty();
    const float pad_m  = has_bc4 ? 950.0f : 260.0f;

    Frustum frustum = extract_frustum_zo(vp_rel);
    double  split_m = static_cast<double>(detail_terrain_split_mult(detail));
    select_cdlod(t->max_lod, t->max_lod, 0, 0, *t->map, t->bounds, pad_m, cam_x, cam_y, cam_z, split_m, frustum, &t->patches);
    if (t->patches.empty()) return;

    {
        MapHelper<HeightPatchGPU> dst(gpu->ctx, t->patch_buf, MAP_WRITE, MAP_FLAG_DISCARD);
        std::memcpy(dst, t->patches.data(), t->patches.size() * sizeof(HeightPatchGPU));
    }

    {
        MapHelper<InsetRegionGPU> im(gpu->ctx, t->inset_region_buf, MAP_WRITE, MAP_FLAG_DISCARD);
        const auto& ins = t->map->insets;
        const uint32_t usable_px = has_ins ? (ins.header.page_size - 2u * ins.header.gutter) : 1u;
        const uint32_t count     = has_ins ? std::min<uint32_t>(static_cast<uint32_t>(ins.regions.size()), kTerrainMaxInsets) : 0u;
        for (uint32_t i = 0; i < kTerrainMaxInsets; ++i) {
            InsetRegionGPU g{};
            if (i < count) {
                const auto& r = ins.regions[i];
                float reg_cell_m = static_cast<float>(r.world_width_m / static_cast<double>(r.cols * usable_px));
                g.rel_min_size = float4{
                    static_cast<float>(r.world_min_x_m - cam_x),
                    static_cast<float>(r.world_min_z_m - cam_z),
                    static_cast<float>(r.world_width_m),
                    static_cast<float>(r.world_depth_m)
                };
                g.elev_params = float4{
                    static_cast<float>(r.height_min_m - cam_y),
                    static_cast<float>(r.height_max_m - r.height_min_m),
                    r.default_skirt_m,
                    reg_cell_m
                };
                g.page_info = float4{
                    static_cast<float>(r.base_slice),
                    static_cast<float>(r.cols),
                    static_cast<float>(r.rows),
                    static_cast<float>(usable_px)
                };
                g.extra_info = float4{
                    r.native_res_m,
                    static_cast<float>(ins.header.gutter),
                    static_cast<float>(ins.header.page_size),
                    static_cast<float>(ins.page_mips > 0 ? ins.page_mips - 1u : 0u)
                };
            }
            im[i] = g;
        }
    }

    bool  use_vsm = (shadow_q == ShadowQuality::Vsm8K || shadow_q == ShadowQuality::Vsm16K);
    float smode   = (shadow_q == ShadowQuality::Off) ? 0.0f : (use_vsm ? 2.0f : 1.0f);
    float vpages  = static_cast<float>(shadow_vsm_virtual_pages(shadow_q));

    const HeightMapHeader& hdr = t->map->header;
    float cell_x = static_cast<float>(hdr.world_width_m / std::max(1.0, static_cast<double>(hdr.width - 1)));
    float cell_z = static_cast<float>(hdr.world_depth_m / std::max(1.0, static_cast<double>(hdr.height - 1)));

    MapHelper<TerrainCB> cb(gpu->ctx, t->cb, MAP_WRITE, MAP_FLAG_DISCARD);
    cb->view_proj     = vp_rel;
    cb->light_vp      = light_vp;
    cb->light_dir     = float4{light_dir.x, light_dir.y, light_dir.z, vol_shadow_on ? 1.0f : 0.0f};
    cb->height_rel    = float4{
        static_cast<float>(hdr.height_min_m - cam_y),
        static_cast<float>(hdr.height_max_m - hdr.height_min_m),
        static_cast<float>(hdr.world_width_m),
        static_cast<float>(hdr.world_depth_m)
    };
    cb->map_res       = float4{static_cast<float>(hdr.width), static_cast<float>(hdr.height), cell_x, cell_z};
    cb->params        = float4{static_cast<float>(shade_mode), smode, ao_enabled ? 1.0f : 0.0f, vpages};
    cb->screen_params = float4{
        1.0f / static_cast<float>(std::max(1u, fb_w)),
        1.0f / static_cast<float>(std::max(1u, fb_h)),
        1.0f / static_cast<float>(kShadowMapSize),
        has_ins ? static_cast<float>(std::min<size_t>(t->map->insets.regions.size(), kTerrainMaxInsets)) : 0.0f
    };
    cb->bc4_params = has_bc4
        ? float4{static_cast<float>(t->map->bc4.header.grid_x), static_cast<float>(t->map->bc4.header.grid_z),
                 static_cast<float>(t->map->bc4.header.tile_size), static_cast<float>(t->map->bc4.header.gutter)}
        : float4{1.0f, 1.0f, 4.0f, 0.0f};
    cb->bc4_info = float4{
        has_bc4 ? 1.0f : 0.0f,
        has_bc4 ? t->map->bc4.header.eff_cell_m : 1000.0f,
        has_bc4 && t->map->bc4.header.mip_levels > 0 ? static_cast<float>(t->map->bc4.header.mip_levels - 1u) : 0.0f,
        pom_enabled ? 1.0f : 0.0f
    };

    // Precompute double-precision wrapped lattice phase per octave/scale so mm features never lose float32 precision
    auto fill_scales = [&](float4* phase_out, float4* basis_out, int count, double base_len, double lac, double angle_off) {
        double oct_len = base_len;
        for (int k = 0; k < count; ++k) {
            double theta = angle_off + static_cast<double>(k) * 2.399963229728653;
            double ck    = std::cos(theta);
            double sk    = std::sin(theta);
            double inv_l = 1.0 / oct_len;
            double u     = (cam_x * ck - cam_z * sk) * inv_l;
            double v     = (cam_x * sk + cam_z * ck) * inv_l;
            double iu    = std::floor(u);
            double iv    = std::floor(v);
            double wu    = iu - std::floor(iu / kTerrainFbmPeriod) * kTerrainFbmPeriod;
            double wv    = iv - std::floor(iv / kTerrainFbmPeriod) * kTerrainFbmPeriod;

            phase_out[k] = float4{
                static_cast<float>(u - iu), static_cast<float>(v - iv),
                static_cast<float>(wu),     static_cast<float>(wv)
            };
            basis_out[k] = float4{
                static_cast<float>(ck),      static_cast<float>(sk),
                static_cast<float>(oct_len), static_cast<float>(inv_l)
            };
            oct_len /= lac;
        }
    };
    fill_scales(cb->fbm_phase,    cb->fbm_basis,    kTerrainFbmOctaves,   kTerrainFbmBaseLen,    kTerrainFbmLac,    0.0);
    fill_scales(cb->crater_phase, cb->crater_basis, kTerrainCraterScales, kTerrainCraterBaseLen, kTerrainCraterLac, 0.73);
}

void terrain_draw_prepass(TerrainRenderer* t, GpuContext* gpu) {
    if (t->patches.empty() || !t->depth_pso || !t->depth_srb) return;
    gpu->ctx->SetPipelineState(t->depth_pso);
    gpu->ctx->CommitShaderResources(t->depth_srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    IBuffer* vbs[] = {t->patch_vb};
    Uint64   off[] = {0};
    gpu->ctx->SetVertexBuffers(0, 1, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
    gpu->ctx->SetIndexBuffer(t->patch_ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->DrawIndexed(DrawIndexedAttribs{t->patch_index_count, VT_UINT32, DRAW_FLAG_VERIFY_ALL, static_cast<Uint32>(t->patches.size())});
}

void terrain_draw_color(TerrainRenderer* t, GpuContext* gpu, ShadowQuality shadow_q) {
    if (t->patches.empty() || !t->color_pso || !t->srb_classic) return;
    bool use_vsm = (shadow_q == ShadowQuality::Vsm8K || shadow_q == ShadowQuality::Vsm16K);
    gpu->ctx->SetPipelineState(t->color_pso);
    gpu->ctx->CommitShaderResources(use_vsm ? t->srb_vsm : t->srb_classic, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    IBuffer* vbs[] = {t->patch_vb};
    Uint64   off[] = {0};
    gpu->ctx->SetVertexBuffers(0, 1, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
    gpu->ctx->SetIndexBuffer(t->patch_ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->DrawIndexed(DrawIndexedAttribs{t->patch_index_count, VT_UINT32, DRAW_FLAG_VERIFY_ALL, static_cast<Uint32>(t->patches.size())});
}

} // namespace rts
