#pragma once

#include "core/gpu.h"

#include <cstdint>

namespace rts {

struct AoSystem {
    Diligent::RefCntAutoPtr<Diligent::ITexture>               ssao_raw;
    Diligent::RefCntAutoPtr<Diligent::ITexture>               ssao_blur;
    Diligent::RefCntAutoPtr<Diligent::ITexture>               fallback_white;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                ssao_cb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                blur_cb;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState>         ssao_pso;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState>         blur_pso;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> ssao_srb;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> blur_srb;
};

bool ao_init(AoSystem* ao, GpuContext* gpu);
void ao_shutdown(AoSystem* ao);
void ao_resize(AoSystem* ao, GpuContext* gpu, uint32_t fb_w, uint32_t fb_h, Diligent::ITextureView* depth_srv);
void ao_render(AoSystem* ao, GpuContext* gpu, const Diligent::float4x4& proj, float znear, float zfar, uint32_t fb_w, uint32_t fb_h);
Diligent::ITextureView* ao_srv(const AoSystem* ao);

} // namespace rts
