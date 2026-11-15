#pragma once
#include "renderer/pipeline/render_pipeline.h"
#include "renderer/pipeline/scene_runtime_semantics.h"

namespace arp::test {
using renderer::RendererResult;
using renderer::RenderPipeline;
using renderer::RenderPipelineContext;
using renderer::RenderPipelineCreateContext;
using renderer::RenderPipelineDesc;
using renderer::RenderPipelineFrameFeatures;
using renderer::RenderPipelineGraphCompositionContext;
using renderer::SceneRuntimeRenderPipelineSemanticRecord;

// Structural graph validator only. Never admitted on a native GPU backend.
class SceneRuntimeNullPipeline final : public RenderPipeline {
public:
    SceneRuntimeNullPipeline();

    const RenderPipelineDesc& desc() const override;
    RendererResult create(const RenderPipelineCreateContext& context) override;
    RendererResult resize(rhi::Extent2D extent) override;
    RendererResult render(RenderPipelineContext& context) override;
    RendererResult composeGraph(render_graph::FrameGraph& graph,
        render_graph::TextureHandle backbuffer,
        const RenderPipelineGraphCompositionContext& context,
        RenderPipelineFrameFeatures frameFeatures) override;

    const SceneRuntimeRenderPipelineSemanticRecord& lastSemanticRecord() const;

private:
    RenderPipelineDesc desc_;
    rhi::GpuDevice* device_ = nullptr;
    SceneRuntimeRenderPipelineSemanticRecord lastSemanticRecord_;
};

} // namespace arp::test
