#pragma once

#include "assets/heightmap_format.h"
#include "assets/mesh_format.h"
#include "core/gpu.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace rts {

struct MeshAsset {
    MeshHeader                    header{};
    std::vector<Submesh>          submeshes;
    std::vector<MeshSocket>       sockets;
    std::vector<MeshClusterGroup> groups;
    std::vector<MeshCluster>      clusters;
    std::vector<Vertex>           vertices;
    std::vector<uint32_t>         indices;

    Diligent::RefCntAutoPtr<Diligent::IBuffer> vb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer> ib;
};

struct TrimsheetAsset {
    std::string name;
    Diligent::RefCntAutoPtr<Diligent::ITexture> albedo_alpha;
    Diligent::RefCntAutoPtr<Diligent::ITexture> normal;
    Diligent::RefCntAutoPtr<Diligent::ITexture> metal_rough;
    Diligent::RefCntAutoPtr<Diligent::ITexture> emissive;
};

struct HeightBc4Layer {
    HeightBc4Header                             header{};
    std::vector<HeightBc4TileMeta>              meta;
    std::vector<uint8_t>                        mip0_cpu; // Mip 0 BC4 blocks kept for O(1) CPU height queries
    size_t                                      mip0_tile_bytes = 0;
    Diligent::RefCntAutoPtr<Diligent::ITexture> tiles_tex;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>  meta_buf;
};

struct HeightInsetLayer {
    HeightInsetHeader                           header{};
    std::vector<HeightInsetRegion>              regions;
    std::vector<uint16_t>                       pages_cpu;
    uint32_t                                    page_mips = 1;
    Diligent::RefCntAutoPtr<Diligent::ITexture> pages_tex;
    Diligent::RefCntAutoPtr<Diligent::ITexture> lowpass_tex;
};

struct HeightMapAsset {
    HeightMapHeader                             header{};
    std::vector<uint16_t>                       samples;
    Diligent::RefCntAutoPtr<Diligent::ITexture> gpu_tex;
    HeightBc4Layer                              bc4;
    HeightInsetLayer                            insets;
};

struct IconAtlasAsset {
    Diligent::RefCntAutoPtr<Diligent::ITexture> tex;
    uint32_t width    = 1;
    uint32_t height   = 1;
    float    px_range = 8.0f;
};

struct AssetStore {
    std::string content_root;
    std::vector<MeshAsset>                     meshes;
    std::vector<TrimsheetAsset>                trimsheets;
    std::unordered_map<std::string, uint32_t>  mesh_lookup;
    std::unordered_map<std::string, uint32_t>  trimsheet_lookup;
};

void assets_init(AssetStore* store, const std::string& content_root);
void assets_shutdown(AssetStore* store);

uint32_t assets_load_mesh(AssetStore* store, GpuContext* gpu, const std::string& name_or_path, bool force_reload = false);
uint32_t assets_create_sphere_mesh(AssetStore* store, GpuContext* gpu, const std::string& name, float radius = 4.0f, uint32_t rings = 16, uint32_t sectors = 24);
uint32_t assets_load_trimsheet(AssetStore* store, GpuContext* gpu, const std::string& name_or_dir, bool force_reload = false);

std::vector<std::string> assets_list_cooked_meshes(const AssetStore* store);
std::vector<std::string> assets_list_trimsheets(const AssetStore* store);
std::vector<std::string> assets_list_maps(const AssetStore* store);

bool assets_load_heightmap(const AssetStore* store, GpuContext* gpu, const std::string& name_or_path, HeightMapAsset* out);
bool assets_load_heightmap_bc4(const AssetStore* store, GpuContext* gpu, const std::string& name_or_path, HeightBc4Layer* out);
bool assets_load_heightmap_insets(const AssetStore* store, GpuContext* gpu, const std::string& name_or_path, HeightInsetLayer* out);
bool assets_load_icon_atlas(const AssetStore* store, GpuContext* gpu, const std::string& name_or_path, float px_range, IconAtlasAsset* out);

double heightmap_sample_m(const HeightMapAsset* map, double wx, double wz);

} // namespace rts
