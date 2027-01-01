#include "render/renderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace rts {

using namespace Diligent;

namespace {

constexpr TEXTURE_FORMAT kHdrFmt = TEX_FORMAT_RGBA16_FLOAT;

struct TonemapCB {
    float4x4 inv_vp;
    float4   light_dir;
};

bool init_tonemap(Renderer* r, GpuContext* gpu, TEXTURE_FORMAT rt_fmt) {
    GpuSamplers samp = gpu_default_samplers();
    r->tonemap_cb    = gpu_create_dynamic_buffer(gpu, "Tonemap CB", sizeof(TonemapCB), BIND_UNIFORM_BUFFER);

    auto vs = gpu_load_shader(gpu, "tonemap.hlsl", "VSMain", SHADER_TYPE_VERTEX);
    auto ps = gpu_load_shader(gpu, "tonemap.hlsl", "PSMain", SHADER_TYPE_PIXEL);
    if (!vs || !ps) return false;

    ShaderResourceVariableDesc vars[] = {
        {SHADER_TYPE_PIXEL, "g_hdr_color",   SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
        {SHADER_TYPE_PIXEL, "g_scene_depth", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
    };
    ImmutableSamplerDesc isamp[] = {
        {SHADER_TYPE_PIXEL, "g_linear_clamp", samp.linear_clamp},
        {SHADER_TYPE_PIXEL, "g_point_clamp",  samp.point_clamp},
    };

    GraphicsPipelineStateCreateInfo ci;
    ci.PSODesc.Name = "Tonemap PSO";
    ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
    ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
    ci.PSODesc.ResourceLayout.Variables = vars;
    ci.PSODesc.ResourceLayout.NumVariables = 2;
    ci.PSODesc.ResourceLayout.ImmutableSamplers = isamp;
    ci.PSODesc.ResourceLayout.NumImmutableSamplers = 2;
    ci.pVS = vs; ci.pPS = ps;
    ci.GraphicsPipeline.NumRenderTargets = 1;
    ci.GraphicsPipeline.RTVFormats[0] = rt_fmt;
    ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_NONE;
    ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = false;

    gpu->device->CreateGraphicsPipelineState(ci, &r->tonemap_pso);
    if (!r->tonemap_pso) return false;
    r->tonemap_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL, "TonemapCB")->Set(r->tonemap_cb);
    return true;
}

} // namespace

bool renderer_init(
    Renderer* r, GpuContext* gpu, GraphicsSettings* settings,
    InputMap* input, const std::string& content_root)
{
    TEXTURE_FORMAT rt_fmt = gpu->swap_chain->GetDesc().ColorBufferFormat;
    if (!shadows_init(&r->shadows, gpu))          return false;
    if (!ao_init(&r->ao, gpu))                    return false;
    if (!models_init(&r->models, gpu, kHdrFmt))   return false;
    if (!volumes_init(&r->volumes, gpu, kHdrFmt)) return false;
    if (!terrain_init(&r->terrain, gpu, kHdrFmt)) return false;
    if (!lines_init(&r->lines, gpu, rt_fmt))      return false;
    if (!init_tonemap(r, gpu, rt_fmt))            return false;
    if (!ui_init(&r->ui, gpu, settings, input, content_root + "/ui")) return false;

    renderer_resize(r, gpu, gpu->fb_w, gpu->fb_h);
    return true;
}

void renderer_shutdown(Renderer* r) {
    ui_shutdown(&r->ui);
    lines_shutdown(&r->lines);
    terrain_shutdown(&r->terrain);
    volumes_shutdown(&r->volumes);
    models_shutdown(&r->models);
    ao_shutdown(&r->ao);
    shadows_shutdown(&r->shadows);
    r->tonemap_srb.Release();
    r->tonemap_pso.Release();
    r->tonemap_cb.Release();
    r->hdr_1x.Release();
    r->depth_1x.Release();
}

void renderer_resize(Renderer* r, GpuContext* gpu, uint32_t fb_w, uint32_t fb_h) {
    uint32_t w  = std::max(1u, fb_w);
    uint32_t h  = std::max(1u, fb_h);
    // Keep 3D HDR/depth/SSAO at logical pixel resolution while swapchain lines & RmlUi stay native DPI
    float    sc = (gpu->dpi > 1.0f) ? (1.0f / gpu->dpi) : 1.0f;
    uint32_t rw = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(w) * sc)));
    uint32_t rh = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(h) * sc)));
    r->render_w = rw;
    r->render_h = rh;

    r->hdr_1x   = gpu_create_texture_2d(gpu, "HDR 1x",   rw, rh, kHdrFmt,            BIND_RENDER_TARGET | BIND_SHADER_RESOURCE);
    r->depth_1x = gpu_create_texture_2d(gpu, "Depth 1x", rw, rh, TEX_FORMAT_D32_FLOAT, BIND_DEPTH_STENCIL | BIND_SHADER_RESOURCE);

    ITextureView* depth_srv = r->depth_1x->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
    shadows_bind_depth(&r->shadows, depth_srv);
    ao_resize(&r->ao, gpu, rw, rh, depth_srv);
    volumes_bind_resources(&r->volumes, depth_srv, &r->shadows);
    lines_bind_depth(&r->lines, depth_srv);
    models_invalidate_srbs(&r->models);
    terrain_bind_resources(&r->terrain, &r->shadows, ao_srv(&r->ao));

    r->tonemap_srb.Release();
    r->tonemap_pso->CreateShaderResourceBinding(&r->tonemap_srb, true);
    r->tonemap_srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_hdr_color")->Set(r->hdr_1x->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    r->tonemap_srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_scene_depth")->Set(depth_srv);

    ui_resize(&r->ui, w, h, gpu->dpi);
}

