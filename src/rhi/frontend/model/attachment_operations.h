#pragma once

#include "rhi/gpu_resource_types.h"
#include "rhi/gpu_subpass.h"

namespace arp::rhi {

enum class LoadOp { Load, Clear, DontCare };

enum class StoreOp { Store, DontCare };

struct RenderPassColorAttachmentDesc {
    core::pmr::String label{&core::defaultCpuMemoryResource()};
    GpuResourceId target;
    TextureFormat format = TextureFormat::Unknown;
    LoadOp loadOp = LoadOp::Load;
    StoreOp storeOp = StoreOp::Store;
    bool hasResolveTarget = false;
    GpuResourceId resolveTarget;
    Color clearColor;
};

struct RenderPassDepthStencilAttachmentDesc {
    core::pmr::String label{&core::defaultCpuMemoryResource()};
    GpuResourceId target;
    TextureFormat format = TextureFormat::Unknown;
    LoadOp depthLoadOp = LoadOp::Load;
    StoreOp depthStoreOp = StoreOp::Store;
    LoadOp stencilLoadOp = LoadOp::Load;
    StoreOp stencilStoreOp = StoreOp::Store;
    // DepthStencilAttachmentInput/1. Clear values are L2 intent, including
    // when the selected load operation does not consume them. Read-only
    // enforcement requires a complete pass/pipeline proof and currently fails
    // closed on every backend.
    float depthClearValue = 1.0f;
    std::uint32_t stencilClearValue = 0u;
    bool depthReadOnly = false;
    bool stencilReadOnly = false;
};

struct RenderPassDesc {
    core::pmr::String colorTargetName{&core::defaultCpuMemoryResource()};
    core::pmr::String label{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<RenderPassColorAttachmentDesc> colorAttachments{
        &core::defaultCpuMemoryResource()};
    bool hasDepthStencilAttachment = false;
    RenderPassDepthStencilAttachmentDesc depthStencilAttachment;

    /// Multi-subpass layout. Empty (default) = single subpass with all color
    /// attachments + depth (existing behavior). Non-empty = explicit subpass
    /// layout; the backend creates a render pass with subpassCount > 1 and
    /// the executor calls nextSubpass() between subpass recordings.
    core::pmr::Vector<SubpassDesc> subpasses{&core::defaultCpuMemoryResource()};
    /// Dependencies between subpasses (tile-local barriers). Ignored when
    /// `subpasses` is empty.
    core::pmr::Vector<SubpassDependency> subpassDependencies{&core::defaultCpuMemoryResource()};
    /// Explicit opt-in for rendering to a 2D texture-array view. Every color,
    /// resolve, and depth attachment must expose the same layer count greater
    /// than one, and the selected fragment entry point must declare the
    /// render-target-array-index ABI. A multi-layer view is never interpreted
    /// as layered rendering implicitly.
    bool layeredRendering = false;
};

} // namespace arp::rhi
