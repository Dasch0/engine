#include "assets/asset_loader.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace rts {

namespace {

std::string resolve_path(const std::string& root, const std::string& subdir, const std::string& name_or_path, const char* default_ext) {
    namespace fs = std::filesystem;
    if (fs::exists(name_or_path)) return name_or_path;
    std::string candidate = root + "/" + subdir + "/" + name_or_path;
    if (fs::exists(candidate)) return candidate;
    if (default_ext && name_or_path.find('.') == std::string::npos) {
        std::string with_ext = candidate + default_ext;
        if (fs::exists(with_ext)) return with_ext;
    }
    return candidate;
}

uint8_t* load_first_existing(const std::string& dir, const char* const* names, int count, int* w, int* h) {
    namespace fs = std::filesystem;
    for (int i = 0; i < count; ++i) {
        std::string p = dir + "/" + names[i];
        if (!fs::exists(p)) continue;
        int comp = 0;
        if (uint8_t* px = stbi_load(p.c_str(), w, h, &comp, 4)) return px;
    }
    return nullptr;
}

// Decode a single pixel (x, y) from an 8-byte BC4_UNORM block in [0..1]
double decode_bc4_pixel(const uint8_t* tile_blocks, uint32_t tile_size, uint32_t px, uint32_t py) {
    const uint32_t blocks_x = tile_size >> 2;
    const uint32_t bx = std::min(px >> 2, blocks_x - 1u);
    const uint32_t by = std::min(py >> 2, blocks_x - 1u);
    const uint8_t* blk = tile_blocks + (static_cast<size_t>(by) * blocks_x + bx) * 8u;

    uint32_t e0 = blk[0];
    uint32_t e1 = blk[1];
    uint64_t bits = 0;
    for (int b = 0; b < 6; ++b) bits |= static_cast<uint64_t>(blk[2 + b]) << (8 * b);

    uint32_t idx = static_cast<uint32_t>((bits >> (3u * ((py & 3u) * 4u + (px & 3u)))) & 7u);
    uint32_t val = 0;
    if (idx == 0)      val = e0 * 7u;
    else if (idx == 1) val = e1 * 7u;
    else if (e0 > e1)  val = (8u - idx) * e0 + (idx - 1u) * e1;
    else {
        if (idx == 6)      return 0.0;
        if (idx == 7)      return 1.0;
        return static_cast<double>((6u - idx) * e0 + (idx - 1u) * e1) / (5.0 * 255.0);
    }
    return static_cast<double>(val) / (7.0 * 255.0);
}

double sample_bc4_residual_m(const HeightBc4Layer& bc4, double u, double v) {
    if (bc4.mip0_cpu.empty() || bc4.meta.empty()) return 0.0;
    const auto& h = bc4.header;
    double tc_x = std::clamp(u, 0.0, 1.0) * static_cast<double>(h.grid_x);
    double tc_z = std::clamp(v, 0.0, 1.0) * static_cast<double>(h.grid_z);
    uint32_t tx = std::min(static_cast<uint32_t>(tc_x), h.grid_x - 1u);
    uint32_t tz = std::min(static_cast<uint32_t>(tc_z), h.grid_z - 1u);
    const HeightBc4TileMeta& m = bc4.meta[static_cast<size_t>(tz) * h.grid_x + tx];
    if (m.slice_idx < -0.5f) return 0.0;

    const uint32_t slice = static_cast<uint32_t>(m.slice_idx + 0.5f);
    if (slice >= h.num_tiles) return 0.0;

    const double usable = static_cast<double>(h.tile_size - 2u * h.gutter);
    const double gx = static_cast<double>(h.gutter) + (tc_x - tx) * usable - 0.5;
    const double gz = static_cast<double>(h.gutter) + (tc_z - tz) * usable - 0.5;
    const uint32_t x0 = static_cast<uint32_t>(std::clamp(std::floor(gx), 0.0, static_cast<double>(h.tile_size - 1u)));
    const uint32_t z0 = static_cast<uint32_t>(std::clamp(std::floor(gz), 0.0, static_cast<double>(h.tile_size - 1u)));
    const uint32_t x1 = std::min(x0 + 1u, h.tile_size - 1u);
    const uint32_t z1 = std::min(z0 + 1u, h.tile_size - 1u);
    const double fx = std::clamp(gx - x0, 0.0, 1.0);
    const double fz = std::clamp(gz - z0, 0.0, 1.0);

    const uint8_t* blk = bc4.mip0_cpu.data() + static_cast<size_t>(slice) * bc4.mip0_tile_bytes;
    double r00 = decode_bc4_pixel(blk, h.tile_size, x0, z0);
    double r10 = decode_bc4_pixel(blk, h.tile_size, x1, z0);
    double r01 = decode_bc4_pixel(blk, h.tile_size, x0, z1);
    double r11 = decode_bc4_pixel(blk, h.tile_size, x1, z1);
    double r   = (r00 + (r10 - r00) * fx) * (1.0 - fz) + (r01 + (r11 - r01) * fx) * fz;
    return static_cast<double>(m.res_min_m) + r * static_cast<double>(m.res_scale_m);
}

bool sample_insets_m(const HeightInsetLayer& ins, double wx, double wz, double* out_y) {
    if (ins.pages_cpu.empty() || ins.regions.empty()) return false;
    const uint32_t ps     = ins.header.page_size;
    const uint32_t g      = ins.header.gutter;
    const uint32_t usable = ps - 2u * g;

    for (int i = static_cast<int>(ins.regions.size()) - 1; i >= 0; --i) {
        const auto& r = ins.regions[static_cast<size_t>(i)];
        double lx = wx - r.world_min_x_m;
        double lz = wz - r.world_min_z_m;
        if (lx < 0.0 || lz < 0.0 || lx > r.world_width_m || lz > r.world_depth_m) continue;

        double u = std::clamp(lx / r.world_width_m, 0.0, 0.9999999);
        double v = std::clamp(lz / r.world_depth_m, 0.0, 0.9999999);
        double px_tot = u * static_cast<double>(r.cols * usable);
        double pz_tot = v * static_cast<double>(r.rows * usable);
        uint32_t pg_x = std::min(static_cast<uint32_t>(px_tot / usable), r.cols - 1u);
        uint32_t pg_z = std::min(static_cast<uint32_t>(pz_tot / usable), r.rows - 1u);
        double gx = static_cast<double>(g) + (px_tot - pg_x * usable);
        double gz = static_cast<double>(g) + (pz_tot - pg_z * usable);
        uint32_t x0 = std::min(static_cast<uint32_t>(gx), ps - 1u);
        uint32_t z0 = std::min(static_cast<uint32_t>(gz), ps - 1u);
        uint32_t x1 = std::min(x0 + 1u, ps - 1u);
        uint32_t z1 = std::min(z0 + 1u, ps - 1u);
        double fx = gx - x0;
        double fz = gz - z0;

        uint32_t slice = r.base_slice + pg_z * r.cols + pg_x;
        const uint16_t* p = ins.pages_cpu.data() + static_cast<size_t>(slice) * ps * ps;
        auto to_m = [&](uint16_t s) {
            return r.height_min_m + (static_cast<double>(s) / 65535.0) * (r.height_max_m - r.height_min_m);
        };
        double h00 = to_m(p[static_cast<size_t>(z0) * ps + x0]);
        double h10 = to_m(p[static_cast<size_t>(z0) * ps + x1]);
        double h01 = to_m(p[static_cast<size_t>(z1) * ps + x0]);
        double h11 = to_m(p[static_cast<size_t>(z1) * ps + x1]);
        *out_y = (h00 + (h10 - h00) * fx) * (1.0 - fz) + (h01 + (h11 - h01) * fx) * fz;
        return true;
    }
    return false;
}

} // namespace

