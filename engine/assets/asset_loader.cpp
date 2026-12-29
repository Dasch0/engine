#include "assets/asset_loader.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <algorithm>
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

bool assets_load_heightmap(const AssetStore* store, GpuContext* gpu, const std::string& name_or_path, HeightMapAsset* out) {
    if (!store || !gpu || !out) return false;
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

    Diligent::TextureDesc d;
    d.Name      = "Heightmap";
    d.Type      = Diligent::RESOURCE_DIM_TEX_2D;
    d.Width     = hm.header.width;
    d.Height    = hm.header.height;
    d.Format    = Diligent::TEX_FORMAT_R16_UNORM;
    d.MipLevels = 1;
    d.BindFlags = Diligent::BIND_SHADER_RESOURCE;
    Diligent::TextureSubResData sr{hm.samples.data(), static_cast<Diligent::Uint64>(hm.header.width) * sizeof(uint16_t)};
    Diligent::TextureData td{&sr, 1};
    gpu->device->CreateTexture(d, &td, &hm.gpu_tex);

    *out = std::move(hm);
    return out->gpu_tex != nullptr;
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
    double hx0 = h00 + (h10 - h00) * fx;
    double hx1 = h01 + (h11 - h01) * fx;
    return hx0 + (hx1 - hx0) * fz;
}

} // namespace rts
