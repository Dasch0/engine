#include "editor/model_viewer.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace rts {

using namespace Diligent;

namespace {

float3 quat_rotate(float4 q, float3 v) {
    float3 u{q.x, q.y, q.z};
    float  s = q.w;
    return 2.0f * dot(u, v) * u
         + (s * s - dot(u, u)) * v
         + 2.0f * s * cross(u, v);
}

void draw_wire_box(LineBatch* lb, float3 bmin, float3 bmax, float3 eye, float4 col) {
    float3 c[8];
    for (int i = 0; i < 8; ++i) {
        float3 p{
            (i & 1) ? bmax.x : bmin.x,
            (i & 2) ? bmax.y : bmin.y,
            (i & 4) ? bmax.z : bmin.z
        };
        c[i] = p - eye;
    }
    static constexpr int kEdges[12][2] = {
        {0,1},{1,3},{3,2},{2,0},
        {4,5},{5,7},{7,6},{6,4},
        {0,4},{1,5},{2,6},{3,7}
    };
    for (const auto& e : kEdges) {
        lines_line_3d(lb, c[e[0]], c[e[1]], 1.25f, col, col, true, true, 0.25f);
    }
}

} // namespace

void model_viewer_refresh_lists(ModelViewer* mv, const AssetStore* assets) {
    if (!mv || !assets) return;
    mv->mesh_files = assets_list_cooked_meshes(assets);
    mv->trim_dirs  = assets_list_trimsheets(assets);

    mv->selected_mesh_idx = -1;
    for (size_t i = 0; i < mv->mesh_files.size(); ++i) {
        if (mv->mesh_files[i] == mv->loaded_mesh_name) {
            mv->selected_mesh_idx = static_cast<int>(i);
            break;
        }
    }
    mv->selected_trim_idx = -1;
    for (size_t i = 0; i < mv->trim_dirs.size(); ++i) {
        if (mv->trim_dirs[i] == mv->loaded_trim_name) {
            mv->selected_trim_idx = static_cast<int>(i);
            break;
        }
    }
}

bool model_viewer_load_mesh(
    ModelViewer* mv, AssetStore* assets, GpuContext* gpu,
    const std::string& name_or_path, bool force_reload)
{
    if (!mv || !assets || !gpu || name_or_path.empty()) return false;
    uint32_t id = assets_load_mesh(assets, gpu, name_or_path, force_reload);
    if (id == UINT32_MAX || id >= assets->meshes.size()) return false;

    mv->mesh_id          = id;
    mv->loaded_mesh_name = name_or_path;
    mv->selected_socket  = -1;
    mv->socket_fx_enabled.assign(assets->meshes[id].sockets.size(), 0);

    std::string base = std::filesystem::path(name_or_path).filename().string();
    mv->selected_mesh_idx = -1;
    for (size_t i = 0; i < mv->mesh_files.size(); ++i) {
        if (mv->mesh_files[i] == name_or_path || mv->mesh_files[i] == base) {
            mv->selected_mesh_idx = static_cast<int>(i);
            break;
        }
    }

    if (!force_reload) model_viewer_frame(mv, assets);
    return true;
}

bool model_viewer_load_trimsheet(
    ModelViewer* mv, AssetStore* assets, GpuContext* gpu, Renderer* renderer,
    const std::string& name_or_dir, bool force_reload)
{
    if (!mv || !assets || !gpu || name_or_dir.empty()) return false;
    uint32_t id = assets_load_trimsheet(assets, gpu, name_or_dir, force_reload);
    if (id == UINT32_MAX) return false;

    mv->trimsheet_id     = id;
    mv->loaded_trim_name = name_or_dir;
    if (force_reload && renderer) renderer_invalidate_materials(renderer);

    mv->selected_trim_idx = -1;
    for (size_t i = 0; i < mv->trim_dirs.size(); ++i) {
        if (mv->trim_dirs[i] == name_or_dir) {
            mv->selected_trim_idx = static_cast<int>(i);
            break;
        }
    }
    return true;
}

void model_viewer_frame(ModelViewer* mv, const AssetStore* assets) {
    if (!mv || !assets || mv->mesh_id >= assets->meshes.size()) return;
    const MeshHeader& h = assets->meshes[mv->mesh_id].header;
    mv->camera.frame_bounds(h.bounds_min, h.bounds_max);
}

