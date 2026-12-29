#include "mesh_format.h"
using namespace rts;

#include "meshoptimizer.h"
#define CLUSTERLOD_IMPLEMENTATION
#include "clusterlod.h"
#include "ufbx.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

struct Vec3 {
    float x, y, z;
};

static Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static Vec3 normalize(Vec3 v) {
    float len = std::sqrt(dot(v, v));
    return len > 1e-8f ? v * (1.0f / len) : Vec3{0.0f, 1.0f, 0.0f};
}

static void compute_tangents(std::vector<Vertex>& verts, const std::vector<uint32_t>& indices) {
    std::vector<Vec3> tan1(verts.size(), {0, 0, 0});
    std::vector<Vec3> tan2(verts.size(), {0, 0, 0});

    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        uint32_t i0 = indices[i], i1 = indices[i + 1], i2 = indices[i + 2];
        Vec3 p0{verts[i0].pos[0], verts[i0].pos[1], verts[i0].pos[2]};
        Vec3 p1{verts[i1].pos[0], verts[i1].pos[1], verts[i1].pos[2]};
        Vec3 p2{verts[i2].pos[0], verts[i2].pos[1], verts[i2].pos[2]};
        float u0 = verts[i0].uv[0], v0 = verts[i0].uv[1];
        float u1 = verts[i1].uv[0], v1 = verts[i1].uv[1];
        float u2 = verts[i2].uv[0], v2 = verts[i2].uv[1];

        Vec3 e1 = p1 - p0;
        Vec3 e2 = p2 - p0;
        float du1 = u1 - u0, dv1 = v1 - v0;
        float du2 = u2 - u0, dv2 = v2 - v0;
        float det = du1 * dv2 - du2 * dv1;
        if (std::fabs(det) < 1e-10f) continue;

        float r = 1.0f / det;
        Vec3 t = (e1 * dv2 - e2 * dv1) * r;
        Vec3 b = (e2 * du1 - e1 * du2) * r;

        tan1[i0] = tan1[i0] + t; tan1[i1] = tan1[i1] + t; tan1[i2] = tan1[i2] + t;
        tan2[i0] = tan2[i0] + b; tan2[i1] = tan2[i1] + b; tan2[i2] = tan2[i2] + b;
    }

    for (size_t i = 0; i < verts.size(); ++i) {
        Vec3 n = normalize({verts[i].normal[0], verts[i].normal[1], verts[i].normal[2]});
        Vec3 t = tan1[i] - n * dot(n, tan1[i]);
        float len = std::sqrt(dot(t, t));
        if (len < 1e-6f) {
            Vec3 up = std::fabs(n.y) < 0.999f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
            t = normalize(cross(up, n));
        } else {
            t = t * (1.0f / len);
        }
        float w = dot(cross(n, t), tan2[i]) < 0.0f ? -1.0f : 1.0f;
        verts[i].tangent[0] = t.x;
        verts[i].tangent[1] = t.y;
        verts[i].tangent[2] = t.z;
        verts[i].tangent[3] = w;
    }
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: cook <input.fbx> <output.mesh>\n");
        return 1;
    }

    ufbx_load_opts opts{};
    opts.target_axes = ufbx_axes_right_handed_y_up;
    opts.target_unit_meters = 1.0f;
    opts.generate_missing_normals = true;

    ufbx_error err{};
    ufbx_scene* scene = ufbx_load_file(argv[1], &opts, &err);
    if (!scene) {
        std::fprintf(stderr, "ufbx_load_file failed: %s\n", err.description.data);
        return 1;
    }

    std::vector<std::string> material_order;
    std::unordered_map<std::string, std::vector<Vertex>> groups;
    std::vector<MeshSocket> sockets;
    std::vector<uint32_t> tri_indices;

    for (size_t ni = 0; ni < scene->nodes.count; ++ni) {
        ufbx_node* node = scene->nodes.data[ni];
        if (!node->mesh) {
            if (!node->is_root && node->name.length >= 5) {
                std::string n(node->name.data, node->name.length);
                std::string lower = n;
                for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (lower.rfind("sock_", 0) == 0 || lower.rfind("fx_", 0) == 0) {
                    ufbx_transform t = ufbx_matrix_to_transform(&node->node_to_world);
                    MeshSocket s{};
                    std::strncpy(s.name, n.c_str(), sizeof(s.name) - 1);
                    s.pos[0] = (float)t.translation.x; s.pos[1] = (float)t.translation.y; s.pos[2] = (float)t.translation.z;
                    s.rot[0] = (float)t.rotation.x;    s.rot[1] = (float)t.rotation.y;    s.rot[2] = (float)t.rotation.z; s.rot[3] = (float)t.rotation.w;
                    s.scale[0] = (float)t.scale.x;     s.scale[1] = (float)t.scale.y;     s.scale[2] = (float)t.scale.z;
                    sockets.push_back(s);
                }
            }
            continue;
        }

        ufbx_mesh* mesh = node->mesh;
        ufbx_matrix xform = node->geometry_to_world;
        ufbx_matrix norm_xform = ufbx_matrix_for_normals(&xform);

        for (size_t pi = 0; pi < mesh->material_parts.count; ++pi) {
            ufbx_mesh_part part = mesh->material_parts.data[pi];
            if (part.num_triangles == 0) continue;

            std::string mat_name = "default";
            if (part.index < mesh->materials.count && mesh->materials.data[part.index]) {
                ufbx_material* m = mesh->materials.data[part.index];
                if (m->name.length > 0) mat_name.assign(m->name.data, m->name.length);
            }
            if (groups.find(mat_name) == groups.end()) {
                material_order.push_back(mat_name);
            }
            auto& dst = groups[mat_name];

            for (size_t fi = 0; fi < part.face_indices.count; ++fi) {
                ufbx_face face = mesh->faces.data[part.face_indices.data[fi]];
                uint32_t num_tris = face.num_indices >= 3 ? face.num_indices - 2 : 0;
                tri_indices.resize(num_tris * 3);
                uint32_t out_tris = ufbx_triangulate_face(tri_indices.data(), tri_indices.size(), mesh, face);

                for (uint32_t ti = 0; ti < out_tris * 3; ++ti) {
                    uint32_t idx = tri_indices[ti];
                    ufbx_vec3 p = ufbx_transform_position(&xform, ufbx_get_vertex_vec3(&mesh->vertex_position, idx));
                    ufbx_vec3 n = mesh->vertex_normal.exists
                        ? ufbx_transform_direction(&norm_xform, ufbx_get_vertex_vec3(&mesh->vertex_normal, idx))
                        : ufbx_vec3{{{0, 1, 0}}};
                    Vec3 nn = normalize({(float)n.x, (float)n.y, (float)n.z});
                    ufbx_vec2 uv = mesh->vertex_uv.exists
                        ? ufbx_get_vertex_vec2(&mesh->vertex_uv, idx)
                        : ufbx_vec2{{{0, 0}}};

                    Vertex v{};
                    v.pos[0] = (float)p.x; v.pos[1] = (float)p.y; v.pos[2] = (float)p.z;
                    v.normal[0] = nn.x;    v.normal[1] = nn.y;    v.normal[2] = nn.z;
                    v.uv[0] = (float)uv.x;
                    v.uv[1] = 1.0f - (float)uv.y; // Flip V from FBX bottom-left to GPU top-left
                    dst.push_back(v);
                }
            }
        }
    }

    std::vector<Vertex>           all_vertices;
    std::vector<uint32_t>         all_indices;
    std::vector<Submesh>          submeshes;
    std::vector<MeshClusterGroup> clod_groups;
    std::vector<MeshCluster>      clod_clusters;
    uint32_t                  base_triangles = 0;

    for (const auto& mat_name : material_order) {
        const auto& raw = groups[mat_name];
        if (raw.empty()) continue;

        std::vector<uint32_t> remap(raw.size());
        size_t unique_count = meshopt_generateVertexRemap(remap.data(), nullptr, raw.size(), raw.data(), raw.size(), sizeof(Vertex));

        std::vector<Vertex> verts(unique_count);
        std::vector<uint32_t> inds(raw.size());
        meshopt_remapVertexBuffer(verts.data(), raw.data(), raw.size(), sizeof(Vertex), remap.data());
        meshopt_remapIndexBuffer(inds.data(), nullptr, raw.size(), remap.data());

        compute_tangents(verts, inds);

        meshopt_optimizeVertexCache(inds.data(), inds.data(), inds.size(), verts.size());
        meshopt_optimizeOverdraw(inds.data(), inds.data(), inds.size(), &verts[0].pos[0], verts.size(), sizeof(Vertex), 1.05f);
        size_t fetched = meshopt_optimizeVertexFetch(verts.data(), inds.data(), inds.size(), verts.data(), verts.size(), sizeof(Vertex));
        verts.resize(fetched);

        uint32_t submesh_idx = static_cast<uint32_t>(submeshes.size());
        uint32_t base_vertex = static_cast<uint32_t>(all_vertices.size());
        all_vertices.insert(all_vertices.end(), verts.begin(), verts.end());

        Submesh sm{};
        sm.index_offset = static_cast<uint32_t>(all_indices.size());
        sm.index_count  = static_cast<uint32_t>(inds.size());
        std::strncpy(sm.material, mat_name.c_str(), sizeof(sm.material) - 1);
        submeshes.push_back(sm);
        base_triangles += static_cast<uint32_t>(inds.size() / 3);

        // Strict topology/UV-preserving simplification first; sloppy fallback only at extreme distance (high error cost)
        clodConfig cfg = clodDefaultConfig(64);
        cfg.partition_size               = 8;
        cfg.simplify_permissive          = false;
        cfg.simplify_fallback_permissive = false;
        cfg.simplify_fallback_sloppy     = true;
        cfg.simplify_error_factor_sloppy = 25.0f;

        // Strongly weight UVs so trimsheet islands stay intact across LOD transitions
        const float attr_weights[5] = {0.5f, 0.5f, 0.5f, 8.0f, 8.0f};
        clodMesh cmesh{};
        cmesh.indices                  = inds.data();
        cmesh.index_count              = inds.size();
        cmesh.vertex_count             = verts.size();
        cmesh.vertex_positions         = &verts[0].pos[0];
        cmesh.vertex_positions_stride  = sizeof(Vertex);
        cmesh.vertex_attributes        = &verts[0].normal[0];
        cmesh.vertex_attributes_stride = sizeof(Vertex);
        cmesh.attribute_weights        = attr_weights;
        cmesh.attribute_count          = 5;
        cmesh.attribute_protect_mask   = (1u << 3) | (1u << 4);

        int group_base = static_cast<int>(clod_groups.size());
        clodBuild(cfg, cmesh, [&](clodGroup grp, const clodCluster* clusters, size_t count) -> int {
            int gid = static_cast<int>(clod_groups.size());
            MeshClusterGroup cg{};
            cg.depth     = grp.depth;
            cg.center[0] = grp.simplified.center[0];
            cg.center[1] = grp.simplified.center[1];
            cg.center[2] = grp.simplified.center[2];
            cg.radius    = grp.simplified.radius;
            cg.error     = grp.simplified.error;
            clod_groups.push_back(cg);

            for (size_t ci = 0; ci < count; ++ci) {
                const clodCluster& c = clusters[ci];
                MeshCluster out{};
                out.index_offset     = static_cast<uint32_t>(all_indices.size());
                out.index_count      = static_cast<uint32_t>(c.index_count);
                out.group_id         = gid;
                out.refined_group_id = (c.refined >= 0) ? (group_base + c.refined) : -1;
                out.depth            = grp.depth;
                out.submesh_index    = submesh_idx;
                out.center[0]        = c.bounds.center[0];
                out.center[1]        = c.bounds.center[1];
                out.center[2]        = c.bounds.center[2];
                out.radius           = c.bounds.radius;
                clod_clusters.push_back(out);

                for (size_t k = 0; k < c.index_count; ++k) {
                    all_indices.push_back(base_vertex + c.indices[k]);
                }
            }
            return gid - group_base;
        });
    }

    ufbx_free_scene(scene);

    float bmin[3] = { std::numeric_limits<float>::max(),  std::numeric_limits<float>::max(),  std::numeric_limits<float>::max()};
    float bmax[3] = {-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
    for (const auto& v : all_vertices) {
        for (int k = 0; k < 3; ++k) {
            bmin[k] = std::min(bmin[k], v.pos[k]);
            bmax[k] = std::max(bmax[k], v.pos[k]);
        }
    }

    MeshHeader header{};
    header.magic          = kMeshMagic;
    header.version        = kMeshVersion;
    header.vertex_count   = static_cast<uint32_t>(all_vertices.size());
    header.index_count    = static_cast<uint32_t>(all_indices.size());
    header.submesh_count  = static_cast<uint32_t>(submeshes.size());
    header.socket_count   = static_cast<uint32_t>(sockets.size());
    header.group_count    = static_cast<uint32_t>(clod_groups.size());
    header.cluster_count  = static_cast<uint32_t>(clod_clusters.size());
    header.base_triangles = base_triangles;
    std::memcpy(header.bounds_min, bmin, sizeof(bmin));
    std::memcpy(header.bounds_max, bmax, sizeof(bmax));

    FILE* f = std::fopen(argv[2], "wb");
    if (!f) {
        std::fprintf(stderr, "failed to open output: %s\n", argv[2]);
        return 1;
    }
    std::fwrite(&header, sizeof(header), 1, f);
    std::fwrite(submeshes.data(), sizeof(Submesh), submeshes.size(), f);
    std::fwrite(sockets.data(), sizeof(MeshSocket), sockets.size(), f);
    std::fwrite(clod_groups.data(), sizeof(MeshClusterGroup), clod_groups.size(), f);
    std::fwrite(clod_clusters.data(), sizeof(MeshCluster), clod_clusters.size(), f);
    std::fwrite(all_vertices.data(), sizeof(Vertex), all_vertices.size(), f);
    std::fwrite(all_indices.data(), sizeof(uint32_t), all_indices.size(), f);
    std::fclose(f);

    int max_depth = 0;
    for (const auto& g : clod_groups) max_depth = std::max(max_depth, g.depth);
    std::printf("cooked %s -> %s (%u verts, %u base tris, %u sockets, %u CLOD clusters across %d LOD levels, %u groups)\n",
        argv[1], argv[2],
        header.vertex_count, header.base_triangles, header.socket_count, header.cluster_count, max_depth + 1, header.group_count);
    for (int d = 0; d <= max_depth; ++d) {
        uint32_t c_cnt = 0, t_cnt = 0;
        for (const auto& c : clod_clusters) {
            if (c.depth == d) { c_cnt++; t_cnt += c.index_count / 3; }
        }
        std::printf("  LOD %d: %u clusters, %u tris\n", d, c_cnt, t_cnt);
    }
    return 0;
}
