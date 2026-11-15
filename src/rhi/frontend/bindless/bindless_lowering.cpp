#include "rhi/gpu_bindless.h"
#include "rhi/gpu_commands.h"

namespace arp::rhi {

namespace {
template <class ColorAt>
ValidationResult inspectBindlessRenderPass(std::size_t colors,
    ColorAt colorAt,
    TextureFormat depth,
    std::uint32_t samples,
    bool complex,
    const RenderPassDesc& pass)
{
    if (!pass.subpasses.empty() || !pass.subpassDependencies.empty() || pass.layeredRendering
        || complex || samples != 1u)
        return {false, "RHI-BINDLESS-RENDER-PASS-ABI-UNAVAILABLE"};
    if (colors != pass.colorAttachments.size()
        || depth
            != (pass.hasDepthStencilAttachment ? pass.depthStencilAttachment.format
                                               : TextureFormat::Unknown))
        return {false, "RHI-BINDLESS-RENDER-PASS-FORMAT-MISMATCH"};
    for (std::size_t i = 0; i < pass.colorAttachments.size(); ++i) {
        const auto& attachment = pass.colorAttachments[i];
        if (!attachment.target.isValid() || attachment.format != colorAt(i))
            return {false, "RHI-BINDLESS-RENDER-PASS-FORMAT-MISMATCH"};
        if (attachment.hasResolveTarget)
            return {false, "RHI-BINDLESS-RENDER-PASS-ABI-UNAVAILABLE"};
    }
    if ((pass.hasDepthStencilAttachment && !pass.depthStencilAttachment.target.isValid())
        || (pass.colorAttachments.empty() && !pass.hasDepthStencilAttachment))
        return {false, "RHI-BINDLESS-RENDER-PASS-FORMAT-MISMATCH"};
    return {true, {}};
}
} // namespace

ValidationResult validateBindlessRenderPass(
    const RenderPipelineDesc& pipeline, const RenderPassDesc& pass)
{
    return inspectBindlessRenderPass(
        effectiveColorTargetCount(pipeline),
        [&](std::size_t i) {
            return effectiveColorTargetAt(pipeline, i).format;
        },
        effectiveDepthStencilFormat(pipeline),
        pipeline.multisample.sampleCount,
        pipeline.subpassIndex || pipeline.renderPassCompatibility.enabled(),
        pass);
}

ValidationResult validateBindlessRenderPass(
    const PipelineValidationReport& pipeline, const RenderPassDesc& pass)
{
    // Only an already validated direct pipeline may use this recording view.
    if (!pipeline.success || pipeline.colorTargetCount != pipeline.colorFormats.size())
        return {false, "RHI-BINDLESS-PIPELINE-REPORT-INVALID"};
    return inspectBindlessRenderPass(
        pipeline.colorFormats.size(),
        [&](std::size_t i) {
            return pipeline.colorFormats[i];
        },
        pipeline.depthStencilFormat,
        pipeline.sampleCount,
        false,
        pass);
}

} // namespace arp::rhi