void model_viewer_focus_socket(ModelViewer* mv, const AssetStore* assets, int socket_idx) {
    if (!mv || !assets || mv->mesh_id >= assets->meshes.size()) return;
    const auto& sockets = assets->meshes[mv->mesh_id].sockets;
    if (socket_idx < 0 || static_cast<size_t>(socket_idx) >= sockets.size()) return;

    mv->selected_socket = socket_idx;
    const MeshSocket& s = sockets[static_cast<size_t>(socket_idx)];
    mv->camera.focus_point(float3{s.pos[0], s.pos[1], s.pos[2]}, std::max(mv->camera.radius * 0.45f, 8.0f));
}

void model_viewer_toggle_socket_fx(ModelViewer* mv, int socket_idx) {
    if (!mv || socket_idx < 0 || static_cast<size_t>(socket_idx) >= mv->socket_fx_enabled.size()) return;
    mv->socket_fx_enabled[static_cast<size_t>(socket_idx)] ^= 1u;
}

void model_viewer_build_scene(const ModelViewer* mv, const AssetStore* assets, ExtractedScene* out) {
    if (!out) return;
    out->models.clear();
    out->volumes.clear();
    if (!mv || !assets || mv->mesh_id >= assets->meshes.size()) return;

    float3 eye  = mv->camera.eye_pos();
    float3 prel = float3{0.0f, 0.0f, 0.0f} - eye;

    RenderModelInstance inst{};
    inst.mesh_id      = mv->mesh_id;
    inst.trimsheet_id = mv->trimsheet_id;
    inst.pos_rel      = prel;
    inst.model_rel    = mat_trs(prel, {0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 1.0f});
    out->models.push_back(inst);

    const MeshAsset& mesh = assets->meshes[mv->mesh_id];
    float fx_len = std::max(mv->camera.radius * 0.45f, 6.0f);
    float fx_rad = std::max(mv->camera.radius * 0.10f, 1.4f);

    for (size_t i = 0; i < mesh.sockets.size() && i < mv->socket_fx_enabled.size(); ++i) {
        if (!mv->socket_fx_enabled[i]) continue;
        const MeshSocket& s = mesh.sockets[i];
        float4 sq{s.rot[0], s.rot[1], s.rot[2], s.rot[3]};
        float3 pos = float3{s.pos[0], s.pos[1], s.pos[2]} - eye;
        float3 dir = normalize(quat_rotate(sq, float3{0.0f, 0.0f, 1.0f}));

        RenderVolumeCone cone{};
        cone.origin_rel      = pos;
        cone.dir             = dir;
        cone.length          = fx_len;
        cone.radius_end      = fx_rad;
        cone.color_intensity = {0.32f, 0.78f, 1.0f, 2.2f};
        cone.fresnel_pow     = 2.2f;
        cone.axial_pow       = 2.4f;
        cone.shadow_density  = 0.40f;
        out->volumes.push_back(cone);
    }
}

