#include "core/math/unsigned_range.h"
#include "core/memory/cpu_allocator.h"
#include "rhi/backends/metal/metal_backend_objects.h"
#include "rhi/backends/metal/metal_binding_validation.h"
#include "rhi/backends/metal/metal_bindless_validation.h"
#include "rhi/backends/metal/metal_closed_consumer_geometry.h"
#include "rhi/backends/metal/metal_closed_consumer_native_preparation.h"
#include "rhi/backends/metal/metal_device.h"
#include "rhi/backends/metal/metal_graphics_preparation.h"
#include "rhi/backends/metal/metal_indirect_preparation.h"
#include "rhi/backends/metal/metal_instance_attribute_consumer.h"
#include "rhi/backends/metal/metal_native_pipelines.h"
#include "rhi/backends/metal/metal_native_runtime.h"
#include "rhi/backends/metal/metal_native_secondary.h"
#include "rhi/backends/metal/metal_ordinary_binding.h"
#include "rhi/backends/metal/metal_original_ordinary_command.h"
#include "rhi/backends/metal/metal_staging_upload_pool.h"
#include "rhi/backends/metal/metal_zero_base_indirect_cold_bindings.h"
#include "rhi/backends/metal/metal_zero_base_indirect_consumer_cold_bindings.h"
#include "rhi/backends/metal/metal_zero_base_indirect_packet_storage.h"
#include "rhi/backends/metal/metal_zero_base_indirect_source.h"
#include "rhi/frontend/bindless/bindless_graphics_binding.h"
#include "rhi/frontend/bindless/bindless_shader_package.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/frontend/command/command_attachment_validation.h"
#include "rhi/frontend/command/command_encoder_base.h"
#include "rhi/frontend/descriptor/descriptor_bound_descriptor_slots.h"
#include "rhi/frontend/descriptor/descriptor_resource_validation.h"
#include "rhi/frontend/descriptor/descriptor_set_validation.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/frontend/model/command_indirect_commands.h"
#include "rhi/frontend/model/command_recording_state.h"
#include "rhi/frontend/model/indirect_sequence_range.h"
#include "rhi/frontend/model/transfer_policy.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/gpu_bindless.h"
#include "rhi/gpu_extensions.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/semantics/bindless_original_preparation_lowering.h"
#include "rhi/semantics/bindless_pipeline_interface.h"
#include "rhi/semantics/command_retention_validation.h"
#include "rhi/semantics/command_state_lowering.h"
#include "rhi/semantics/compute_dispatch_recording.h"
#include "rhi/semantics/native_command_lowering.h"
#include "rhi/semantics/push_constant_validation_values.h"
#include "rhi/semantics/resource_memory_barrier.h"
#include "rhi/semantics/viewport_scissor_validation.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

