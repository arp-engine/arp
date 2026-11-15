#pragma once

#include "rhi/frontend/model/graphics_contract_input.h"
#include "rhi/gpu_commands.h"

namespace arp::rhi {

inline GraphicsPipelineStateInput buildGraphicsPipelineStateInput(
    const RenderPipelineDesc& source) noexcept
{
    GraphicsPipelineStateInput input;
    input.contractVersion = GraphicsPipelineStateInput::currentVersion;
    input.colorFormat = source.colorFormat;
    input.depthFormat = source.depthFormat;
    input.colorTargets = source.colorTargets;
    input.depthStencil = source.depthStencil;
    input.topology = source.topology;
    input.multisample = source.multisample;
    input.hasViewport = source.hasViewport;
    input.hasScissor = source.hasScissor;
    input.dynamicViewportScissor = source.dynamicViewportScissor;
    input.vertexBuffers = source.vertexBuffers;
    input.subpassIndex = source.subpassIndex;
    input.patchControlPointCount = source.patchControlPointCount;
    input.renderPassCompatibilityEnabled = source.renderPassCompatibility.enabled();
    const auto entry = [](const ShaderEntrypoint& shader) noexcept {
        return GraphicsShaderEntryInput{shader.stage, shader.entryPoint, shader.modulePath};
    };
    input.tessellationControlShader = entry(source.tessellationControlShader);
    input.tessellationEvaluationShader = entry(source.tessellationEvaluationShader);
    input.effectiveColorTargetCount = effectiveColorTargetCount(source);
    input.effectiveDepthStencilFormat = effectiveDepthStencilFormat(source);
    if (input.effectiveColorTargetCount)
        input.effectiveFirstColorTarget = effectiveColorTargetAt(source, 0u);
    return input;
}

inline OpaqueDepthAttachmentInput buildOpaqueDepthAttachmentInput(
    const RenderPipelineDesc& pipeline, const RenderPassDesc& pass) noexcept
{
    OpaqueDepthAttachmentInput input;
    input.contractVersion = OpaqueDepthAttachmentInput::currentVersion;
    input.pipelineFormat = effectiveDepthStencilFormat(pipeline);
    input.pipelineDepth = pipeline.depthStencil;
    input.hasDepthStencilAttachment = pass.hasDepthStencilAttachment;
    const auto& attachment = pass.depthStencilAttachment;
    input.attachmentFormat = attachment.format;
    input.depthReadOnly = attachment.depthReadOnly;
    input.depthLoadOp = attachment.depthLoadOp;
    input.depthStoreOp = attachment.depthStoreOp;
    input.stencilLoadOp = attachment.stencilLoadOp;
    input.stencilStoreOp = attachment.stencilStoreOp;
    return input;
}
} // namespace arp::rhi
