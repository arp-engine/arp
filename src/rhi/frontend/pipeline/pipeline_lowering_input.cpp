#include "rhi/frontend/pipeline/pipeline_lowering_input.h"

#include "rhi/gpu_pipeline.h"

#include <utility>

namespace arp::rhi {
RenderPipelineLoweringInput buildRenderPipelineLoweringInput(const RenderPipelineDesc& desc)
{
    auto validation = validateRenderPipelineState(desc);
    RenderPipelineLoweringInput facts;
    facts.contractVersion = PipelineLoweringValidation::currentVersion;
    facts.validated = validation.success;
    facts.pipelineCacheKey = validation.pipelineCacheKey;
    facts.diagnostics = std::move(validation.diagnostics);
    facts.colorTargetCount = validation.colorTargetCount;
    facts.sampleCount = desc.multisample.sampleCount;
    facts.sampleMask = desc.multisample.sampleMask;
    if (!facts.validated)
        return facts;
    facts.depthOnly = isDepthOnlyRenderPipeline(desc);
    facts.vertexInput = !desc.vertexBuffers.empty();
    facts.resolve = renderPipelineRequiresResolve(desc);
    facts.patchList = desc.topology == PrimitiveTopology::PatchList;
    facts.metalTessellationAbi = facts.patchList && desc.shaderPackage
        && hasMetalTessellationAbi(desc.shaderPackage->reflection, desc.patchControlPointCount);
    facts.dynamicViewportScissor = desc.dynamicViewportScissor;
    facts.stencilEnabled = desc.depthStencil.stencilEnabled;
    facts.depthBiasEnabled = desc.depthStencil.depthBiasEnabled;
    facts.depthBiasClamp = desc.depthStencil.depthBiasClamp;
    for (std::uint32_t index = 0; index < facts.colorTargetCount; ++index) {
        const auto target = effectiveColorTargetAt(desc, index);
        const auto component = [](const BlendComponent& blend) {
            return blend.sourceFactor >= BlendFactor::SrcColor
                || blend.destinationFactor >= BlendFactor::SrcColor;
        };
        facts.componentColorBlendFactors |=
            target.blendEnabled && (component(target.colorBlend) || component(target.alphaBlend));
    }
    return facts;
}

ComputePipelineLoweringInput buildComputePipelineLoweringInput(const ComputePipelineDesc& desc)
{
    auto validation = validateComputePipelineState(desc);
    ComputePipelineLoweringInput facts;
    facts.contractVersion = PipelineLoweringValidation::currentVersion;
    facts.validated = validation.success;
    facts.pipelineCacheKey = validation.pipelineCacheKey;
    facts.diagnostics = std::move(validation.diagnostics);
    return facts;
}
} // namespace arp::rhi
