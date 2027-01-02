#include "core/gpu.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace rts {

using namespace Diligent;

bool gpu_init(GpuContext* gpu, const char* title, const GraphicsSettings& settings, const char* shaders_dir) {
    if (!gpu) return false;

#ifdef __APPLE__
    if (!std::getenv("VK_ICD_FILENAMES")) {
        const char* icd = "/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json";
        if (FILE* f = std::fopen(icd, "r")) {
            std::fclose(f);
            setenv("VK_ICD_FILENAMES", icd, 0);
        }
    }
#endif

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }

    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef __APPLE__
    flags |= SDL_WINDOW_METAL;
#endif
    gpu->window = SDL_CreateWindow(title, static_cast<int>(settings.width), static_cast<int>(settings.height), flags);
    if (!gpu->window) return false;

    gpu_apply_display(gpu, settings.width, settings.height, settings.window_mode);

#ifdef __APPLE__
    gpu->metal_view = SDL_Metal_CreateView(gpu->window);
    if (!gpu->metal_view) return false;
    NativeWindow nw{gpu->metal_view};
#elif defined(_WIN32)
    void* hwnd = SDL_GetPointerProperty(
        SDL_GetWindowProperties(gpu->window),
        SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    if (!hwnd) return false;
    NativeWindow nw{hwnd};
#elif defined(__linux__)
    SDL_PropertiesID props = SDL_GetWindowProperties(gpu->window);
    NativeWindow nw{};
    nw.WindowId = static_cast<Uint32>(SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    nw.pDisplay = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    if (!nw.WindowId || !nw.pDisplay) return false;
#else
#error "Unsupported platform for Vulkan swapchain NativeWindow"
#endif

    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(gpu->window, &pw, &ph);
    gpu->fb_w = static_cast<uint32_t>(std::max(1, pw));
    gpu->fb_h = static_cast<uint32_t>(std::max(1, ph));
    gpu->dpi  = std::max(SDL_GetWindowPixelDensity(gpu->window), 1.0f);

    auto* factory = GetEngineFactoryVk();
    EngineVkCreateInfo ci;
    ci.EnableValidation = false;
    ci.DynamicHeapSize  = 32u * 1024u * 1024u;
    factory->CreateDeviceAndContextsVk(ci, &gpu->device, &gpu->ctx);
    if (!gpu->device || !gpu->ctx) return false;

    SwapChainDesc sc;
    sc.Width             = gpu->fb_w;
    sc.Height            = gpu->fb_h;
    sc.ColorBufferFormat = TEX_FORMAT_BGRA8_UNORM_SRGB;
    sc.DepthBufferFormat = TEX_FORMAT_UNKNOWN;
    factory->CreateSwapChainVk(gpu->device, gpu->ctx, sc, nw, &gpu->swap_chain);
    if (!gpu->swap_chain) return false;

    factory->CreateDefaultShaderSourceStreamFactory(shaders_dir, &gpu->shader_src);
    return gpu->shader_src != nullptr;
}

void gpu_shutdown(GpuContext* gpu) {
    if (!gpu) return;
    if (gpu->ctx) gpu->ctx->WaitForIdle();
    gpu->shader_src.Release();
    gpu->swap_chain.Release();
    gpu->ctx.Release();
    gpu->device.Release();
#ifdef __APPLE__
    if (gpu->metal_view) { SDL_Metal_DestroyView(gpu->metal_view); gpu->metal_view = nullptr; }
#endif
    if (gpu->window)     { SDL_DestroyWindow(gpu->window); gpu->window = nullptr; }
    SDL_Quit();
}

void gpu_apply_display(GpuContext* gpu, uint32_t width, uint32_t height, WindowMode mode) {
    if (!gpu || !gpu->window) return;

    if (mode == WindowMode::Fullscreen) {
        SDL_DisplayID disp = SDL_GetDisplayForWindow(gpu->window);
        SDL_DisplayMode chosen{};
        if (SDL_GetClosestFullscreenDisplayMode(disp, static_cast<int>(width), static_cast<int>(height), 0.0f, true, &chosen)) {
            SDL_SetWindowFullscreenMode(gpu->window, &chosen);
        } else {
            SDL_SetWindowFullscreenMode(gpu->window, nullptr);
        }
        SDL_SetWindowFullscreen(gpu->window, true);
    } else if (mode == WindowMode::Borderless) {
        SDL_SetWindowFullscreenMode(gpu->window, nullptr);
        SDL_SetWindowFullscreen(gpu->window, true);
    } else {
        SDL_SetWindowFullscreen(gpu->window, false);
        SDL_SetWindowBordered(gpu->window, true);
        SDL_SetWindowSize(gpu->window, static_cast<int>(width), static_cast<int>(height));
    }
}

void gpu_on_resize(GpuContext* gpu, uint32_t fb_w, uint32_t fb_h) {
    if (!gpu || !gpu->swap_chain || fb_w == 0 || fb_h == 0) return;
    gpu->ctx->WaitForIdle();
    gpu->swap_chain->Resize(fb_w, fb_h);
    gpu->fb_w = gpu->swap_chain->GetDesc().Width;
    gpu->fb_h = gpu->swap_chain->GetDesc().Height;
    gpu->dpi  = std::max(SDL_GetWindowPixelDensity(gpu->window), 1.0f);
}

void gpu_present(GpuContext* gpu) {
    if (gpu && gpu->swap_chain) gpu->swap_chain->Present();
}

GpuSamplers gpu_default_samplers() {
    GpuSamplers s{};
    s.linear_clamp = SamplerDesc{
        FILTER_TYPE_LINEAR, FILTER_TYPE_LINEAR, FILTER_TYPE_LINEAR,
        TEXTURE_ADDRESS_CLAMP, TEXTURE_ADDRESS_CLAMP, TEXTURE_ADDRESS_CLAMP
    };
    s.linear_wrap_aniso = SamplerDesc{
        FILTER_TYPE_ANISOTROPIC, FILTER_TYPE_ANISOTROPIC, FILTER_TYPE_ANISOTROPIC,
        TEXTURE_ADDRESS_WRAP, TEXTURE_ADDRESS_WRAP, TEXTURE_ADDRESS_WRAP,
        0.0f, 8
    };
    s.point_clamp = SamplerDesc{
        FILTER_TYPE_POINT, FILTER_TYPE_POINT, FILTER_TYPE_POINT,
        TEXTURE_ADDRESS_CLAMP, TEXTURE_ADDRESS_CLAMP, TEXTURE_ADDRESS_CLAMP
    };
    s.shadow_cmp = SamplerDesc{
        FILTER_TYPE_COMPARISON_LINEAR, FILTER_TYPE_COMPARISON_LINEAR, FILTER_TYPE_COMPARISON_POINT,
        TEXTURE_ADDRESS_CLAMP, TEXTURE_ADDRESS_CLAMP, TEXTURE_ADDRESS_CLAMP
    };
    s.shadow_cmp.ComparisonFunc = COMPARISON_FUNC_LESS_EQUAL;
    return s;
}

RefCntAutoPtr<IBuffer> gpu_create_static_buffer(
    GpuContext* gpu, const char* name, const void* data, size_t bytes, BIND_FLAGS bind)
{
    BufferDesc d;
    d.Name = name; d.Size = bytes; d.Usage = USAGE_IMMUTABLE; d.BindFlags = bind;
    BufferData init{data, bytes};
    RefCntAutoPtr<IBuffer> buf;
    gpu->device->CreateBuffer(d, &init, &buf);
    return buf;
}

RefCntAutoPtr<IBuffer> gpu_create_dynamic_buffer(
    GpuContext* gpu, const char* name, size_t bytes, BIND_FLAGS bind)
{
    BufferDesc d;
    d.Name = name; d.Size = bytes; d.Usage = USAGE_DYNAMIC;
    d.BindFlags = bind; d.CPUAccessFlags = CPU_ACCESS_WRITE;
    RefCntAutoPtr<IBuffer> buf;
    gpu->device->CreateBuffer(d, nullptr, &buf);
    return buf;
}

RefCntAutoPtr<IBuffer> gpu_create_structured_buffer(
    GpuContext* gpu, const char* name, uint32_t count, uint32_t stride,
    BIND_FLAGS bind, USAGE usage, CPU_ACCESS_FLAGS cpu_access)
{
    BufferDesc d;
    d.Name = name;
    d.Size = static_cast<Uint64>(count) * stride;
    d.Usage = usage;
    d.BindFlags = bind;
    d.CPUAccessFlags = cpu_access;
    d.Mode = BUFFER_MODE_STRUCTURED;
    d.ElementByteStride = stride;
    RefCntAutoPtr<IBuffer> buf;
    gpu->device->CreateBuffer(d, nullptr, &buf);
    return buf;
}

RefCntAutoPtr<ITexture> gpu_create_texture_2d(
    GpuContext* gpu, const char* name, uint32_t w, uint32_t h,
    TEXTURE_FORMAT fmt, BIND_FLAGS bind, uint32_t sample_count, uint32_t mips)
{
    TextureDesc d;
    d.Name = name; d.Type = RESOURCE_DIM_TEX_2D;
    d.Width = std::max(1u, w); d.Height = std::max(1u, h);
    d.Format = fmt; d.BindFlags = bind;
    d.SampleCount = sample_count; d.MipLevels = mips;
    RefCntAutoPtr<ITexture> tex;
    gpu->device->CreateTexture(d, nullptr, &tex);
    return tex;
}

RefCntAutoPtr<ITexture> gpu_upload_rgba_texture(
    GpuContext* gpu, const char* name, uint32_t w, uint32_t h,
    const uint8_t* rgba, TEXTURE_FORMAT fmt, bool gen_mips)
{
    TextureDesc d;
    d.Name      = name;
    d.Type      = RESOURCE_DIM_TEX_2D;
    d.Width     = w;
    d.Height    = h;
    d.Format    = fmt;
    d.MipLevels = gen_mips ? 0 : 1;
    d.BindFlags = gen_mips ? (BIND_SHADER_RESOURCE | BIND_RENDER_TARGET) : BIND_SHADER_RESOURCE;
    d.MiscFlags = gen_mips ? MISC_TEXTURE_FLAG_GENERATE_MIPS : MISC_TEXTURE_FLAG_NONE;

    RefCntAutoPtr<ITexture> tex;
    gpu->device->CreateTexture(d, nullptr, &tex);
    Box box{0, w, 0, h};
    TextureSubResData sub{rgba, static_cast<Uint64>(w) * 4};
    gpu->ctx->UpdateTexture(tex, 0, 0, box, sub,
                            RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
                            RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    if (gen_mips) gpu->ctx->GenerateMips(tex->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    return tex;
}

RefCntAutoPtr<IShader> gpu_load_shader(
    GpuContext* gpu, const char* file, const char* entry, SHADER_TYPE type,
    const ShaderMacro* macros, uint32_t macro_count)
{
    ShaderCreateInfo ci;
    ci.SourceLanguage             = SHADER_SOURCE_LANGUAGE_HLSL;
    ci.pShaderSourceStreamFactory = gpu->shader_src;
    ci.FilePath                   = file;
    ci.Desc                       = {entry, type, false};
    ci.EntryPoint                 = entry;
    if (macros && macro_count > 0) ci.Macros = {macros, macro_count};
    RefCntAutoPtr<IShader> sh;
    gpu->device->CreateShader(ci, &sh);
    return sh;
}

float4x4 mat_look_at_rh(float3 eye, float3 target, float3 up) {
    float3 f = normalize(target - eye);
    float3 r = normalize(cross(f, up));
    float3 u = cross(r, f);
    return float4x4(
         r.x,  u.x, -f.x, 0.0f,
         r.y,  u.y, -f.y, 0.0f,
         r.z,  u.z, -f.z, 0.0f,
        -dot(r, eye), -dot(u, eye), dot(f, eye), 1.0f
    );
}

float4x4 mat_perspective_rh_zo(float fov_y, float aspect, float zn, float zf) {
    float t = std::tan(fov_y * 0.5f);
    return float4x4(
        1.0f / (aspect * t), 0.0f,     0.0f,                    0.0f,
        0.0f,                1.0f / t, 0.0f,                    0.0f,
        0.0f,                0.0f,     -zf / (zf - zn),        -1.0f,
        0.0f,                0.0f,     -(zf * zn) / (zf - zn),  0.0f
    );
}

float4x4 mat_ortho_rh_zo(float half_w, float half_h, float zn, float zf) {
    return float4x4(
        1.0f / half_w, 0.0f,          0.0f,              0.0f,
        0.0f,          1.0f / half_h, 0.0f,              0.0f,
        0.0f,          0.0f,          -1.0f / (zf - zn), 0.0f,
        0.0f,          0.0f,          -zn / (zf - zn),   1.0f
    );
}

float4x4 mat_trs(float3 pos, float4 q, float3 s) {
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;

    return float4x4(
        (1.0f - 2.0f * (yy + zz)) * s.x, (2.0f * (xy + wz)) * s.x,        (2.0f * (xz - wy)) * s.x,        0.0f,
        (2.0f * (xy - wz)) * s.y,        (1.0f - 2.0f * (xx + zz)) * s.y, (2.0f * (yz + wx)) * s.y,        0.0f,
        (2.0f * (xz + wy)) * s.z,        (2.0f * (yz - wx)) * s.z,        (1.0f - 2.0f * (xx + yy)) * s.z, 0.0f,
        pos.x,                           pos.y,                           pos.z,                           1.0f
    );
}

} // namespace rts