void assets_init(AssetStore* store, const std::string& content_root) {
    if (!store) return;
    store->content_root = content_root;
    store->meshes.clear();
    store->trimsheets.clear();
    store->mesh_lookup.clear();
    store->trimsheet_lookup.clear();
}

void assets_shutdown(AssetStore* store) {
    if (!store) return;
    store->meshes.clear();
    store->trimsheets.clear();
    store->mesh_lookup.clear();
    store->trimsheet_lookup.clear();
}

uint32_t assets_load_mesh(AssetStore* store, GpuContext* gpu, const std::string& name_or_path, bool force_reload) {
    if (!store || !gpu) return UINT32_MAX;
    uint32_t existing_id = UINT32_MAX;
    if (auto it = store->mesh_lookup.find(name_or_path); it != store->mesh_lookup.end()) {
        if (!force_reload) return it->second;
        existing_id = it->second;
    }

    std::string full = resolve_path(store->content_root, "models/cooked", name_or_path, ".mesh");
    FILE* f = std::fopen(full.c_str(), "rb");
    if (!f) {
        std::fprintf(stderr, "assets_load_mesh: cannot open %s\n", full.c_str());
        return UINT32_MAX;
    }

    MeshAsset m{};
    bool ok = std::fread(&m.header, sizeof(m.header), 1, f) == 1 &&
              m.header.magic == kMeshMagic &&
              m.header.version == kMeshVersion;
    if (ok) {
        m.submeshes.resize(m.header.submesh_count);
        m.sockets.resize(m.header.socket_count);
        m.groups.resize(m.header.group_count);
        m.clusters.resize(m.header.cluster_count);
        m.vertices.resize(m.header.vertex_count);
        m.indices.resize(m.header.index_count);
        ok = std::fread(m.submeshes.data(), sizeof(Submesh),          m.submeshes.size(), f) == m.submeshes.size() &&
             std::fread(m.sockets.data(),   sizeof(MeshSocket),       m.sockets.size(),   f) == m.sockets.size() &&
             std::fread(m.groups.data(),    sizeof(MeshClusterGroup), m.groups.size(),    f) == m.groups.size() &&
             std::fread(m.clusters.data(),  sizeof(MeshCluster),      m.clusters.size(),  f) == m.clusters.size() &&
             std::fread(m.vertices.data(),  sizeof(Vertex),           m.vertices.size(),  f) == m.vertices.size() &&
             std::fread(m.indices.data(),   sizeof(uint32_t),         m.indices.size(),   f) == m.indices.size();
    }
    std::fclose(f);
    if (!ok) {
        std::fprintf(stderr, "assets_load_mesh: invalid mesh %s\n", full.c_str());
        return UINT32_MAX;
    }

    m.vb = gpu_create_static_buffer(gpu, "Mesh VB", m.vertices.data(), m.vertices.size() * sizeof(Vertex),   Diligent::BIND_VERTEX_BUFFER);
    m.ib = gpu_create_static_buffer(gpu, "Mesh IB", m.indices.data(),  m.indices.size()  * sizeof(uint32_t), Diligent::BIND_INDEX_BUFFER);

    if (existing_id != UINT32_MAX && existing_id < store->meshes.size()) {
        if (gpu->ctx) gpu->ctx->WaitForIdle();
        store->meshes[existing_id] = std::move(m);
        return existing_id;
    }

    uint32_t id = static_cast<uint32_t>(store->meshes.size());
    store->meshes.push_back(std::move(m));
    store->mesh_lookup[name_or_path] = id;
    return id;
}

