#include "render/ao.h"

#include <algorithm>

namespace rts {

using namespace Diligent;

namespace {

struct SsaoCB {
    float4x4 inv_proj;
    float4x4 proj;
    float4   ssao_params;
    float4   screen_info;
};

struct SsaoBlurCB {
    float4 blur_params;
};

} // namespace

bool ao_init(AoSystem* ao, GpuContext* gpu) {
    GpuSamplers samp = gpu_default_samplers();

    const uint8_t white[4] = {255, 255, 255, 255};
    ao->fallback_white = gpu_upload_rgba_texture(gpu, "AO Fallback", 1, 1, white, TEX_FORMAT_RGBA8_UNORM, false);
    ao->ssao_cb        = gpu_create_dynamic_buffer(gpu, "SSAO CB",      sizeof(SsaoCB),     BIND_UNIFORM_BUFFER);
    ao->blur_cb        = gpu_create_dynamic_buffer(gpu, "SSAO Blur CB", sizeof(SsaoBlurCB), BIND_UNIFORM_BUFFER);

    {
        auto vs = gpu_load_shader(gpu, "ssao.hlsl", "VSMain", SHADER_TYPE_VERTEX);
        auto ps = gpu_load_shader(gpu, "ssao.hlsl", "PSMain", SHADER_TYPE_PIXEL);
        if (!vs || !ps) return false;
        ShaderResourceVariableDesc vars[] = {{SHADER_TYPE_PIXEL, "g_depth", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE}};
        ImmutableSamplerDesc isamp[]      = {{SHADER_TYPE_PIXEL, "g_point_clamp", samp.point_clamp}};
        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "SSAO PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.PSODesc.ResourceLayout.Variables = vars;
        ci.PSODesc.ResourceLayout.NumVariables = 1;
        ci.PSODesc.ResourceLayout.ImmutableSamplers = isamp;
        ci.PSODesc.ResourceLayout.NumImmutableSamplers = 1;
        ci.pVS = vs; ci.pPS = ps;
        ci.GraphicsPipeline.NumRenderTargets = 1;
        ci.GraphicsPipeline.RTVFormats[0] = TEX_FORMAT_R8_UNORM;
        ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_NONE;
        ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = false;
        gpu->device->CreateGraphicsPipelineState(ci, &ao->ssao_pso);
        if (!ao->ssao_pso) return false;
        ao->ssao_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL, "SsaoCB")->Set(ao->ssao_cb);
    }

