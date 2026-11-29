#pragma once

#include "rhi/gpu_commands.h"
#include "rhi/semantics/resource_state_sequence.h"

namespace arp::rhi::semantics {

enum class CommandBatchDomain { Shader, Graphics, BufferTransfer, TextureUpload, GraphicsBufferCopy };

class CommandBatchPassContract final {
public:
    static const char* validate(const RenderPassDesc& desc) noexcept
    {
        return !desc.subpasses.empty() || desc.layeredRendering
            ? "RHI-COMMAND-BATCH-RENDER-PASS-DOMAIN"
            : nullptr;
    }
};

// Same-queue usage scopes. Native replay closes passes before dependencies.
// Domain selection is validation only; it never admits a recording profile.
class CommandBatchBarrierLowering final {
public:
    static const char* transition(const ResourceBarrierDesc& desc,
        bool texture,
        CommandBatchDomain domain = CommandBatchDomain::Shader) noexcept
    {
        if (desc.before == desc.after)
            return "RHI-COMMAND-BATCH-BARRIER-NO-OP";
        if (const auto* id = RecordedResourceStateSequence::validateBarrier(desc, desc.before))
            return id;
        if (!state(desc.before, texture, true, domain)
            || !state(desc.after, texture, false, domain))
            return "RHI-COMMAND-BATCH-BARRIER-DOMAIN";
        return scope(desc.sourceStages,
                   desc.sourceAccess,
                   texture && domain != CommandBatchDomain::TextureUpload
                       ? CommandBatchDomain::Shader
                       : domain)
                && scope(desc.destinationStages,
                    desc.destinationAccess,
                    texture && domain != CommandBatchDomain::TextureUpload
                        ? CommandBatchDomain::Shader
                        : domain)
            ? nullptr
            : "RHI-COMMAND-BATCH-BARRIER-DOMAIN";
    }

    static const char* memory(const ResourceMemoryBarrierDesc& desc,
        ResourceState current,
        bool texture = false,
        CommandBatchDomain domain = CommandBatchDomain::Shader) noexcept
    {
        if (const auto* id = RecordedResourceStateSequence::validateMemoryBarrier(desc, current))
            return id;
        if (!scope(desc.sourceStages,
                desc.sourceAccess,
                texture && domain != CommandBatchDomain::TextureUpload ? CommandBatchDomain::Shader
                                                                       : domain)
            || !scope(desc.destinationStages,
                desc.destinationAccess,
                texture && domain != CommandBatchDomain::TextureUpload ? CommandBatchDomain::Shader
                                                                       : domain)
            || !state(current, texture, false, domain))
            return "RHI-COMMAND-BATCH-BARRIER-DOMAIN";
        return nullptr;
    }

private:
    static bool state(
        ResourceState value, bool texture, bool source, CommandBatchDomain domain) noexcept
    {
        if (domain == CommandBatchDomain::TextureUpload)
            return texture
                && (value == ResourceState::CopyDst || value == ResourceState::ShaderRead);
        if (domain == CommandBatchDomain::BufferTransfer)
            return !texture
                && ((source && value == ResourceState::Undefined) || value == ResourceState::CopySrc
                    || value == ResourceState::CopyDst || value == ResourceState::ShaderRead);
        if (domain == CommandBatchDomain::GraphicsBufferCopy && !texture
            && (value == ResourceState::CopySrc || value == ResourceState::CopyDst))
            return true;
        return (source && value == ResourceState::Undefined) || value == ResourceState::ShaderRead
            || value == ResourceState::ShaderWrite
            || (texture
                && (value == ResourceState::ColorAttachment
                    || value == ResourceState::DepthAttachment || value == ResourceState::Present));
    }

    static bool scope(
        PipelineStage stages, ResourceAccess access, CommandBatchDomain domain) noexcept
    {
        if (domain == CommandBatchDomain::TextureUpload) {
            const auto permittedStages = PipelineStage::Transfer | PipelineStage::VertexShader
                | PipelineStage::FragmentShader | PipelineStage::ComputeShader;
            const auto permittedAccess = ResourceAccess::TransferWrite | ResourceAccess::ShaderRead;
            return (stages & permittedStages) == stages && (access & permittedAccess) == access;
        }
        if (domain == CommandBatchDomain::BufferTransfer) {
            const auto permittedStages =
                PipelineStage::TopOfPipe | PipelineStage::Transfer | PipelineStage::VertexInput;
            const auto permittedAccess = ResourceAccess::TransferRead
                | ResourceAccess::TransferWrite | ResourceAccess::VertexAttributeRead
                | ResourceAccess::IndexRead;
            return (stages & permittedStages) == stages && (access & permittedAccess) == access;
        }
        auto permittedStages = PipelineStage::TopOfPipe | PipelineStage::VertexShader
            | PipelineStage::FragmentShader | PipelineStage::ComputeShader
            | PipelineStage::ColorAttachmentOutput | PipelineStage::DepthStencil
            | PipelineStage::Present;
        auto permittedAccess = ResourceAccess::ShaderRead | ResourceAccess::ShaderWrite
            | ResourceAccess::ColorAttachmentRead | ResourceAccess::ColorAttachmentWrite
            | ResourceAccess::DepthStencilRead | ResourceAccess::DepthStencilWrite
            | ResourceAccess::PresentRead;
        if (domain == CommandBatchDomain::Graphics || domain == CommandBatchDomain::GraphicsBufferCopy) {
            permittedStages = permittedStages | PipelineStage::VertexInput;
            permittedAccess =
                permittedAccess | ResourceAccess::VertexAttributeRead | ResourceAccess::IndexRead;
        }
        if (domain == CommandBatchDomain::GraphicsBufferCopy) {
            permittedStages = permittedStages | PipelineStage::Transfer;
            permittedAccess = permittedAccess | ResourceAccess::TransferRead | ResourceAccess::TransferWrite;
        }
        return (stages & permittedStages) == stages && (access & permittedAccess) == access;
    }
};
} // namespace arp::rhi::semantics