uint32_t assets_create_sphere_mesh(AssetStore* store, GpuContext* gpu, const std::string& name, float radius, uint32_t rings, uint32_t sectors) {
    if (!store || !gpu) return UINT32_MAX;
    if (auto it = store->mesh_lookup.find(name); it != store->mesh_lookup.end()) {
        return it->second;
    }

    rings   = std::max(rings, 4u);
    sectors = std::max(sectors, 6u);
    const float kPi = 3.14159265358979323846f;

    MeshAsset m{};
    m.vertices.reserve(static_cast<size_t>(rings + 1) * (sectors + 1));
    for (uint32_t r = 0; r <= rings; ++r) {
        float v     = static_cast<float>(r) / static_cast<float>(rings);
        float theta = v * kPi;
        float st    = std::sin(theta);
        float ct    = std::cos(theta);
        for (uint32_t s = 0; s <= sectors; ++s) {
            float u   = static_cast<float>(s) / static_cast<float>(sectors);
            float phi = u * 2.0f * kPi;
            float sp  = std::sin(phi);
            float cp  = std::cos(phi);

            Vertex vert{};
            vert.normal[0]  = st * cp;
            vert.normal[1]  = ct;
            vert.normal[2]  = st * sp;
            vert.pos[0]     = vert.normal[0] * radius;
            vert.pos[1]     = vert.normal[1] * radius;
            vert.pos[2]     = vert.normal[2] * radius;
            vert.uv[0]      = u;
            vert.uv[1]      = v;
            vert.tangent[0] = -sp;
            vert.tangent[1] = 0.0f;
            vert.tangent[2] = cp;
            vert.tangent[3] = 1.0f;
            m.vertices.push_back(vert);
        }
    }

    const uint32_t row = sectors + 1;
    m.indices.reserve(static_cast<size_t>(rings) * sectors * 6);
    for (uint32_t r = 0; r < rings; ++r) {
        for (uint32_t s = 0; s < sectors; ++s) {
            uint32_t a = r * row + s;
            uint32_t b = a + 1;
            uint32_t c = (r + 1) * row + s;
            uint32_t d = c + 1;
            // Winding matches FrontCounterClockwise = true outward normals
            m.indices.push_back(a); m.indices.push_back(b); m.indices.push_back(c);
            m.indices.push_back(b); m.indices.push_back(d); m.indices.push_back(c);
        }
    }

    Submesh sm{};
    sm.index_offset = 0;
    sm.index_count  = static_cast<uint32_t>(m.indices.size());
    std::snprintf(sm.material, sizeof(sm.material), "placeholder");
    m.submeshes.push_back(sm);

    MeshClusterGroup grp{};
    grp.depth  = 0;
    grp.radius = radius;
    grp.error  = 1e30f; // Root cluster group always passes CLOD parent threshold
    m.groups.push_back(grp);

    MeshCluster cl{};
    cl.index_offset     = 0;
    cl.index_count      = static_cast<uint32_t>(m.indices.size());
    cl.group_id         = 0;
    cl.refined_group_id = -1;
    cl.depth            = 0;
    cl.submesh_index    = 0;
    cl.radius           = radius;
    m.clusters.push_back(cl);

    m.header.magic          = kMeshMagic;
    m.header.version        = kMeshVersion;
    m.header.vertex_count   = static_cast<uint32_t>(m.vertices.size());
    m.header.index_count    = static_cast<uint32_t>(m.indices.size());
    m.header.submesh_count  = 1;
    m.header.socket_count   = 0;
    m.header.group_count    = 1;
    m.header.cluster_count  = 1;
    m.header.base_triangles = static_cast<uint32_t>(m.indices.size() / 3);
    for (int i = 0; i < 3; ++i) {
        m.header.bounds_min[i] = -radius;
        m.header.bounds_max[i] =  radius;
    }

    m.vb = gpu_create_static_buffer(gpu, "Sphere VB", m.vertices.data(), m.vertices.size() * sizeof(Vertex),   Diligent::BIND_VERTEX_BUFFER);
    m.ib = gpu_create_static_buffer(gpu, "Sphere IB", m.indices.data(),  m.indices.size()  * sizeof(uint32_t), Diligent::BIND_INDEX_BUFFER);

    uint32_t id = static_cast<uint32_t>(store->meshes.size());
    store->meshes.push_back(std::move(m));
    store->mesh_lookup[name] = id;
    return id;
}