namespace arp::rhi_metal {
using namespace rhi;

core::MutationJournal* MetalRhiNativeCommandPayload::originalOrdinaryJournal() const noexcept
{
    return originalOrdinary_ ? originalOrdinary_->journal_.get() : nullptr;
}

bool MetalRhiNativeCommandPayload::acceptOriginalOrdinaryOwnership() const noexcept
{
    return originalOrdinary_ && originalOrdinary_->sealed_ && readbackWasSubmitted()
        && !submissionFailed_.load(std::memory_order_acquire) && publishOriginalQueueAcceptance();
}

bool MetalRhiNativeCommandPayload::rejectOriginalOrdinary(
    std::string_view message, core::pmr::String& diagnostic)
{
    diagnostic = message;
    if (originalOrdinary_ && originalOrdinary_->owner_ != std::this_thread::get_id())
        return false;
    poisonRecording(diagnostic);
    return false;
}

bool MetalRhiNativeCommandPayload::recordOriginalOrdinaryScope(rhi::CommandUsageKind kind,
    std::uint32_t command,
    const rhi::RenderPassDesc* incoming,
    core::pmr::String& diagnostic,
    std::string_view label)
{
    using K = rhi::CommandUsageKind;
    if (!originalOrdinary_)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-OWNER-MISSING", diagnostic);
    auto& owner = *originalOrdinary_;
    if (const auto* id = owner.preflight(kind, command))
        return rejectOriginalOrdinary(id, diagnostic);
    if ((kind == K::BeginComputePass || kind == K::BeginTransferPass)
        && owner.program_->originalInputs()->originalScalars()->originalArguments()->text(command)
            != label)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-PASS-LABEL", diagnostic);
    if (const auto* id = owner.claim())
        return rejectOriginalOrdinary(id, diagnostic);
    bool recorded = false;
    if (kind == K::BeginRenderPass) {
        const auto& args = std::get<std::shared_ptr<const rhi::RenderPassArguments>>(
            *owner.program_->originalInputs()->descriptorAt(command));
        if (!incoming || !args->matches(*incoming))
            return rejectOriginalOrdinary("RHI-METAL-ORDINARY-PASS-INPUT", diagnostic);
        const auto pass =
            std::find_if(owner.passes_.begin(), owner.passes_.end(), [&](const auto& value) {
                return value.command == command;
            });
        if (pass == owner.passes_.end())
            return rejectOriginalOrdinary("RHI-METAL-ORDINARY-PASS-STORAGE", diagnostic);
        for (const auto& attachment : owner.attachments_)
            if (attachment.command == command) {
                const auto required = attachment.operand < incoming->colorAttachments.size()
                    ? rhi::ResourceState::ColorAttachment
                    : rhi::ResourceState::DepthAttachment;
                if (!rhi::OriginalCommandStateTransaction::ordinaryAttachmentState(
                        *owner.attachmentSource(attachment).originalParentLease()->originalObject(),
                        attachment.initialContent.range(),
                        required,
                        *owner.journal_))
                    return rejectOriginalOrdinary("RHI-METAL-ORDINARY-PASS-STATE", diagnostic);
            }
        recorded = encodeOriginalOrdinary([&] {
            return beginPreparedNativeRenderPass(pass->native, owner.encoderSlot_, diagnostic);
        });
    } else if (incoming) {
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-PASS-INPUT", diagnostic);
    } else {
        recorded = encodeOriginalOrdinary([&] {
            switch (kind) {
            case K::EndRenderPass:
                return recordRenderPassEnd(diagnostic);
            case K::BeginComputePass:
                return beginPreparedNativeComputePass(owner.encoderSlot_, diagnostic);
            case K::EndComputePass:
                return recordComputePassEnd(diagnostic);
            case K::BeginTransferPass:
                return beginPreparedNativeBlitPass(owner.encoderSlot_, diagnostic);
            case K::EndTransferPass:
                return recordBlitPassEnd(diagnostic);
            case K::Finish:
                if (command + 1u != owner.program_->operations().size())
                    return false;
                return finish(diagnostic);
            default:
                return false;
            }
        });
    }
    if (!recorded)
        return rejectOriginalOrdinary(
            diagnostic.empty() ? "RHI-METAL-ORDINARY-NATIVE-SCOPE" : std::string_view(diagnostic),
            diagnostic);
    if (kind == K::EndRenderPass || kind == K::EndComputePass || kind == K::EndTransferPass)
        owner.encoderSlot_->reset();
    owner.computePipeline_ = nullptr;
    owner.graphicsPipeline_ = nullptr;
    owner.descriptor_ = nullptr;
    owner.viewport_ = owner.scissor_ = false;
    owner.consume();
    if (kind == K::Finish) {
        owner.meter_.seal();
        owner.sealed_ = true;
    }
    return true;
}

bool MetalRhiNativeCommandPayload::recordOriginalOrdinaryPipeline(
    std::uint32_t command, const rhi::ComputePipeline& pipeline, core::pmr::String& diagnostic)
{
    constexpr auto kind = rhi::CommandUsageKind::BindComputePipeline;
    if (!originalOrdinary_)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-OWNER-MISSING", diagnostic);
    auto& owner = *originalOrdinary_;
    if (const auto* id = owner.preflight(kind, command))
        return rejectOriginalOrdinary(id, diagnostic);
    const auto& binding = std::get<rhi::OriginalCommandPipelineBinding>(
        *owner.program_->originalInputs()->descriptorAt(command));
    const auto& source = std::get<std::shared_ptr<const rhi::OriginalCommandComputePipelineSource>>(
        owner.program_->originalInputs()
            ->originalScalars()
            ->originalUsage()
            ->originalSources()
            ->sources()[binding.sourceIndex]);
    if (source->originalObject() != &pipeline)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-PIPELINE-INPUT", diagnostic);
    const auto native = metalRhiNativePayloadFor(pipeline);
    if (!native || !encodeOriginalOrdinary([&] {
            return recordComputePipelineBind(native, diagnostic);
        }))
        return rejectOriginalOrdinary(diagnostic.empty() ? "RHI-METAL-ORDINARY-NATIVE-PIPELINE"
                                                         : std::string_view(diagnostic),
            diagnostic);
    owner.computePipeline_ = &pipeline;
    owner.descriptor_ = nullptr;
    owner.consume();
    return true;
}

bool MetalRhiNativeCommandPayload::recordOriginalOrdinaryPipeline(
    std::uint32_t command, const rhi::RenderPipeline& pipeline, core::pmr::String& diagnostic)
{
    constexpr auto kind = rhi::CommandUsageKind::BindGraphicsPipeline;
    if (!originalOrdinary_)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-OWNER-MISSING", diagnostic);
    auto& owner = *originalOrdinary_;
    if (const auto* id = owner.preflight(kind, command))
        return rejectOriginalOrdinary(id, diagnostic);
    const auto& binding = std::get<rhi::OriginalCommandPipelineBinding>(
        *owner.program_->originalInputs()->descriptorAt(command));
    const auto& source =
        std::get<std::shared_ptr<const rhi::OriginalCommandGraphicsPipelineSource>>(
            owner.program_->originalInputs()
                ->originalScalars()
                ->originalUsage()
                ->originalSources()
                ->sources()[binding.sourceIndex]);
    if (source->originalObject() != &pipeline)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-PIPELINE-INPUT", diagnostic);
    const auto native = metalRhiNativePayloadFor(pipeline);
    if (!native || !encodeOriginalOrdinary([&] {
            return recordGraphicsPipelineBind(native, diagnostic);
        }))
        return rejectOriginalOrdinary(diagnostic.empty() ? "RHI-METAL-ORDINARY-NATIVE-PIPELINE"
                                                         : std::string_view(diagnostic),
            diagnostic);
    owner.graphicsPipeline_ = &pipeline;
    owner.descriptor_ = nullptr;
    owner.viewport_ = owner.scissor_ = false;
    owner.consume();
    return true;
}

bool MetalRhiNativeCommandPayload::recordOriginalOrdinaryDescriptor(std::uint32_t command,
    std::uint32_t set,
    const rhi::DescriptorSet& descriptor,
    const std::uint32_t* offsets,
    std::uint32_t offsetCount,
    core::pmr::String& diagnostic)
{
    if (!originalOrdinary_)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-OWNER-MISSING", diagnostic);
    auto& owner = *originalOrdinary_;
    const bool compute = bool(nativeComputeEncoder_);
    const auto kind = compute ? rhi::CommandUsageKind::BindComputeDescriptor
                              : rhi::CommandUsageKind::BindRenderDescriptor;
    if (const auto* id = owner.preflight(kind, command))
        return rejectOriginalOrdinary(id, diagnostic);
    const auto& binding = std::get<rhi::OriginalCommandDescriptorBinding>(
        *owner.program_->originalInputs()->descriptorAt(command));
    const auto& sources = owner.program_->originalInputs()
                              ->originalScalars()
                              ->originalUsage()
                              ->originalSources()
                              ->sources();
    const auto& source = std::get<std::shared_ptr<const rhi::OriginalCommandDescriptorSetSource>>(
        sources[binding.sourceIndex]);
    const auto& scalar = owner.program_->originalInputs()
                             ->originalScalars()
                             ->originalArguments()
                             ->records()[command]
                             .scalar;
    if (offsets || offsetCount || source->originalObject() != &descriptor
        || set != source->frozenLogicalSet()
        || scalar.get<rhi::CommandScalarArguments::DescriptorBinding>()->set != set)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-DESCRIPTOR-INPUT", diagnostic);
    if (compute ? std::get<std::shared_ptr<const rhi::OriginalCommandComputePipelineSource>>(
                      sources[binding.pipelineSourceIndex])
                      ->originalObject()
                != owner.computePipeline_
                : std::get<std::shared_ptr<const rhi::OriginalCommandGraphicsPipelineSource>>(
                      sources[binding.pipelineSourceIndex])
                      ->originalObject()
                != owner.graphicsPipeline_)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-DESCRIPTOR-PIPELINE", diagnostic);
    const auto native = metalRhiOriginalSynchronousPayloadFor(source);
    if (!native || !encodeOriginalOrdinary([&] {
            return recordDescriptorSetBindContents(set,
                native,
                compute ? rhi::ShaderStage::Compute
                        : rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
                nullptr,
                0u,
                diagnostic,
                true);
        }))
        return rejectOriginalOrdinary(diagnostic.empty() ? "RHI-METAL-ORDINARY-NATIVE-DESCRIPTOR"
                                                         : std::string_view(diagnostic),
            diagnostic);
    owner.descriptor_ = &descriptor;
    owner.consume();
    return true;
}

bool MetalRhiNativeCommandPayload::recordOriginalOrdinaryScalar(
    std::uint32_t command, const rhi::CommandScalarArguments& scalar, core::pmr::String& diagnostic)
{
    using K = rhi::CommandUsageKind;
    if (!originalOrdinary_)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-OWNER-MISSING", diagnostic);
    auto& owner = *originalOrdinary_;
    if (const auto* id = owner.preflight(scalar.kind(), command))
        return rejectOriginalOrdinary(id, diagnostic);
    const auto& expected = owner.program_->originalInputs()
                               ->originalScalars()
                               ->originalArguments()
                               ->records()[command];
    if (!expected.scalar.matches(scalar) || expected.offsetCount || expected.byteCount)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-SCALAR-INPUT", diagnostic);
    if (const auto* id = owner.validatePending())
        return rejectOriginalOrdinary(id, diagnostic);
    const bool recorded = encodeOriginalOrdinary([&] {
        switch (scalar.kind()) {
        case K::SetViewport:
            return owner.graphicsPipeline_
                && recordSetViewport(*scalar.get<rhi::ViewportState>(), diagnostic);
        case K::SetScissor:
            return owner.graphicsPipeline_
                && recordSetScissor(*scalar.get<rhi::ScissorState>(), diagnostic);
        case K::Draw: {
            const auto& draw = *scalar.get<rhi::CommandScalarArguments::Draw>();
            return owner.graphicsPipeline_ && owner.descriptor_ && owner.viewport_ && owner.scissor_
                && recordDraw(draw.vertices,
                    draw.instances,
                    draw.firstVertex,
                    draw.firstInstance,
                    diagnostic);
        }
        case K::Dispatch: {
            const auto& groups = *scalar.get<rhi::CommandScalarArguments::Dispatch>();
            const auto found = std::find_if(
                owner.dispatches_.begin(), owner.dispatches_.end(), [&](const auto& value) {
                    return value.command == command;
                });
            if (!owner.computePipeline_ || !owner.descriptor_ || found == owner.dispatches_.end())
                return false;
            const auto& source =
                std::get<std::shared_ptr<const rhi::OriginalCommandComputePipelineSource>>(
                    owner.program_->originalInputs()
                        ->originalScalars()
                        ->originalUsage()
                        ->originalSources()
                        ->sources()[found->pipelineSource]);
            if (source->originalObject() != owner.computePipeline_
                || found->frozen.diagnostic(source, {groups.x, groups.y, groups.z}))
                return false;
            const auto& local =
                source->originalPipeline()->originalComputeCreation()->definition().computeShader;
            if (!computePipeline_
                || computePipeline_->computeWorkgroupSizeX != local.computeWorkgroupSizeX
                || computePipeline_->computeWorkgroupSizeY != local.computeWorkgroupSizeY
                || computePipeline_->computeWorkgroupSizeZ != local.computeWorkgroupSizeZ)
                return false;
            return recordDispatch(groups.x, groups.y, groups.z, diagnostic);
        }
        default:
            return false;
        }
    });
    if (!recorded)
        return rejectOriginalOrdinary(
            diagnostic.empty() ? "RHI-METAL-ORDINARY-NATIVE-SCALAR" : std::string_view(diagnostic),
            diagnostic);
    if (scalar.kind() == K::SetViewport)
        owner.viewport_ = true;
    if (scalar.kind() == K::SetScissor)
        owner.scissor_ = true;
    owner.consume();
    return true;
}

bool MetalRhiNativeCommandPayload::recordOriginalOrdinaryTransition(std::uint32_t command,
    rhi::GpuBuffer& object,
    const rhi::ResourceBarrierDesc& desc,
    core::pmr::String& diagnostic)
{
    constexpr auto kind = rhi::CommandUsageKind::BufferBarrier;
    if (!originalOrdinary_)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-OWNER-MISSING", diagnostic);
    auto& owner = *originalOrdinary_;
    if (const auto* id = owner.preflight(kind, command))
        return rejectOriginalOrdinary(id, diagnostic);
    const auto& operation = owner.program_->operations()[command];
    const auto* input = owner.program_->originalInputs()->descriptorAt(command);
    const auto* expected = input ? std::get_if<rhi::ResourceDependencyArguments>(input) : nullptr;
    const auto& usage = *owner.program_->originalInputs()->originalScalars()->originalUsage();
    if (!expected || !expected->matches(kind, desc) || operation.referenceCount != 1u
        || std::get<std::shared_ptr<const rhi::OriginalCommandBufferLease>>(
               usage.originalSources()
                   ->sources()[usage.references()[operation.firstReference].sourceIndex])
                ->originalObject()
            != &object)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-BARRIER-INPUT", diagnostic);
    if (const auto* id = owner.claim())
        return rejectOriginalOrdinary(id, diagnostic);
    if (!rhi::OriginalCommandStateTransaction::ordinaryBufferState(
            object, desc.before, *owner.journal_))
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-BARRIER-STATE", diagnostic);
    if (!encodeOriginalOrdinary([&] {
            return recordBufferBarrier(diagnostic);
        }))
        return rejectOriginalOrdinary(diagnostic, diagnostic);
    const auto changed = setMetalRhiBufferStateForBarrier(object, desc, owner.journal_.get());
    if (!changed.ok())
        return rejectOriginalOrdinary(changed.status().diagnosticIdView(), diagnostic);
    owner.consume();
    return true;
}

bool MetalRhiNativeCommandPayload::recordOriginalOrdinaryTransition(std::uint32_t command,
    rhi::GpuTexture& object,
    const rhi::ResourceBarrierDesc& desc,
    core::pmr::String& diagnostic)
{
    constexpr auto kind = rhi::CommandUsageKind::TextureBarrier;
    if (!originalOrdinary_)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-OWNER-MISSING", diagnostic);
    auto& owner = *originalOrdinary_;
    if (const auto* id = owner.preflight(kind, command))
        return rejectOriginalOrdinary(id, diagnostic);
    const auto& operation = owner.program_->operations()[command];
    const auto* input = owner.program_->originalInputs()->descriptorAt(command);
    const auto* expected = input ? std::get_if<rhi::ResourceDependencyArguments>(input) : nullptr;
    const auto& usage = *owner.program_->originalInputs()->originalScalars()->originalUsage();
    if (!expected || !expected->matches(kind, desc) || operation.referenceCount != 1u
        || std::get<std::shared_ptr<const rhi::OriginalCommandTextureLease>>(
               usage.originalSources()
                   ->sources()[usage.references()[operation.firstReference].sourceIndex])
                ->originalObject()
            != &object)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-BARRIER-INPUT", diagnostic);
    if (const auto* id = owner.claim())
        return rejectOriginalOrdinary(id, diagnostic);
    if (!rhi::OriginalCommandStateTransaction::ordinaryAttachmentState(
            object, desc.textureSubresources, desc.before, *owner.journal_))
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-BARRIER-STATE", diagnostic);
    if (!encodeOriginalOrdinary([&] {
            return recordTextureBarrier(diagnostic);
        }))
        return rejectOriginalOrdinary(
            diagnostic.empty() ? "RHI-METAL-ORDINARY-BARRIER-CLAIM" : std::string_view(diagnostic),
            diagnostic);
    if (const auto* id = rhi::OriginalCommandStateTransaction::transitionOrdinaryAttachment(
            object, desc, *owner.journal_))
        return rejectOriginalOrdinary(id, diagnostic);
    owner.consume();
    return true;
}

bool MetalRhiNativeCommandPayload::recordOriginalOrdinaryCopy(
    std::uint32_t command, const rhi::TextureToBufferCopyDesc& desc, core::pmr::String& diagnostic)
{
    constexpr auto kind = rhi::CommandUsageKind::TextureToBufferCopy;
    if (!originalOrdinary_)
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-OWNER-MISSING", diagnostic);
    auto& owner = *originalOrdinary_;
    if (const auto* id = owner.preflight(kind, command))
        return rejectOriginalOrdinary(id, diagnostic);
    const auto* input = owner.program_->originalInputs()->descriptorAt(command);
    const auto* expected = input ? std::get_if<rhi::TransferCopyArguments>(input) : nullptr;
    if (!expected || !expected->matches(desc))
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-COPY-INPUT", diagnostic);
    const auto& operation = owner.program_->operations()[command];
    const auto& usage = *owner.program_->originalInputs()->originalScalars()->originalUsage();
    const auto& sources = usage.originalSources()->sources();
    const auto& source = std::get<std::shared_ptr<const rhi::OriginalCommandTextureLease>>(
        sources[usage.references()[operation.firstReference].sourceIndex]);
    const auto& destination = std::get<std::shared_ptr<const rhi::OriginalCommandBufferLease>>(
        sources[usage.references()[operation.firstReference + 1u].sourceIndex]);
    if (destination->originalObject()->gpuTransferWritesSealed()
        || !rhi::OriginalCommandStateTransaction::ordinaryAttachmentState(*source->originalObject(),
            desc.textureSubresources,
            rhi::ResourceState::CopySrc,
            *owner.journal_)
        || !rhi::OriginalCommandStateTransaction::ordinaryBufferState(
            *destination->originalObject(), rhi::ResourceState::CopyDst, *owner.journal_))
        return rejectOriginalOrdinary("RHI-METAL-ORDINARY-COPY-STATE", diagnostic);
    if (!encodeOriginalOrdinary([&] {
            return recordBlitTextureToBufferContents(desc, diagnostic);
        }))
        return rejectOriginalOrdinary(diagnostic, diagnostic);
    owner.consume();
    return true;
}

void MetalRhiNativeCommandPayload::cancelClosedConsumerReservation(bool failure) noexcept
{
    if (closedConsumerNative_) {
        closedConsumerNative_->states()->rollback();
        for (const auto& slot : closedConsumerNative_->slots())
            if (slot)
                slot->reset();
        if (closedConsumerSequence_)
            (void)closedConsumerSequence_->transition(failure
                    ? rhi::GpuIndirectOutputLifetimeContract::Status::Failed
                    : rhi::GpuIndirectOutputLifetimeContract::Status::Abandoned,
                closedConsumerNative_->reservation()->preparation()->facts().identity);
    }
    if (closedConsumerReservation_)
        closedConsumerReservation_->cancel(failure);
    closedConsumerNative_.reset();
    closedConsumerReservation_.reset();
}

} // namespace arp::rhi_metal
