#pragma once

#include "core/config.h"

#include <SDL3/SDL.h>
#ifdef __APPLE__
#include <SDL3/SDL_metal.h>
#endif

#include "BasicMath.hpp"
#include "DeviceContext.h"
#include "EngineFactoryVk.h"
#include "MapHelper.hpp"
#include "RefCntAutoPtr.hpp"
#include "RenderDevice.h"
#include "SwapChain.h"

#include <cstdint>
#include <string>

namespace rts {

struct GpuContext {
    SDL_Window*                                          window     = nullptr;
#ifdef __APPLE__
    SDL_MetalView                                        metal_view = nullptr;
#endif
    Diligent::RefCntAutoPtr<Diligent::IRenderDevice>     device;
    Diligent::RefCntAutoPtr<Diligent::IDeviceContext>    ctx;
    Diligent::RefCntAutoPtr<Diligent::ISwapChain>        swap_chain;
    Diligent::RefCntAutoPtr<Diligent::IShaderSourceInputStreamFactory> shader_src;
    uint32_t                                             fb_w = 0;
    uint32_t                                             fb_h = 0;
    float                                                dpi  = 1.0f;
};

struct GpuSamplers {
    Diligent::SamplerDesc linear_clamp;
    Diligent::SamplerDesc linear_wrap_aniso;
    Diligent::SamplerDesc point_clamp;
    Diligent::SamplerDesc shadow_cmp;
};

bool gpu_init(GpuContext* gpu, const char* title, const GraphicsSettings& settings, const char* shaders_dir);
void gpu_shutdown(GpuContext* gpu);
void gpu_apply_display(GpuContext* gpu, uint32_t width, uint32_t height, WindowMode mode);
void gpu_on_resize(GpuContext* gpu, uint32_t fb_w, uint32_t fb_h);
void gpu_present(GpuContext* gpu);

GpuSamplers gpu_default_samplers();

Diligent::RefCntAutoPtr<Diligent::IBuffer> gpu_create_static_buffer(
    GpuContext* gpu, const char* name, const void* data, size_t bytes, Diligent::BIND_FLAGS bind);

Diligent::RefCntAutoPtr<Diligent::IBuffer> gpu_create_dynamic_buffer(
    GpuContext* gpu, const char* name, size_t bytes, Diligent::BIND_FLAGS bind);

Diligent::RefCntAutoPtr<Diligent::IBuffer> gpu_create_structured_buffer(
    GpuContext* gpu, const char* name, uint32_t count, uint32_t stride,
    Diligent::BIND_FLAGS bind, Diligent::USAGE usage = Diligent::USAGE_DEFAULT,
    Diligent::CPU_ACCESS_FLAGS cpu_access = Diligent::CPU_ACCESS_NONE);

Diligent::RefCntAutoPtr<Diligent::ITexture> gpu_create_texture_2d(
    GpuContext* gpu, const char* name, uint32_t w, uint32_t h,
    Diligent::TEXTURE_FORMAT fmt, Diligent::BIND_FLAGS bind,
    uint32_t sample_count = 1, uint32_t mips = 1);

Diligent::RefCntAutoPtr<Diligent::ITexture> gpu_upload_rgba_texture(
    GpuContext* gpu, const char* name, uint32_t w, uint32_t h,
    const uint8_t* rgba, Diligent::TEXTURE_FORMAT fmt, bool gen_mips = true);

Diligent::RefCntAutoPtr<Diligent::IShader> gpu_load_shader(
    GpuContext* gpu, const char* file, const char* entry, Diligent::SHADER_TYPE type,
    const Diligent::ShaderMacro* macros = nullptr, uint32_t macro_count = 0);

Diligent::float4x4 mat_look_at_rh(Diligent::float3 eye, Diligent::float3 target, Diligent::float3 up);
Diligent::float4x4 mat_perspective_rh_zo(float fov_y, float aspect, float zn, float zf);
Diligent::float4x4 mat_ortho_rh_zo(float half_w, float half_h, float zn, float zf);
Diligent::float4x4 mat_trs(Diligent::float3 pos, Diligent::float4 quat_xyzw, Diligent::float3 scale);

} // namespace rts
