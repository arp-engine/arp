#pragma once
#include "renderer/pipeline/render_pipeline.h"
#include "renderer/scene_2d_renderer.h"

namespace arp::renderer {
class Scene2DRenderPipeline final : public RenderPipeline {
public:
    explicit Scene2DRenderPipeline(Scene2DRendererDesc configuration)
        : configuration_(std::move(configuration))
    {
        desc_.name = "Scene2D";
    }

    const RenderPipelineDesc& desc() const override { return desc_; }

    RendererResult create(const RenderPipelineCreateContext& context) override
    {
        return create(context, nullptr);
    }

    RendererResult create(
        const RenderPipelineCreateContext& context, const ShaderPackagePreparationDesc& preparation)
    {
        return create(context, &preparation);
    }

    RendererResult prepareAtlas(SpriteAtlasLease atlas)
    {
        return renderer_ ? renderer_->prepareAtlas(atlas)
                         : RendererResult{false, "ARP-2D-PIPELINE-NOT-CREATED"};
    }

    bool readyForFrame(std::uint64_t index) const
    {
        return renderer_ && renderer_->readyForFrame(index);
    }

    std::uint32_t lastDrawCount() const { return renderer_ ? renderer_->lastDrawCount() : 0; }

    RendererResult resize(rhi::Extent2D extent) override
    {
        if (!extent.width || !extent.height)
            return {false, "ARP-2D-PIPELINE-EXTENT"};
        desc_.extent = extent;
        return {true, {}};
    }

    RendererResult render(RenderPipelineContext&) override
    {
        return {false, "ARP-2D-TYPED-FRAME-REQUIRED"};
    }

    RendererResult renderFrame(RenderPipelineContext& context,
        const SpriteDrawPacket& sprites,
        const Viewport2DMapping& mapping,
        core::Vec2 camera,
        float pixelsPerUnit)
    {
        const auto& request = context.request;
        if (!renderer_ || !context.colorTexture)
            return {false, "ARP-2D-PIPELINE-NOT-CREATED"};
        return renderer_->draw(*context.colorTexture,
            sprites,
            mapping,
            camera,
            pixelsPerUnit,
            request.view.frameIndex);
    }

    RendererResult renderGraphFrame(render_graph::FrameGraph& graph,
        rhi::AcquiredSwapchainImage image,
        const SpriteDrawPacket& sprites,
        const Viewport2DMapping& mapping,
        core::Vec2 camera,
        float pixelsPerUnit,
        std::uint64_t frameIndex)
    {
        if (!renderer_)
            return {false, "ARP-2D-PIPELINE-NOT-CREATED"};
        return renderer_->drawGraph(
            graph, std::move(image), sprites, mapping, camera, pixelsPerUnit, frameIndex);
    }

private:
    RendererResult create(
        const RenderPipelineCreateContext& context, const ShaderPackagePreparationDesc* preparation)
    {
        if (renderer_)
            return {false, "ARP-2D-PIPELINE-ALREADY-CREATED"};
        configuration_.colorFormat = context.colorFormat;
        auto renderer = core::makeUnique<Scene2DRenderer>(context.device);
        auto result = preparation ? renderer->create(configuration_, *preparation)
                                  : renderer->create(configuration_);
        if (!result.success)
            return result;
        renderer_ = std::move(renderer);
        desc_.colorFormat = context.colorFormat;
        desc_.extent = context.extent;
        return {true, {}};
    }

    Scene2DRendererDesc configuration_;
    RenderPipelineDesc desc_;
    core::UniquePtr<Scene2DRenderer> renderer_;
};
} // namespace arp::renderer