    {
        auto vs = gpu_load_shader(gpu, "ssao_blur.hlsl", "VSMain", SHADER_TYPE_VERTEX);
        auto ps = gpu_load_shader(gpu, "ssao_blur.hlsl", "PSMain", SHADER_TYPE_PIXEL);
        if (!vs || !ps) return false;
        ShaderResourceVariableDesc vars[] = {
            {SHADER_TYPE_PIXEL, "g_ssao_raw", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL, "g_depth",    SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
        };
        ImmutableSamplerDesc isamp[] = {
            {SHADER_TYPE_PIXEL, "g_linear_clamp", samp.linear_clamp},
            {SHADER_TYPE_PIXEL, "g_point_clamp",  samp.point_clamp},
        };
        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "SSAO Blur PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.PSODesc.ResourceLayout.Variables = vars;
        ci.PSODesc.ResourceLayout.NumVariables = 2;
        ci.PSODesc.ResourceLayout.ImmutableSamplers = isamp;
        ci.PSODesc.ResourceLayout.NumImmutableSamplers = 2;
        ci.pVS = vs; ci.pPS = ps;
        ci.GraphicsPipeline.NumRenderTargets = 1;
        ci.GraphicsPipeline.RTVFormats[0] = TEX_FORMAT_R8_UNORM;
        ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_NONE;
        ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = false;
        gpu->device->CreateGraphicsPipelineState(ci, &ao->blur_pso);
        if (!ao->blur_pso) return false;
        ao->blur_pso->GetStaticVariableByName(SHADER_TYPE_PIXEL, "SsaoBlurCB")->Set(ao->blur_cb);
    }

    return true;
}

void ao_shutdown(AoSystem* ao) {
    ao->ssao_srb.Release();
    ao->blur_srb.Release();
    ao->ssao_pso.Release();
    ao->blur_pso.Release();
    ao->ssao_cb.Release();
    ao->blur_cb.Release();
    ao->ssao_raw.Release();
    ao->ssao_blur.Release();
    ao->fallback_white.Release();
}

void ao_resize(AoSystem* ao, GpuContext* gpu, uint32_t fb_w, uint32_t fb_h, ITextureView* depth_srv) {
    uint32_t w = std::max(1u, fb_w / 2);
    uint32_t h = std::max(1u, fb_h / 2);

    ao->ssao_raw  = gpu_create_texture_2d(gpu, "SSAO Raw",  w, h, TEX_FORMAT_R8_UNORM, BIND_RENDER_TARGET | BIND_SHADER_RESOURCE);
    ao->ssao_blur = gpu_create_texture_2d(gpu, "SSAO Blur", w, h, TEX_FORMAT_R8_UNORM, BIND_RENDER_TARGET | BIND_SHADER_RESOURCE);

    ao->ssao_srb.Release();
    ao->ssao_pso->CreateShaderResourceBinding(&ao->ssao_srb, true);
    ao->ssao_srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_depth")->Set(depth_srv);

    ao->blur_srb.Release();
    ao->blur_pso->CreateShaderResourceBinding(&ao->blur_srb, true);
    ao->blur_srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_ssao_raw")->Set(ao->ssao_raw->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    ao->blur_srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_depth")->Set(depth_srv);
}

void ao_render(AoSystem* ao, GpuContext* gpu, const float4x4& proj, float znear, float zfar, uint32_t fb_w, uint32_t fb_h) {
    if (!ao->ssao_raw || !ao->ssao_blur) return;
    float fw = static_cast<float>(fb_w);
    float fh = static_cast<float>(fb_h);

    {
        MapHelper<SsaoCB> cb(gpu->ctx, ao->ssao_cb, MAP_WRITE, MAP_FLAG_DISCARD);
        cb->inv_proj    = proj.Inverse();
        cb->proj        = proj;
        cb->ssao_params = float4{5.5f, 0.14f, 1.65f, 1.85f};
        cb->screen_info = float4{fw, fh, 1.0f / fw, 1.0f / fh};
    }
    ITextureView* raw_rtv = ao->ssao_raw->GetDefaultView(TEXTURE_VIEW_RENDER_TARGET);
    gpu->ctx->SetRenderTargets(1, &raw_rtv, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->SetPipelineState(ao->ssao_pso);
    gpu->ctx->CommitShaderResources(ao->ssao_srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->Draw(DrawAttribs{3, DRAW_FLAG_VERIFY_ALL});

    {
        MapHelper<SsaoBlurCB> cb(gpu->ctx, ao->blur_cb, MAP_WRITE, MAP_FLAG_DISCARD);
        cb->blur_params = float4{
            1.0f / static_cast<float>(ao->ssao_raw->GetDesc().Width),
            1.0f / static_cast<float>(ao->ssao_raw->GetDesc().Height),
            znear, zfar
        };
    }
    ITextureView* blur_rtv = ao->ssao_blur->GetDefaultView(TEXTURE_VIEW_RENDER_TARGET);
    gpu->ctx->SetRenderTargets(1, &blur_rtv, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->SetPipelineState(ao->blur_pso);
    gpu->ctx->CommitShaderResources(ao->blur_srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    gpu->ctx->Draw(DrawAttribs{3, DRAW_FLAG_VERIFY_ALL});
    gpu->ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
}

ITextureView* ao_srv(const AoSystem* ao) {
    if (ao->ssao_blur) return ao->ssao_blur->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
    return ao->fallback_white ? ao->fallback_white->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE) : nullptr;
}

} // namespace rts
