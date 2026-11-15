#pragma once
#include "core/math/math.h"
#include "rhi/gpu_common.h"

namespace arp::renderer {
// Owned view values shared by scheduling and render-scene visibility.
struct RenderView {
    rhi::Extent2D extent;
    rhi::TextureFormat colorFormat = rhi::TextureFormat::Unknown;
    std::uint64_t frameIndex = 0;
    float deltaSeconds = 0;
    core::Mat4 viewProjection = core::Mat4::identity();
    std::uint32_t layers = UINT32_MAX;
    bool cull = true;
};
} // namespace arp::renderer
