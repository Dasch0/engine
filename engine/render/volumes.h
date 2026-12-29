#pragma once

#include "core/config.h"
#include "core/gpu.h"
#include "core/sim.h"
#include "render/shadows.h"

#include <cstdint>
#include <vector>

namespace rts {

struct VolumeRenderer {
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                vb;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                ib;
    uint32_t                                                  index_count = 0;
    Diligent::RefCntAutoPtr<Diligent::IBuffer>                cb;
    Diligent::RefCntAutoPtr<Diligent::IPipelineState>         pso;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> srb_classic;
    Diligent::RefCntAutoPtr<Diligent::IShaderResourceBinding> srb_vsm;
};

Diligent::float4x4 volume_model_matrix(const RenderVolumeCone& c);

bool volumes_init(VolumeRenderer* v, GpuContext* gpu, Diligent::TEXTURE_FORMAT hdr_fmt);
void volumes_shutdown(VolumeRenderer* v);
void volumes_bind_resources(VolumeRenderer* v, Diligent::ITextureView* depth_srv, const ShadowSystem* shadows);

void volumes_draw(
    VolumeRenderer* v, GpuContext* gpu,
    const std::vector<RenderVolumeCone>& volumes,
    const Diligent::float4x4& vp_rel, const Diligent::float4x4& light_vp,
    float znear, float zfar, ShadowQuality shadow_q);

} // namespace rts