uint32_t assets_load_trimsheet(AssetStore* store, GpuContext* gpu, const std::string& name_or_dir, bool force_reload) {
    if (!store || !gpu) return UINT32_MAX;
    uint32_t existing_id = UINT32_MAX;
    if (auto it = store->trimsheet_lookup.find(name_or_dir); it != store->trimsheet_lookup.end()) {
        if (!force_reload) return it->second;
        existing_id = it->second;
    }

    std::string dir = resolve_path(store->content_root, "materials/trimsheets", name_or_dir, nullptr);

    const char* kDiffNames[]  = {"Diffuse.png",   "Trimsheet1Diffuse.png",   "albedo.png"};
    const char* kAlphaNames[] = {"Alpha.png",     "Trimsheet1Alpha.png",     "alpha.png"};
    const char* kNormNames[]  = {"Normal.png",    "Trimsheet1Normal.png",    "normal.png"};
    const char* kRoughNames[] = {"Roughness.png", "Trimsheet1Roughness.png", "roughness.png"};
    const char* kMetalNames[] = {"Metallic.png",  "Trimsheet1Metallic.png",  "metallic.png"};
    const char* kEmissNames[] = {"Emissive.png",  "Trimsheet1Emissive.png",  "emissive.png"};

    int dw = 0, dh = 0, aw = 0, ah = 0, nw = 0, nh = 0, rw = 0, rh = 0, mw = 0, mh = 0, ew = 0, eh = 0;
    uint8_t* diff_px  = load_first_existing(dir, kDiffNames,  3, &dw, &dh);
    uint8_t* alpha_px = load_first_existing(dir, kAlphaNames, 3, &aw, &ah);
    uint8_t* norm_px  = load_first_existing(dir, kNormNames,  3, &nw, &nh);
    uint8_t* rough_px = load_first_existing(dir, kRoughNames, 3, &rw, &rh);
    uint8_t* metal_px = load_first_existing(dir, kMetalNames, 3, &mw, &mh);
    uint8_t* emiss_px = load_first_existing(dir, kEmissNames, 3, &ew, &eh);

    TrimsheetAsset ts{};
    ts.name = name_or_dir;

    if (diff_px) {
        size_t n = static_cast<size_t>(dw) * dh;
        std::vector<uint8_t> aa(n * 4);
        for (size_t i = 0; i < n; ++i) {
            aa[i * 4 + 0] = diff_px[i * 4 + 0];
            aa[i * 4 + 1] = diff_px[i * 4 + 1];
            aa[i * 4 + 2] = diff_px[i * 4 + 2];
            aa[i * 4 + 3] = (alpha_px && aw == dw && ah == dh) ? alpha_px[i * 4 + 3] : 255;
        }
        ts.albedo_alpha = gpu_upload_rgba_texture(gpu, "Trim AlbedoAlpha", dw, dh, aa.data(), Diligent::TEX_FORMAT_RGBA8_UNORM_SRGB, true);
    } else {
        const uint8_t fb[4] = {160, 160, 160, 255};
        ts.albedo_alpha = gpu_upload_rgba_texture(gpu, "Trim AlbedoFallback", 1, 1, fb, Diligent::TEX_FORMAT_RGBA8_UNORM_SRGB, false);
    }

    if (norm_px) {
        ts.normal = gpu_upload_rgba_texture(gpu, "Trim Normal", nw, nh, norm_px, Diligent::TEX_FORMAT_RGBA8_UNORM, true);
    } else {
        const uint8_t fb[4] = {128, 128, 255, 255};
        ts.normal = gpu_upload_rgba_texture(gpu, "Trim NormalFallback", 1, 1, fb, Diligent::TEX_FORMAT_RGBA8_UNORM, false);
    }

    if (rough_px) {
        size_t n = static_cast<size_t>(rw) * rh;
        std::vector<uint8_t> mr(n * 4);
        for (size_t i = 0; i < n; ++i) {
            mr[i * 4 + 0] = 255;
            mr[i * 4 + 1] = rough_px[i * 4 + 0];
            mr[i * 4 + 2] = (metal_px && mw == rw && mh == rh) ? metal_px[i * 4 + 0] : 0;
            mr[i * 4 + 3] = 255;
        }
        ts.metal_rough = gpu_upload_rgba_texture(gpu, "Trim MetalRough", rw, rh, mr.data(), Diligent::TEX_FORMAT_RGBA8_UNORM, true);
    } else {
        const uint8_t fb[4] = {255, 192, 0, 255};
        ts.metal_rough = gpu_upload_rgba_texture(gpu, "Trim MRFallback", 1, 1, fb, Diligent::TEX_FORMAT_RGBA8_UNORM, false);
    }

    if (emiss_px) {
        ts.emissive = gpu_upload_rgba_texture(gpu, "Trim Emissive", ew, eh, emiss_px, Diligent::TEX_FORMAT_RGBA8_UNORM_SRGB, true);
    } else {
        const uint8_t fb[4] = {0, 0, 0, 255};
        ts.emissive = gpu_upload_rgba_texture(gpu, "Trim EmissiveFallback", 1, 1, fb, Diligent::TEX_FORMAT_RGBA8_UNORM_SRGB, false);
    }

    if (diff_px)  stbi_image_free(diff_px);
    if (alpha_px) stbi_image_free(alpha_px);
    if (norm_px)  stbi_image_free(norm_px);
    if (rough_px) stbi_image_free(rough_px);
    if (metal_px) stbi_image_free(metal_px);
    if (emiss_px) stbi_image_free(emiss_px);

    if (existing_id != UINT32_MAX && existing_id < store->trimsheets.size()) {
        if (gpu->ctx) gpu->ctx->WaitForIdle();
        store->trimsheets[existing_id] = std::move(ts);
        return existing_id;
    }

    uint32_t id = static_cast<uint32_t>(store->trimsheets.size());
    store->trimsheets.push_back(std::move(ts));
    store->trimsheet_lookup[name_or_dir] = id;
    return id;
}