void renderer_set_terrain(Renderer* r, const HeightMapAsset* map) {
    terrain_set_map(&r->terrain, map);
    terrain_bind_resources(&r->terrain, &r->shadows, ao_srv(&r->ao));
}

void renderer_invalidate_materials(Renderer* r) {
    models_invalidate_srbs(&r->models);
    shadows_invalidate_srbs(&r->shadows);
}

void renderer_render_frame(
    Renderer* r, GpuContext* gpu, const AssetStore* assets,
    const GraphicsSettings& settings, const CameraView& cam,
    const ExtractedScene& scene, float3 light_dir,
    bool render_terrain,
    const std::function<void(LineBatch*)>& draw_lines,
    FrameProfile* profile)
{
    using Clock = std::chrono::steady_clock;
    auto mark = [&](Clock::time_point* t_last, double* dst_ms) {
        if (!profile) return;
        if (profile->sync_gpu && gpu->ctx) {
            gpu->ctx->Flush();
            gpu->ctx->WaitForIdle();
        }
        auto now = Clock::now();
        if (dst_ms) *dst_ms += std::chrono::duration<double, std::milli>(now - *t_last).count();
        *t_last = now;
    };
    auto t_stage = profile ? Clock::now() : Clock::time_point{};
    if (profile) {
        if (profile->sync_gpu && gpu->ctx) { gpu->ctx->Flush(); gpu->ctx->WaitForIdle(); }
        t_stage = Clock::now();
        profile->model_count = static_cast<uint32_t>(scene.models.size());
    }

    uint32_t fb_w = gpu->fb_w;
    uint32_t fb_h = gpu->fb_h;
    uint32_t rw   = r->render_w;
    uint32_t rh   = r->render_h;

    const float4x4& proj   = cam.proj;
    const float4x4& vp_rel = cam.vp_rel;
    float4x4 inv_vp_rel    = vp_rel.Inverse();

    float4x4 light_vp;
    float    light_ray_len = 500.0f;
    uint32_t shadow_snap   = (settings.shadows == ShadowQuality::Vsm8K || settings.shadows == ShadowQuality::Vsm16K)
        ? shadow_vsm_virtual_pages(settings.shadows)
        : kShadowMapSize;
    shadows_compute_light_vp(
        light_dir, cam.eye_x, cam.eye_y, cam.eye_z, cam.focus_rel,
        cam.shadow_radius, shadow_snap, render_terrain ? 450.0f : 0.0f,
        &light_vp, &light_ray_len);

    bool  has_vol_shadow = (settings.shadows != ShadowQuality::Off);
    float clod_err_px    = detail_clod_error_px(settings.render_detail);
    float px_per_rad     = proj._22 * static_cast<float>(rh);
    models_select_clod(assets, scene.models, cam.znear, proj._22, static_cast<float>(rh), clod_err_px, &r->active_clusters);
    models_prepare_batches(&r->models, gpu, assets, scene.models, r->active_clusters, vp_rel, px_per_rad);

    if (render_terrain) {
        terrain_prepare(
            &r->terrain, gpu,
            cam.eye_x, cam.eye_y, cam.eye_z,
            vp_rel, light_vp, light_dir, has_vol_shadow,
            settings.terrain_mode, settings.shadows, settings.render_detail,
            settings.ao_enabled, settings.terrain_pom, rw, rh);
    }
    mark(&t_stage, profile ? &profile->prep_ms : nullptr);

    // Pass 0: Depth prepass (terrain + models) feeding VSM page marking, SSAO, volumes, and 3D lines
    {
        ITextureView* dsv = r->depth_1x->GetDefaultView(TEXTURE_VIEW_DEPTH_STENCIL);
        gpu->ctx->SetRenderTargets(0, nullptr, dsv, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        gpu->ctx->ClearDepthStencil(dsv, CLEAR_DEPTH_FLAG, 1.0f, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        if (render_terrain) terrain_draw_prepass(&r->terrain, gpu);
        if (profile && profile->sync_gpu) {
            gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
            mark(&t_stage, &profile->prepass_terr_ms);
            gpu->ctx->SetRenderTargets(0, nullptr, dsv, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        models_draw_prepass(&r->models, gpu, assets, vp_rel);
        gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
        mark(&t_stage, profile ? &profile->prepass_mod_ms : nullptr);
    }

    // Pass 1: Half-res SSAO + bilateral blur
    if (settings.ao_enabled) {
        ao_render(&r->ao, gpu, proj, cam.znear, cam.zfar, rw, rh);
    }
    mark(&t_stage, profile ? &profile->ssao_ms : nullptr);

    // Pass 2: Directional shadows (Simple 2K or GPU-driven VSM 8K/16K) + volumetric transmittance shadow map
    if (settings.shadows == ShadowQuality::Simple2K) {
        shadows_render_classic(&r->shadows, gpu, assets, scene.models, r->active_clusters, light_vp,
                               px_per_rad, kModelMinScreenPx);
    } else if (settings.shadows == ShadowQuality::Vsm8K || settings.shadows == ShadowQuality::Vsm16K) {
        shadows_render_vsm(&r->shadows, gpu, assets, scene.models, r->active_clusters, inv_vp_rel, light_vp,
                           rw, rh, shadow_vsm_virtual_pages(settings.shadows),
                           px_per_rad, kModelMinScreenPx);
    }
    shadows_render_volumes(&r->shadows, gpu, light_vp, light_ray_len, scene.volumes, has_vol_shadow);
    mark(&t_stage, profile ? &profile->shadows_ms : nullptr);

    // Pass 3: Opaque HDR color (early-Z against depth_1x)
    {
        ITextureView* rtv = r->hdr_1x->GetDefaultView(TEXTURE_VIEW_RENDER_TARGET);
        ITextureView* dsv = r->depth_1x->GetDefaultView(TEXTURE_VIEW_DEPTH_STENCIL);
        const float clear_hdr[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        gpu->ctx->SetRenderTargets(1, &rtv, dsv, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        gpu->ctx->ClearRenderTarget(rtv, clear_hdr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

        if (render_terrain) terrain_draw_color(&r->terrain, gpu, settings.shadows);
        if (profile && profile->sync_gpu) {
            gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
            mark(&t_stage, &profile->hdr_terr_ms);
            gpu->ctx->SetRenderTargets(1, &rtv, dsv, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        models_draw_pbr(
            &r->models, gpu, assets, &r->shadows, ao_srv(&r->ao),
            vp_rel, light_vp,
            light_dir, has_vol_shadow, settings.shadows, settings.ao_enabled, rw, rh);
        if (profile && profile->sync_gpu) {
            gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
            mark(&t_stage, &profile->hdr_mod_ms);
        }

        // Unbind DSV so volumetric cones can read depth_1x as SRV for soft intersection fade
        gpu->ctx->SetRenderTargets(1, &rtv, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        volumes_draw(&r->volumes, gpu, scene.volumes, vp_rel, light_vp, cam.znear, cam.zfar, settings.shadows);
        gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
        mark(&t_stage, profile ? &profile->volumes_ms : nullptr);
    }

    // Pass 4: Tonemap + Sky -> SwapChain backbuffer
    ITextureView* back_rtv = gpu->swap_chain->GetCurrentBackBufferRTV();
    gpu->ctx->SetRenderTargets(1, &back_rtv, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    {
        MapHelper<TonemapCB> cb(gpu->ctx, r->tonemap_cb, MAP_WRITE, MAP_FLAG_DISCARD);
        cb->inv_vp    = inv_vp_rel;
        cb->light_dir = float4{light_dir.x, light_dir.y, light_dir.z, 1.0f};
    }
    gpu->ctx->SetPipelineState(r->tonemap_pso);
    gpu->ctx->CommitShaderResources(r->tonemap_srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->Draw(DrawAttribs{3, DRAW_FLAG_VERIFY_ALL});
    mark(&t_stage, profile ? &profile->tonemap_ms : nullptr);

    // Pass 5: Analytic 2D/3D line drawing & MSDF icons
    lines_begin(&r->lines, vp_rel, fb_w, fb_h, gpu->dpi);
    auto t_lc = profile ? Clock::now() : Clock::time_point{};
    if (draw_lines) draw_lines(&r->lines);
    if (profile) {
        profile->lines_cpu_ms   += std::chrono::duration<double, std::milli>(Clock::now() - t_lc).count();
        profile->line_instances  = static_cast<uint32_t>(r->lines.instances.size());
        t_stage                  = Clock::now();
    }
    lines_flush(&r->lines, gpu);
    mark(&t_stage, profile ? &profile->lines_gpu_ms : nullptr);

    // Pass 6: RmlUi
    ui_update_and_render(&r->ui, fb_w, fb_h);
    mark(&t_stage, profile ? &profile->ui_ms : nullptr);
}

} // namespace rts
