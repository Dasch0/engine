#pragma once

#include <cstdint>

namespace rts {

inline constexpr uint32_t kMeshMagic   = 0x48534D54; // "TMSH"
inline constexpr uint32_t kMeshVersion = 3;

struct Vertex {
    float pos[3];
    float normal[3];
    float uv[2];
    float tangent[4]; // xyz = tangent, w = bitangent sign (+1 / -1)
};

struct Submesh {
    uint32_t index_offset;
    uint32_t index_count;
    char     material[64];
};

struct MeshSocket {
    char  name[64];
    float pos[3];
    float rot[4];
    float scale[3];
};

struct MeshClusterGroup {
    int32_t depth;
    float   center[3];
    float   radius;
    float   error; // FLT_MAX for root groups
};

struct MeshCluster {
    uint32_t index_offset;
    uint32_t index_count;
    int32_t  group_id;
    int32_t  refined_group_id; // -1 for LOD 0 leaf clusters
    int32_t  depth;
    uint32_t submesh_index;
    float    center[3];
    float    radius;
};

struct MeshHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t vertex_count;
    uint32_t index_count;
    uint32_t submesh_count;
    uint32_t socket_count;
    uint32_t group_count;
    uint32_t cluster_count;
    uint32_t base_triangles;
    float    bounds_min[3];
    float    bounds_max[3];
};

} // namespace rts