std::vector<std::string> assets_list_cooked_meshes(const AssetStore* store) {
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    if (!store) return out;
    fs::path dir = fs::path(store->content_root) / "models" / "cooked";
    if (!fs::is_directory(dir)) return out;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() == ".mesh") {
            out.push_back(entry.path().filename().string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> assets_list_trimsheets(const AssetStore* store) {
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    if (!store) return out;
    fs::path dir = fs::path(store->content_root) / "materials" / "trimsheets";
    if (!fs::is_directory(dir)) return out;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.is_directory()) {
            out.push_back(entry.path().filename().string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> assets_list_maps(const AssetStore* store) {
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    if (!store) return out;
    fs::path dir = fs::path(store->content_root) / "maps" / "cooked";
    if (!fs::is_directory(dir)) return out;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() == ".hmap") {
            out.push_back(entry.path().stem().string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool assets_load_heightmap(const AssetStore* store, GpuContext* gpu, const std::string& name_or_path, HeightMapAsset* out) {
    if (!store || !out) return false;
    std::string full = resolve_path(store->content_root, "maps/cooked", name_or_path, ".hmap");
    FILE* f = std::fopen(full.c_str(), "rb");
    if (!f) {
        std::fprintf(stderr, "assets_load_heightmap: cannot open %s\n", full.c_str());
        return false;
    }

    HeightMapAsset hm{};
    bool ok = std::fread(&hm.header, sizeof(hm.header), 1, f) == 1 &&
              hm.header.magic == kHeightMapMagic &&
              hm.header.version == kHeightMapVersion;
    if (ok) {
        size_t count = static_cast<size_t>(hm.header.width) * hm.header.height;
        hm.samples.resize(count);
        ok = std::fread(hm.samples.data(), sizeof(uint16_t), count, f) == count;
    }
    std::fclose(f);
    if (!ok) {
        std::fprintf(stderr, "assets_load_heightmap: invalid hmap %s\n", full.c_str());
        return false;
    }

    if (gpu && gpu->device) {
        Diligent::TextureDesc d;
        d.Name      = "HeightmapBase";
        d.Type      = Diligent::RESOURCE_DIM_TEX_2D;
        d.Width     = hm.header.width;
        d.Height    = hm.header.height;
        d.Format    = Diligent::TEX_FORMAT_R16_UNORM;
        d.MipLevels = 1;
        d.Usage     = Diligent::USAGE_IMMUTABLE;
        d.BindFlags = Diligent::BIND_SHADER_RESOURCE;
        Diligent::TextureSubResData sr{hm.samples.data(), static_cast<Diligent::Uint64>(hm.header.width) * sizeof(uint16_t)};
        Diligent::TextureData td{&sr, 1};
        gpu->device->CreateTexture(d, &td, &hm.gpu_tex);
    }

    std::filesystem::path bc4_path(full);
    bc4_path.replace_extension(".hbc4");
    if (std::filesystem::exists(bc4_path)) {
        assets_load_heightmap_bc4(store, gpu, bc4_path.string(), &hm.bc4);
    }

    std::filesystem::path ins_path(full);
    ins_path.replace_extension(".hinset");
    if (std::filesystem::exists(ins_path)) {
        assets_load_heightmap_insets(store, gpu, ins_path.string(), &hm.insets);
    }

    *out = std::move(hm);
    return (!gpu || out->gpu_tex != nullptr);
}

bool assets_load_heightmap_bc4(const AssetStore* store, GpuContext* gpu, const std::string& name_or_path, HeightBc4Layer* out) {
    if (!store || !out) return false;
    std::string full = resolve_path(store->content_root, "maps/cooked", name_or_path, ".hbc4");
    FILE* f = std::fopen(full.c_str(), "rb");
    if (!f) {
        std::fprintf(stderr, "assets_load_heightmap_bc4: cannot open %s\n", full.c_str());
        return false;
    }

    HeightBc4Layer layer{};
    bool ok = std::fread(&layer.header, sizeof(layer.header), 1, f) == 1 &&
              layer.header.magic == kHeightBc4Magic &&
              layer.header.version == kHeightBc4Version &&
              layer.header.grid_x >= 1 && layer.header.grid_z >= 1 &&
              layer.header.num_tiles >= 1 &&
              layer.header.tile_size >= 16 && (layer.header.tile_size % 4u == 0u) &&
              layer.header.mip_levels >= 1 && layer.header.mip_levels <= 12;

    std::vector<uint8_t>  raw_blocks;
    std::vector<size_t>   mip_sizes;
    std::vector<uint32_t> mip_strides;
    size_t tile_bytes = 0;

    if (ok) {
        uint32_t d = layer.header.tile_size;
        for (uint32_t m = 0; m < layer.header.mip_levels; ++m) {
            uint32_t bx     = std::max(1u, (d + 3u) / 4u);
            uint32_t stride = bx * 8u;
            size_t   sz     = static_cast<size_t>(stride) * bx;
            mip_strides.push_back(stride);
            mip_sizes.push_back(sz);
            tile_bytes += sz;
            d = std::max(4u, d >> 1);
        }
        const size_t grid_cnt = static_cast<size_t>(layer.header.grid_x) * layer.header.grid_z;
        layer.meta.resize(grid_cnt);
        raw_blocks.resize(static_cast<size_t>(layer.header.num_tiles) * tile_bytes);
        ok = std::fread(layer.meta.data(), sizeof(HeightBc4TileMeta), grid_cnt, f) == grid_cnt &&
             std::fread(raw_blocks.data(), 1, raw_blocks.size(), f) == raw_blocks.size();
    }
    std::fclose(f);
    if (!ok) {
        std::fprintf(stderr, "assets_load_heightmap_bc4: invalid hbc4 %s\n", full.c_str());
        return false;
    }

    layer.mip0_tile_bytes = mip_sizes[0];
    layer.mip0_cpu.resize(static_cast<size_t>(layer.header.num_tiles) * mip_sizes[0]);

    std::vector<Diligent::TextureSubResData> subres(static_cast<size_t>(layer.header.num_tiles) * layer.header.mip_levels);
    for (uint32_t t = 0; t < layer.header.num_tiles; ++t) {
        const uint8_t* p = raw_blocks.data() + static_cast<size_t>(t) * tile_bytes;
        std::memcpy(layer.mip0_cpu.data() + static_cast<size_t>(t) * mip_sizes[0], p, mip_sizes[0]);
        size_t off = 0;
        for (uint32_t m = 0; m < layer.header.mip_levels; ++m) {
            subres[static_cast<size_t>(t) * layer.header.mip_levels + m] = {p + off, mip_strides[m]};
            off += mip_sizes[m];
        }
    }

    if (gpu && gpu->device) {
        Diligent::TextureDesc td{};
        td.Name      = "HeightBc4Tiles";
        td.Type      = Diligent::RESOURCE_DIM_TEX_2D_ARRAY;
        td.Width     = layer.header.tile_size;
        td.Height    = layer.header.tile_size;
        td.ArraySize = layer.header.num_tiles;
        td.MipLevels = layer.header.mip_levels;
        td.Format    = Diligent::TEX_FORMAT_BC4_UNORM;
        td.Usage     = Diligent::USAGE_IMMUTABLE;
        td.BindFlags = Diligent::BIND_SHADER_RESOURCE;
        Diligent::TextureData tdata{subres.data(), static_cast<Diligent::Uint32>(subres.size())};
        gpu->device->CreateTexture(td, &tdata, &layer.tiles_tex);

        Diligent::BufferDesc bd{};
        bd.Name              = "HeightBc4Meta";
        bd.Size              = static_cast<Diligent::Uint64>(layer.meta.size()) * sizeof(HeightBc4TileMeta);
        bd.Usage             = Diligent::USAGE_IMMUTABLE;
        bd.BindFlags         = Diligent::BIND_SHADER_RESOURCE;
        bd.Mode              = Diligent::BUFFER_MODE_STRUCTURED;
        bd.ElementByteStride = sizeof(HeightBc4TileMeta);
        Diligent::BufferData bdata{layer.meta.data(), bd.Size};
        gpu->device->CreateBuffer(bd, &bdata, &layer.meta_buf);
    }

    *out = std::move(layer);
    return (!gpu || (out->tiles_tex && out->meta_buf));
}

bool assets_load_heightmap_insets(const AssetStore* store, GpuContext* gpu, const std::string& name_or_path, HeightInsetLayer* out) {
    if (!store || !out) return false;
    std::string full = resolve_path(store->content_root, "maps/cooked", name_or_path, ".hinset");
    FILE* f = std::fopen(full.c_str(), "rb");
    if (!f) {
        std::fprintf(stderr, "assets_load_heightmap_insets: cannot open %s\n", full.c_str());
        return false;
    }

    HeightInsetLayer ins{};
    bool ok = std::fread(&ins.header, sizeof(ins.header), 1, f) == 1 &&
              ins.header.magic == kHeightInsetMagic &&
              ins.header.version == kHeightInsetVersion &&
              ins.header.num_regions >= 1 && ins.header.num_regions <= 16 &&
              ins.header.num_pages >= 1 && ins.header.page_size >= 64 &&
              ins.header.lowpass_size >= 8;

    std::vector<uint16_t> lp_data;
    if (ok) {
        ins.regions.resize(ins.header.num_regions);
        lp_data.resize(static_cast<size_t>(ins.header.num_regions) * ins.header.lowpass_size * ins.header.lowpass_size);
        ins.pages_cpu.resize(static_cast<size_t>(ins.header.num_pages) * ins.header.page_size * ins.header.page_size);
        ok = std::fread(ins.regions.data(), sizeof(HeightInsetRegion), ins.regions.size(), f) == ins.regions.size() &&
             std::fread(lp_data.data(), sizeof(uint16_t), lp_data.size(), f) == lp_data.size() &&
             std::fread(ins.pages_cpu.data(), sizeof(uint16_t), ins.pages_cpu.size(), f) == ins.pages_cpu.size();
    }
    std::fclose(f);
    if (!ok) {
        std::fprintf(stderr, "assets_load_heightmap_insets: invalid hinset %s\n", full.c_str());
        return false;
    }

    if (!gpu || !gpu->device) {
        *out = std::move(ins);
        return true;
    }

    {
        const uint32_t lps = ins.header.lowpass_size;
        std::vector<Diligent::TextureSubResData> lsr(ins.header.num_regions);
        for (uint32_t r = 0; r < ins.header.num_regions; ++r) {
            lsr[r] = {lp_data.data() + static_cast<size_t>(r) * lps * lps, static_cast<Diligent::Uint64>(lps) * sizeof(uint16_t)};
        }
        Diligent::TextureDesc ld{};
        ld.Name      = "HeightInsetLowpass";
        ld.Type      = Diligent::RESOURCE_DIM_TEX_2D_ARRAY;
        ld.Width     = lps;
        ld.Height    = lps;
        ld.ArraySize = ins.header.num_regions;
        ld.MipLevels = 1;
        ld.Format    = Diligent::TEX_FORMAT_R16_UNORM;
        ld.Usage     = Diligent::USAGE_IMMUTABLE;
        ld.BindFlags = Diligent::BIND_SHADER_RESOURCE;
        Diligent::TextureData td{lsr.data(), static_cast<Diligent::Uint32>(lsr.size())};
        gpu->device->CreateTexture(ld, &td, &ins.lowpass_tex);
    }

    const uint32_t ps     = ins.header.page_size;
    const uint32_t slices = ins.header.num_pages;
    uint32_t mips = 1;
    for (uint32_t d = ps; d > 32 && mips < 8; d >>= 1) ++mips;
    ins.page_mips = mips;

    std::vector<std::vector<uint16_t>>       mip_bufs(static_cast<size_t>(slices) * mips);
    std::vector<Diligent::TextureSubResData> subres(static_cast<size_t>(slices) * mips);
    for (uint32_t s = 0; s < slices; ++s) {
        size_t base = static_cast<size_t>(s) * mips;
        const uint16_t* prev = ins.pages_cpu.data() + static_cast<size_t>(s) * ps * ps;
        subres[base] = {prev, static_cast<Diligent::Uint64>(ps) * sizeof(uint16_t)};
        uint32_t pw = ps;
        for (uint32_t m = 1; m < mips; ++m) {
            uint32_t cw = std::max(1u, pw >> 1);
            auto& buf = mip_bufs[base + m];
            buf.resize(static_cast<size_t>(cw) * cw);
            uint16_t* dst = buf.data();
            for (uint32_t y = 0; y < cw; ++y) {
                uint32_t y0 = std::min(y * 2, pw - 1), y1 = std::min(y * 2 + 1, pw - 1);
                for (uint32_t x = 0; x < cw; ++x) {
                    uint32_t x0 = std::min(x * 2, pw - 1), x1 = std::min(x * 2 + 1, pw - 1);
                    uint32_t sum = static_cast<uint32_t>(prev[static_cast<size_t>(y0) * pw + x0])
                                 + static_cast<uint32_t>(prev[static_cast<size_t>(y0) * pw + x1])
                                 + static_cast<uint32_t>(prev[static_cast<size_t>(y1) * pw + x0])
                                 + static_cast<uint32_t>(prev[static_cast<size_t>(y1) * pw + x1]);
                    dst[static_cast<size_t>(y) * cw + x] = static_cast<uint16_t>((sum + 2u) >> 2);
                }
            }
            subres[base + m] = {dst, static_cast<Diligent::Uint64>(cw) * sizeof(uint16_t)};
            prev = dst;
            pw   = cw;
        }
    }

    Diligent::TextureDesc pd{};
    pd.Name      = "HeightInsetPages";
    pd.Type      = Diligent::RESOURCE_DIM_TEX_2D_ARRAY;
    pd.Width     = ps;
    pd.Height    = ps;
    pd.ArraySize = slices;
    pd.MipLevels = mips;
    pd.Format    = Diligent::TEX_FORMAT_R16_UNORM;
    pd.Usage     = Diligent::USAGE_IMMUTABLE;
    pd.BindFlags = Diligent::BIND_SHADER_RESOURCE;
    Diligent::TextureData td{subres.data(), static_cast<Diligent::Uint32>(subres.size())};
    gpu->device->CreateTexture(pd, &td, &ins.pages_tex);

    *out = std::move(ins);
    return out->pages_tex && out->lowpass_tex;
}

bool assets_load_icon_atlas(const AssetStore* store, GpuContext* gpu, const std::string& name_or_path, float px_range, IconAtlasAsset* out) {
    if (!store || !gpu || !out) return false;
    std::string full = resolve_path(store->content_root, "icons/cooked", name_or_path, ".png");
    int w = 0, h = 0, ch = 0;
    uint8_t* px = stbi_load(full.c_str(), &w, &h, &ch, 4);
    if (!px) return false;
    // MTSDF atlas must stay linear RGBA8_UNORM without mipmaps
    out->tex      = gpu_upload_rgba_texture(gpu, "IconAtlas", static_cast<uint32_t>(w), static_cast<uint32_t>(h), px, Diligent::TEX_FORMAT_RGBA8_UNORM, false);
    out->width    = static_cast<uint32_t>(w);
    out->height   = static_cast<uint32_t>(h);
    out->px_range = px_range;
    stbi_image_free(px);
    return out->tex != nullptr;
}

double heightmap_sample_m(const HeightMapAsset* map, double wx, double wz) {
    if (!map || map->samples.empty() || map->header.width < 2 || map->header.height < 2) return 0.0;

    double inset_y = 0.0;
    if (sample_insets_m(map->insets, wx, wz, &inset_y)) return inset_y;

    const auto& hdr = map->header;
    double u  = std::clamp((wx + hdr.world_width_m * 0.5) / hdr.world_width_m, 0.0, 1.0);
    double v  = std::clamp((wz + hdr.world_depth_m * 0.5) / hdr.world_depth_m, 0.0, 1.0);
    double gx = u * static_cast<double>(hdr.width  - 1);
    double gz = v * static_cast<double>(hdr.height - 1);
    uint32_t x0 = std::min(static_cast<uint32_t>(gx), hdr.width  - 1);
    uint32_t z0 = std::min(static_cast<uint32_t>(gz), hdr.height - 1);
    uint32_t x1 = std::min(x0 + 1, hdr.width  - 1);
    uint32_t z1 = std::min(z0 + 1, hdr.height - 1);
    double fx = gx - x0;
    double fz = gz - z0;

    auto to_m = [&](uint16_t s) {
        return hdr.height_min_m + (static_cast<double>(s) / 65535.0) * (hdr.height_max_m - hdr.height_min_m);
    };
    double h00 = to_m(map->samples[static_cast<size_t>(z0) * hdr.width + x0]);
    double h10 = to_m(map->samples[static_cast<size_t>(z0) * hdr.width + x1]);
    double h01 = to_m(map->samples[static_cast<size_t>(z1) * hdr.width + x0]);
    double h11 = to_m(map->samples[static_cast<size_t>(z1) * hdr.width + x1]);
    double base_y = (h00 + (h10 - h00) * fx) * (1.0 - fz) + (h01 + (h11 - h01) * fx) * fz;
    return base_y + sample_bc4_residual_m(map->bc4, u, v);
}

} // namespace rts