void model_viewer_draw_overlays(const ModelViewer* mv, const AssetStore* assets, LineBatch* lb) {
    if (!mv || !assets || !lb) return;

    float3 eye = mv->camera.eye_pos();

    if (mv->show_grid) {
        float y_floor = 0.0f;
        float extent  = 100.0f;
        float step    = 10.0f;
        if (mv->mesh_id < assets->meshes.size()) {
            const MeshHeader& h = assets->meshes[mv->mesh_id].header;
            y_floor = h.bounds_min[1];
            float span = std::max({h.bounds_max[0] - h.bounds_min[0], h.bounds_max[2] - h.bounds_min[2], 20.0f});
            step   = (span > 200.0f) ? 25.0f : (span > 40.0f ? 10.0f : 2.0f);
            extent = std::ceil((span * 1.4f) / step) * step;
        }
        float4 minor_c = lines_color_hex(0x475569, 0.35f);
        float4 major_c = lines_color_hex(0x94A3B8, 0.55f);
        int    half_n  = std::clamp(static_cast<int>(extent / step), 4, 24);
        float  half_m  = static_cast<float>(half_n) * step;

        for (int i = -half_n; i <= half_n; ++i) {
            float  p   = static_cast<float>(i) * step;
            bool   maj = (i == 0 || (i % 5) == 0);
            float4 col = maj ? major_c : minor_c;
            float  w   = maj ? 1.25f : 0.9f;
            lines_line_3d(lb, float3{-half_m, y_floor, p} - eye, float3{half_m, y_floor, p} - eye, w, col, col, false, true, 0.0f);
            lines_line_3d(lb, float3{p, y_floor, -half_m} - eye, float3{p, y_floor, half_m} - eye, w, col, col, false, true, 0.0f);
        }

        float axis_len = step * 1.5f;
        float3 o = float3{0.0f, y_floor, 0.0f} - eye;
        lines_line_3d(lb, o, o + float3{axis_len, 0.0f, 0.0f}, 2.0f, lines_color_hex(0xEF4444, 0.9f), lines_color_hex(0xEF4444, 0.9f));
        lines_line_3d(lb, o, o + float3{0.0f, axis_len, 0.0f}, 2.0f, lines_color_hex(0x22C55E, 0.9f), lines_color_hex(0x22C55E, 0.9f));
        lines_line_3d(lb, o, o + float3{0.0f, 0.0f, axis_len}, 2.0f, lines_color_hex(0x3B82F6, 0.9f), lines_color_hex(0x3B82F6, 0.9f));
    }

    if (mv->mesh_id >= assets->meshes.size()) return;
    const MeshAsset& mesh = assets->meshes[mv->mesh_id];

    if (mv->show_bounds) {
        float3 bmin{mesh.header.bounds_min[0], mesh.header.bounds_min[1], mesh.header.bounds_min[2]};
        float3 bmax{mesh.header.bounds_max[0], mesh.header.bounds_max[1], mesh.header.bounds_max[2]};
        draw_wire_box(lb, bmin, bmax, eye, lines_color_hex(0x38BDF8, 0.65f));
    }

    if (mv->show_sockets && !mesh.sockets.empty()) {
        float base_len = std::max(mv->camera.radius * 0.09f, 1.0f);

        for (size_t i = 0; i < mesh.sockets.size(); ++i) {
            const MeshSocket& s = mesh.sockets[i];
            bool selected = (static_cast<int>(i) == mv->selected_socket);
            bool has_fx   = (i < mv->socket_fx_enabled.size() && mv->socket_fx_enabled[i] != 0);

            float4 sq{s.rot[0], s.rot[1], s.rot[2], s.rot[3]};
            float3 pos = float3{s.pos[0], s.pos[1], s.pos[2]} - eye;
            float3 ax  = normalize(quat_rotate(sq, float3{1.0f, 0.0f, 0.0f}));
            float3 ay  = normalize(quat_rotate(sq, float3{0.0f, 1.0f, 0.0f}));
            float3 az  = normalize(quat_rotate(sq, float3{0.0f, 0.0f, 1.0f}));

            float  len = selected ? (base_len * 1.6f) : base_len;
            float  th  = selected ? 2.4f : 1.5f;
            float4 c_r = lines_color_hex(0xF87171, selected ? 1.0f : 0.75f);
            float4 c_g = lines_color_hex(0x4ADE80, selected ? 1.0f : 0.75f);
            float4 c_b = lines_color_hex(selected ? 0xFBBF24 : 0x38BDF8, selected ? 1.0f : 0.85f);

            // Socket local axes (Z = socket forward direction, shown extended)
            lines_line_3d(lb, pos, pos + ax * (len * 0.7f), th, c_r, c_r, true, true, 0.45f);
            lines_line_3d(lb, pos, pos + ay * (len * 0.7f), th, c_g, c_g, true, true, 0.45f);
            lines_line_3d(lb, pos, pos + az * (len * 1.4f), th * 1.15f, c_b, c_b, true, true, 0.45f);

            float4 ring_c = selected
                ? lines_color_hex(0xFBBF24, 1.0f)
                : (has_fx ? lines_color_hex(0x38BDF8, 0.95f) : lines_color_hex(0xA78BFA, 0.80f));
            lines_ring_3d(lb, pos, ax, ay, len * 0.45f, selected ? 2.2f : 1.4f, ring_c, ring_c, 0.0f, kLinesTau, true, true, 0.45f);

            float2 sp{};
            if (lines_project_world(lb, pos, &sp)) {
                if (selected) {
                    lines_bracket_2d(lb, sp, {12.0f, 12.0f}, 5.0f, 2.0f, 2.0f, lines_color_hex(0xFBBF24, 1.0f));
                } else {
                    lines_poly_2d(lb, sp, 5.5f, 4, 0.785398f, 1.4f, 0.0f, ring_c);
                }
            }
        }
    }
}

} // namespace rts
