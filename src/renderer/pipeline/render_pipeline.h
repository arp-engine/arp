#pragma once

#include "core/api.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/particles/prepared_particle_frame.h"
#include "renderer/pipeline/owned_render_payload.h"
#include "renderer/render_graph/render_graph.h"
#include "renderer/renderer_result.h"
#include "renderer/scene/render_view.h"
#include "rhi/gpu_device.h"
#include "rhi/gpu_swapchain.h"
#include "rhi/semantics/render_target_coordinates.h"

#include <cstdint>
#include <functional>
#include <string>

namespace arp::renderer {

class GuiRenderer;

struct RenderPipelineDesc {
    std::pmr::string name = "RenderPipeline";
    rhi::TextureFormat colorFormat = rhi::TextureFormat::Unknown;
    rhi::TextureFormat depthFormat = rhi::TextureFormat::Unknown;
    rhi::Extent2D extent;
    bool usesDepth = false;
};

struct RenderFrameRequest {
    RenderView view;
    OwnedRenderPayload ownedPayload;
};

struct RenderPipelineCreateContext {
    rhi::GpuDevice& device;
    rhi::TextureFormat colorFormat = rhi::TextureFormat::Unknown;
    rhi::TextureFormat depthFormat = rhi::TextureFormat::Unknown;
    rhi::Extent2D extent;
    rhi::semantics::TextureUvYTransform sampledColorInputUvYTransform =
        rhi::semantics::TextureUvYTransform::Identity;
};

struct RenderPipelineContext {
    rhi::AcquiredFrame frame;
    rhi::RenderTargetDesc colorTarget;
    const rhi::DepthTargetDesc* depthTarget = nullptr;
    rhi::GpuTexture* colorTexture = nullptr;
    rhi::GpuTexture* depthTexture = nullptr;
    const RenderFrameRequest& request;
};

enum class RenderGraphPostprocessPass {
    Fxaa,
    Taa,
};

struct RenderGraphPostprocessContext {
    RenderGraphPostprocessPass pass = RenderGraphPostprocessPass::Fxaa;
    rhi::GpuTexture* sourceColor = nullptr;

    bool valid() const { return sourceColor != nullptr; }
};

struct RenderGraphColorTargetContext {
    rhi::RenderTargetDesc colorTarget;
    rhi::GpuTexture* colorTexture = nullptr;

    bool colorValid() const
    {
        return colorTexture != nullptr && colorTarget.target.isValid()
            && colorTarget.extent.width > 0u && colorTarget.extent.height > 0u
            && colorTarget.format != rhi::TextureFormat::Unknown;
    }

    bool valid() const { return colorValid(); }
};

struct RenderPipelineGraphCompositionContext {
    rhi::AcquiredFrame frame;
    RenderFrameRequest request;
    bool sceneEnabled = false;
};

struct RenderPipelineFrameFeatures {
    std::function<void(render_graph::RenderContext&, const RenderGraphColorTargetContext&)>
        particlesWithColor;
    render_graph::FrameGraph::ExecuteCallback gui;
    render_graph::FrameGraph::ExecuteCallback debugOverlay;
    PreparedParticleFrame particleInputs;
    // Borrowed during composition only. The graph retains the imported atlas and index buffer.
    const GuiRenderer* guiInputs = nullptr;
};

class ARP_API RenderPipeline {
public:
    virtual ~RenderPipeline() = default;
    virtual const RenderPipelineDesc& desc() const = 0;
    virtual RendererResult create(const RenderPipelineCreateContext& context) = 0;
    virtual RendererResult resize(rhi::Extent2D extent) = 0;

    // Declared mutable input requirement only; platform owns frame admission.
    // Default means this pipeline declares no pending input lease.
    virtual bool frameInputsReady(std::uint32_t) const { return true; }

    virtual RendererResult render(RenderPipelineContext& context) = 0;
    virtual RendererResult recordGraph(
        render_graph::RenderContext& graphContext, RenderPipelineContext& context);
    virtual RendererResult composeGraph(render_graph::FrameGraph& graph,
        render_graph::TextureHandle backbuffer,
        const RenderPipelineGraphCompositionContext& context,
        RenderPipelineFrameFeatures frameFeatures);

    virtual bool supportsGraphPostprocess(RenderGraphPostprocessPass) const { return false; }

    virtual RendererResult recordGraphPostprocess(
        render_graph::RenderContext&, RenderPipelineContext&, const RenderGraphPostprocessContext&)
    {
        return RendererResult{
            false, "render pipeline does not support the requested graph postprocess pass"};
    }

    // Slot-independent mutable inputs must be ready before requesting a native
    // drawable: its acquisition may itself depend on previous GPU/present work.
    // This polls actual input-owner completion; it never waits or proves WSI
    // completion. Default declares no such shared input requirement. Private
    // per-slot inputs remain governed by frameInputsReady after acquisition.
    virtual bool sharedFrameInputsReady() const { return true; }
};

} // namespace arp::renderer
