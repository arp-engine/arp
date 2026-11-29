#include "core/memory/cpu_allocator.h"
#include "rhi/backends/webgpu/webgpu_attachment_operation_lowering.h"
#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_binding_space_lowering.h"
#include "rhi/backends/webgpu/webgpu_descriptor_dynamic_offset_validation.h"
#include "rhi/backends/webgpu/webgpu_native_buffer_map_receipt.h"
#include "rhi/backends/webgpu/webgpu_native_command_payload_impl.h"
#include "rhi/backends/webgpu/webgpu_native_command_preparation.h"
#include "rhi/backends/webgpu/webgpu_native_dynamic_offsets.h"
#include "rhi/backends/webgpu/webgpu_native_string_view.h"
#include "rhi/backends/webgpu/webgpu_ordinary_completion_retention.h"
#include "rhi/backends/webgpu/webgpu_original_geometry_content.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/command/prototype_command_batch_validation.h"
#include "rhi/frontend/model/command_indirect_commands.h"
#include "rhi/frontend/model/command_recording_state.h"
#include "rhi/frontend/pipeline/pipeline_definition_identity.h"
#include "rhi/frontend/transfer/transfer_readback_borrowed_retirement.h"
#include "rhi/gpu_common.h"
#include "rhi/gpu_extensions.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/semantics/command_state_lowering.h"
#include "rhi/semantics/push_constant_upload.h"
#include "rhi/semantics/push_constant_validation_values.h"
#include "rhi/semantics/viewport_scissor_validation.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <utility>

#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
#include <emscripten/emscripten.h>
#endif

#include "core/diagnostics/diagnostic_error.h"
#include "rhi/backends/webgpu/webgpu_command_batch.h"
#include "rhi/backends/webgpu/webgpu_native_command_payload_impl.h"
#include "rhi/backends/webgpu/webgpu_native_string_view.h"
#include "rhi/backends/webgpu/webgpu_original_geometry_content.h"
#include "rhi/backends/webgpu/webgpu_staging_upload_pool.h"
#include "rhi/backends/webgpu/webgpu_transfer_copy_validation.h"
#include "rhi/frontend/command/command_attachment_validation.h"
#include "rhi/frontend/command/prototype_command_batch_validation.h"
#include "rhi/semantics/command_lowering.h"
#include "rhi/semantics/prototype_texture_upload.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>

#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
#include <emscripten/emscripten.h>
#endif

#include "core/math/unsigned_range.h"
#include "core/memory/cpu_allocator.h"
#include "rhi/backends/webgpu/webgpu_command_batch.h"
#include "rhi/backends/webgpu/webgpu_native_command_payload_impl.h"
#include "rhi/backends/webgpu/webgpu_native_texture_upload.h"
#include "rhi/backends/webgpu/webgpu_native_transfer_copy_lowering.h"
#include "rhi/backends/webgpu/webgpu_ordinary_resource_retention.h"
#include "rhi/backends/webgpu/webgpu_transfer_retention.h"
#include "rhi/frontend/transfer/transfer_upload_layout_validation.h"
#include "rhi/semantics/transfer_validation.h"

#include <cstring>

#if defined(__EMSCRIPTEN__)
#include <cstdint>
#include <emscripten/emscripten.h>
#endif

// Webgpu native commands
namespace arp::rhi_webgpu {

namespace {

#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
bool browserWebGpuEnvironmentAvailable()
{
    // clang-format off
    return EM_ASM_INT({
        return typeof navigator !== 'undefined' && !!navigator.gpu
            && typeof Module !== 'undefined' && !!Module.preinitializedWebGPUDevice
            && !Module.webGpuDeviceLostInfo;
    }) != 0;
    // clang-format on
}

void releaseBuffer(WGPUBuffer& buffer)
{
    if (buffer) {
        if (!webGpuNativeDeviceLost()) {
            wgpuBufferDestroy(buffer);
        }
        wgpuBufferRelease(buffer);
        buffer = nullptr;
    }
}

void releaseBindGroupLayout(WGPUBindGroupLayout& layout)
{
    if (layout) {
        wgpuBindGroupLayoutRelease(layout);
        layout = nullptr;
    }
}

void releaseBindGroup(WGPUBindGroup& group)
{
    if (group) {
        wgpuBindGroupRelease(group);
        group = nullptr;
    }
}

void releaseTextureView(WGPUTextureView& view)
{
    if (view) {
        if (!webGpuNativeDeviceLost())
            wgpuTextureViewRelease(view);
        view = nullptr;
    }
}

void releaseRenderPass(WGPURenderPassEncoder& pass)
{
    if (pass) {
        if (!webGpuNativeDeviceLost())
            wgpuRenderPassEncoderRelease(pass);
        pass = nullptr;
    }
}

void releaseComputePass(WGPUComputePassEncoder& pass)
{
    if (pass) {
        if (!webGpuNativeDeviceLost())
            wgpuComputePassEncoderRelease(pass);
        pass = nullptr;
    }
}

void releaseCommandBuffer(WGPUCommandBuffer& commandBuffer)
{
    if (commandBuffer) {
        if (!webGpuNativeDeviceLost())
            wgpuCommandBufferRelease(commandBuffer);
        commandBuffer = nullptr;
    }
}

void releaseCommandEncoder(WGPUCommandEncoder& encoder)
{
    if (encoder) {
        if (!webGpuNativeDeviceLost())
            wgpuCommandEncoderRelease(encoder);
        encoder = nullptr;
    }
}

void releaseQueue(WGPUQueue& queue)
{
    if (queue) {
        if (!webGpuNativeDeviceLost())
            wgpuQueueRelease(queue);
        queue = nullptr;
    }
}

void releaseQuerySet(WGPUQuerySet& querySet)
{
    if (querySet) {
        if (!webGpuNativeDeviceLost()) {
            wgpuQuerySetDestroy(querySet);
            wgpuQuerySetRelease(querySet);
        }
        querySet = nullptr;
    }
}

void releaseDevice(WGPUDevice& device)
{
    if (device) {
        wgpuDeviceRelease(device);
        device = nullptr;
    }
}

void webgpuNativeCommandsRecordCommand(const std::shared_ptr<WebGpuNativeCommandStats>& stats)
{
    if (stats) {
        ++stats->nativeCommandRecordCount;
    }
}

void releaseRenderBundleEncoder(WGPURenderBundleEncoder& encoder)
{
    if (encoder) {
        wgpuRenderBundleEncoderRelease(encoder);
        encoder = nullptr;
    }
}

void releaseRenderBundle(WGPURenderBundle& bundle)
{
    if (bundle) {
        wgpuRenderBundleRelease(bundle);
        bundle = nullptr;
    }
}

struct WebGpuTimestampReadbackCallbackState {
    WGPUBuffer resolveBuffer = nullptr;
    WGPUBuffer readbackBuffer = nullptr;
    std::shared_ptr<WebGpuRhiQueryPoolPayload> pool;
    std::uint32_t queryIndex = 0u;
};

void completeWebGpuProducerDeviceLoss(void* userdata)
{
    auto* observer = static_cast<std::shared_ptr<WebGpuProducerCompletionOwner>*>(userdata);
    if (observer && *observer) {
        (*observer)->ordinaryTransfers.invalidate();
    }
    core::destroyCpuAllocatedUnique<std::shared_ptr<WebGpuProducerCompletionOwner>>(observer);
}

void completeWebGpuOrdinaryTransferRetention(
    WGPUQueueWorkDoneStatus status, WGPUStringView, void* userdata, void*)
{
    auto* callback = static_cast<WebGpuOrdinaryTransferCompletionCallback*>(userdata);
    if (!callback)
        return;
    if (callback->owner) {
        auto& pool = callback->owner->ordinaryTransfers;
        bool completed = status == WGPUQueueWorkDoneStatus_Success;
        if (auto* root = pool.get(callback->ticket)) {
            completed = completed && root->storage().retireAfterCompletion(true);
            pool.resolve(callback->ticket, completed);
            if (!completed)
                EM_ASM({
                    // clang-format off
                    Module.webGpuOrdinaryTransferDiagnostic = "RHI-WEBGPU-TRANSFER-COMPLETION-UNPROVEN";
                    // clang-format on
                });
        }
    }
    core::destroyCpuAllocatedUnique<WebGpuOrdinaryTransferCompletionCallback>(callback);
}

void completeWebGpuOrdinaryCompletionDeviceLoss(void* userdata)
{
    auto* observer = static_cast<std::shared_ptr<WebGpuOrdinaryCompletionOwner>*>(userdata);
    if (observer && *observer)
        (*observer)->retained.invalidate([](auto& graph) noexcept {
            graph.quarantineState();
        });
    core::destroyCpuAllocatedUnique<std::shared_ptr<WebGpuOrdinaryCompletionOwner>>(observer);
}

void completeWebGpuTimestampReadback(
    WGPUMapAsyncStatus status, WGPUStringView, void* userdata1, void*)
{
    auto* state = static_cast<WebGpuTimestampReadbackCallbackState*>(userdata1);
    bool available = false;
    if (state && state->readbackBuffer && status == WGPUMapAsyncStatus_Success) {
        std::uint64_t timestamp = 0u;
        available =
            wgpuBufferReadMappedRange(state->readbackBuffer, 0u, &timestamp, sizeof(timestamp))
            == WGPUStatus_Success;
        wgpuBufferUnmap(state->readbackBuffer);
    }
    if (state && state->pool) {
        if (available) {
            state->pool->markAvailable(state->queryIndex);
        } else {
            state->pool->markDiagnosticFailure(state->queryIndex);
        }
    }
    if (state) {
        releaseBuffer(state->resolveBuffer);
        releaseBuffer(state->readbackBuffer);
        core::destroyCpuAllocatedUnique<WebGpuTimestampReadbackCallbackState>(state);
    }
}

WGPUBindGroup createPersistentPushConstantBindGroup(WebGpuNativeCommandPayload::Impl& impl,
    WGPUBindGroupLayout layout,
    std::uint32_t binding,
    std::pmr::string& diagnostics)
{
    if (!layout || !impl.device || !impl.pushConstantUploadRing || binding == UINT32_MAX
        || impl.pushConstantDynamicBindingSize == 0u
        || impl.pushConstantDynamicBindingSize > impl.pushConstantUploadRingByteCapacity) {
        diagnostics = rhi::semantics::PushConstantDiagCode::kNativeBindGroup;
        diagnostics += "WebGPU B2 push-constant group requires a bounded dynamic binding";
        return nullptr;
    }
    if (impl.pushConstantBindGroup && impl.pushConstantBindGroupLayout == layout
        && impl.pushConstantBinding == binding) {
        wgpuBindGroupAddRef(impl.pushConstantBindGroup);
        return impl.pushConstantBindGroup;
    }
    auto entry = WGPU_BIND_GROUP_ENTRY_INIT;
    entry.binding = binding;
    entry.buffer = impl.pushConstantUploadRing;
    entry.offset = 0u;
    entry.size = impl.pushConstantDynamicBindingSize;
    auto groupDesc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    groupDesc.label = webGpuNativeStringView("RHI WebGPU B2 push constant bind group");
    groupDesc.layout = layout;
    groupDesc.entryCount = 1u;
    groupDesc.entries = &entry;
    auto group = wgpuDeviceCreateBindGroup(impl.device, &groupDesc);
    if (group && impl.stats)
        ++impl.stats->nativePushConstantBindGroupCreateCount;
    if (!group) {
        diagnostics = rhi::semantics::PushConstantDiagCode::kNativeBindGroup;
        diagnostics += "WebGPU B2 persistent push-constant bind-group creation failed";
    }
    return group;
}

bool physicalGroupForCurrentPipeline(core::ArrayView<WebGpuNativeDescriptorSetGroupLowering> groups,
    std::uint32_t logicalSet,
    std::uint32_t& physicalGroup)
{
    for (const auto& group : groups) {
        if (group.logicalSet == logicalSet) {
            physicalGroup = group.webGpuGroup;
            return true;
        }
    }
    return false;
}

const WebGpuNativeDescriptorBindingLowering* findDescriptorBindingLowering(
    core::ArrayView<WebGpuNativeDescriptorBindingLowering> bindings,
    std::uint32_t logicalSet,
    std::uint32_t logicalBinding)
{
    for (const auto& binding : bindings) {
        if (binding.logicalSet == logicalSet && binding.logicalBinding == logicalBinding) {
            return &binding;
        }
    }
    return nullptr;
}

const WebGpuNativeDescriptorTableLowering* findDescriptorTableLowering(
    core::ArrayView<WebGpuNativeDescriptorTableLowering> tables, std::uint32_t logicalSet)
{
    for (const auto& table : tables) {
        if (table.logicalSet == logicalSet) {
            return &table;
        }
    }
    return nullptr;
}

const WebGpuNativeCommandPayload::Impl::BoundDescriptorSet* findBoundDescriptorSet(
    const core::pmr::Vector<WebGpuNativeCommandPayload::Impl::BoundDescriptorSet>& sets,
    std::uint32_t logicalSet)
{
    for (const auto& set : sets) {
        if (set.payload && set.logicalSet == logicalSet) {
            return &set;
        }
    }
    return nullptr;
}

bool appendNativeBindGroupEntry(const WebGpuNativeDescriptorGroupPayload& group,
    std::uint32_t logicalBinding,
    std::uint32_t physicalBinding,
    WGPUBindGroupEntry* entry,
    std::pmr::string& diagnostics)
{
    if (const auto* id = group.ordinaryShapeDiagnostic()) {
        diagnostics = id;
        return false;
    }
    const auto* payload = group.findOrdinaryBinding(logicalBinding);
    if (!payload) {
        diagnostics = "RHI-WEBGPU-DESCRIPTOR-ARRAY-PAYLOAD-MISSING";
        return false;
    }
    if (entry) {
        *entry = WGPU_BIND_GROUP_ENTRY_INIT;
        entry->binding = physicalBinding;
    }
    const auto physicalType = payload->binding.type == rhi::DescriptorType::InputAttachment
        ? payload->write.physicalLowering.enabled ? payload->write.physicalLowering.physicalType
                                                  : rhi::DescriptorType::InputAttachment
        : payload->binding.type;
    if (payload->binding.type == rhi::DescriptorType::InputAttachment
        && (!payload->write.physicalLowering.enabled
            || physicalType != rhi::DescriptorType::SampledTexture
            || payload->write.physicalLowering.shaderPackageHash == 0)) {
        diagnostics = "RHI-WEBGPU-LOWERING-INPUT-ATTACHMENT-TICKET-MISSING";
        return false;
    }
    switch (physicalType) {
    case rhi::DescriptorType::UniformBuffer:
    case rhi::DescriptorType::StorageBuffer:
    case rhi::DescriptorType::ReadOnlyStorageBuffer:
        if (const auto* id = rhi::DescriptorBufferBindingRangeContract::writeDiagnostic(
                payload->write.bufferBindingRange, true)) {
            diagnostics = id;
            return false;
        }
        if (!payload->buffer || !payload->buffer->buffer) {
            diagnostics = "RHI-WEBGPU-DESCRIPTOR-BUFFER-PAYLOAD-MISSING";
            return false;
        }
        if (entry) {
            entry->buffer = payload->buffer->buffer;
            entry->offset = 0u;
            entry->size = WGPU_WHOLE_SIZE;
        }
        return true;
    case rhi::DescriptorType::SampledTexture:
    case rhi::DescriptorType::StorageTexture:
        if (!payload->textureView || !payload->textureView->view) {
            diagnostics = "RHI-WEBGPU-DESCRIPTOR-TEXTURE-PAYLOAD-MISSING";
            return false;
        }
        if (!payload->textureView->parentTexture) {
            diagnostics = "RHI-WEBGPU-DESCRIPTOR-TEXTURE-PARENT-MISSING";
            return false;
        }
        if (const auto* id = payload->textureView->parentTexture->contentAccessPolicy()
                .ordinaryAccessDiagnostic()) {
            diagnostics = id;
            return false;
        }
        if (entry)
            entry->textureView = payload->textureView->view;
        return true;
    case rhi::DescriptorType::Sampler:
        if (!payload->sampler || !payload->sampler->sampler) {
            diagnostics = "RHI-WEBGPU-DESCRIPTOR-SAMPLER-PAYLOAD-MISSING";
            return false;
        }
        if (entry)
            entry->sampler = payload->sampler->sampler;
        return true;
    case rhi::DescriptorType::InputAttachment:
        break;
    }
    diagnostics = "RHI-WEBGPU-DESCRIPTOR-PHYSICAL-TYPE-UNSUPPORTED";
    return false;
}

bool validateDynamicOffsetValue(const WebGpuNativeDescriptorGroupPayload& descriptorGroup,
    std::uint32_t binding,
    std::uint32_t dynamicOffset,
    std::string_view diagnosticPrefix,
    std::pmr::string& diagnostics,
    const WebGpuNativeDeviceLimits& limits);

// The pipeline fixes physical order and dynamic ordinals at creation. Resource
// payload, offset values and texture content remain live checks at each bind.
bool appendPhysicalDescriptorEntry(const WebGpuNativePhysicalDescriptorBinding& physical,
    const WebGpuNativeDescriptorGroupPayload& payload,
    const std::uint32_t* offsets,
    std::uint32_t offsetCount,
    core::pmr::Vector<WGPUBindGroupEntry>* entries,
    core::pmr::Vector<std::uint32_t>& physicalOffsets,
    std::pmr::string& diagnostics,
    bool dynamicOffsetsValidated = false)
{
    if (offsetCount != payload.dynamicCount() || (offsetCount && !offsets)) {
        diagnostics = "RHI-WEBGPU-COMPACT-REMAP-DYNAMIC-OFFSET-COUNT-MISMATCH";
        return false;
    }
    WGPUBindGroupEntry entry;
    if (!appendNativeBindGroupEntry(payload,
            physical.mapping.logicalBinding,
            physical.mapping.webGpuBinding,
            entries ? &entry : nullptr,
            diagnostics))
        return false;
    if (physical.dynamicOffsetIndex != UINT32_MAX) {
        const auto index = physical.dynamicOffsetIndex;
        if (payload.tableBacked) {
            diagnostics = "RHI-WEBGPU-COMPACT-REMAP-TABLE-DYNAMIC-OFFSET-UNSUPPORTED";
            return false;
        }
        if (index >= offsetCount || index >= payload.dynamicBindings().size()
            || payload.dynamicBindings()[index] != physical.mapping.logicalBinding) {
            diagnostics = "RHI-WEBGPU-COMPACT-REMAP-DYNAMIC-OFFSET-METADATA-MISSING";
            return false;
        }
        if (!dynamicOffsetsValidated
            && !validateDynamicOffsetValue(payload,
                physical.mapping.logicalBinding,
                offsets[index],
                "RHI-WEBGPU-COMPACT-REMAP-DYNAMIC-OFFSET",
                diagnostics,
                webGpuNativeDeviceLimits()))
            return false;
        physicalOffsets.push_back(offsets[index]);
    }
    if (entries)
        entries->push_back(entry);
    return true;
}

// Build a bind group for one compact physical group.  A missing logical set
// is a normal intermediate state while the caller records several L2 binds;
// in that case the function returns true with a null candidate group and the
// draw/dispatch gate will reject an incomplete physical group later.
bool sameOrdinaryRenderDescriptorGroup(const WebGpuNativeIssuedPipelineContract& a,
    const WebGpuNativeIssuedPipelineContract& b,
    std::uint32_t group)
{
    const auto& x = a.semantics();
    const auto& y = b.semantics();
    if (a.nativeDevice() != b.nativeDevice() || x.contractVersion != 1u || y.contractVersion != 1u
        || (x.usesPush && x.pushGroup == group) || (y.usesPush && y.pushGroup == group))
        return false;
    // Both are explicitly created layouts. Compare the creation facts, not
    // the shader hash or the address of an independently created layout.
    const auto inGroup = [group](const auto& fact) {
        return fact.mapping.webGpuGroup == group;
    };
    auto left = a.facts().begin();
    auto right = b.facts().begin();
    bool found = false;
    while (true) {
        left = std::find_if(left, a.facts().end(), inGroup);
        right = std::find_if(right, b.facts().end(), inGroup);
        if (left == a.facts().end() || right == b.facts().end())
            return found && left == a.facts().end() && right == b.facts().end();
        if (!(left->mapping == right->mapping) || left->physicalType != right->physicalType
            || left->nativeDeclaredMinimumBytes != right->nativeDeclaredMinimumBytes
            || !rhi::PipelineDefinitionIdentity::matches(left->shape, right->shape))
            return false;
        found = true;
        ++left;
        ++right;
    }
}

bool buildCompactDescriptorGroup(WebGpuNativeCommandPayload::Impl& impl,
    std::uint32_t logicalSet,
    const std::shared_ptr<WebGpuNativeDescriptorGroupPayload>& replacementOwner,
    const std::uint32_t* dynamicOffsets,
    std::uint32_t dynamicOffsetCount,
    std::uint32_t physicalGroup,
    WGPUBindGroup& candidateGroup,
    core::pmr::Vector<std::uint32_t>& candidateDynamicOffsets,
    std::pmr::string& diagnostics)
{
    const auto& replacement = *replacementOwner;
    candidateGroup = nullptr;
    candidateDynamicOffsets.clear();
    if (physicalGroup >= impl.activeDescriptorGroupLayouts.size()
        || !impl.activeDescriptorGroupLayouts[physicalGroup]) {
        diagnostics = "RHI-WEBGPU-COMPACT-REMAP-GROUP-LAYOUT-MISSING";
        return false;
    }

    const auto* previous = findBoundDescriptorSet(impl.boundDescriptorSets, logicalSet);
    auto reusableGroup = previous && previous->payload.get() == &replacement
            && replacement.sharedOwnerMatches(previous->payload)
        ? impl.activeDescriptorGroups[physicalGroup]
        : nullptr;
    const bool cacheable = !reusableGroup && impl.activePipelineOwner && !replacement.tableBacked
        && !replacement.containsLoweredInputAttachment
        && std::none_of(impl.activeDescriptorSetGroups.begin(),
            impl.activeDescriptorSetGroups.end(),
            [&](const auto& mapping) {
                return mapping.webGpuGroup == physicalGroup && mapping.logicalSet != logicalSet;
            });
    if (cacheable) {
        for (const auto& cached : impl.compactDescriptorGroups) {
            if (!cached.native || cached.physicalGroup != physicalGroup
                || cached.descriptorIdentity != &replacement
                || cached.descriptor.owner_before(replacementOwner)
                || replacementOwner.owner_before(cached.descriptor))
                continue;
            const bool samePipeline = cached.pipelineIdentity == impl.activePipelineOwner.get()
                && !cached.pipeline.owner_before(impl.activePipelineOwner)
                && !impl.activePipelineOwner.owner_before(cached.pipeline);
            const auto previousPipeline = !samePipeline && cached.graphicsContract
                    && impl.renderPass && impl.activeRenderPipeline
                ? cached.pipeline.lock()
                : nullptr;
            if (samePipeline
                || (previousPipeline
                    && sameOrdinaryRenderDescriptorGroup(*cached.graphicsContract,
                        *impl.activeRenderPipeline->issuedContract(),
                        physicalGroup))) {
                reusableGroup = cached.native;
                break;
            }
        }
    }
    auto& entries = impl.candidateDescriptorEntries;
    if (!reusableGroup)
        entries.clear();
    // Even exact-owner reuse checks current resources and all physical offsets.
    // Immutable native entries are needed only when publishing a new group.
    for (const auto& physical : impl.activePhysicalBindings) {
        const auto& mapping = physical.mapping;
        if (mapping.webGpuGroup != physicalGroup)
            continue;
        const auto* payload = &replacement;
        auto* offsets = dynamicOffsets;
        auto offsetCount = dynamicOffsetCount;
        if (mapping.logicalSet != logicalSet) {
            const auto* bound =
                findBoundDescriptorSet(impl.boundDescriptorSets, mapping.logicalSet);
            if (!bound || !bound->payload) {
                diagnostics = "RHI-WEBGPU-COMPACT-REMAP-MISSING-BOUND-SET group=";
                diagnostics += std::to_string(physicalGroup).c_str();
                diagnostics += " logicalSet=";
                diagnostics += std::to_string(mapping.logicalSet).c_str();
                return true;
            }
            payload = bound->payload.get();
            offsets = bound->dynamicOffsets.data();
            offsetCount = static_cast<std::uint32_t>(bound->dynamicOffsets.size());
        }
        if (payload->tableBacked
            && !findDescriptorTableLowering(impl.activeDescriptorTables, mapping.logicalSet)) {
            diagnostics = "RHI-WEBGPU-COMPACT-REMAP-TABLE-MISSING";
            return false;
        }
        if (!appendPhysicalDescriptorEntry(physical,
                *payload,
                offsets,
                offsetCount,
                reusableGroup ? nullptr : &entries,
                candidateDynamicOffsets,
                diagnostics,
                // Both primary entrypoints validate all replacement offsets
                // before this call, including when another set is still missing.
                mapping.logicalSet == logicalSet))
            return false;
    }
    if (reusableGroup) {
        candidateGroup = reusableGroup;
        wgpuBindGroupAddRef(candidateGroup);
        if (impl.stats)
            ++impl.stats->nativeCompactBindGroupReuseCount;
        return true;
    }
    if (entries.empty()) {
        diagnostics = "RHI-WEBGPU-COMPACT-REMAP-GROUP-EMPTY";
        return false;
    }
    auto groupDesc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    groupDesc.label = webGpuNativeStringView("RHI WebGPU compact remapped descriptor group");
    groupDesc.layout = impl.activeDescriptorGroupLayouts[physicalGroup];
    groupDesc.entryCount = static_cast<std::uint32_t>(entries.size());
    groupDesc.entries = entries.data();
    candidateGroup = wgpuDeviceCreateBindGroup(impl.device, &groupDesc);
    if (candidateGroup && cacheable) {
        auto& cached = impl.compactDescriptorGroups[impl.nextCompactDescriptorGroup];
        impl.nextCompactDescriptorGroup =
            (impl.nextCompactDescriptorGroup + 1u) % impl.compactDescriptorGroups.size();
        releaseBindGroup(cached.native);
        wgpuBindGroupAddRef(candidateGroup);
        cached = {impl.activePipelineOwner,
            replacementOwner,
            impl.renderPass && impl.activeRenderPipeline
                ? impl.activeRenderPipeline->issuedContract().get()
                : nullptr,
            impl.activePipelineOwner.get(),
            &replacement,
            physicalGroup,
            candidateGroup};
    }
    if (candidateGroup && impl.stats)
        ++impl.stats->nativeCompactBindGroupCreateCount;
    if (!candidateGroup) {
        diagnostics = "RHI-WEBGPU-COMPACT-REMAP-BIND-GROUP-CREATE-FAILED";
        return false;
    }
    return true;
}

void retainBoundDescriptorSet(WebGpuNativeCommandPayload::Impl& impl,
    std::uint32_t logicalSet,
    const std::shared_ptr<WebGpuNativeDescriptorGroupPayload>& payload,
    const std::uint32_t* dynamicOffsets,
    std::uint32_t dynamicOffsetCount)
{
    WebGpuNativeCommandPayload::Impl::BoundDescriptorSet* destination = nullptr;
    for (auto& bound : impl.boundDescriptorSets) {
        if (bound.payload && bound.logicalSet == logicalSet) {
            destination = &bound;
            break;
        }
        if (!bound.payload && !destination)
            destination = &bound;
    }
    // Pipeline admission reserved one slot per issued logical set, including
    // nested offset storage. A native-accepted bind cannot grow this sequence.
    if (!destination)
        std::terminate(); // Issued logical-set capacity is an internal invariant.
    destination->logicalSet = logicalSet;
    destination->payload = payload;
    destination->dynamicOffsets.clear();
    if (dynamicOffsetCount)
        destination->dynamicOffsets.assign(dynamicOffsets, dynamicOffsets + dynamicOffsetCount);
}

void clearActiveDescriptorState(WebGpuNativeCommandPayload::Impl& impl)
{
    for (auto& group : impl.activeDescriptorGroups) {
        releaseBindGroup(group);
    }
    impl.activeDescriptorGroups.clear();
    for (auto& offsets : impl.activeDescriptorOffsets)
        offsets.clear();
    impl.missingDescriptorGroups = 0u;
    impl.activeDescriptorGroupLayouts = {};
    impl.activeDescriptorBindings = {};
    impl.activeDescriptorTables = {};
    impl.activePhysicalBindings = {};
    for (auto& bound : impl.boundDescriptorSets) {
        bound.payload.reset();
        bound.dynamicOffsets.clear();
    }
    impl.activeDescriptorSetGroups = {};
    impl.activePipelineOwner.reset();
    impl.activeRenderPipeline = nullptr;
}

bool descriptorGroupsComplete(
    const WebGpuNativeCommandPayload::Impl& impl, std::pmr::string& diagnostics)
{
    if (!impl.missingDescriptorGroups)
        return true;
    for (const auto& binding : impl.activeDescriptorBindings) {
        if (binding.webGpuGroup >= impl.activeDescriptorGroups.size()
            || !impl.activeDescriptorGroups[binding.webGpuGroup]) {
            diagnostics = "RHI-WEBGPU-COMPACT-REMAP-DESCRIPTOR-GROUP-INCOMPLETE group=";
            diagnostics += std::to_string(binding.webGpuGroup).c_str();
            diagnostics += " logicalSet=";
            diagnostics += std::to_string(binding.logicalSet).c_str();
            diagnostics += " logicalBinding=";
            diagnostics += std::to_string(binding.logicalBinding).c_str();
            return false;
        }
    }
    return true;
}

#endif

} // namespace

#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
#endif

WebGpuProducerCompletionOwner::~WebGpuProducerCompletionOwner()
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    releaseDevice(device);
#endif
}

std::shared_ptr<WebGpuProducerCompletionOwner> prepareWebGpuOrdinaryTransferCompletionOwner(
    const WebGpuOrdinaryTransferCompletionBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    core::pmr::String& diagnostic)
{
    diagnostic.clear();
    if (budget.contractVersion != 1u || !budget.prototypeOptIn || !budget.maxPendingSubmissions
        || !budget.maxCpuMetadataBytes) {
        diagnostic = "RHI-WEBGPU-TRANSFER-COMPLETION-BUDGET";
        return {};
    }
    if (!quota || quota->limitBytes() != budget.maxCpuMetadataBytes) {
        diagnostic = "RHI-COMMAND-RETENTION-CPU-QUOTA-MISMATCH";
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!browserWebGpuEnvironmentAvailable()) {
        diagnostic = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(quota);
        auto owner = core::makeShared<WebGpuProducerCompletionOwner>(budget.maxPendingSubmissions);
        owner->transferPreparationQuota = std::move(quota);
        owner->device = emscripten_webgpu_get_device();
        if (!owner->device
            || !observeWebGpuNativeOwnerDeviceLoss(
                owner, owner->device, &completeWebGpuProducerDeviceLoss)) {
            diagnostic = "RHI-WEBGPU-TRANSFER-COMPLETION-LOSS-OBSERVER-MISSING";
            return {};
        }
        return owner;
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-WEBGPU-TRANSFER-PREPARATION-ALLOCATION";
        return {};
    } catch (const std::length_error&) {
        diagnostic = "RHI-WEBGPU-TRANSFER-PREPARATION-ALLOCATION";
        return {};
    }
#else
    diagnostic = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
    return {};
#endif
}

WebGpuOrdinaryCompletionOwner::~WebGpuOrdinaryCompletionOwner()
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    releaseDevice(device_);
#endif
}

void WebGpuOrdinaryCompletionOwner::consumeOriginalDeviceLoss(void* userdata) noexcept
{
    auto* registration = static_cast<OriginalLossRegistration*>(userdata);
    if (!registration || !registration->gate.beginDelivery())
        return;
    // Keep the exact owner alive while severing its deliberate subscription
    // cycle. The native bridge has already cleared captured userdata/function.
    auto owner = registration->owner;
    if (owner && owner->originalLoss_.get() == registration)
        owner->retained.invalidate([](auto& graph) noexcept {
            graph.quarantineState();
        });
    registration->gate.finishDelivery();
    releaseWebGpuNativeDeviceLossRegistration(registration->nativeState);
    registration->nativeState = 0u;
    registration->registrationCapacity.release();
    registration->callbackCapacity.release();
    registration->owner.reset();
}

const char* WebGpuOrdinaryCompletionOwner::detachOriginalDeviceLoss(
    const std::shared_ptr<WebGpuOrdinaryCompletionOwner>& original) noexcept
{
    // Copy first: callers may pass a reference aliased to retained ownership.
    auto owner = original;
    if (!owner || !owner->sharedOwnerMatches(owner) || !owner->originalLoss_
        || !owner->originalPlan_)
        return "RHI-DEVICE-LOSS-REGISTRATION-OWNER";
    auto& registration = *owner->originalLoss_;
    if (registration.gate.phase() != core::runtime::ExternalCallbackGate::Phase::Armed)
        return "RHI-DEVICE-LOSS-REGISTRATION-RETIRED";
    if (const auto* id = rhi::DeviceLossRegistrationContract::validateDetachment(
            owner->retained.pending(), owner->retained.failed(), owner->retained.closed()))
        return id;
    if (!detachWebGpuNativeDeviceLossRegistration(registration.nativeState))
        return "RHI-DEVICE-LOSS-REGISTRATION-NATIVE-DETACH";
    // Native suppression precedes gate mutation, closed admission and retirement.
    registration.gate.detach();
    owner->retained.invalidate();
    releaseWebGpuNativeDeviceLossRegistration(registration.nativeState);
    registration.nativeState = 0u;
    registration.registrationCapacity.release();
    registration.callbackCapacity.release();
    registration.owner.reset();
    return nullptr;
}

std::shared_ptr<WebGpuOrdinaryCompletionOwner> prepareWebGpuOriginalReadbackCompletionOwner(
    const std::shared_ptr<const rhi::TextureReadbackColdBudgetPlan>& plan,
    const WebGpuOrdinaryCompletionBudget& budget,
    const rhi::DeviceLossRegistrationBudget& lossBudget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    const char*& diagnostic)
{
    diagnostic = rhi::TextureReadbackColdBudgetPlan::validateOriginal(plan);
    if (diagnostic)
        return {};
    diagnostic = WebGpuOrdinaryCompletionOwner::validateBudget(budget);
    if (diagnostic)
        return {};
    const auto& b = plan->budget();
    if (budget.maxPendingRecords != b.maxPendingRequests
        || budget.maxCpuMetadataBytes != b.maxCpuDeviceBytes
        || !rhi::DeviceLossRegistrationContract::sameBudget(lossBudget, b.deviceLoss)) {
        diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-PLAN-BUDGET";
        return {};
    }
    if (!core::SharedOwnerProjection::sameOwner(quota,
            plan->quotas()[static_cast<std::size_t>(
                rhi::TextureReadbackColdBudgetPlan::CpuDomain::Device)])) {
        diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-DEVICE-QUOTA";
        return {};
    }
    const auto registrationCapacity =
        rhi::TextureReadbackColdBudgetPlan::originalLossRegistrationCapacity(plan);
    const auto callbackCapacity =
        rhi::TextureReadbackColdBudgetPlan::originalLossCallbackCapacity(plan);
    if (registrationCapacity->used() >= registrationCapacity->capacity()
        || callbackCapacity->used() >= callbackCapacity->capacity()) {
        diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-CAPACITY";
        return {};
    }
    if (!rhi::TextureReadbackColdBudgetPlan::originalLossBindingAvailable(plan)) {
        diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-REUSED-PLAN";
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!browserWebGpuEnvironmentAvailable() || webGpuNativeDeviceLost()) {
        diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-NATIVE-UNAVAILABLE";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(quota);
        auto owner = core::makeShared<WebGpuOrdinaryCompletionOwner>(
            WebGpuOrdinaryCompletionOwner::ConstructionKey{},
            budget.maxPendingRecords,
            std::move(quota));
        owner->originalPlan_ = plan;
        owner->originalLoss_ =
            core::makeUnique<WebGpuOrdinaryCompletionOwner::OriginalLossRegistration>(plan);
        if (!owner->originalLoss_->registrationCapacity.charged()
            || !owner->originalLoss_->callbackCapacity.charged()) {
            diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-CAPACITY";
            return {};
        }
        owner->device_ = emscripten_webgpu_get_device();
        auto& registration = *owner->originalLoss_;
        if (!rhi::TextureReadbackColdBudgetPlan::commitOriginalLossBinding(plan)) {
            diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-REUSED-PLAN";
            return {};
        }
        registration.gate.arm();
        registration.nativeState = prepareWebGpuNativeDeviceLossRegistration(owner->device_,
            &registration,
            &WebGpuOrdinaryCompletionOwner::consumeOriginalDeviceLoss);
        if (!registration.nativeState) {
            registration.gate.detach();
            diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-NATIVE-BINDING";
            return {};
        }
        // Every fallible C++ allocation precedes native binding. This final
        // shared-owner assignment is allocation-free on the serialized thread.
        registration.owner = owner;
        return owner;
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-ALLOCATION";
        return {};
    } catch (const std::length_error&) {
        diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-ALLOCATION";
        return {};
    }
#else
    diagnostic = "RHI-DEVICE-LOSS-REGISTRATION-NATIVE-UNAVAILABLE";
    return {};
#endif
}

std::shared_ptr<WebGpuOrdinaryCompletionOwner> prepareWebGpuOrdinaryCompletionOwner(
    const WebGpuOrdinaryCompletionBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    const char*& diagnostic)
{
    diagnostic = WebGpuOrdinaryCompletionOwner::validateBudget(budget);
    if (diagnostic)
        return {};
    if (!quota || quota->limitBytes() != budget.maxCpuMetadataBytes) {
        diagnostic = "RHI-WEBGPU-ORDINARY-COMPLETION-QUOTA";
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!browserWebGpuEnvironmentAvailable() || webGpuNativeDeviceLost()) {
        diagnostic = "RHI-WEBGPU-ORDINARY-COMPLETION-NATIVE-UNAVAILABLE";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(quota);
        auto owner = core::makeShared<WebGpuOrdinaryCompletionOwner>(
            WebGpuOrdinaryCompletionOwner::ConstructionKey{},
            budget.maxPendingRecords,
            std::move(quota));
        owner->device_ = emscripten_webgpu_get_device();
        if (!owner->device_
            || !observeWebGpuNativeOwnerDeviceLoss(
                owner, owner->device_, &completeWebGpuOrdinaryCompletionDeviceLoss)) {
            diagnostic = "RHI-WEBGPU-ORDINARY-COMPLETION-LOSS-OBSERVER";
            return {};
        }
        return owner;
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-WEBGPU-ORDINARY-COMPLETION-ALLOCATION";
        return {};
    } catch (const std::length_error&) {
        diagnostic = "RHI-WEBGPU-ORDINARY-COMPLETION-ALLOCATION";
        return {};
    }
#else
    diagnostic = "RHI-WEBGPU-ORDINARY-COMPLETION-NATIVE-UNAVAILABLE";
    return {};
#endif
}

namespace {

#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
class WebGpuBundleCpuTimer final {
public:
    WebGpuBundleCpuTimer(bool enabled, double& elapsed)
        : elapsed_(enabled ? &elapsed : nullptr), start_(enabled ? emscripten_get_now() : 0.0)
    {}

    ~WebGpuBundleCpuTimer()
    {
        if (elapsed_)
            *elapsed_ += emscripten_get_now() - start_;
    }

private:
    double* elapsed_;
    double start_;
};
#endif

} // namespace

std::shared_ptr<WebGpuNativeRenderBundlePayload> createWebGpuNativeRenderBundlePayload(
    const rhi::RenderBundleDesc& desc,
    std::pmr::string& diagnostics,
    const WebGpuNativeDeviceLimits* deviceLimits)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (desc.maxCommandCount == 0u || desc.sampleCount == 0u
        || (desc.colorFormats.empty() && desc.depthStencilFormat == rhi::TextureFormat::Unknown)) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-DESC-INVALID";
        return nullptr;
    }
    core::pmr::Vector<WGPUTextureFormat> colorFormats;
    colorFormats.reserve(desc.colorFormats.size());
    for (const auto format : desc.colorFormats) {
        const auto nativeFormat = nativeTextureFormat(format);
        if (nativeFormat == WGPUTextureFormat_Undefined) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-COLOR-FORMAT-INVALID";
            return nullptr;
        }
        colorFormats.push_back(nativeFormat);
    }
    const auto nativeDepthFormat = desc.depthStencilFormat == rhi::TextureFormat::Unknown
        ? WGPUTextureFormat_Undefined
        : nativeTextureFormat(desc.depthStencilFormat);
    if (desc.depthStencilFormat != rhi::TextureFormat::Unknown
        && nativeDepthFormat == WGPUTextureFormat_Undefined) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-DEPTH-FORMAT-INVALID";
        return nullptr;
    }
    if (!browserWebGpuEnvironmentAvailable()) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
        return nullptr;
    }
    auto encoderDesc = WGPU_RENDER_BUNDLE_ENCODER_DESCRIPTOR_INIT;
    encoderDesc.label = webGpuNativeStringView(desc.label);
    encoderDesc.colorFormatCount = static_cast<std::uint32_t>(colorFormats.size());
    encoderDesc.colorFormats = colorFormats.empty() ? nullptr : colorFormats.data();
    encoderDesc.depthStencilFormat = nativeDepthFormat;
    encoderDesc.sampleCount = desc.sampleCount;
    // Match the pass lowering for depth-only attachments.
    encoderDesc.stencilReadOnly = rhi::isDepthTextureFormat(desc.depthStencilFormat)
        && desc.depthStencilFormat != rhi::TextureFormat::Depth24Stencil8;
    auto payload = arp::core::makeShared<WebGpuNativeRenderBundlePayload>();
    // clang-format off
    static thread_local const bool profileEnabled = EM_ASM_INT({
        return typeof globalThis.arpRecordWebGpuBundleProfile === 'function';
    });
    // clang-format on
    payload->profileEnabled = profileEnabled;
    payload->primitiveTopology = desc.primitiveTopology;
    payload->colorFormats = desc.colorFormats;
    payload->depthStencilFormat = desc.depthStencilFormat;
    payload->sampleCount = desc.sampleCount;
    payload->maxCommandCount = desc.maxCommandCount;
    payload->limits = deviceLimits ? *deviceLimits : webGpuNativeDeviceLimits();
    if (desc.maxPushConstantUpdates) {
        const auto alignment = std::uint64_t{payload->limits.uniformBufferOffsetAlignment};
        const auto bindingBytes = std::min(
            payload->limits.maxUniformBufferBindingSize, rhi::kL2AtomicPushConstantLimitBytes);
        std::uint64_t stride = 0u;
        if (!alignment || !bindingBytes
            || !core::roundUpUnsigned(std::uint64_t{bindingBytes}, alignment, stride)
            || stride > std::min<std::uint64_t>(payload->limits.maxBufferSize, UINT32_MAX)
                    / desc.maxPushConstantUpdates) {
            diagnostics = "RHI-RENDER-BUNDLE-PUSH-CONSTANT-BUDGET";
            return nullptr;
        }
        payload->pushConstantCapacity = stride * desc.maxPushConstantUpdates;
        payload->pushConstantUpdatesRemaining = desc.maxPushConstantUpdates;
    }
    if (!payload->limits.maxVertexBuffers) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-VERTEX-LIMIT-UNAVAILABLE";
        return nullptr;
    }
    payload->boundVertexBuffers.resize(payload->limits.maxVertexBuffers);
    payload->retainedPipelines.reserve(desc.maxCommandCount);
    payload->retainedBuffers.reserve(desc.maxCommandCount);
    payload->consumedIndexContents.reserve(desc.maxCommandCount);
    payload->retainedDescriptorGroups.reserve(desc.maxCommandCount);
    payload->retainedNativeDescriptorGroups.reserve(desc.maxCommandCount);
    payload->boundDescriptorSets.reserve(desc.maxCommandCount);
    auto* device = emscripten_webgpu_get_device();
    if (!device) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-DEVICE-MISSING";
        return nullptr;
    }
    payload->encoder = wgpuDeviceCreateRenderBundleEncoder(device, &encoderDesc);
    wgpuDeviceRelease(device);
    if (!payload->encoder) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-ENCODER-CREATE-FAILED";
        return nullptr;
    }
    payload->nativeRuntimeBacked = true;
    return payload;
#else
    (void)desc;
    (void)deviceLimits;
    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
    return nullptr;
#endif
}

namespace {

#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
bool validRenderBundlePayload(
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle, std::pmr::string& diagnostics)
{
    if (!bundle || !bundle->nativeRuntimeBacked || !bundle->encoder || bundle->finished) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-PAYLOAD-INVALID";
        return false;
    }
    return true;
}

bool validateDynamicOffsetValue(const WebGpuNativeDescriptorGroupPayload& descriptorGroup,
    std::uint32_t binding,
    std::uint32_t dynamicOffset,
    std::string_view diagnosticPrefix,
    std::pmr::string& diagnostics,
    const WebGpuNativeDeviceLimits& limits)
{
    if (const auto* id = WebGpuDescriptorDynamicOffsetValidation::validateBinding(
            descriptorGroup, binding, dynamicOffset, limits)) {
        diagnostics.assign(diagnosticPrefix.data(), diagnosticPrefix.size());
        diagnostics += " ";
        diagnostics += id;
        return false;
    }
    return true;
}

bool descriptorDynamicOffsetsValid(const WebGpuNativeDescriptorGroupPayload& descriptorGroup,
    const std::uint32_t* dynamicOffsets,
    std::uint32_t dynamicOffsetCount,
    const WebGpuNativeDeviceLimits& limits,
    std::pmr::string& diagnostics)
{
    if (dynamicOffsetCount != descriptorGroup.dynamicCount()
        || (dynamicOffsetCount > 0u && !dynamicOffsets)
        || descriptorGroup.dynamicBindings().size() != dynamicOffsetCount) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-DYNAMIC-OFFSET-COUNT-INVALID";
        return false;
    }
    for (std::uint32_t index = 0u; index < dynamicOffsetCount; ++index) {
        if (!validateDynamicOffsetValue(descriptorGroup,
                descriptorGroup.dynamicBindings()[index],
                dynamicOffsets[index],
                "RHI-WEBGPU-RENDER-BUNDLE-DYNAMIC-OFFSET",
                diagnostics,
                limits)) {
            return false;
        }
    }
    return true;
}

bool renderBundleDescriptorStateComplete(
    const WebGpuNativeRenderBundlePayload& bundle, std::pmr::string& diagnostics)
{
    if (bundle.retainedPipelines.back()->usesPushConstantGroup && !bundle.pushConstantsBound) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-PUSH-CONSTANTS-REQUIRED";
        return false;
    }
    for (const auto& required : bundle.retainedPipelines.back()->descriptorSetGroups) {
        bool found = false;
        for (const auto& bound : bundle.boundDescriptorSets) {
            if (bound.logicalSet == required.logicalSet && bound.payload != nullptr) {
                found = true;
                break;
            }
        }
        if (!found) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-DESCRIPTOR-SET-INCOMPLETE";
            return false;
        }
    }
    return true;
}

const char* renderBundleVertexRangeDiagnostic(const WebGpuNativeRenderBundlePayload& bundle,
    std::uint64_t vertexCount,
    std::uint64_t firstVertex,
    std::uint64_t instanceCount,
    std::uint64_t firstInstance) noexcept
{
    for (const auto& stream : bundle.retainedPipelines.back()->vertexInputStreams) {
        if (stream.slot >= bundle.boundVertexBuffers.size()
            || !bundle.boundVertexBuffers[stream.slot].sizeBytes)
            return "RHI-VERTEX-INPUT-BINDING-MISSING";
        const auto& bound = bundle.boundVertexBuffers[stream.slot];
        if (const auto* id = rhi::VertexInputValidation::validateStreamRange(stream,
                bound.sizeBytes,
                bound.offsetBytes,
                vertexCount,
                firstVertex,
                instanceCount,
                firstInstance))
            return id;
    }
    return nullptr;
}

const char* captureRenderBundleRasterState(WebGpuNativeRenderBundlePayload& bundle) noexcept
{
    const auto& pipeline = *bundle.retainedPipelines.back();
    if ((pipeline.hasViewport && bundle.requiredViewport
            && !rhi::semantics::viewportStatesEqual(pipeline.viewport, *bundle.requiredViewport))
        || (pipeline.hasScissor && bundle.requiredScissor
            && !rhi::semantics::scissorStatesEqual(pipeline.scissor, *bundle.requiredScissor)))
        return "RHI-WEBGPU-RENDER-BUNDLE-INHERITED-RASTER-STATE-MISMATCH";
    // Last fallible draw preflight: record only actually consumed state.
    if (pipeline.hasViewport)
        bundle.requiredViewport = pipeline.viewport;
    if (pipeline.hasScissor)
        bundle.requiredScissor = pipeline.scissor;
    return nullptr;
}
#endif

} // namespace

bool recordWebGpuNativeRenderBundlePipeline(
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle,
    const std::shared_ptr<WebGpuNativeRenderPipelinePayload>& pipeline,
    std::pmr::string& diagnostics)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!validRenderBundlePayload(bundle, diagnostics) || !pipeline || !pipeline->pipeline) {
        if (diagnostics.empty()) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-PIPELINE-PAYLOAD-MISSING";
        }
        return false;
    }
    if (pipeline->usesPushConstantGroup) {
        if (!bundle->pushConstantCapacity) {
            diagnostics = "RHI-RENDER-BUNDLE-PUSH-CONSTANTS-UNAVAILABLE";
            return false;
        }
        const auto sharesPushGroup = [&](const auto& descriptor) {
            return descriptor.webGpuGroup == pipeline->pushConstantGroup;
        };
        if (pipeline->pushConstantGroup >= pipeline->groupLayouts.size()
            || !pipeline->groupLayouts[pipeline->pushConstantGroup]
            || std::any_of(pipeline->descriptorSetGroups.begin(),
                pipeline->descriptorSetGroups.end(),
                sharesPushGroup)
            || std::any_of(pipeline->descriptorTables.begin(),
                pipeline->descriptorTables.end(),
                sharesPushGroup)) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-PUSH-GROUP-LAYOUT";
            return false;
        }
    }
    if (pipeline->primitiveTopology != bundle->primitiveTopology
        || pipeline->sampleCount != bundle->sampleCount
        || pipeline->depthStencilFormat != bundle->depthStencilFormat
        || pipeline->colorFormats.size() != bundle->colorFormats.size()) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-PIPELINE-TOPOLOGY-MISMATCH";
        return false;
    }
    for (std::size_t index = 0; index < pipeline->colorFormats.size(); ++index) {
        if (pipeline->colorFormats[index] != bundle->colorFormats[index]) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-ATTACHMENT-FORMAT-MISMATCH";
            return false;
        }
    }
    bundle->activeDescriptorGroups.assign(pipeline->bindGroupCount, nullptr);
    bundle->candidateDescriptorEntries.reserve(pipeline->descriptorBindings.size());
    bundle->candidateDescriptorOffsets.reserve(pipeline->descriptorBindings.size());
    bundle->retainedPipelines.push_back(pipeline);
    wgpuRenderBundleEncoderSetPipeline(bundle->encoder, pipeline->pipeline);
    bundle->boundDescriptorSets.clear();
    bundle->pushConstantsBound = false;
    return true;
#else
    (void)bundle;
    (void)pipeline;
    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
    return false;
#endif
}

bool recordWebGpuNativeRenderBundleVertexBuffer(
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle,
    std::uint32_t slot,
    const std::shared_ptr<WebGpuNativeBufferPayload>& buffer,
    std::uint64_t offsetBytes,
    std::pmr::string& diagnostics)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!validRenderBundlePayload(bundle, diagnostics) || bundle->retainedPipelines.empty()
        || !buffer || !buffer->buffer) {
        if (diagnostics.empty()) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-VERTEX-PAYLOAD-MISSING";
        }
        return false;
    }
    if (slot >= bundle->boundVertexBuffers.size()) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-VERTEX-SLOT-OUT-OF-RANGE";
        return false;
    }
    wgpuRenderBundleEncoderSetVertexBuffer(
        bundle->encoder, slot, buffer->buffer, offsetBytes, WGPU_WHOLE_SIZE);
    bundle->retainedBuffers.push_back(buffer);
    bundle->boundVertexBuffers[slot] = {buffer->sizeBytes, offsetBytes};
    return true;
#else
    (void)bundle;
    (void)slot;
    (void)buffer;
    (void)offsetBytes;
    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
    return false;
#endif
}

bool recordWebGpuNativeRenderBundleIndexBuffer(
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle,
    const std::shared_ptr<WebGpuNativeBufferPayload>& buffer,
    rhi::IndexFormat format,
    std::uint64_t offsetBytes,
    std::pmr::string& diagnostics,
    const rhi::GpuBuffer::InitializedIndexContent* content)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!validRenderBundlePayload(bundle, diagnostics) || bundle->retainedPipelines.empty()
        || !buffer || !buffer->buffer) {
        if (diagnostics.empty()) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-INDEX-PAYLOAD-MISSING";
        }
        return false;
    }
    const auto elementBytes = rhi::IndexInputConsumptionContract::elementBytes(format);
    if (!elementBytes) {
        diagnostics = "RHI-INDEX-INPUT-FORMAT-UNKNOWN";
        return false;
    }
    if (offsetBytes >= buffer->sizeBytes || offsetBytes % elementBytes
        || buffer->sizeBytes - offsetBytes < elementBytes) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-INDEX-BIND-ARGUMENTS-INVALID";
        return false;
    }
    wgpuRenderBundleEncoderSetIndexBuffer(bundle->encoder,
        buffer->buffer,
        format == rhi::IndexFormat::Uint16 ? WGPUIndexFormat_Uint16 : WGPUIndexFormat_Uint32,
        offsetBytes,
        WGPU_WHOLE_SIZE);
    bundle->remainingIndices = (buffer->sizeBytes - offsetBytes) / elementBytes;
    bundle->indexContent = WebGpuOriginalGeometryContent::forPayload(buffer);
    bundle->ordinaryIndexContent = content ? std::optional{*content} : std::nullopt;
    bundle->indexOffset = offsetBytes;
    bundle->indexFormat = format;
    bundle->retainedBuffers.push_back(buffer);
    return true;
#else
    (void)bundle;
    (void)buffer;
    (void)format;
    (void)offsetBytes;
    (void)content;
    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
    return false;
#endif
}

bool recordWebGpuNativeRenderBundleDescriptorSet(
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle,
    std::uint32_t set,
    const WebGpuNativeRenderPipelinePayload& pipeline,
    const std::shared_ptr<WebGpuNativeDescriptorGroupPayload>& descriptorGroup,
    const std::uint32_t* dynamicOffsets,
    std::uint32_t dynamicOffsetCount,
    std::pmr::string& diagnostics)
{
    if (descriptorGroup)
        if (const auto* id = descriptorGroup->ordinaryTextureAccessDiagnostic()) {
            diagnostics = id;
            return false;
        }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!validRenderBundlePayload(bundle, diagnostics) || bundle->retainedPipelines.empty()
        || bundle->retainedPipelines.back().get() != &pipeline || !descriptorGroup
        || descriptorGroup->bindingPayloads().empty()) {
        if (diagnostics.empty()) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-DESCRIPTOR-PAYLOAD-MISSING";
        }
        return false;
    }
    // Logical descriptor payloads retain validated native resources. The physical
    // group is created below against the selected pipeline; a standalone logical
    // group is intentionally absent after binding-space lowering.
    const WebGpuBundleCpuTimer descriptorTimer(
        bundle->profileEnabled, bundle->profile.descriptorMs);
    if (!descriptorDynamicOffsetsValid(
            *descriptorGroup, dynamicOffsets, dynamicOffsetCount, bundle->limits, diagnostics)) {
        return false;
    }
    std::uint32_t physicalGroup = UINT32_MAX;
    for (const auto& mapping : pipeline.descriptorSetGroups) {
        if (mapping.logicalSet == set) {
            physicalGroup = mapping.webGpuGroup;
            break;
        }
    }
    if (physicalGroup == UINT32_MAX || pipeline.bindGroupCount == 0u
        || physicalGroup >= pipeline.bindGroupCount) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-DESCRIPTOR-GROUP-LOWERING-MISSING";
        return false;
    }
    auto destination = bundle->boundDescriptorSets.size();
    for (std::size_t i = 0u; i < bundle->boundDescriptorSets.size(); ++i)
        if (bundle->boundDescriptorSets[i].logicalSet == set) {
            destination = i;
            break;
        }
    if (destination == bundle->boundDescriptorSets.size()
        && destination >= bundle->maxCommandCount) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-COMMAND-BUDGET";
        return false;
    }
    const bool sameOffsets = destination < bundle->boundDescriptorSets.size()
        && bundle->boundDescriptorSets[destination].dynamicOffsets.size() == dynamicOffsetCount
        && (!dynamicOffsetCount
            || std::equal(bundle->boundDescriptorSets[destination].dynamicOffsets.begin(),
                bundle->boundDescriptorSets[destination].dynamicOffsets.end(),
                dynamicOffsets));
    auto& candidateOffsets = bundle->candidateLogicalOffsets;
    if (!sameOffsets) {
        candidateOffsets.clear();
        if (dynamicOffsetCount)
            candidateOffsets.assign(dynamicOffsets, dynamicOffsets + dynamicOffsetCount);
    }
    // Publish only after successful lowering. Scratch owns no rejected resource.
    const auto commitBinding = [&] {
        if (destination == bundle->boundDescriptorSets.size())
            bundle->boundDescriptorSets.emplace_back();
        auto& published = bundle->boundDescriptorSets[destination];
        published.logicalSet = set;
        published.payload = descriptorGroup;
        if (!sameOffsets)
            published.dynamicOffsets.swap(candidateOffsets);
        // Keep every distinct owner until completion, including superseded
        // versions. Logical command/quota accounting remains at the encoder.
        const auto retained = std::find_if(bundle->retainedDescriptorGroups.begin(),
            bundle->retainedDescriptorGroups.end(),
            [&](const auto& owner) {
                return owner == descriptorGroup && descriptorGroup->sharedOwnerMatches(owner);
            });
        if (retained == bundle->retainedDescriptorGroups.end())
            bundle->retainedDescriptorGroups.push_back(descriptorGroup);
    };

    // An active group was built for exactly these immutable logical payloads.
    // Pipeline rebinding clears this state. Reuse still checks current native
    // resources/content and every physical dynamic offset before native binding.
    if (destination < bundle->boundDescriptorSets.size()
        && bundle->boundDescriptorSets[destination].payload == descriptorGroup
        && descriptorGroup->sharedOwnerMatches(bundle->boundDescriptorSets[destination].payload)
        && physicalGroup < bundle->activeDescriptorGroups.size()
        && bundle->activeDescriptorGroups[physicalGroup]) {
        auto& physicalOffsets = bundle->candidateDescriptorOffsets;
        physicalOffsets.clear();
        for (const auto& physical : pipeline.issuedContract()->physicalBindings()) {
            if (physical.mapping.webGpuGroup != physicalGroup)
                continue;
            const auto* selectedPayload = descriptorGroup.get();
            const auto* selectedOffsets = dynamicOffsets;
            auto selectedCount = dynamicOffsetCount;
            if (physical.mapping.logicalSet != set) {
                const auto selected = std::find_if(bundle->boundDescriptorSets.begin(),
                    bundle->boundDescriptorSets.end(),
                    [&](const auto& bound) {
                        return bound.logicalSet == physical.mapping.logicalSet;
                    });
                if (selected == bundle->boundDescriptorSets.end() || !selected->payload) {
                    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-DESCRIPTOR-SET-INCOMPLETE";
                    return false;
                }
                selectedPayload = selected->payload.get();
                selectedOffsets = selected->dynamicOffsets.data();
                selectedCount = static_cast<std::uint32_t>(selected->dynamicOffsets.size());
            }
            // Each physical entry checks its current native resource and texture
            // policy below. Sibling payload shape/membership is immutable and was
            // proven when this active group was built; do not rescan the entire
            // logical group once per physical binding.
            if (!appendPhysicalDescriptorEntry(physical,
                    *selectedPayload,
                    selectedOffsets,
                    selectedCount,
                    nullptr,
                    physicalOffsets,
                    diagnostics))
                return false;
        }
        if (!setWebGpuBindGroupFixed(bundle->encoder,
                physicalGroup,
                bundle->activeDescriptorGroups[physicalGroup],
                static_cast<std::uint32_t>(physicalOffsets.size()),
                physicalOffsets.empty() ? nullptr : physicalOffsets.data())) {
            diagnostics = "RHI-WEBGPU-DYNAMIC-OFFSETS-NATIVE-BIND";
            return false;
        }
        commitBinding();
        return true;
    }

    // A compact physical group is emitted only after every logical set mapped
    // to it has been supplied. This mirrors the primary render-pass lowering;
    // binding one logical set must not silently discard its siblings.
    bool singleLogicalSet = true;
    for (const auto& mapping : pipeline.descriptorSetGroups) {
        if (mapping.webGpuGroup != physicalGroup) {
            continue;
        }
        bool found = mapping.logicalSet == set;
        for (const auto& bound : bundle->boundDescriptorSets) {
            if (bound.logicalSet == mapping.logicalSet && bound.payload) {
                found = true;
                break;
            }
        }
        if (mapping.logicalSet != set)
            singleLogicalSet = false;
        if (!found) {
            commitBinding();
            return true;
        }
    }

    auto& entries = bundle->candidateDescriptorEntries;
    auto& physicalDynamicOffsets = bundle->candidateDescriptorOffsets;
    entries.clear();
    physicalDynamicOffsets.clear();
    entries.reserve(pipeline.issuedContract()->physicalBindings().size());
    physicalDynamicOffsets.reserve(pipeline.issuedContract()->physicalBindings().size());
    for (const auto& mapping : pipeline.descriptorSetGroups) {
        if (mapping.webGpuGroup != physicalGroup)
            continue;
        const auto* selectedPayload = descriptorGroup.get();
        if (mapping.logicalSet != set) {
            const auto selected = std::find_if(bundle->boundDescriptorSets.begin(),
                bundle->boundDescriptorSets.end(),
                [&](const auto& bound) {
                    return bound.logicalSet == mapping.logicalSet;
                });
            selectedPayload = selected->payload.get();
        }
        const auto& payload = *selectedPayload;
        if (payload.containsLoweredInputAttachment
            && (!payload.shaderPackageHash || !pipeline.shaderPackageHash
                || payload.shaderPackageHash != pipeline.shaderPackageHash)) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-INPUT-ATTACHMENT-IDENTITY-MISMATCH";
            return false;
        }
        if (payload.tableBacked
            && !findDescriptorTableLowering(pipeline.descriptorTables, mapping.logicalSet)) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-COMPACT-REMAP-TABLE-MISSING";
            return false;
        }
        // Bundle admission rejects payload fields outside the selected entry.
        for (const auto& binding : payload.bindingPayloads())
            if (!findDescriptorBindingLowering(
                    pipeline.descriptorBindings, mapping.logicalSet, binding.binding.binding)) {
                diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-COMPACT-REMAP-BINDING-MISSING";
                return false;
            }
    }
    for (const auto& physical : pipeline.issuedContract()->physicalBindings()) {
        if (physical.mapping.webGpuGroup != physicalGroup)
            continue;
        const auto* selectedPayload = descriptorGroup.get();
        const auto* offsets = dynamicOffsets;
        auto offsetCount = dynamicOffsetCount;
        if (physical.mapping.logicalSet != set) {
            const auto selected = std::find_if(bundle->boundDescriptorSets.begin(),
                bundle->boundDescriptorSets.end(),
                [&](const auto& bound) {
                    return bound.logicalSet == physical.mapping.logicalSet;
                });
            selectedPayload = selected->payload.get();
            offsets = selected->dynamicOffsets.data();
            offsetCount = static_cast<std::uint32_t>(selected->dynamicOffsets.size());
        }
        if (!appendPhysicalDescriptorEntry(physical,
                *selectedPayload,
                offsets,
                offsetCount,
                &entries,
                physicalDynamicOffsets,
                diagnostics))
            return false;
    }
    if (entries.empty()) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-COMPACT-REMAP-GROUP-EMPTY";
        return false;
    }
    auto layout = physicalGroup < pipeline.groupLayouts.size()
        ? pipeline.groupLayouts[physicalGroup]
        : nullptr;
    if (!layout) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-DESCRIPTOR-GROUP-LAYOUT-MISSING";
        return false;
    }
    const bool canCache = singleLogicalSet && !descriptorGroup->tableBacked
        && !descriptorGroup->containsLoweredInputAttachment && !dynamicOffsetCount;
    WGPUBindGroup mergedGroup = nullptr;
    if (canCache) {
        const std::lock_guard lock(descriptorGroup->bundleGroupMutex);
        for (const auto& cached : descriptorGroup->bundleGroups) {
            if (!cached.native || cached.physicalGroup != physicalGroup)
                continue;
            const auto owner = cached.layoutOwner.lock();
            if (owner
                && (owner.get() == &pipeline
                    || sameOrdinaryRenderDescriptorGroup(
                        *owner->issuedContract(), *pipeline.issuedContract(), physicalGroup))) {
                mergedGroup = cached.native;
                wgpuBindGroupAddRef(mergedGroup);
                break;
            }
        }
    }
    const bool cacheMiss = !mergedGroup;
    if (!mergedGroup) {
        auto* device = emscripten_webgpu_get_device();
        if (!device) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-DESCRIPTOR-DEVICE-MISSING";
            return false;
        }
        auto groupDesc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        groupDesc.layout = layout;
        groupDesc.entryCount = static_cast<std::uint32_t>(entries.size());
        groupDesc.entries = entries.data();
        {
            const WebGpuBundleCpuTimer timer(bundle->profileEnabled, bundle->profile.createGroupMs);
            mergedGroup = wgpuDeviceCreateBindGroup(device, &groupDesc);
        }
        if (bundle->profileEnabled)
            ++bundle->profile.groupsCreated;
        if (!webGpuNativeDeviceLost())
            wgpuDeviceRelease(device);
        if (!mergedGroup) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-COMPACT-REMAP-BIND-GROUP-CREATE-FAILED";
            return false;
        }
    }
    if (!setWebGpuBindGroupFixed(bundle->encoder,
            physicalGroup,
            mergedGroup,
            static_cast<std::uint32_t>(physicalDynamicOffsets.size()),
            physicalDynamicOffsets.empty() ? nullptr : physicalDynamicOffsets.data())) {
        wgpuBindGroupRelease(mergedGroup);
        diagnostics = "RHI-WEBGPU-DYNAMIC-OFFSETS-NATIVE-BIND";
        return false;
    }
    if (canCache && cacheMiss) {
        const std::lock_guard lock(descriptorGroup->bundleGroupMutex);
        auto& cached = descriptorGroup->bundleGroups[descriptorGroup->nextBundleGroup];
        if (cached.native)
            wgpuBindGroupRelease(cached.native);
        wgpuBindGroupAddRef(mergedGroup);
        cached = {bundle->retainedPipelines.back(), mergedGroup, physicalGroup};
        descriptorGroup->nextBundleGroup =
            (descriptorGroup->nextBundleGroup + 1u) % descriptorGroup->bundleGroups.size();
    }
    bundle->retainedNativeDescriptorGroups.push_back(mergedGroup);
    bundle->activeDescriptorGroups[physicalGroup] = mergedGroup;
    commitBinding();
    return true;
#else
    (void)bundle;
    (void)set;
    (void)pipeline;
    (void)descriptorGroup;
    (void)dynamicOffsets;
    (void)dynamicOffsetCount;
    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
    return false;
#endif
}

bool recordWebGpuNativeRenderBundlePushConstants(
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle,
    std::uint32_t sizeBytes,
    const void* data,
    std::pmr::string& diagnostics)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!validRenderBundlePayload(bundle, diagnostics) || bundle->retainedPipelines.empty()
        || !bundle->retainedPipelines.back()->usesPushConstantGroup || !data) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-PUSH-STATE-INVALID";
        return false;
    }
    if (!bundle->pushConstantUpdatesRemaining) {
        diagnostics = "RHI-RENDER-BUNDLE-PUSH-CONSTANT-BUDGET";
        return false;
    }
    const WebGpuBundleCpuTimer pushTimer(bundle->profileEnabled, bundle->profile.pushMs);
    const auto& pipeline = *bundle->retainedPipelines.back();
    const auto& limits = bundle->limits;
    const auto bindingBytes =
        std::min(limits.maxUniformBufferBindingSize, rhi::kL2AtomicPushConstantLimitBytes);
    rhi::semantics::PushConstantUploadSlice slice;
    if (const auto* id = rhi::semantics::planPushConstantUploadSlice(bundle->pushConstantCursor,
            sizeBytes,
            bindingBytes,
            bundle->pushConstantCapacity,
            {limits.maxBufferSize,
                limits.maxUniformBufferBindingSize,
                limits.uniformBufferOffsetAlignment},
            slice)) {
        diagnostics = id;
        return false;
    }
    const auto layout = pipeline.groupLayouts[pipeline.pushConstantGroup];
    auto group = bundle->pushConstantGroups.find(layout);
    if (group == bundle->pushConstantGroups.end()) {
        const auto device = emscripten_webgpu_get_device();
        if (!device) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-DEVICE-MISSING";
            return false;
        }
        if (!bundle->pushConstantBuffer) {
            auto desc = WGPU_BUFFER_DESCRIPTOR_INIT;
            desc.label = webGpuNativeStringView("RHI WebGPU render bundle push constants");
            desc.usage = WGPUBufferUsage_Uniform;
            desc.size = bundle->pushConstantCapacity;
            desc.mappedAtCreation = WGPU_TRUE;
            const auto buffer = wgpuDeviceCreateBuffer(device, &desc);
            auto* mapped = buffer ? wgpuBufferGetMappedRange(buffer, 0u, desc.size) : nullptr;
            if (!mapped) {
                if (buffer)
                    wgpuBufferRelease(buffer);
                wgpuDeviceRelease(device);
                diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-PUSH-BUFFER-MAP";
                return false;
            }
            bundle->pushConstantBuffer = buffer;
            bundle->mappedPushConstants = static_cast<std::byte*>(mapped);
        }
        auto entry = WGPU_BIND_GROUP_ENTRY_INIT;
        entry.binding = pipeline.pushConstantBinding;
        entry.buffer = bundle->pushConstantBuffer;
        entry.size = bindingBytes;
        auto desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        desc.layout = layout;
        desc.entryCount = 1u;
        desc.entries = &entry;
        const auto nativeGroup = wgpuDeviceCreateBindGroup(device, &desc);
        wgpuDeviceRelease(device);
        if (!nativeGroup) {
            diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-PUSH-BIND-GROUP-CREATE";
            return false;
        }
        group = bundle->pushConstantGroups.emplace(layout, nativeGroup).first;
    }
    if (!setWebGpuBindGroupFixed(
            bundle->encoder, pipeline.pushConstantGroup, group->second, 1u, &slice.dynamicOffset)) {
        diagnostics = "RHI-WEBGPU-DYNAMIC-OFFSETS-NATIVE-BIND";
        return false;
    }
    std::memcpy(bundle->mappedPushConstants + slice.dynamicOffset, data, sizeBytes);
    bundle->pushConstantCursor = slice.bindingEnd;
    --bundle->pushConstantUpdatesRemaining;
    bundle->pushConstantsBound = true;
    return true;
#else
    (void)bundle;
    (void)sizeBytes;
    (void)data;
    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
    return false;
#endif
}

bool recordWebGpuNativeRenderBundleDrawIndexed(
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle,
    std::uint32_t indexCount,
    std::uint32_t instanceCount,
    std::uint32_t firstIndex,
    std::int32_t vertexOffset,
    std::uint32_t firstInstance,
    std::pmr::string& diagnostics)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!validRenderBundlePayload(bundle, diagnostics) || bundle->retainedPipelines.empty()
        || !bundle->remainingIndices || indexCount == 0u || instanceCount == 0u) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-INDEXED-DRAW-STATE-INVALID";
        return false;
    }
    if (!renderBundleDescriptorStateComplete(*bundle, diagnostics)) {
        return false;
    }
    if (firstIndex > bundle->remainingIndices
        || indexCount > bundle->remainingIndices - firstIndex) {
        diagnostics = "RHI-INDEX-INPUT-DRAW-RANGE";
        return false;
    }
    rhi::IndexInputConsumptionContract::DrawRange fetch;
    if (!bundle->retainedPipelines.back()->vertexInputStreams.empty()) {
        if (bundle->ordinaryIndexContent) {
            if (const auto* id = bundle->ordinaryIndexContent->analyze(bundle->indexFormat,
                    bundle->indexOffset,
                    firstIndex,
                    indexCount,
                    vertexOffset,
                    fetch)) {
                diagnostics = id;
                return false;
            }
        } else if (!bundle->indexContent) {
            diagnostics = "RHI-WEBGPU-INDEX-CONTENT-SOURCE-MISSING";
            return false;
        } else if (const auto* id = WebGpuOriginalGeometryContent::analyzeInitializedIndices(
                       bundle->indexContent,
                       bundle->indexContent->originalLease(),
                       bundle->indexFormat,
                       bundle->indexOffset,
                       firstIndex,
                       indexCount,
                       vertexOffset,
                       fetch)) {
            diagnostics = id;
            return false;
        }
    }
    if (const auto* id = renderBundleVertexRangeDiagnostic(
            *bundle, fetch.vertexCount, fetch.firstVertex, instanceCount, firstInstance)) {
        diagnostics = id;
        return false;
    }
    if (const auto* id = captureRenderBundleRasterState(*bundle)) {
        diagnostics = id;
        return false;
    }
    if (bundle->ordinaryIndexContent)
        bundle->consumedIndexContents.push_back(*bundle->ordinaryIndexContent);
    else
        bundle->hasUntrackedIndexedDraw = true;
    wgpuRenderBundleEncoderDrawIndexed(
        bundle->encoder, indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
    ++bundle->commandCount;
    return true;
#else
    (void)bundle;
    (void)indexCount;
    (void)instanceCount;
    (void)firstIndex;
    (void)vertexOffset;
    (void)firstInstance;
    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
    return false;
#endif
}

bool recordWebGpuNativeRenderBundleDraw(
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle,
    std::uint32_t vertexCount,
    std::uint32_t instanceCount,
    std::uint32_t firstVertex,
    std::uint32_t firstInstance,
    std::pmr::string& diagnostics)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!validRenderBundlePayload(bundle, diagnostics) || bundle->retainedPipelines.empty()
        || vertexCount == 0u || instanceCount == 0u) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-DRAW-STATE-INVALID";
        return false;
    }
    if (!renderBundleDescriptorStateComplete(*bundle, diagnostics)) {
        return false;
    }
    if (const auto* id = renderBundleVertexRangeDiagnostic(
            *bundle, vertexCount, firstVertex, instanceCount, firstInstance)) {
        diagnostics = id;
        return false;
    }
    if (const auto* id = captureRenderBundleRasterState(*bundle)) {
        diagnostics = id;
        return false;
    }
    wgpuRenderBundleEncoderDraw(
        bundle->encoder, vertexCount, instanceCount, firstVertex, firstInstance);
    ++bundle->commandCount;
    return true;
#else
    (void)bundle;
    (void)vertexCount;
    (void)instanceCount;
    (void)firstVertex;
    (void)firstInstance;
    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
    return false;
#endif
}

bool finishWebGpuNativeRenderBundle(
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle, std::pmr::string& diagnostics)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!validRenderBundlePayload(bundle, diagnostics) || bundle->retainedPipelines.empty()
        || bundle->commandCount == 0u) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-FINISH-STATE-INVALID";
        return false;
    }
    if (bundle->mappedPushConstants) {
        const WebGpuBundleCpuTimer timer(bundle->profileEnabled, bundle->profile.unmapMs);
        wgpuBufferUnmap(bundle->pushConstantBuffer);
        bundle->mappedPushConstants = nullptr;
    }
    {
        const WebGpuBundleCpuTimer timer(bundle->profileEnabled, bundle->profile.nativeFinishMs);
        bundle->bundle = wgpuRenderBundleEncoderFinish(bundle->encoder, nullptr);
        releaseRenderBundleEncoder(bundle->encoder);
    }
    if (!bundle->bundle) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-FINISH-FAILED";
        return false;
    }
    bundle->finished = true;
    return true;
#else
    (void)bundle;
    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
    return false;
#endif
}

bool executeWebGpuNativeRenderBundle(
    const std::shared_ptr<WebGpuNativeCommandPayload>& commandPayload,
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle,
    std::pmr::string& diagnostics)
{
    return commandPayload && bundle
        ? commandPayload->recordRenderBundleExecute(bundle, diagnostics)
        : (diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-PAYLOAD-INVALID", false);
}

WebGpuNativeCommandPayload::WebGpuNativeCommandPayload(core::UniquePtr<Impl> impl)
    : impl_(std::move(impl))
{}

WebGpuNativeCommandPayload::~WebGpuNativeCommandPayload()
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_) {
        return;
    }
    if (!impl_->submitted) {
        for (const auto& query : impl_->recordedTimestampQueries) {
            if (query.pool) {
                query.pool->rollbackRecorded(query.queryIndex);
            }
        }
    }
    for (auto& pending : impl_->pendingTimestampReadbacks) {
        releaseBuffer(pending.resolveBuffer);
        releaseBuffer(pending.readbackBuffer);
    }
    releaseComputePass(impl_->computePass);
    releaseRenderPass(impl_->renderPass);
    releaseBuffer(impl_->timingResolveBuffer);
    releaseBuffer(impl_->timingReadbackBuffer);
    releaseQuerySet(impl_->timingQuerySet);
    for (auto& group : impl_->activeDescriptorGroups) {
        releaseBindGroup(group);
    }
    for (auto& cached : impl_->compactDescriptorGroups)
        releaseBindGroup(cached.native);
    releaseCommandBuffer(impl_->commandBuffer);
    releaseCommandEncoder(impl_->encoder);
    releaseBindGroup(impl_->pushConstantBindGroup);
    releaseBindGroupLayout(impl_->pushConstantBindGroupLayout);
    releaseBuffer(impl_->pushConstantUploadRing);
    releaseQueue(impl_->queue);
    releaseDevice(impl_->device);
#endif
}

void* WebGpuNativeCommandPayload::nativeQueue() const noexcept
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    return impl_ ? static_cast<void*>(impl_->queue) : nullptr;
#else
    return nullptr;
#endif
}

bool WebGpuNativeCommandPayload::ordinaryTransferOnly() const noexcept
{
    return impl_ && impl_->ordinaryTransfer;
}

const char* WebGpuNativeCommandPayload::restrictedRecordingDiagnostic() const noexcept
{
    if (const auto* id = preparedRecordingDiagnostic())
        return id;
    return ordinaryTransferOnly() ? "RHI-WEBGPU-TRANSFER-UNSUPPORTED-COMMAND" : nullptr;
}

const char* WebGpuNativeCommandPayload::preparedRecordingDiagnostic() const noexcept
{
    if (impl_ && impl_->commandBatch) {
        auto& b = *impl_->commandBatch;
        if (b.diagnostic())
            return b.diagnostic();
        return b.replaying() ? nullptr : b.latch("RHI-PROTOTYPE-BATCH-UNSUPPORTED-COMMAND");
    }
    if (impl_ && impl_->ordinaryPrepared)
        return "RHI-WEBGPU-ORDINARY-RECORDING-OWNER-REQUIRED";
    return ordinaryTransferOnly() ? nullptr : webGpuGenericRecordingUsageDiagnostic;
}

const char* WebGpuNativeCommandPayload::nonTransferRecordingDiagnostic() const noexcept
{
    if (impl_ && impl_->commandBatch)
        return impl_->commandBatch->diagnostic();
    return restrictedRecordingDiagnostic();
}

const char* WebGpuNativeCommandPayload::bufferTransferRecordingDiagnostic() const noexcept
{
    if (impl_ && impl_->commandBatch
        && (impl_->commandBatch->bufferCopies()
            || impl_->commandBatch->domain() == WebGpuCommandBatch::Domain::TextureUpload))
        return impl_->commandBatch->diagnostic();
    return preparedRecordingDiagnostic();
}

const char* WebGpuNativeCommandPayload::transitionRecordingDiagnostic() const noexcept
{
    if (impl_ && impl_->commandBatch)
        return impl_->commandBatch->diagnostic();
    if (const auto* id = restrictedRecordingDiagnostic())
        return id;
    return "RHI-WEBGPU-BARRIER-LOWERING-UNPROVEN";
}

const char* WebGpuNativeCommandPayload::sampledGeometryBarrierDiagnostic(
    const rhi::ResourceBarrierDesc& desc) const noexcept
{
    if (impl_ && impl_->commandBatch
        && (impl_->commandBatch->graphics()
            || impl_->commandBatch->domain() == WebGpuCommandBatch::Domain::BufferTransfer))
        return impl_->commandBatch->diagnostic();
    return rhi::semantics::GeometryInputAccessLowering::geometryInputBarrierDiagnostic(
        rhi::Backend::WebGPU, desc);
}

const char* WebGpuNativeCommandPayload::memoryBarrierRecordingDiagnostic() const noexcept
{
    if (impl_ && impl_->commandBatch)
        return impl_->commandBatch->diagnostic();
    if (const auto* id = restrictedRecordingDiagnostic())
        return id;
    return "RHI-WEBGPU-MEMORY-BARRIER-LOWERING-UNPROVEN";
}

const char* WebGpuNativeCommandPayload::sampledGeometryBarrierDiagnostic(
    const rhi::ResourceMemoryBarrierDesc& desc) const noexcept
{
    if (impl_ && impl_->commandBatch
        && (impl_->commandBatch->graphics()
            || impl_->commandBatch->domain() == WebGpuCommandBatch::Domain::BufferTransfer))
        return impl_->commandBatch->diagnostic();
    return rhi::semantics::GeometryInputAccessLowering::geometryInputBarrierDiagnostic(
        rhi::Backend::WebGPU, desc);
}

bool WebGpuNativeCommandPayload::completionDeviceMatches(void* nativeDevice) const noexcept
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    return impl_ && nativeDevice && impl_->device == nativeDevice && impl_->queue
        && (!impl_->ordinaryOriginalTextureTransaction
            || (!impl_->ordinaryOriginalStateTransaction
                && !impl_->ordinaryOriginalTextureTransaction->validate()));
#else
    (void)nativeDevice;
    return false;
#endif
}

std::uint64_t WebGpuNativeCommandPayload::recordingIdentity() const noexcept
{
    return impl_ ? impl_->recordingIdentity : 0u;
}

std::shared_ptr<WebGpuOriginalStateTransaction>
WebGpuNativeCommandPayload::originalStateTransaction() const noexcept
{
    return impl_ ? impl_->ordinaryOriginalStateTransaction
                 : std::shared_ptr<WebGpuOriginalStateTransaction>{};
}

std::shared_ptr<WebGpuOriginalTextureUploadTransaction>
WebGpuNativeCommandPayload::originalTextureTransaction() const noexcept
{
    return impl_ ? impl_->ordinaryOriginalTextureTransaction
                 : std::shared_ptr<WebGpuOriginalTextureUploadTransaction>{};
}

std::shared_ptr<const WebGpuOriginalTextureReadbackCopies>
WebGpuNativeCommandPayload::originalReadbackCopies() const noexcept
{
    return impl_ ? impl_->ordinaryOriginalReadbackCopies
                 : std::shared_ptr<const WebGpuOriginalTextureReadbackCopies>{};
}

bool WebGpuNativeCommandPayload::recordBufferBarrier(const WebGpuNativeBufferPayload& buffer,
    const rhi::ResourceBarrierDesc& desc,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::BufferBarrier,
            [&](auto& r) {
                r.barrier = desc;
                return b.resource(r, desc.resource, &buffer, false, diagnostics);
            },
            diagnostics);
    }
    if (impl_ && impl_->commandBatch && impl_->commandBatch->replaying()) {
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        if (const auto* id = impl_->commandBatch->transitionDiagnostic(desc, false)) {
            diagnostics = impl_->commandBatch->latch(id);
            return false;
        }
        webgpuNativeCommandsRecordCommand(impl_->stats);
        return true;
#else
        diagnostics = "RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE";
        return false;
#endif
    }

    (void)buffer;
    (void)desc;
    diagnostics = transitionRecordingDiagnostic();
    return false;
}

bool WebGpuNativeCommandPayload::recordTextureBarrier(const WebGpuNativeTexturePayload& texture,
    const rhi::ResourceBarrierDesc& desc,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::TextureBarrier,
            [&](auto& r) {
                r.barrier = desc;
                return b.resource(r, desc.resource, &texture, true, diagnostics);
            },
            diagnostics);
    }
    if (impl_ && impl_->commandBatch && impl_->commandBatch->replaying()) {
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        if (const auto* id = impl_->commandBatch->transitionDiagnostic(desc, true)) {
            diagnostics = impl_->commandBatch->latch(id);
            return false;
        }
        webgpuNativeCommandsRecordCommand(impl_->stats);
        return true;
#else
        diagnostics = "RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE";
        return false;
#endif
    }

    if (const auto* id = texture.contentAccessPolicy().ordinaryAccessDiagnostic()) {
        diagnostics = id;
        return false;
    }
    (void)texture;
    (void)desc;
    diagnostics = transitionRecordingDiagnostic();
    return false;
}

bool WebGpuNativeCommandPayload::recordBufferMemoryBarrier(const WebGpuNativeBufferPayload& buffer,
    const rhi::ResourceMemoryBarrierDesc& desc,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::BufferMemory,
            [&](auto& r) {
                r.memory = desc;
                r.memoryState = buffer.recordedState().state();
                return b.resource(r, desc.resource, &buffer, false, diagnostics);
            },
            diagnostics);
    }
    if (impl_ && impl_->commandBatch && impl_->commandBatch->replaying()) {
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        if (const auto* id = impl_->commandBatch->memoryDiagnostic(
                desc, impl_->commandBatch->replayMemoryState(), false)) {
            diagnostics = impl_->commandBatch->latch(id);
            return false;
        }
        webgpuNativeCommandsRecordCommand(impl_->stats);
        return true;
#else
        diagnostics = "RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE";
        return false;
#endif
    }

    (void)buffer;
    (void)desc;
    diagnostics = memoryBarrierRecordingDiagnostic();
    return false;
}

bool WebGpuNativeCommandPayload::recordTextureMemoryBarrier(
    const WebGpuNativeTexturePayload& texture,
    const rhi::ResourceMemoryBarrierDesc& desc,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::TextureMemory,
            [&](auto& r) {
                r.memory = desc;
                r.memoryState = texture.recordedState().state();
                return b.resource(r, desc.resource, &texture, true, diagnostics);
            },
            diagnostics);
    }
    if (impl_ && impl_->commandBatch && impl_->commandBatch->replaying()) {
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        if (const auto* id = impl_->commandBatch->memoryDiagnostic(
                desc, impl_->commandBatch->replayMemoryState(), true)) {
            diagnostics = impl_->commandBatch->latch(id);
            return false;
        }
        webgpuNativeCommandsRecordCommand(impl_->stats);
        return true;
#else
        diagnostics = "RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE";
        return false;
#endif
    }

    if (const auto* id = texture.contentAccessPolicy().ordinaryAccessDiagnostic()) {
        diagnostics = id;
        return false;
    }
    (void)texture;
    (void)desc;
    diagnostics = memoryBarrierRecordingDiagnostic();
    return false;
}

struct WebGpuCommandBatch::PassTiming {
    static constexpr std::size_t capacity = rhi::GpuTimingSample::kMaxScopes;
    static constexpr std::size_t bytesPerScope = 2u * sizeof(std::uint64_t);
    std::array<std::uint64_t, capacity> ids{};
    std::uint32_t count = 0u;
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    WGPUQuerySet queries = nullptr;
    WGPUBuffer resolve = nullptr;
    WGPUBuffer readback = nullptr;
    WebGpuNativeBufferMapReceipt map;
    std::shared_ptr<WebGpuPassTimingPublication> publication;
    std::uint64_t serial = 0u;
    bool started = false;
    bool mapTransition = false;
    bool delivered = false;

    ~PassTiming()
    {
        if (queries)
            wgpuQuerySetRelease(queries);
        if (resolve)
            wgpuBufferRelease(resolve);
        if (readback)
            wgpuBufferRelease(readback);
        if (publication) {
            const std::lock_guard lock(publication->mutex);
            --publication->inFlight;
        }
    }

    std::size_t byteCount() const noexcept { return count * bytesPerScope; }

    bool prepare(WebGpuCommandBatch& batch,
        WGPUDevice device,
        const std::shared_ptr<WebGpuPassTimingPublication>& target,
        core::pmr::String& message)
    {
        {
            const std::lock_guard lock(target->mutex);
            if (target->inFlight == WebGpuPassTimingPublication::maxInFlight)
                return true;
            ++target->inFlight;
            publication = target;
        }
        // The query set and both buffers count against the owning batch.
        if (!batch.charge(0u, message) || !batch.charge(byteCount(), message)
            || !batch.charge(byteCount(), message))
            return false;
        serial = webGpuNativeAllocateTimingFrameSerial();
        auto queryDesc = WGPU_QUERY_SET_DESCRIPTOR_INIT;
        queryDesc.type = WGPUQueryType_Timestamp;
        queryDesc.count = count * 2u;
        queries = wgpuDeviceCreateQuerySet(device, &queryDesc);
        auto bufferDesc = WGPU_BUFFER_DESCRIPTOR_INIT;
        bufferDesc.size = byteCount();
        bufferDesc.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
        resolve = wgpuDeviceCreateBuffer(device, &bufferDesc);
        bufferDesc.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
        readback = wgpuDeviceCreateBuffer(device, &bufferDesc);
        return queries && resolve && readback
            && !map.prepareCold(readback, byteCount(), &batch, &mapped);
    }

    void publish(const std::uint64_t* values, const char* diagnostic) noexcept
    {
        const std::lock_guard lock(publication->mutex);
        auto& latest = publication->latest;
        if (serial <= latest.completedFrameSerial)
            return;
        if (diagnostic) {
            if (latest.availability != rhi::GpuTimingAvailability::Available) {
                latest.availability = rhi::GpuTimingAvailability::DiagnosticFailure;
                latest.diagnostic = diagnostic;
            }
            return;
        }
        rhi::GpuTimingSample sample;
        sample.availability = rhi::GpuTimingAvailability::Available;
        sample.completedFrameSerial = serial;
        sample.scopeCount = count;
        sample.diagnostic = nullptr;
        for (std::uint32_t i = 0; i < count; ++i)
            sample.scopes[i] = {
                ids[i], static_cast<float>(values[i * 2u + 1u] - values[i * 2u]) / 1'000'000.0f};
        latest = sample;
    }

    static void mapped(void* data, WebGpuNativeBufferMapReceipt::Outcome outcome) noexcept
    {
        auto& batch = *static_cast<WebGpuCommandBatch*>(data);
        const auto lease = batch.callbackLease_;
        auto& timing = *batch.passTiming_;
        if (!batch.physicalLoss_) {
            std::array<std::uint64_t, capacity * 2u> ticks{};
            const char* diagnostic = "RHI-WEBGPU-PASS-TIMING-MAP";
            if (outcome == WebGpuNativeBufferMapReceipt::Outcome::Success)
                diagnostic = timing.map.readAndUnmap(ticks.data(), timing.byteCount());
            if (!diagnostic) {
                for (std::uint32_t i = 0; i < timing.count; ++i) {
                    if (ticks[i * 2u + 1u] < ticks[i * 2u]) {
                        diagnostic = "RHI-WEBGPU-PASS-TIMING-TIMESTAMP-ORDER";
                        break;
                    }
                }
            }
            timing.publish(ticks.data(), diagnostic);
        }
        timing.delivered = true;
        batch.releaseIfDrained();
    }
#endif
};

bool WebGpuNativeCommandPayload::recordRenderPassBegin(const rhi::RenderPassDesc& desc,
    const core::pmr::Vector<const WebGpuNativeTexturePayload*>& colorTargets,
    const core::pmr::Vector<const WebGpuNativeTexturePayload*>& resolveTargets,
    const WebGpuNativeTexturePayload* depthTarget,
    std::pmr::string& diagnostics,
    std::uint64_t timingScopeId)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::RenderBegin,
            [&](auto& r) {
                r.render = desc;
                if (colorTargets.size() != desc.colorAttachments.size()
                    || resolveTargets.size() != colorTargets.size())
                    return b.reject("RHI-PROTOTYPE-BATCH-ATTACHMENT-COUNT", diagnostics);
                for (std::size_t i = 0; i < colorTargets.size(); ++i) {
                    WebGpuCommandBatch::Record resource{WebGpuCommandBatch::Op::TextureBarrier};
                    if (!b.resource(resource,
                            desc.colorAttachments[i].target,
                            colorTargets[i],
                            true,
                            diagnostics))
                        return false;
                    r.colors.push_back(resource.texture);
                    if (resolveTargets[i]) {
                        if (!b.resource(resource,
                                desc.colorAttachments[i].resolveTarget,
                                resolveTargets[i],
                                true,
                                diagnostics))
                            return false;
                        r.resolves.push_back(resource.texture);
                    } else
                        r.resolves.push_back({});
                }
                if (depthTarget
                    && !b.resource(
                        r, desc.depthStencilAttachment.target, depthTarget, true, diagnostics))
                    return false;
                if (timingScopeId) {
                    if (!passBoundaryTimingSupported())
                        return b.reject("RHI-WEBGPU-PASS-TIMING-ENCODER", diagnostics);
                    if (!b.passTiming_) {
                        b.passTiming_ = core::makeUnique<WebGpuCommandBatch::PassTiming>();
                        auto& publication = *impl_->stats->passTiming;
                        const std::lock_guard lock(publication.mutex);
                        publication.requested = true;
                    }
                    auto& timing = *b.passTiming_;
                    if (timing.count == timing.ids.size())
                        return b.reject("RHI-WEBGPU-PASS-TIMING-SCOPE-CAPACITY", diagnostics);
                    const auto end = timing.ids.begin() + timing.count;
                    if (std::find(timing.ids.begin(), end, timingScopeId) != end)
                        return b.reject("RHI-WEBGPU-PASS-TIMING-DUPLICATE-SCOPE", diagnostics);
                    timing.ids[timing.count++] = timingScopeId;
                    r.args[0] = timing.count;
                }
                return true;
            },
            diagnostics);
    }

    for (const auto* target : colorTargets)
        if (target)
            if (const auto* id = target->contentAccessPolicy().ordinaryAccessDiagnostic()) {
                diagnostics = id;
                return false;
            }
    for (const auto* target : resolveTargets)
        if (target)
            if (const auto* id = target->contentAccessPolicy().ordinaryAccessDiagnostic()) {
                diagnostics = id;
                return false;
            }
    if (depthTarget)
        if (const auto* id = depthTarget->contentAccessPolicy().ordinaryAccessDiagnostic()) {
            diagnostics = id;
            return false;
        }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
    const auto operations = rhi::semantics::validateRenderPassAttachmentOperations(desc);
    if (!operations.success) {
        diagnostics = operations.diagnostics;
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    const bool depthOnlyRenderPass =
        desc.colorAttachments.empty() && desc.hasDepthStencilAttachment;
    if (!impl_ || !impl_->encoder || impl_->renderPass
        || (desc.colorAttachments.empty() && !depthOnlyRenderPass)) {
        diagnostics =
            "WebGPU RHI native render pass requires a live encoder and color or depth target";
        return false;
    }
    if (!depthOnlyRenderPass && colorTargets.size() != desc.colorAttachments.size()) {
        diagnostics = "WebGPU RHI native render pass color target count does not match attachments";
        return false;
    }
    if (!depthOnlyRenderPass && resolveTargets.size() != colorTargets.size()) {
        diagnostics =
            "WebGPU RHI native render pass resolve target count does not match color targets";
        return false;
    }
    for (const auto* colorTarget : colorTargets) {
        if (!colorTarget || !colorTarget->texture
            || colorTarget->format == WGPUTextureFormat_Undefined) {
            diagnostics = "WebGPU RHI native render pass requires a compatible color target";
            return false;
        }
    }
    if (depthOnlyRenderPass
        && (!depthTarget || !depthTarget->texture
            || depthTarget->format == WGPUTextureFormat_Undefined)) {
        diagnostics = "WebGPU RHI native depth-only render pass requires a compatible depth target";
        return false;
    }
    if (desc.hasDepthStencilAttachment
        && (!depthTarget || !depthTarget->texture
            || depthTarget->format == WGPUTextureFormat_Undefined
            || (!depthOnlyRenderPass
                && (depthTarget->extent.width != colorTargets.front()->extent.width
                    || depthTarget->extent.height != colorTargets.front()->extent.height)))) {
        diagnostics = "WebGPU RHI native render pass requires a compatible depth target";
        return false;
    }

    // Render bundles are compatible with a render pass only when the actual
    // attachment formats and sample count match the encoder descriptor. Keep
    // this metadata from the validated native resources instead of deriving it
    // from the pipeline or from the logical attachment labels.
    impl_->activeRenderPassColorFormats.clear();
    impl_->activeRenderPipeline = nullptr;
    impl_->activeRenderPassDepthStencilFormat = rhi::TextureFormat::Unknown;
    impl_->activeRenderPassSampleCount = 0u;
    for (std::size_t index = 0; index < colorTargets.size(); ++index) {
        const auto* colorTarget = colorTargets[index];
        if (colorTarget->rhiFormat == rhi::TextureFormat::Unknown || colorTarget->sampleCount == 0u
            || (desc.colorAttachments[index].format != rhi::TextureFormat::Unknown
                && desc.colorAttachments[index].format != colorTarget->rhiFormat)) {
            diagnostics = "RHI-WEBGPU-RENDER-PASS-COLOR-METADATA-INVALID";
            return false;
        }
        if (impl_->activeRenderPassSampleCount == 0u) {
            impl_->activeRenderPassSampleCount = colorTarget->sampleCount;
        } else if (impl_->activeRenderPassSampleCount != colorTarget->sampleCount) {
            diagnostics = "RHI-WEBGPU-RENDER-PASS-SAMPLE-COUNT-MISMATCH";
            return false;
        }
        impl_->activeRenderPassColorFormats.push_back(colorTarget->rhiFormat);
        const auto* resolveTarget = resolveTargets[index];
        if (desc.colorAttachments[index].hasResolveTarget
            && (!resolveTarget || resolveTarget->rhiFormat != colorTarget->rhiFormat
                || resolveTarget->sampleCount != 1u
                || resolveTarget->extent.width != colorTarget->extent.width
                || resolveTarget->extent.height != colorTarget->extent.height)) {
            diagnostics = "RHI-WEBGPU-RENDER-PASS-RESOLVE-METADATA-INVALID";
            return false;
        }
    }
    if (desc.hasDepthStencilAttachment) {
        if (depthTarget->rhiFormat == rhi::TextureFormat::Unknown || depthTarget->sampleCount == 0u
            || (desc.depthStencilAttachment.format != rhi::TextureFormat::Unknown
                && desc.depthStencilAttachment.format != depthTarget->rhiFormat)) {
            diagnostics = "RHI-WEBGPU-RENDER-PASS-DEPTH-METADATA-INVALID";
            return false;
        }
        if (impl_->activeRenderPassSampleCount == 0u) {
            impl_->activeRenderPassSampleCount = depthTarget->sampleCount;
        } else if (impl_->activeRenderPassSampleCount != depthTarget->sampleCount) {
            diagnostics = "RHI-WEBGPU-RENDER-PASS-SAMPLE-COUNT-MISMATCH";
            return false;
        }
        impl_->activeRenderPassDepthStencilFormat = depthTarget->rhiFormat;
    }
    if (impl_->activeRenderPassSampleCount == 0u) {
        diagnostics = "RHI-WEBGPU-RENDER-PASS-SAMPLE-COUNT-MISSING";
        return false;
    }

    core::pmr::Vector<WGPURenderPassColorAttachment> colorAttachments(
        &core::defaultCpuMemoryResource());
    colorAttachments.resize(desc.colorAttachments.size(), WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT);
    if (!depthOnlyRenderPass) {
        for (std::size_t index = 0; index < colorTargets.size(); ++index) {
            const auto* colorTarget = colorTargets[index];
            rhi::TextureViewDesc viewDesc;
            viewDesc.label = desc.colorAttachments[index].label;
            viewDesc.format = colorTarget->rhiFormat;
            viewDesc.usage = rhi::TextureUsage::RenderAttachment;
            viewDesc.dimension = rhi::TextureViewDimension::Texture2D;
            viewDesc.aspect = rhi::TextureAspect::Color;
            auto colorViewResult =
                getOrCreateWebGpuNativeTextureViewPayload(*colorTarget, viewDesc);
            if (!colorViewResult) {
                diagnostics = colorViewResult.status().diagnosticId();
                return false;
            }
            auto colorViewPayload = std::move(colorViewResult).takeValue();
            auto colorView = colorViewPayload->view;
            impl_->retainedTextureViews.push_back(std::move(colorViewPayload));
            auto& colorAttachment = colorAttachments[index];
            colorAttachment.view = colorView;
            colorAttachment.loadOp =
                WebGpuAttachmentOperationLowering::load(desc.colorAttachments[index].loadOp);
            colorAttachment.storeOp =
                WebGpuAttachmentOperationLowering::store(desc.colorAttachments[index].storeOp);
            const auto clearColor = desc.colorAttachments[index].clearColor;
            colorAttachment.clearValue =
                WGPUColor{clearColor.r, clearColor.g, clearColor.b, clearColor.a};
            const auto* resolveTarget = resolveTargets[index];
            if (desc.colorAttachments[index].hasResolveTarget) {
                if (!resolveTarget || !resolveTarget->texture
                    || resolveTarget->format == WGPUTextureFormat_Undefined
                    || resolveTarget->extent.width != colorTarget->extent.width
                    || resolveTarget->extent.height != colorTarget->extent.height) {
                    diagnostics = "WebGPU RHI native render pass resolve target is incompatible";
                    return false;
                }
                rhi::TextureViewDesc resolveViewDesc;
                resolveViewDesc.label = desc.colorAttachments[index].label;
                resolveViewDesc.format = resolveTarget->rhiFormat;
                resolveViewDesc.usage = rhi::TextureUsage::RenderAttachment;
                resolveViewDesc.dimension = rhi::TextureViewDimension::Texture2D;
                resolveViewDesc.aspect = rhi::TextureAspect::Color;
                auto resolveViewResult =
                    getOrCreateWebGpuNativeTextureViewPayload(*resolveTarget, resolveViewDesc);
                if (!resolveViewResult) {
                    diagnostics = resolveViewResult.status().diagnosticId();
                    return false;
                }
                auto resolveViewPayload = std::move(resolveViewResult).takeValue();
                auto resolveView = resolveViewPayload->view;
                impl_->retainedTextureViews.push_back(std::move(resolveViewPayload));
                colorAttachment.resolveTarget = resolveView;
            } else if (resolveTarget) {
                diagnostics = "WebGPU RHI native render pass received an unexpected resolve target";
                return false;
            }
        }
    }

    WGPURenderPassDepthStencilAttachment depthStencilAttachment =
        WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    WGPUTextureView depthView = nullptr;
    if (desc.hasDepthStencilAttachment) {
        rhi::TextureViewDesc depthViewDesc;
        depthViewDesc.label = desc.depthStencilAttachment.label;
        depthViewDesc.format = depthTarget->rhiFormat;
        depthViewDesc.usage = rhi::TextureUsage::RenderAttachment;
        depthViewDesc.dimension = rhi::TextureViewDimension::Texture2D;
        depthViewDesc.aspect = rhi::TextureAspect::Depth;
        auto depthViewResult =
            getOrCreateWebGpuNativeTextureViewPayload(*depthTarget, depthViewDesc);
        if (!depthViewResult) {
            diagnostics = depthViewResult.status().diagnosticId();
            return false;
        }
        auto depthViewPayload = std::move(depthViewResult).takeValue();
        depthView = depthViewPayload->view;
        impl_->retainedTextureViews.push_back(std::move(depthViewPayload));
        if (const auto* id =
                WebGpuAttachmentOperationLowering::depthStencil(desc.depthStencilAttachment,
                    depthTarget->rhiFormat,
                    depthView,
                    depthStencilAttachment)) {
            diagnostics = id;
            return false;
        }
    }

    auto renderDesc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    renderDesc.label = webGpuNativeStringView(desc.label);
    renderDesc.colorAttachmentCount =
        depthOnlyRenderPass ? 0u : static_cast<std::uint32_t>(colorAttachments.size());
    renderDesc.colorAttachments = depthOnlyRenderPass ? nullptr : colorAttachments.data();
    if (desc.hasDepthStencilAttachment) {
        renderDesc.depthStencilAttachment = &depthStencilAttachment;
    }
    auto timestampWrites = WGPU_PASS_TIMESTAMP_WRITES_INIT;
    if (const auto* batch = impl_->commandBatch.get(); batch && batch->replaying()
        && batch->passTiming_ && batch->passTiming_->queries && batch->replayRecord_->args[0]) {
        const auto first = (batch->replayRecord_->args[0] - 1u) * 2u;
        timestampWrites.querySet = batch->passTiming_->queries;
        timestampWrites.beginningOfPassWriteIndex = first;
        timestampWrites.endOfPassWriteIndex = first + 1u;
        renderDesc.timestampWrites = &timestampWrites;
    }
    impl_->boundIndexBuffer = nullptr;
    impl_->boundIndexFormat = WGPUIndexFormat_Undefined;
    impl_->boundIndexOffset = 0u;
    impl_->renderPass = wgpuCommandEncoderBeginRenderPass(impl_->encoder, &renderDesc);
    if (!impl_->renderPass) {
        diagnostics = "WebGPU RHI native render pass creation failed";
        return false;
    }
    impl_->activeViewport.reset();
    impl_->activeScissor.reset();
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativeRenderPassBeginRecordCount;
    }
    return true;
#else
    (void)desc;
    (void)colorTargets;
    (void)resolveTargets;
    (void)depthTarget;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordGraphicsPipelineBind(
    const std::shared_ptr<WebGpuNativeRenderPipelinePayload>& owner,
    std::pmr::string& diagnostics,
    bool* preserved)
{
    if (preserved)
        *preserved = false;
    if (commandBatchPrepared() && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::GraphicsPipeline,
            [&](auto& r) {
                r.graphics = owner;
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
    if (!owner || !owner->sharedOwnerMatches(owner) || !owner->issuedContract()) {
        diagnostics = "RHI-WEBGPU-ORDINARY-PIPELINE-ORIGINAL-OWNER";
        return false;
    }
    const auto& pipeline = *owner;
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->renderPass || !pipeline.pipeline) {
        diagnostics = "WebGPU RHI native graphics bind requires render pass and pipeline";
        return false;
    }
    if (pipeline.colorFormats != impl_->activeRenderPassColorFormats
        || pipeline.depthStencilFormat != impl_->activeRenderPassDepthStencilFormat
        || pipeline.sampleCount != impl_->activeRenderPassSampleCount) {
        diagnostics = "RHI-WEBGPU-PIPELINE-RENDER-PASS-ATTACHMENT-MISMATCH";
        return false;
    }
    // These handles and remap facts were resolved while creating this pipeline.
    impl_->activeDescriptorGroups.reserve(pipeline.groupLayouts.size());
    if (impl_->activeDescriptorOffsets.size() < pipeline.groupLayouts.size())
        impl_->activeDescriptorOffsets.resize(pipeline.groupLayouts.size());
    impl_->candidateDescriptorOffsets.reserve(pipeline.descriptorBindings.size());
    for (auto& offsets : impl_->activeDescriptorOffsets)
        offsets.reserve(pipeline.descriptorBindings.size());
    impl_->candidateDescriptorEntries.reserve(pipeline.issuedContract()->physicalBindings().size());
    if (impl_->boundDescriptorSets.size() < pipeline.descriptorSetGroups.size())
        impl_->boundDescriptorSets.resize(pipeline.descriptorSetGroups.size());
    for (auto& bound : impl_->boundDescriptorSets)
        bound.dynamicOffsets.reserve(pipeline.descriptorBindings.size());
    WGPUBindGroupLayout newPushConstantLayout = nullptr;
    WGPUBindGroup newPushConstantBindGroup = nullptr;
    if (pipeline.usesPushConstantGroup) {
        newPushConstantLayout = pipeline.groupLayouts[pipeline.pushConstantGroup];
        if (newPushConstantLayout)
            wgpuBindGroupLayoutAddRef(newPushConstantLayout);
        if (!newPushConstantLayout) {
            diagnostics =
                "WebGPU RHI native graphics pipeline has no push-constant bind-group layout";
            return false;
        }
        newPushConstantBindGroup = createPersistentPushConstantBindGroup(
            *impl_, newPushConstantLayout, pipeline.pushConstantBinding, diagnostics);
        if (!newPushConstantBindGroup) {
            releaseBindGroupLayout(newPushConstantLayout);
            return false;
        }
    }
    wgpuRenderPassEncoderSetPipeline(impl_->renderPass, pipeline.pipeline);
    // StaticViewportScissor/1 uses encoder state for declared L2 rectangles.
    if (pipeline.hasViewport) {
        const auto& viewport = pipeline.viewport;
        wgpuRenderPassEncoderSetViewport(impl_->renderPass,
            viewport.x,
            viewport.y,
            viewport.width,
            viewport.height,
            viewport.minDepth,
            viewport.maxDepth);
        impl_->activeViewport = viewport;
    }
    if (pipeline.hasScissor) {
        const auto& scissor = pipeline.scissor;
        wgpuRenderPassEncoderSetScissorRect(impl_->renderPass,
            static_cast<std::uint32_t>(scissor.x),
            static_cast<std::uint32_t>(scissor.y),
            scissor.width,
            scissor.height);
        impl_->activeScissor = scissor;
    }
    const auto* old = impl_->activeRenderPipeline;
    // Only ordinary explicitly laid out groups with the same physical routing.
    // Capture/replay above deliberately uses the ordinary rebinding contract.
    const bool keepGroups = preserved && old && old->sourceContractVersion == 1u
        && pipeline.sourceContractVersion == 1u && !old->hasValidatedInputAttachmentLowering
        && old->descriptorTables.empty() && pipeline.descriptorTables.empty()
        && webGpuPipelineBindingSemantics(*old) == webGpuPipelineBindingSemantics(pipeline)
        && old->requiredDescriptorGroups == pipeline.requiredDescriptorGroups
        && old->groupLayouts == pipeline.groupLayouts
        && old->descriptorBindings == pipeline.descriptorBindings
        && old->descriptorSetGroups == pipeline.descriptorSetGroups;
    if (!keepGroups)
        clearActiveDescriptorState(*impl_);
    releaseBindGroup(impl_->pushConstantBindGroup);
    releaseBindGroupLayout(impl_->pushConstantBindGroupLayout);
    impl_->pushConstantGroup = UINT32_MAX;
    impl_->pushConstantBinding = UINT32_MAX;
    impl_->activePipelineOwner = owner;
    impl_->activeDescriptorGroupLayouts = pipeline.groupLayouts;
    impl_->activeDescriptorGroups.resize(impl_->activeDescriptorGroupLayouts.size(), nullptr);
    if (!keepGroups)
        impl_->missingDescriptorGroups = pipeline.requiredDescriptorGroups;
    if (preserved)
        *preserved = keepGroups;
    impl_->activeDescriptorBindings = pipeline.descriptorBindings;
    impl_->activeDescriptorTables = pipeline.descriptorTables;
    impl_->activePhysicalBindings = pipeline.issuedContract()->physicalBindings();
    if (pipeline.usesPushConstantGroup) {
        impl_->pushConstantGroup = pipeline.pushConstantGroup;
        impl_->pushConstantBinding = pipeline.pushConstantBinding;
        impl_->pushConstantBindGroupLayout = newPushConstantLayout;
        impl_->pushConstantBindGroup = newPushConstantBindGroup;
    }
    impl_->activeDescriptorSetGroups = pipeline.descriptorSetGroups;
    impl_->activeInputAttachmentLoweringValidated = pipeline.hasValidatedInputAttachmentLowering;
    impl_->activeShaderPackageHash = pipeline.shaderPackageHash;
    impl_->activeRenderPipeline = &pipeline;
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativeGraphicsPipelineBindRecordCount;
    }
    return true;
#else
    (void)pipeline;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordRenderBundleExecute(
    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& bundle, std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        return impl_->commandBatch->capture(
            WebGpuCommandBatch::Op::RenderBundle,
            [&](auto& record) {
                record.bundle = bundle;
                return true;
            },
            diagnostics);
    }
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
    if (bundle && !bundle->consumedIndexContents.empty() && !impl_->commandBatch) {
        // The existing generic bundle execution path has no completion-owned
        // read-pin storage. Do not turn successful recording into execution.
        diagnostics = "RHI-INDEX-CONTENT-RETENTION-MISSING";
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (bundle && bundle->pushConstantBuffer && (!impl_ || !impl_->commandBatch)) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-PUSH-REQUIRES-OWNED-BATCH";
        return false;
    }
    if (!impl_ || !impl_->renderPass || !bundle || !bundle->finished || !bundle->bundle) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-EXECUTE-STATE-INVALID";
        return false;
    }
    if (bundle->colorFormats != impl_->activeRenderPassColorFormats
        || bundle->depthStencilFormat != impl_->activeRenderPassDepthStencilFormat
        || bundle->sampleCount != impl_->activeRenderPassSampleCount) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-ATTACHMENT-COMPATIBILITY-MISMATCH";
        return false;
    }
    if ((bundle->requiredViewport
            && (!impl_->activeViewport
                || !rhi::semantics::viewportStatesEqual(
                    *bundle->requiredViewport, *impl_->activeViewport)))
        || (bundle->requiredScissor
            && (!impl_->activeScissor
                || !rhi::semantics::scissorStatesEqual(
                    *bundle->requiredScissor, *impl_->activeScissor)))) {
        diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-INHERITED-RASTER-STATE-MISMATCH";
        return false;
    }
    auto bundleHandle = bundle->bundle;
    if (!impl_->commandBatch) // The owned record keeps the bundle through completion.
        impl_->retainedRenderBundles.push_back(bundle);
    double nativeExecuteMs = 0.0;
    {
        const WebGpuBundleCpuTimer timer(bundle->profileEnabled, nativeExecuteMs);
        wgpuRenderPassEncoderExecuteBundles(impl_->renderPass, 1u, &bundleHandle);
    }
    if (bundle->profileEnabled) {
        const auto& profile = bundle->profile;
        EM_ASM(
            {
                // clang-format off
            globalThis.arpRecordWebGpuBundleProfile($0, $1, $2, $3, $4, $5, $6, $7);
                // clang-format on
            },
            profile.descriptorMs,
            profile.createGroupMs,
            profile.pushMs,
            profile.unmapMs,
            profile.nativeFinishMs,
            nativeExecuteMs,
            profile.groupsCreated,
            bundle->commandCount);
    }
    clearActiveDescriptorState(*impl_);
    impl_->activeRenderPipeline = nullptr;
    impl_->activeDescriptorSetGroups = {};
    impl_->activeInputAttachmentLoweringValidated = false;
    impl_->activeShaderPackageHash = 0u;
    impl_->boundIndexBuffer = nullptr;
    impl_->boundIndexFormat = WGPUIndexFormat_Undefined;
    impl_->boundIndexOffset = 0u;
    webgpuNativeCommandsRecordCommand(impl_->stats);
    return true;
#else
    (void)bundle;
    diagnostics = "RHI-WEBGPU-RENDER-BUNDLE-NATIVE-RUNTIME-UNAVAILABLE";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordSetViewport(
    const rhi::ViewportState& viewport, std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::Viewport,
            [&](auto& r) {
                r.viewport = viewport;
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->renderPass) {
        diagnostics = "WebGPU RHI native setViewport requires an active render pass";
        return false;
    }
    // wgpuRenderPassEncoderSetViewport: x, y, width, height, minDepth, maxDepth.
    // WebGPU core - no extension gate. The viewport values are L1-validated
    // by the encoder before this call.
    wgpuRenderPassEncoderSetViewport(impl_->renderPass,
        viewport.x,
        viewport.y,
        viewport.width,
        viewport.height,
        viewport.minDepth,
        viewport.maxDepth);
    impl_->activeViewport = viewport;
    webgpuNativeCommandsRecordCommand(impl_->stats);
    return true;
#else
    (void)viewport;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordSetScissor(
    const rhi::ScissorState& scissor, std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::Scissor,
            [&](auto& r) {
                r.scissor = scissor;
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->renderPass) {
        diagnostics = "WebGPU RHI native setScissor requires an active render pass";
        return false;
    }
    // wgpuRenderPassEncoderSetScissorRect: x, y, width, height (uint32).
    wgpuRenderPassEncoderSetScissorRect(impl_->renderPass,
        static_cast<std::uint32_t>(scissor.x),
        static_cast<std::uint32_t>(scissor.y),
        scissor.width,
        scissor.height);
    impl_->activeScissor = scissor;
    webgpuNativeCommandsRecordCommand(impl_->stats);
    return true;
#else
    (void)scissor;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordRenderDescriptorSetBind(std::uint32_t set,
    const std::shared_ptr<WebGpuNativeDescriptorGroupPayload>& descriptorGroup,
    const std::uint32_t* dynamicOffsets,
    std::uint32_t dynamicOffsetCount,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::RenderDescriptors,
            [&](auto& r) {
                r.args[0] = set;
                r.descriptors = descriptorGroup;
                return b.captureDescriptorOffsets(
                    r, dynamicOffsets, dynamicOffsetCount, diagnostics);
            },
            diagnostics);
    }

    if (descriptorGroup)
        if (const auto* id = descriptorGroup->ordinaryTextureAccessDiagnostic()) {
            diagnostics = id;
            return false;
        }
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->renderPass || !descriptorGroup) {
        diagnostics = "WebGPU RHI native render descriptor bind requires render pass and group";
        return false;
    }
    if (dynamicOffsetCount != descriptorGroup->dynamicCount()
        || (dynamicOffsetCount > 0u && !dynamicOffsets)) {
        diagnostics = "WebGPU RHI render descriptor bind has invalid dynamic offset count";
        return false;
    }
    if (descriptorGroup->dynamicBindings().size() != dynamicOffsetCount) {
        diagnostics =
            "WebGPU RHI render descriptor bind has invalid dynamic offset binding metadata";
        return false;
    }
    for (std::uint32_t index = 0u; index < dynamicOffsetCount; ++index) {
        if (!validateDynamicOffsetValue(*descriptorGroup,
                descriptorGroup->dynamicBindings()[index],
                dynamicOffsets[index],
                "WebGPU RHI render descriptor bind",
                diagnostics,
                webGpuNativeDeviceLimits())) {
            return false;
        }
    }
    if (descriptorGroup->containsLoweredInputAttachment
        && !impl_->activeInputAttachmentLoweringValidated) {
        diagnostics =
            "WebGPU RHI input attachment bind requires a pipeline-validated lowering artifact";
        return false;
    }
    if (descriptorGroup->containsLoweredInputAttachment
        && (descriptorGroup->shaderPackageHash == 0 || impl_->activeShaderPackageHash == 0
            || descriptorGroup->shaderPackageHash != impl_->activeShaderPackageHash)) {
        diagnostics = "WebGPU RHI input attachment bind has a mismatched shader-package identity";
        return false;
    }
    std::uint32_t physicalGroup = 0u;
    if (!physicalGroupForCurrentPipeline(impl_->activeDescriptorSetGroups, set, physicalGroup)) {
        diagnostics = "WebGPU RHI descriptor bind has no lowering for the current pipeline set";
        return false;
    }
    WGPUBindGroup candidateGroup = nullptr;
    auto& candidateDynamicOffsets = impl_->candidateDescriptorOffsets;
    if (!buildCompactDescriptorGroup(*impl_,
            set,
            descriptorGroup,
            dynamicOffsets,
            dynamicOffsetCount,
            physicalGroup,
            candidateGroup,
            candidateDynamicOffsets,
            diagnostics)) {
        return false;
    }
    if (candidateGroup) {
        if (!setWebGpuBindGroupFixed(impl_->renderPass,
                physicalGroup,
                candidateGroup,
                static_cast<std::uint32_t>(candidateDynamicOffsets.size()),
                candidateDynamicOffsets.empty() ? nullptr : candidateDynamicOffsets.data())) {
            releaseBindGroup(candidateGroup);
            diagnostics = "RHI-WEBGPU-DYNAMIC-OFFSETS-NATIVE-BIND";
            return false;
        }
        if (!impl_->activeDescriptorGroups[physicalGroup])
            --impl_->missingDescriptorGroups;
        releaseBindGroup(impl_->activeDescriptorGroups[physicalGroup]);
        impl_->activeDescriptorGroups[physicalGroup] = candidateGroup;
        impl_->activeDescriptorOffsets[physicalGroup].swap(candidateDynamicOffsets);
        webgpuNativeCommandsRecordCommand(impl_->stats);
        if (impl_->stats) {
            ++impl_->stats->nativeDescriptorBindRecordCount;
        }
    } else {
        if (impl_->activeDescriptorGroups[physicalGroup])
            ++impl_->missingDescriptorGroups;
        releaseBindGroup(impl_->activeDescriptorGroups[physicalGroup]);
        impl_->activeDescriptorGroups[physicalGroup] = nullptr;
        impl_->activeDescriptorOffsets[physicalGroup].clear();
    }
    retainBoundDescriptorSet(*impl_, set, descriptorGroup, dynamicOffsets, dynamicOffsetCount);
    return true;
#else
    (void)set;
    (void)descriptorGroup;
    (void)dynamicOffsets;
    (void)dynamicOffsetCount;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordIndexBufferBind(const WebGpuNativeBufferPayload& buffer,
    rhi::IndexFormat format,
    std::uint64_t offsetBytes,
    std::pmr::string& diagnostics,
    rhi::GpuResourceId resource,
    const rhi::GpuBuffer::InitializedIndexContent* content)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::IndexBuffer,
            [&](auto& r) {
                r.offsetBytes = offsetBytes;
                r.indexFormat = format;
                r.ordinaryIndexContent = content ? std::optional{*content} : std::nullopt;
                return b.geometry(r, resource, buffer, true, diagnostics);
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->renderPass || !buffer.buffer) {
        diagnostics = "WebGPU RHI index bind requires an active render pass and native buffer";
        return false;
    }
    const auto nativeFormat =
        format == rhi::IndexFormat::Uint16 ? WGPUIndexFormat_Uint16 : WGPUIndexFormat_Uint32;
    wgpuRenderPassEncoderSetIndexBuffer(
        impl_->renderPass, buffer.buffer, nativeFormat, offsetBytes, WGPU_WHOLE_SIZE);
    impl_->boundIndexBuffer = buffer.buffer;
    impl_->boundIndexFormat = nativeFormat;
    impl_->boundIndexOffset = offsetBytes;
    webgpuNativeCommandsRecordCommand(impl_->stats);
    return true;
#else
    (void)buffer;
    (void)format;
    (void)offsetBytes;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordVertexBufferBind(std::uint32_t slot,
    const WebGpuNativeBufferPayload& buffer,
    std::uint64_t offsetBytes,
    std::pmr::string& diagnostics,
    rhi::GpuResourceId resource)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::VertexBuffer,
            [&](auto& r) {
                r.offsetBytes = offsetBytes;
                r.args[0] = slot;
                return b.geometry(r, resource, buffer, false, diagnostics);
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->renderPass || !buffer.buffer) {
        diagnostics = "WebGPU RHI vertex bind requires an active render pass and native buffer";
        return false;
    }
    wgpuRenderPassEncoderSetVertexBuffer(
        impl_->renderPass, slot, buffer.buffer, offsetBytes, WGPU_WHOLE_SIZE);
    webgpuNativeCommandsRecordCommand(impl_->stats);
    return true;
#else
    (void)slot;
    (void)buffer;
    (void)offsetBytes;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordDrawIndexed(std::uint32_t indexCount,
    std::uint32_t instanceCount,
    std::uint32_t firstIndex,
    std::int32_t vertexOffset,
    std::uint32_t firstInstance,
    std::pmr::string& diagnostics,
    rhi::CommandValidationMode validationMode)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::DrawIndexed,
            [&](auto& r) {
                r.args = {indexCount, instanceCount, firstIndex, firstInstance};
                r.vertexOffset = vertexOffset;
                r.validationMode = validationMode;
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->renderPass || !impl_->boundIndexBuffer || indexCount == 0) {
        diagnostics = "WebGPU RHI native indexed draw requires a bound index buffer";
        return false;
    }
    if (!descriptorGroupsComplete(*impl_, diagnostics)) {
        return false;
    }
    wgpuRenderPassEncoderDrawIndexed(
        impl_->renderPass, indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativeIndexedDrawRecordCount;
    }
    return true;
#else
    (void)indexCount;
    (void)instanceCount;
    (void)firstIndex;
    (void)vertexOffset;
    (void)firstInstance;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordDrawIndexedIndirect(const WebGpuNativeBufferPayload&,
    std::uint64_t,
    std::uint32_t,
    std::uint32_t,
    std::pmr::string& diagnostics)
{
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return false;
    }
    // Prototype replay has no indirect opcode. Approved typed indirect
    // recording belongs to the existing native command preparation executor.
    diagnostics = "RHI-PROTOTYPE-BATCH-UNSUPPORTED-COMMAND";
    return false;
}

bool WebGpuNativeCommandPayload::recordDrawIndexedIndirectCount(
    const WebGpuNativeBufferPayload& indirectBuffer,
    std::uint64_t indirectOffset,
    const WebGpuNativeBufferPayload& countBuffer,
    std::uint64_t countOffset,
    std::uint32_t maxDrawCount,
    std::uint32_t stride,
    std::pmr::string& diagnostics)
{
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    (void)indirectBuffer;
    (void)indirectOffset;
    (void)countBuffer;
    (void)countOffset;
    (void)maxDrawCount;
    (void)stride;
    diagnostics = "WebGPU RHI does not provide GPU-counted indexed-indirect draw lowering";
    return false;
#else
    (void)indirectBuffer;
    (void)indirectOffset;
    (void)countBuffer;
    (void)countOffset;
    (void)maxDrawCount;
    (void)stride;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordDraw(std::uint32_t vertexCount,
    std::uint32_t instanceCount,
    std::uint32_t firstVertex,
    std::uint32_t firstInstance,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::Draw,
            [&](auto& r) {
                r.args = {vertexCount, instanceCount, firstVertex, firstInstance};
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->renderPass || vertexCount == 0) {
        diagnostics = "WebGPU RHI native draw requires render pass and vertices";
        return false;
    }
    if (!descriptorGroupsComplete(*impl_, diagnostics)) {
        return false;
    }
    wgpuRenderPassEncoderDraw(
        impl_->renderPass, vertexCount, instanceCount, firstVertex, firstInstance);
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativeDrawRecordCount;
    }
    return true;
#else
    (void)vertexCount;
    (void)instanceCount;
    (void)firstVertex;
    (void)firstInstance;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordTimestamp(
    const rhi::QueryPool& queryPool, const std::uint32_t queryIndex, std::pmr::string& diagnostics)
{
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || (!impl_->renderPass && !impl_->computePass)) {
        diagnostics = "WebGPU timestamp write requires an active render or compute pass";
        return false;
    }
    const auto* nativePool = asWebGpuRhiQueryPool(queryPool);
    if (!nativePool || queryPool.type() != rhi::QueryType::Timestamp
        || queryIndex >= nativePool->count() || !nativePool->nativeQuerySet()) {
        diagnostics = "WebGPU timestamp write received an incompatible query pool or index";
        return false;
    }
    const auto& payload = nativePool->payload();
    if (!payload) {
        diagnostics = "WebGPU timestamp write query pool payload is unavailable";
        return false;
    }
    bool retained = false;
    for (const auto& retainedPool : impl_->retainedTimingPools) {
        if (retainedPool == payload) {
            retained = true;
            break;
        }
    }
    if (!retained) {
        impl_->retainedTimingPools.push_back(payload);
    }
    if (!payload->markRecorded(queryIndex, diagnostics)) {
        return false;
    }
    impl_->recordedTimestampQueries.push_back({payload, queryIndex});
    if (impl_->renderPass) {
        wgpuRenderPassEncoderWriteTimestamp(
            impl_->renderPass, nativePool->nativeQuerySet(), queryIndex);
    } else {
        wgpuComputePassEncoderWriteTimestamp(
            impl_->computePass, nativePool->nativeQuerySet(), queryIndex);
    }
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats)
        ++impl_->stats->nativeTimestampRecordCount;
    return true;
#else
    (void)queryPool;
    (void)queryIndex;
    diagnostics = "WebGPU RHI timestamp lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordRenderPassEnd(std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::RenderEnd,
            [&](auto& r) {
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->renderPass) {
        diagnostics = "WebGPU RHI native render pass end requires an active pass";
        return false;
    }
    wgpuRenderPassEncoderEnd(impl_->renderPass);
    releaseRenderPass(impl_->renderPass);
    impl_->activeRenderPassColorFormats.clear();
    impl_->activeRenderPassDepthStencilFormat = rhi::TextureFormat::Unknown;
    impl_->activeRenderPassSampleCount = 1u;
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativeRenderPassEndRecordCount;
    }
    return true;
#else
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordComputePassBegin(
    const rhi::ComputePassDesc& desc, std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::ComputeBegin,
            [&](auto& r) {
                r.compute = desc;
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->encoder || impl_->computePass) {
        diagnostics = "WebGPU RHI native compute pass requires a live encoder";
        return false;
    }
    auto computeDesc = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    computeDesc.label = webGpuNativeStringView(desc.label);
    impl_->computePass = wgpuCommandEncoderBeginComputePass(impl_->encoder, &computeDesc);
    if (!impl_->computePass) {
        diagnostics = "WebGPU RHI native compute pass creation failed";
        return false;
    }
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativeComputePassBeginRecordCount;
    }
    return true;
#else
    (void)desc;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordComputePipelineBind(
    const std::shared_ptr<WebGpuNativeComputePipelinePayload>& owner, std::pmr::string& diagnostics)
{
    if (commandBatchPrepared() && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::ComputePipeline,
            [&](auto& r) {
                r.pipeline = owner;
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
    if (!owner || !owner->sharedOwnerMatches(owner) || !owner->issuedContract()) {
        diagnostics = "RHI-WEBGPU-ORDINARY-PIPELINE-ORIGINAL-OWNER";
        return false;
    }
    const auto& pipeline = *owner;
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->computePass || !pipeline.pipeline) {
        diagnostics = "WebGPU RHI native compute bind requires compute pass and pipeline";
        return false;
    }
    // These handles and remap facts were resolved while creating this pipeline.
    impl_->activeDescriptorGroups.reserve(pipeline.groupLayouts.size());
    if (impl_->activeDescriptorOffsets.size() < pipeline.groupLayouts.size())
        impl_->activeDescriptorOffsets.resize(pipeline.groupLayouts.size());
    impl_->candidateDescriptorOffsets.reserve(pipeline.descriptorBindings.size());
    for (auto& offsets : impl_->activeDescriptorOffsets)
        offsets.reserve(pipeline.descriptorBindings.size());
    impl_->candidateDescriptorEntries.reserve(pipeline.issuedContract()->physicalBindings().size());
    if (impl_->boundDescriptorSets.size() < pipeline.descriptorSetGroups.size())
        impl_->boundDescriptorSets.resize(pipeline.descriptorSetGroups.size());
    for (auto& bound : impl_->boundDescriptorSets)
        bound.dynamicOffsets.reserve(pipeline.descriptorBindings.size());
    WGPUBindGroupLayout newPushConstantLayout = nullptr;
    WGPUBindGroup newPushConstantBindGroup = nullptr;
    if (pipeline.usesPushConstantGroup) {
        newPushConstantLayout = pipeline.groupLayouts[pipeline.pushConstantGroup];
        if (newPushConstantLayout)
            wgpuBindGroupLayoutAddRef(newPushConstantLayout);
        if (!newPushConstantLayout) {
            diagnostics =
                "WebGPU RHI native compute pipeline has no push-constant bind-group layout";
            return false;
        }
        newPushConstantBindGroup = createPersistentPushConstantBindGroup(
            *impl_, newPushConstantLayout, pipeline.pushConstantBinding, diagnostics);
        if (!newPushConstantBindGroup) {
            releaseBindGroupLayout(newPushConstantLayout);
            return false;
        }
    }
    wgpuComputePassEncoderSetPipeline(impl_->computePass, pipeline.pipeline);
    clearActiveDescriptorState(*impl_);
    releaseBindGroup(impl_->pushConstantBindGroup);
    releaseBindGroupLayout(impl_->pushConstantBindGroupLayout);
    impl_->pushConstantGroup = UINT32_MAX;
    impl_->pushConstantBinding = UINT32_MAX;
    impl_->activePipelineOwner = owner;
    impl_->activeDescriptorGroupLayouts = pipeline.groupLayouts;
    impl_->activeDescriptorGroups.resize(impl_->activeDescriptorGroupLayouts.size(), nullptr);
    impl_->missingDescriptorGroups = pipeline.requiredDescriptorGroups;
    impl_->activeDescriptorBindings = pipeline.descriptorBindings;
    impl_->activeDescriptorTables = pipeline.descriptorTables;
    impl_->activePhysicalBindings = pipeline.issuedContract()->physicalBindings();
    if (pipeline.usesPushConstantGroup) {
        impl_->pushConstantGroup = pipeline.pushConstantGroup;
        impl_->pushConstantBinding = pipeline.pushConstantBinding;
        impl_->pushConstantBindGroupLayout = newPushConstantLayout;
        impl_->pushConstantBindGroup = newPushConstantBindGroup;
    }
    impl_->activeDescriptorSetGroups = pipeline.descriptorSetGroups;
    impl_->activeInputAttachmentLoweringValidated = pipeline.hasValidatedInputAttachmentLowering;
    impl_->activeShaderPackageHash = pipeline.shaderPackageHash;
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativeComputePipelineBindRecordCount;
    }
    return true;
#else
    (void)pipeline;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordDescriptorSetBind(std::uint32_t set,
    const std::shared_ptr<WebGpuNativeDescriptorGroupPayload>& descriptorGroup,
    const std::uint32_t* dynamicOffsets,
    std::uint32_t dynamicOffsetCount,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::ComputeDescriptors,
            [&](auto& r) {
                r.args[0] = set;
                r.descriptors = descriptorGroup;
                return b.captureDescriptorOffsets(
                    r, dynamicOffsets, dynamicOffsetCount, diagnostics);
            },
            diagnostics);
    }

    if (descriptorGroup)
        if (const auto* id = descriptorGroup->ordinaryTextureAccessDiagnostic()) {
            diagnostics = id;
            return false;
        }
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->computePass || !descriptorGroup) {
        diagnostics = "WebGPU RHI native descriptor bind requires compute pass and group";
        return false;
    }
    if (dynamicOffsetCount != descriptorGroup->dynamicCount()
        || (dynamicOffsetCount > 0u && !dynamicOffsets)) {
        diagnostics = "WebGPU RHI compute descriptor bind has invalid dynamic offset count";
        return false;
    }
    if (descriptorGroup->dynamicBindings().size() != dynamicOffsetCount) {
        diagnostics =
            "WebGPU RHI compute descriptor bind has invalid dynamic offset binding metadata";
        return false;
    }
    for (std::uint32_t index = 0u; index < dynamicOffsetCount; ++index) {
        if (!validateDynamicOffsetValue(*descriptorGroup,
                descriptorGroup->dynamicBindings()[index],
                dynamicOffsets[index],
                "WebGPU RHI compute descriptor bind",
                diagnostics,
                webGpuNativeDeviceLimits())) {
            return false;
        }
    }
    if (descriptorGroup->containsLoweredInputAttachment
        && !impl_->activeInputAttachmentLoweringValidated) {
        diagnostics =
            "WebGPU RHI input attachment bind requires a pipeline-validated lowering artifact";
        return false;
    }
    if (descriptorGroup->containsLoweredInputAttachment
        && (descriptorGroup->shaderPackageHash == 0 || impl_->activeShaderPackageHash == 0
            || descriptorGroup->shaderPackageHash != impl_->activeShaderPackageHash)) {
        diagnostics = "WebGPU RHI input attachment bind has a mismatched shader-package identity";
        return false;
    }
    std::uint32_t physicalGroup = 0u;
    if (!physicalGroupForCurrentPipeline(impl_->activeDescriptorSetGroups, set, physicalGroup)) {
        diagnostics = "WebGPU RHI descriptor bind has no lowering for the current pipeline set";
        return false;
    }
    WGPUBindGroup candidateGroup = nullptr;
    auto& candidateDynamicOffsets = impl_->candidateDescriptorOffsets;
    if (!buildCompactDescriptorGroup(*impl_,
            set,
            descriptorGroup,
            dynamicOffsets,
            dynamicOffsetCount,
            physicalGroup,
            candidateGroup,
            candidateDynamicOffsets,
            diagnostics)) {
        return false;
    }
    if (candidateGroup) {
        if (!setWebGpuBindGroupFixed(impl_->computePass,
                physicalGroup,
                candidateGroup,
                static_cast<std::uint32_t>(candidateDynamicOffsets.size()),
                candidateDynamicOffsets.empty() ? nullptr : candidateDynamicOffsets.data())) {
            releaseBindGroup(candidateGroup);
            diagnostics = "RHI-WEBGPU-DYNAMIC-OFFSETS-NATIVE-BIND";
            return false;
        }
        if (!impl_->activeDescriptorGroups[physicalGroup])
            --impl_->missingDescriptorGroups;
        releaseBindGroup(impl_->activeDescriptorGroups[physicalGroup]);
        impl_->activeDescriptorGroups[physicalGroup] = candidateGroup;
        impl_->activeDescriptorOffsets[physicalGroup].swap(candidateDynamicOffsets);
        webgpuNativeCommandsRecordCommand(impl_->stats);
        if (impl_->stats) {
            ++impl_->stats->nativeDescriptorBindRecordCount;
        }
    } else {
        if (impl_->activeDescriptorGroups[physicalGroup])
            ++impl_->missingDescriptorGroups;
        releaseBindGroup(impl_->activeDescriptorGroups[physicalGroup]);
        impl_->activeDescriptorGroups[physicalGroup] = nullptr;
        impl_->activeDescriptorOffsets[physicalGroup].clear();
    }
    retainBoundDescriptorSet(*impl_, set, descriptorGroup, dynamicOffsets, dynamicOffsetCount);
    return true;
#else
    (void)set;
    (void)descriptorGroup;
    (void)dynamicOffsets;
    (void)dynamicOffsetCount;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordPushConstants(rhi::ShaderStage stages,
    std::uint32_t offsetBytes,
    std::uint32_t sizeBytes,
    const void* data,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::Push,
            [&](auto& r) {
                if (!data || !sizeBytes)
                    return b.reject("RHI-PROTOTYPE-BATCH-PUSH-INPUT", diagnostics);
                r.stages = stages;
                r.args[0] = offsetBytes;
                r.args[1] = sizeBytes;
                r.offsetBytes = b.pushBytes_.size();
                const auto* ptr = static_cast<const std::uint8_t*>(data);
                if (sizeBytes > b.pushBytes_.max_size() - b.pushBytes_.size())
                    return b.reject("RHI-PROTOTYPE-BATCH-CPU-BUDGET", diagnostics);
                b.pushBytes_.insert(b.pushBytes_.end(), ptr, ptr + sizeBytes);
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    (void)stages;
    if (impl_ && impl_->stats) {
        impl_->stats->pushConstantRequestedByteCount += sizeBytes;
    }
    if (offsetBytes > std::numeric_limits<std::uint32_t>::max() - sizeBytes) {
        diagnostics = rhi::semantics::PushConstantDiagCode::kNativeRange;
        diagnostics += "WebGPU RHI native push constants have an overflowing range";
        return false;
    }
    if (offsetBytes != 0u) {
        diagnostics = rhi::semantics::PushConstantDiagCode::kNativeRange;
        diagnostics += "WebGPU B2 push constants require an atomic full-block offset of zero";
        return false;
    }
    const auto bindingSize = offsetBytes + sizeBytes;
    if (!impl_ || !impl_->queue || !impl_->pushConstantUploadRing
        || !impl_->pushConstantBindGroupLayout || !impl_->pushConstantBindGroup || !data
        || sizeBytes == 0 || impl_->pushConstantGroup == UINT32_MAX
        || impl_->pushConstantBinding == UINT32_MAX || impl_->pushConstantMaxBindingSize == 0
        || impl_->pushConstantDynamicBindingSize == 0 || impl_->pushConstantOffsetAlignment == 0
        || bindingSize > impl_->pushConstantMaxBindingSize
        || bindingSize > impl_->pushConstantDynamicBindingSize
        || bindingSize > impl_->pushConstantUploadRingByteCapacity) {
        diagnostics = rhi::semantics::PushConstantDiagCode::kNativeUploadRing;
        diagnostics += "WebGPU RHI native push constants require bounded upload-ring storage";
        return false;
    }
    // B2 binds one persistent group created at pipeline bind. The upload-ring
    // slice is selected by WebGPU's dynamic-offset argument, so an atomic
    // update never creates a native bind group or changes pipeline state.
    // These values are copied from the browser-owned GPUDevice.limits
    // snapshot during device construction. Missing limits fail closed before
    // a native command payload can be created.
    rhi::semantics::PushConstantUploadSlice slice;
    if (const auto* id =
            rhi::semantics::planPushConstantUploadSlice(impl_->pushConstantUploadRingOffset,
                sizeBytes,
                impl_->pushConstantDynamicBindingSize,
                impl_->pushConstantUploadRingByteCapacity,
                {impl_->pushConstantUploadRingByteCapacity,
                    impl_->pushConstantMaxBindingSize,
                    impl_->pushConstantOffsetAlignment},
                slice)) {
        diagnostics = rhi::semantics::PushConstantDiagCode::kNativeUploadRing;
        diagnostics += id;
        diagnostics += " requested=";
        diagnostics += std::to_string(sizeBytes);
        diagnostics += " used=";
        diagnostics += std::to_string(impl_->pushConstantUploadRingOffset);
        diagnostics += " budget=";
        diagnostics += std::to_string(impl_->pushConstantUploadRingByteCapacity);
        if (impl_->stats) {
            ++impl_->stats->pushConstantRingExhaustionCount;
        }
        return false;
    }
    const auto dynamicOffset = slice.dynamicOffset;
    if (!impl_->renderPass && !impl_->computePass) {
        diagnostics = rhi::semantics::PushConstantDiagCode::kNativeEncoder;
        diagnostics += "WebGPU RHI native push constants require an active pass";
        return false;
    }
    wgpuQueueWriteBuffer(
        impl_->queue, impl_->pushConstantUploadRing, dynamicOffset, data, sizeBytes);
    if (impl_->renderPass) {
        if (!setWebGpuBindGroupFixed(impl_->renderPass,
                impl_->pushConstantGroup,
                impl_->pushConstantBindGroup,
                1u,
                &dynamicOffset)) {
            diagnostics = "RHI-WEBGPU-DYNAMIC-OFFSETS-NATIVE-BIND";
            return false;
        }
    } else if (impl_->computePass) {
        if (!setWebGpuBindGroupFixed(impl_->computePass,
                impl_->pushConstantGroup,
                impl_->pushConstantBindGroup,
                1u,
                &dynamicOffset)) {
            diagnostics = "RHI-WEBGPU-DYNAMIC-OFFSETS-NATIVE-BIND";
            return false;
        }
    }
    impl_->pushConstantUploadRingOffset = static_cast<std::uint32_t>(slice.writeEnd);
    if (impl_->stats) {
        impl_->stats->pushConstantUsedByteCount = impl_->pushConstantUploadRingOffset;
    }
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativePushConstantUploadRingWriteCount;
        impl_->stats->nativePushConstantUploadRingByteCount += sizeBytes;
    }
    return true;
#else
    (void)stages;
    (void)offsetBytes;
    (void)sizeBytes;
    (void)data;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordDispatch(std::uint32_t groupCountX,
    std::uint32_t groupCountY,
    std::uint32_t groupCountZ,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::Dispatch,
            [&](auto& r) {
                r.args = {groupCountX, groupCountY, groupCountZ, 0};
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->computePass || groupCountX == 0 || groupCountY == 0 || groupCountZ == 0) {
        diagnostics = "WebGPU RHI native dispatch requires compute pass and non-zero groups";
        return false;
    }
    if (!descriptorGroupsComplete(*impl_, diagnostics)) {
        return false;
    }
    wgpuComputePassEncoderDispatchWorkgroups(
        impl_->computePass, groupCountX, groupCountY, groupCountZ);
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativeDispatchRecordCount;
    }
    return true;
#else
    (void)groupCountX;
    (void)groupCountY;
    (void)groupCountZ;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordDispatchIndirect(
    const WebGpuNativeBufferPayload& indirectBuffer,
    std::uint64_t indirectOffset,
    std::pmr::string& diagnostics)
{
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->computePass || !indirectBuffer.buffer || (indirectOffset & 3u) != 0u) {
        diagnostics =
            "WebGPU RHI native indirect dispatch requires a pass, args buffer, and aligned offset";
        return false;
    }
    if (!descriptorGroupsComplete(*impl_, diagnostics)) {
        return false;
    }
    wgpuComputePassEncoderDispatchWorkgroupsIndirect(
        impl_->computePass, indirectBuffer.buffer, indirectOffset);
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativeDispatchIndirectRecordCount;
    }
    return true;
#else
    (void)indirectBuffer;
    (void)indirectOffset;
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordComputePassEnd(std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::ComputeEnd,
            [&](auto& r) {
                return true;
            },
            diagnostics);
    }

    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->computePass) {
        diagnostics = "WebGPU RHI native compute pass end requires an active pass";
        return false;
    }
    wgpuComputePassEncoderEnd(impl_->computePass);
    releaseComputePass(impl_->computePass);
    webgpuNativeCommandsRecordCommand(impl_->stats);
    if (impl_->stats) {
        ++impl_->stats->nativeComputePassEndRecordCount;
    }
    return true;
#else
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::finish(std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && !impl_->commandBatch->replaying())
        return impl_->commandBatch->replay(*this, diagnostics);
    if (const auto* id = preparedRecordingDiagnostic()) {
        diagnostics = id;
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (impl_ && impl_->ordinaryTransfer) {
        if (impl_->ordinaryUnsupported) {
            diagnostics = "RHI-WEBGPU-TRANSFER-UNSUPPORTED-COMMAND";
            return false;
        }
        if (!impl_->transferCompletion
            || !impl_->transferCompletion->owner->ordinaryTransfers.accepting()) {
            diagnostics = "RHI-WEBGPU-TRANSFER-COMPLETION-CLOSED";
            return false;
        }
        auto* root = impl_->transferCompletion->owner->ordinaryTransfers.get(
            impl_->transferCompletion->ticket);
        if (!root || !root->matches()) {
            impl_->ordinaryUnsupported = true;
            diagnostics = "RHI-WEBGPU-TRANSFER-IDENTITY-CHANGED";
            return false;
        }
        if (impl_->finished)
            return true;
        core::OrderedSpanCursor::Ticket finishTicket;
        if (impl_->frozenTransferUsage) {
            const char* id = nullptr;
            finishTicket = impl_->frozenTransferUsage->preflightFinish(id);
            if (!finishTicket) {
                diagnostics = id;
                return false;
            }
        }
        if (!impl_->encoder || !root->storage().sealForSubmission()) {
            diagnostics = "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
            return false;
        }
        auto descriptor = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
        descriptor.label = webGpuNativeStringView("RHI WebGPU bounded ordinary transfer");
        impl_->commandBuffer = wgpuCommandEncoderFinish(impl_->encoder, &descriptor);
        if (!impl_->commandBuffer) {
            if (impl_->frozenTransferUsage)
                impl_->frozenTransferUsage->abort();
            impl_->ordinaryUnsupported = true;
            diagnostics = "RHI-WEBGPU-TRANSFER-NATIVE-FINISH-FAILED";
            return false;
        }
        if (impl_->frozenTransferUsage) {
            const char* id = nullptr;
            if (!impl_->frozenTransferUsage->commit(finishTicket, id)
                || !impl_->frozenTransferUsage->complete()) {
                impl_->frozenTransferUsage->abort();
                impl_->ordinaryUnsupported = true;
                diagnostics = id ? id : "RHI-WEBGPU-TRANSFER-ARGUMENTS-INCOMPLETE";
                return false;
            }
        }
        impl_->finished = true;
        if (impl_->stats)
            ++impl_->stats->nativeCommandBufferCreateCount;
        return true;
    }
    if (!impl_ || !impl_->encoder || impl_->renderPass || impl_->computePass) {
        diagnostics = "WebGPU RHI native command finish requires a closed encoder";
        return false;
    }
    if (impl_->finished) {
        return true;
    }
    if (impl_->timingQuerySet) {
        if (!impl_->timingResolveBuffer || !impl_->timingReadbackBuffer
            || impl_->timingFrameSerial == 0u) {
            diagnostics = "WebGPU timestamp-query payload is incomplete";
            return false;
        }
        wgpuCommandEncoderWriteTimestamp(impl_->encoder, impl_->timingQuerySet, 1u);
        wgpuCommandEncoderResolveQuerySet(
            impl_->encoder, impl_->timingQuerySet, 0u, 2u, impl_->timingResolveBuffer, 0u);
        wgpuCommandEncoderCopyBufferToBuffer(impl_->encoder,
            impl_->timingResolveBuffer,
            0u,
            impl_->timingReadbackBuffer,
            0u,
            sizeof(std::uint64_t) * 2u);
        impl_->timingResolved = true;
        if (impl_->stats)
            ++impl_->stats->nativeTimestampResolveCount;
    }
    for (const auto& query : impl_->recordedTimestampQueries) {
        if (!query.pool || !query.pool->nativeQuerySet()) {
            diagnostics = "WebGPU timestamp query resolve payload is unavailable";
            return false;
        }
        auto resolveDesc = WGPU_BUFFER_DESCRIPTOR_INIT;
        resolveDesc.label = webGpuNativeStringView("RHI WebGPU query resolve buffer");
        resolveDesc.size = sizeof(std::uint64_t);
        resolveDesc.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
        auto resolveBuffer = wgpuDeviceCreateBuffer(impl_->device, &resolveDesc);
        auto readbackDesc = WGPU_BUFFER_DESCRIPTOR_INIT;
        readbackDesc.label = webGpuNativeStringView("RHI WebGPU query readback buffer");
        readbackDesc.size = sizeof(std::uint64_t);
        readbackDesc.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
        auto readbackBuffer = wgpuDeviceCreateBuffer(impl_->device, &readbackDesc);
        if (!resolveBuffer || !readbackBuffer) {
            releaseBuffer(resolveBuffer);
            releaseBuffer(readbackBuffer);
            diagnostics = "WebGPU timestamp query readback buffer creation failed";
            return false;
        }
        wgpuCommandEncoderResolveQuerySet(
            impl_->encoder, query.pool->nativeQuerySet(), query.queryIndex, 1u, resolveBuffer, 0u);
        wgpuCommandEncoderCopyBufferToBuffer(
            impl_->encoder, resolveBuffer, 0u, readbackBuffer, 0u, sizeof(std::uint64_t));
        impl_->pendingTimestampReadbacks.push_back({
            resolveBuffer,
            readbackBuffer,
            query.pool,
            query.queryIndex,
        });
    }
    auto commandBufferDesc = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
    commandBufferDesc.label = webGpuNativeStringView("RHI WebGPU command buffer");
    impl_->commandBuffer = wgpuCommandEncoderFinish(impl_->encoder, &commandBufferDesc);
    for (auto& cached : impl_->compactDescriptorGroups) {
        releaseBindGroup(cached.native);
        cached = {};
    }
    if (!impl_->commandBuffer) {
        diagnostics = "WebGPU RHI native command buffer creation failed";
        return false;
    }
    impl_->finished = true;
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferCreateCount;
    }
    return true;
#else
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::submit(std::pmr::string& diagnostics)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (impl_ && impl_->ordinaryPrepared) {
        diagnostics = "RHI-WEBGPU-ORDINARY-COMPLETION-UNPREPARED";
        return false;
    }
    if (impl_ && impl_->ordinaryTransfer) {
        if (impl_->ordinaryUnsupported) {
            diagnostics = "RHI-WEBGPU-TRANSFER-UNSUPPORTED-COMMAND";
            return false;
        }
        if (!impl_->finished || !impl_->queue || !impl_->commandBuffer || impl_->submitted) {
            diagnostics = "RHI-WEBGPU-TRANSFER-SUBMISSION-STATE";
            return false;
        }
        auto& callback = impl_->transferCompletion;
        if (!callback || webGpuNativeDeviceLost()
            || !callback->owner->ordinaryTransfers.accepting()) {
            diagnostics = "RHI-WEBGPU-TRANSFER-COMPLETION-CLOSED";
            return false;
        }
        auto& pool = callback->owner->ordinaryTransfers;
        auto* root = pool.get(callback->ticket);
        if (!root || !root->matches()) {
            impl_->ordinaryUnsupported = true;
            diagnostics = "RHI-WEBGPU-TRANSFER-IDENTITY-CHANGED";
            return false;
        }
        if (root->storage().state() != rhi::common::CommandRetentionStorage::State::Sealed
            || !pool.submit(callback->ticket) || !root->storage().markSubmitted()) {
            diagnostics = "RHI-WEBGPU-TRANSFER-COMPLETION-CLOSED";
            return false;
        }
        // The original root is already owned by its cold pool reservation.
        auto info = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
        info.mode = WGPUCallbackMode_AllowSpontaneous;
        info.callback = &completeWebGpuOrdinaryTransferRetention;
        info.userdata1 = callback.release();
        wgpuQueueSubmit(impl_->queue, 1u, &impl_->commandBuffer);
        impl_->submitted = true;
        (void)wgpuQueueOnSubmittedWorkDone(impl_->queue, info);
        if (impl_->stats)
            ++impl_->stats->nativeQueueSubmitCount;
        return true;
    }
    // A producer/fault/readback owner is only one part of a command graph.
    // Never accept general work until its complete original graph and cold
    // completion envelope cover every raw reference and publication domain.
    diagnostics = webGpuGenericCompletionResourceGraphDiagnostic;
    return false;
#else
    diagnostics = "WebGPU RHI native command lowering requires Emscripten WebGPU";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::finished() const
{
    return impl_ && impl_->finished;
}

void WebGpuNativeCommandPayload::retainTextureForSubmission(
    std::shared_ptr<WebGpuNativeTexturePayload> texture)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing())
        return; // Frozen records retain exact owners.
    if (restrictedRecordingDiagnostic()) {
        if (impl_)
            impl_->ordinaryUnsupported = true;
        return;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (impl_ && texture) {
        impl_->retainedTextures.push_back(std::move(texture));
    }
#else
    (void)texture;
#endif
}

bool WebGpuNativeCommandPayload::scheduleTextureReadback(
    std::shared_ptr<WebGpuNativeTexturePayload> source,
    rhi::TextureFormat format,
    const rhi::Extent3D& extent,
    std::string_view label,
    std::pmr::string& diagnostics)
{
    if (source)
        if (const auto* id = source->contentAccessPolicy().ordinaryAccessDiagnostic()) {
            diagnostics = id;
            return false;
        }
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostics = id;
        return {};
    }
    (void)format;
    (void)extent;
    (void)label;
    diagnostics =
        rhi::BorrowedTextureReadbackRetirementContract::lowering(rhi::Backend::WebGPU).diagnostic;
    return false;
}

std::shared_ptr<WebGpuNativeCommandPayload> createWebGpuNativeOrdinaryTransferCommandPayload(
    const WebGpuRhiResourceRegistry& registry,
    const rhi::GpuResourceId* ids,
    std::size_t count,
    const WebGpuOrdinaryTransferBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    std::shared_ptr<WebGpuProducerCompletionOwner> completionOwner,
    std::shared_ptr<WebGpuNativeCommandStats> stats,
    core::pmr::String& diagnostic,
    std::shared_ptr<const WebGpuFrozenTransferArguments> frozenArguments)
{
    diagnostic.clear();
    if (const auto* id = WebGpuOrdinaryTransferRetention::validateBudget(budget)) {
        diagnostic = id;
        return {};
    }
    if (!quota || quota->limitBytes() != budget.retention.maxCpuMetadataBytes) {
        diagnostic = "RHI-COMMAND-RETENTION-CPU-QUOTA-MISMATCH";
        return {};
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!browserWebGpuEnvironmentAvailable()) {
        diagnostic = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
        return {};
    }
    if (!completionOwner || !completionOwner->transferPreparationQuota || !completionOwner->device
        || !completionOwner->ordinaryTransfers.accepting()) {
        diagnostic = "RHI-WEBGPU-TRANSFER-COMPLETION-CLOSED";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(quota);
        const char* admission = nullptr;
        auto root = WebGpuOrdinaryTransferRetention::prepare(
            registry, ids, count, budget, quota, admission);
        if (!root) {
            diagnostic = admission;
            return {};
        }
        if (frozenArguments) {
            if (!frozenArguments->hasQuotaBoundSharedOwner(frozenArguments)) {
                diagnostic = "RHI-WEBGPU-TRANSFER-ARGUMENTS-ORIGINAL-PLAN";
                return {};
            }
            if (const auto* id = frozenArguments->validateAgainst(*root)) {
                diagnostic = id;
                return {};
            }
        }
        for (const auto& resource : root->resources()) {
            const auto device =
                resource.buffer ? resource.buffer->ownerDevice : resource.texture->ownerDevice;
            if (device != completionOwner->device) {
                diagnostic = "RHI-WEBGPU-TRANSFER-DEVICE-MISMATCH";
                return {};
            }
            if (resource.texture
                && (resource.textureDesc.format != rhi::TextureFormat::Rgba8Unorm
                    || resource.textureDesc.extent.depth != 1u
                    || resource.textureDesc.arrayLayerCount != 1u
                    || resource.textureDesc.sampleCount != 1u)) {
                diagnostic = "RHI-WEBGPU-TRANSFER-TEXTURE-DOMAIN-UNSUPPORTED";
                return {};
            }
        }
        auto payload = WebGpuNativeCommandPreparation::allocate(std::move(stats));
        auto& state = *payload->impl_;
        state.ordinaryTransfer = true;
        if (frozenArguments)
            state.frozenTransferUsage =
                core::makeUnique<WebGpuFrozenTransferArguments::Consumption>(
                    std::move(frozenArguments));
        state.transferCompletion = core::makeUnique<WebGpuOrdinaryTransferCompletionCallback>();
        state.transferCompletion->owner = std::move(completionOwner);
        state.transferCompletion->ticket =
            state.transferCompletion->owner->ordinaryTransfers.reserve(root);
        if (!state.transferCompletion->ticket) {
            diagnostic = "RHI-WEBGPU-TRANSFER-COMPLETION-CAPACITY";
            return {};
        }
        const char* nativeDiagnostic = nullptr;
        if (!WebGpuNativeCommandPreparation::open(*payload,
                state.transferCompletion->owner->device,
                "RHI WebGPU bounded ordinary transfer",
                nativeDiagnostic)) {
            diagnostic = std::string_view(nativeDiagnostic) == "RHI-WEBGPU-COMMAND-DEVICE-MISMATCH"
                ? "RHI-WEBGPU-TRANSFER-DEVICE-MISMATCH"
                : "RHI-WEBGPU-TRANSFER-NATIVE-PREPARATION-FAILED";
            return {};
        }
        return payload;
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-WEBGPU-TRANSFER-PREPARATION-ALLOCATION";
        return {};
    }
#else
    (void)registry;
    (void)ids;
    (void)count;
    (void)completionOwner;
    (void)stats;
    (void)frozenArguments;
    diagnostic = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
    return {};
#endif
}

std::shared_ptr<WebGpuNativeCommandPayload> createWebGpuNativeFrozenTransferCommandPayload(
    const WebGpuRhiResourceRegistry& registry,
    const rhi::GpuResourceId* ids,
    std::size_t count,
    const WebGpuOrdinaryTransferBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    std::shared_ptr<WebGpuProducerCompletionOwner> owner,
    std::shared_ptr<WebGpuNativeCommandStats> stats,
    core::pmr::String& diagnostic,
    std::shared_ptr<const WebGpuFrozenTransferArguments> arguments)
{
    if (!arguments || !arguments->hasQuotaBoundSharedOwner(arguments)) {
        diagnostic = "RHI-WEBGPU-TRANSFER-ARGUMENTS-ORIGINAL-PLAN";
        return {};
    }
    return createWebGpuNativeOrdinaryTransferCommandPayload(registry,
        ids,
        count,
        budget,
        std::move(quota),
        std::move(owner),
        std::move(stats),
        diagnostic,
        std::move(arguments));
}

std::shared_ptr<WebGpuNativeCommandPayload> createWebGpuNativeCommandPayload(
    const std::pmr::string& label,
    std::uint32_t pushConstantUploadRingByteCapacity,
    std::uint32_t pushConstantMaxBindingSize,
    std::uint32_t pushConstantOffsetAlignment,
    std::shared_ptr<WebGpuNativeCommandStats> stats,
    bool enableTimestampQueries,
    std::pmr::string& diagnostics)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!browserWebGpuEnvironmentAvailable()) {
        diagnostics = "WebGPU RHI native command payload requires browser WebGPU";
        return nullptr;
    }
    if (pushConstantUploadRingByteCapacity == 0) {
        diagnostics = "WebGPU RHI native command payload requires device and upload ring";
        return nullptr;
    }
    if (pushConstantMaxBindingSize == 0 || pushConstantOffsetAlignment == 0
        || (pushConstantOffsetAlignment & (pushConstantOffsetAlignment - 1u)) != 0u) {
        diagnostics = "WebGPU RHI native command payload requires queried uniform-buffer limits";
        return nullptr;
    }
    std::shared_ptr<WebGpuNativeCommandPayload> payload;
    WebGpuNativeCommandPayload::Impl* impl = nullptr;
    try {
        auto storage = core::makeUnique<WebGpuNativeCommandPayload::Impl>();
        impl = storage.get();
        payload = core::makeShared<WebGpuNativeCommandPayload>(std::move(storage));
    } catch (const std::bad_alloc&) {
        diagnostics = "RHI-WEBGPU-COMMAND-PREPARATION-ALLOCATION";
        return {};
    }
    auto* device = emscripten_webgpu_get_device();
    impl->device = device;
    if (!device) {
        diagnostics = "WebGPU RHI native command payload requires device and upload ring";
        return nullptr;
    }
    auto* queue = wgpuDeviceGetQueue(device);
    impl->queue = queue;
    if (!queue) {
        diagnostics = "WebGPU RHI native command payload requires queue";
        return nullptr;
    }

    auto encoderDesc = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    encoderDesc.label = webGpuNativeStringView(label);
    auto* encoder = wgpuDeviceCreateCommandEncoder(device, &encoderDesc);
    impl->encoder = encoder;
    if (!encoder) {
        diagnostics = "WebGPU RHI native command encoder creation failed";
        return nullptr;
    }

    auto ringDesc = WGPU_BUFFER_DESCRIPTOR_INIT;
    ringDesc.label = webGpuNativeStringView("RHI WebGPU push constant upload ring");
    ringDesc.size = pushConstantUploadRingByteCapacity;
    ringDesc.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_Uniform;
    auto* uploadRing = wgpuDeviceCreateBuffer(device, &ringDesc);
    impl->pushConstantUploadRing = uploadRing;
    if (!uploadRing) {
        diagnostics = "WebGPU RHI native push-constant upload ring creation failed";
        return nullptr;
    }

    try {
        impl->stats = std::move(stats);
        impl->pushConstantUploadRingByteCapacity = pushConstantUploadRingByteCapacity;
        impl->pushConstantMaxBindingSize = pushConstantMaxBindingSize;
        impl->pushConstantDynamicBindingSize =
            std::min(pushConstantMaxBindingSize, rhi::kL2AtomicPushConstantLimitBytes);
        impl->pushConstantOffsetAlignment = pushConstantOffsetAlignment;
        if (impl->stats) {
            impl->stats->pushConstantBudgetByteCapacity = pushConstantUploadRingByteCapacity;
        }
        if (enableTimestampQueries && webGpuNativeTimestampQuerySupported()) {
            auto queryDesc = WGPU_QUERY_SET_DESCRIPTOR_INIT;
            queryDesc.label = webGpuNativeStringView("RHI WebGPU frame timestamp query set");
            queryDesc.type = WGPUQueryType_Timestamp;
            queryDesc.count = 2u;
            impl->timingQuerySet = wgpuDeviceCreateQuerySet(device, &queryDesc);

            auto resolveDesc = WGPU_BUFFER_DESCRIPTOR_INIT;
            resolveDesc.label = webGpuNativeStringView("RHI WebGPU timestamp resolve buffer");
            resolveDesc.size = sizeof(std::uint64_t) * 2u;
            resolveDesc.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
            impl->timingResolveBuffer = wgpuDeviceCreateBuffer(device, &resolveDesc);

            auto readbackDesc = WGPU_BUFFER_DESCRIPTOR_INIT;
            readbackDesc.label = webGpuNativeStringView("RHI WebGPU timestamp readback buffer");
            readbackDesc.size = sizeof(std::uint64_t) * 2u;
            readbackDesc.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
            impl->timingReadbackBuffer = wgpuDeviceCreateBuffer(device, &readbackDesc);

            if (!impl->timingQuerySet || !impl->timingResolveBuffer
                || !impl->timingReadbackBuffer) {
                diagnostics = "WebGPU timestamp-query payload creation failed";
                return nullptr;
            }
            impl->timingFrameSerial = webGpuNativeAllocateTimingFrameSerial();
            wgpuCommandEncoderWriteTimestamp(impl->encoder, impl->timingQuerySet, 0u);
        }
        if (impl->stats) {
            ++impl->stats->nativeCommandEncoderCreateCount;
        }
        return payload;
    } catch (const std::bad_alloc&) {
        diagnostics = "RHI-WEBGPU-COMMAND-PREPARATION-ALLOCATION";
        return {};
    }
#else
    (void)label;
    (void)pushConstantUploadRingByteCapacity;
    (void)pushConstantMaxBindingSize;
    (void)pushConstantOffsetAlignment;
    (void)stats;
    diagnostics = "WebGPU RHI native commands require an Emscripten WebGPU build";
    return nullptr;
#endif
}

bool webGpuOrdinaryCompletionOwnerClosed(
    const std::weak_ptr<WebGpuOrdinaryCompletionOwner>& original) noexcept
{
    const auto owner = original.lock();
    return !owner || owner->retained.closed();
}

} // namespace arp::rhi_webgpu

// Webgpu command batch
namespace arp::rhi_webgpu {

rhi::GpuCompletionObservation WebGpuCommandBatch::Completion::poll() const noexcept
{
    if (nativeSuccess)
        return {rhi::GpuCompletionState::Completed, rhi::Status::success()};
    if (terminal)
        return {rhi::GpuCompletionState::Failed, rhi::Status::failure(diagnostic)};
    return {};
}

rhi::Status WebGpuCommandBatch::Completion::wait() const
{
    if (!accepted && !terminal)
        return rhi::Status::failure("RHI-PROTOTYPE-BATCH-NOT-SUBMITTED");
    while (!terminal) {
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        emscripten_sleep(0);
#else
        return rhi::Status::failure("RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE");
#endif
    }
    return poll().status;
}

WebGpuCommandBatch::WebGpuCommandBatch(rhi::PrototypeCommandBatchBudget budget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    std::shared_ptr<WebGpuRhiResourceRegistry> registry)
    : WebGpuCommandBatch(Configuration{rhi::semantics::PrototypeCommandBatchBarrierLowering::domain(
                                           budget.contractVersion),
                             false,
                             budget.contractVersion == 5u,
                             budget.contractVersion,
                             budget.maxCommands,
                             budget.maxCpuBytes,
                             budget.maxRetainedGpuBytes,
                             UINT64_MAX,
                             budget.timeoutNanoseconds},
          std::move(quota),
          std::move(registry))
{}

WebGpuCommandBatch::WebGpuCommandBatch(rhi::OwnedGraphicsCommandBatchBudget budget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    std::shared_ptr<WebGpuRhiResourceRegistry> registry)
    : WebGpuCommandBatch(Configuration{budget.contractVersion
                                     == rhi::OwnedGraphicsCommandBatchContract::bufferCopyVersion
                                 ? Domain::GraphicsBufferCopy
                                 : Domain::Graphics,
                             true,
                             true,
                             0u,
                             budget.maxCommands,
                             budget.maxCpuBytes,
                             budget.maxRetainedResourceBytes,
                             budget.maxResourceReferences,
                             0u,
                             budget.renderBundles},
          std::move(quota),
          std::move(registry))
{
    if (const auto* id = rhi::OwnedGraphicsCommandBatchContract::validate(budget))
        failure_ = id;
}

WebGpuCommandBatch::WebGpuCommandBatch(rhi::OwnedTransferCommandBatchBudget b,
    std::shared_ptr<core::CpuMemoryQuota> q,
    std::shared_ptr<WebGpuRhiResourceRegistry> registry)
    : WebGpuCommandBatch(Configuration{b.domain == rhi::OwnedTransferBatchDomain::BufferCopy
                                 ? Domain::BufferTransfer
                                 : Domain::TextureUpload,
                             true,
                             true,
                             0u,
                             b.maxCommands,
                             b.maxCpuBytes,
                             b.maxRetainedResourceBytes,
                             b.maxResourceReferences,
                             0u},
          std::move(q),
          std::move(registry))
{
    if (const auto* id = rhi::OwnedTransferCommandBatchContract::validate(b))
        failure_ = id;
}

WebGpuCommandBatch::WebGpuCommandBatch(Configuration config,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    std::shared_ptr<WebGpuRhiResourceRegistry> registry)
    : config_(config), quota_(std::move(quota)), registry_(std::move(registry)),
      records_(config.maxCommands), completion_(core::makeShared<Completion>())
{
    if (graphics()) {
        vertexRecords_.reserve(config.maxCommands);
        rhi::CommandRetentionBudget retention;
        retention.optIn = true;
        retention.maxResourceOwners = config.maxCommands;
        retention.maxCpuMetadataBytes = config.maxCpuBytes;
        indexRetention_ =
            rhi::common::CommandRetentionStorage::prepare(retention, quota_, failure_);
    }
    for (auto& listener : listeners_)
        listener.owner = this;
}

bool WebGpuCommandBatch::fixedStorageFits(std::uint32_t commands, std::uint64_t cpuBytes) noexcept
{
    return commands <= cpuBytes / (sizeof(Record) + sizeof(VertexBinding))
        && commands
        <= std::numeric_limits<std::size_t>::max() / (sizeof(Record) + sizeof(VertexBinding))
        && commands
        <= std::numeric_limits<std::ptrdiff_t>::max() / (sizeof(Record) + sizeof(VertexBinding));
}

WebGpuCommandBatch::~WebGpuCommandBatch()
{
    if (!completion_->terminal) {
        completion_->terminal = true;
        completion_->diagnostic = "RHI-PROTOTYPE-BATCH-DISCARDED";
    }
    for (auto& listener : listeners_)
        Receipt::release(listener.receipt);
    if (lossRegistration_) {
        detachWebGpuNativeDeviceLossRegistration(lossRegistration_);
        releaseWebGpuNativeDeviceLossRegistration(lossRegistration_);
    }
    if (scopeClaimed_)
        Receipt::releaseScopeTransaction(device_, this);
}

bool WebGpuCommandBatch::reject(const char* id, core::pmr::String& message)
{
    message = latch(id);
    completion_->terminal = true;
    completion_->diagnostic = failure_;
    return false;
}

bool WebGpuCommandBatch::textureLeaseValid(
    const std::shared_ptr<WebGpuNativeTexturePayload>& texture) noexcept
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    return !texture || !texture->browserSurfaceTexture
        || (texture->acquiredImageValid
            && webGpuNativeExecutionTurnMatches(texture->acquiredExecutionTurn));
#else
    (void)texture;
    return true; // no native image exists on this host; execution remains closed
#endif
}

bool WebGpuCommandBatch::validateLeases(core::pmr::String& message)
{
    if (indexRetention_)
        if (const auto* id = indexRetention_->validateIndexContents())
            return reject(id, message);
    const auto descriptorLeasesValid = [](const WebGpuNativeDescriptorGroupPayload& group) {
        for (const auto& binding : group.bindingPayloads())
            if (binding.textureView && !textureLeaseValid(binding.textureView->parentTexture))
                return false;
        return true;
    };
    for (const auto& r : records_.values()) {
        if (r.copy
            && (!r.copy->source.matches() || !r.copy->destination.matches()
                || (r.copy->destination.writeSeal
                    && r.copy->destination.writeSeal->transferWritesSealed())))
            return reject("RHI-PROTOTYPE-BATCH-COPY-IDENTITY-OR-SEAL", message);
        if (r.upload && !r.upload->destination.matches())
            return reject("RHI-PROTOTYPE-TEXTURE-UPLOAD-IDENTITY", message);
        if (r.indexContent)
            if (const auto* id = WebGpuOriginalGeometryContent::validateOriginal(r.indexContent))
                return reject(id, message);
        if (!textureLeaseValid(r.texture))
            return reject("RHI-PROTOTYPE-BATCH-ACQUIRED-IMAGE-EXPIRED", message);
        for (const auto& texture : r.colors)
            if (!textureLeaseValid(texture))
                return reject("RHI-PROTOTYPE-BATCH-ACQUIRED-IMAGE-EXPIRED", message);
        for (const auto& texture : r.resolves)
            if (!textureLeaseValid(texture))
                return reject("RHI-PROTOTYPE-BATCH-ACQUIRED-IMAGE-EXPIRED", message);
        if (r.descriptors && !descriptorLeasesValid(*r.descriptors))
            return reject("RHI-PROTOTYPE-BATCH-ACQUIRED-IMAGE-EXPIRED", message);
        if (r.bundle)
            for (const auto& group : r.bundle->retainedDescriptorGroups)
                if (!descriptorLeasesValid(*group))
                    return reject("RHI-PROTOTYPE-BATCH-ACQUIRED-IMAGE-EXPIRED", message);
    }
    return true;
}

bool WebGpuCommandBatch::charge(std::uint64_t bytes, core::pmr::String& message)
{
    if (bytes > config_.maxRetainedBytes - gpuBytes_)
        return reject(
            owned() ? "RHI-OWNED-BATCH-RESOURCE-BYTES" : "RHI-PROTOTYPE-BATCH-GPU-BUDGET", message);
    if (references_ == config_.maxReferences)
        return reject("RHI-OWNED-BATCH-RESOURCE-REFERENCES", message);
    ++references_;
    gpuBytes_ += bytes;
    return true;
}

bool WebGpuCommandBatch::chargeDescriptorGroup(
    const WebGpuNativeDescriptorGroupPayload& group, core::pmr::String& message)
{
    if (owned() && !charge(0u, message))
        return false;
    if (const auto* error = group.ordinaryTextureAccessDiagnostic())
        return reject(error, message);
    const auto* error = registry_->inspectRegistrations([&](const auto& lookup) -> const char* {
        for (const auto& binding : group.bindingPayloads()) {
            if (binding.textureView && !textureLeaseValid(binding.textureView->parentTexture))
                return "RHI-PROTOTYPE-BATCH-ACQUIRED-IMAGE-EXPIRED";
            const auto* found = lookup(binding.write.resource);
            const auto matches = [](const auto& expected, const auto& current) {
                return !expected
                    || (current == expected
                        && core::SharedOwnerProjection::sameOwner(current, expected));
            };
            if (!found || !matches(binding.buffer, found->buffer)
                || !matches(binding.textureView, found->textureView)
                || !matches(binding.sampler, found->sampler))
                return "RHI-PROTOTYPE-BATCH-DESCRIPTOR-RESOURCE";
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
            if (!found->registeredNativeDevice
                || found->registeredNativeDevice != reinterpret_cast<std::uintptr_t>(device_))
                return "RHI-PROTOTYPE-BATCH-RESOURCE-DEVICE";
#endif
            if (!charge(found->allocationBytes, message))
                return failure_;
        }
        return nullptr;
    });
    return error ? reject(error, message) : true;
}

bool WebGpuCommandBatch::resource(Record& r,
    rhi::GpuResourceId id,
    const void* original,
    bool texture,
    core::pmr::String& message)
{
    auto found = registry_ ? registry_->find(id) : std::nullopt;
    if (!found)
        return reject("RHI-PROTOTYPE-BATCH-ORIGINAL-RESOURCE", message);
    return resource(r, *found, original, texture, message);
}

bool WebGpuCommandBatch::resource(Record& r,
    const WebGpuRhiRegisteredResource& found,
    const void* original,
    bool texture,
    core::pmr::String& message)
{
    if ((texture ? found.texture.get() : static_cast<const void*>(found.buffer.get())) != original)
        return reject("RHI-PROTOTYPE-BATCH-ORIGINAL-RESOURCE", message);
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!found.registeredNativeDevice
        || found.registeredNativeDevice != reinterpret_cast<std::uintptr_t>(device_))
        return reject("RHI-PROTOTYPE-BATCH-RESOURCE-DEVICE", message);
#endif
    const bool alreadyRetained = !owned() && domain() == Domain::TextureUpload && texture
        && records_.findIf([&](const Record& prior) {
               return prior.texture == found.texture;
           });
    if (!alreadyRetained && !charge(found.allocationBytes, message))
        return false;
    if (texture) {
        r.texture = found.texture;
        if (!r.texture || !r.texture->sharedOwnerMatches(r.texture))
            return reject("RHI-PROTOTYPE-BATCH-ORIGINAL-RESOURCE", message);
        if (!textureLeaseValid(r.texture))
            return reject("RHI-PROTOTYPE-BATCH-ACQUIRED-IMAGE-EXPIRED", message);
        if (const auto* error = r.texture->contentAccessPolicy().ordinaryAccessDiagnostic())
            return reject(error, message);
    } else {
        r.buffer = found.buffer;
        if (!r.buffer || !r.buffer->sharedOwnerMatches(r.buffer))
            return reject("RHI-PROTOTYPE-BATCH-ORIGINAL-RESOURCE", message);
    }
    return true;
}

bool WebGpuCommandBatch::copy(const WebGpuNativeBufferPayload& source,
    const WebGpuNativeBufferPayload& destination,
    const rhi::BufferCopyDesc& desc,
    core::pmr::String& message)
{
    if (!bufferCopies())
        return reject("RHI-PROTOTYPE-BATCH-TRANSFER-VERSION", message);
    return capture(
        Op::BufferCopy,
        [&](Record& record) {
            const auto s = registry_ ? registry_->find(desc.sourceBuffer) : std::nullopt;
            const auto d = registry_ ? registry_->find(desc.destinationBuffer) : std::nullopt;
            if (!s || !d || s->buffer.get() != &source || d->buffer.get() != &destination)
                return reject("RHI-PROTOTYPE-BATCH-ORIGINAL-RESOURCE", message);
            record.copy = core::makeUnique<BufferCopy>();
            auto& copy = *record.copy;
            copy.desc = desc;
            const char* id = copy.source.capture(desc.sourceBuffer, *s);
            if (!id)
                id = copy.destination.capture(desc.destinationBuffer, *d);
            if (!id)
                id = WebGpuTransferCopyValidation::validate(copy.source, copy.destination, desc);
            if (id)
                return reject(id, message);
            if (copy.destination.writeSeal && copy.destination.writeSeal->transferWritesSealed())
                return reject("RHI-BUFFER-GPU-WRITES-SEALED", message);
            Record destinationOwner{Op::BufferCopy};
            return resource(record, *s, &source, false, message)
                && resource(destinationOwner, *d, &destination, false, message);
        },
        message);
}

bool WebGpuCommandBatch::upload(const WebGpuNativeTexturePayload& destination,
    const rhi::UploadTextureDesc& desc,
    std::shared_ptr<WebGpuRhiStagingUploadPool> pool,
    core::pmr::String& message)
{
    if (domain() != Domain::TextureUpload || !pool)
        return reject("RHI-PROTOTYPE-TEXTURE-UPLOAD-DOMAIN", message);
    return capture(
        Op::TextureUpload,
        [&](Record& record) {
            const auto found = registry_ ? registry_->find(desc.destinationTexture) : std::nullopt;
            if (!found || found->texture.get() != &destination)
                return reject("RHI-PROTOTYPE-BATCH-ORIGINAL-RESOURCE", message);
            rhi::semantics::TextureRegionUploadContract::Input uploadInput;
            uploadInput.extent = desc.extent;
            uploadInput.destinationOffset = desc.destinationOffset;
            uploadInput.format = desc.format;
            uploadInput.subresources = desc.subresources;
            uploadInput.bytesPerRow = desc.bytesPerRow;
            uploadInput.rowsPerImage = desc.rowsPerImage;
            uploadInput.mipLevel = desc.mipLevel;
            uploadInput.arrayLayer = desc.arrayLayer;
            uploadInput.pixelDataSize = desc.pixelDataSize;
            uploadInput.stagingIntent = desc.stagingIntent;
            uploadInput.backendOwnedStaging = desc.backendOwnedStaging;
            uploadInput.hasPixelData = desc.pixelData != nullptr;
            uploadInput.hasMipLayouts = !desc.mipLayouts.empty();
            if (const auto* id = (owned() ? rhi::semantics::TextureRegionUploadContract::inspect(
                                                found->textureDesc, uploadInput)
                                          : rhi::semantics::PrototypeTextureUploadContract::inspect(
                                                found->textureDesc, uploadInput)))
                return reject(id, message);
            record.upload = core::makeUnique<TextureUpload>();
            auto& upload = *record.upload;
            if (const auto* id = upload.destination.capture(desc.destinationTexture, *found))
                return reject(id, message);
            if (!resource(record, *found, &destination, true, message)
                || !charge(desc.pixelDataSize, message))
                return false;
            upload.desc = desc;
            upload.desc.pixelData = nullptr;
            upload.pool = std::move(pool);
            const auto* bytes = static_cast<const std::uint8_t*>(desc.pixelData);
            upload.bytes.assign(bytes, bytes + desc.pixelDataSize);
            return true;
        },
        message);
}

bool WebGpuCommandBatch::geometry(Record& record,
    rhi::GpuResourceId id,
    const WebGpuNativeBufferPayload& buffer,
    bool index,
    core::pmr::String& message)
{
    if (!graphics())
        return reject("RHI-PROTOTYPE-BATCH-GEOMETRY-VERSION", message);
    const auto found = registry_ ? registry_->find(id) : std::nullopt;
    const auto usage = index ? rhi::ResourceUsage::IndexBuffer : rhi::ResourceUsage::VertexBuffer;
    if (!found || (found->bufferUsage & usage) != usage || record.offsetBytes % 4
        || record.offsetBytes >= found->bufferDesc.sizeBytes)
        return reject("RHI-PROTOTYPE-BATCH-GEOMETRY-BINDING", message);
    record.barrier.resource = id;
    if (!resource(record, *found, &buffer, false, message))
        return false;
    if (index)
        record.indexContent = WebGpuOriginalGeometryContent::forPayload(record.buffer);
    return true;
}

bool WebGpuCommandBatch::captureDescriptorOffsets(
    Record& record, const std::uint32_t* offsets, std::uint32_t count, core::pmr::String& message)
{
    if (count && !offsets)
        return reject("RHI-PROTOTYPE-BATCH-DYNAMIC-OFFSETS", message);
    if (count > descriptorOffsets_.max_size() - descriptorOffsets_.size())
        return reject("RHI-PROTOTYPE-BATCH-CPU-BUDGET", message);
    record.args[1] = count;
    record.offsetBytes = descriptorOffsets_.size() * sizeof(std::uint32_t);
    if (count)
        descriptorOffsets_.insert(descriptorOffsets_.end(), offsets, offsets + count);
    return true;
}

bool WebGpuCommandBatch::append(Record&& r, core::pmr::String& message)
{
    if (failure_ || !capturing() || !records_.canAppend())
        return reject("RHI-PROTOTYPE-BATCH-COMMAND-CAPACITY-OR-STATE", message);
    if (domain() == Domain::BufferTransfer && r.op != Op::BufferCopy && r.op != Op::BufferBarrier
        && r.op != Op::BufferMemory && r.op != Op::PushDebug && r.op != Op::PopDebug
        && r.op != Op::Marker)
        return reject("RHI-PROTOTYPE-BATCH-TRANSFER-DOMAIN", message);
    if (domain() == Domain::TextureUpload && r.op != Op::TextureUpload && r.op != Op::TextureBarrier
        && r.op != Op::TextureMemory && r.op != Op::PushDebug && r.op != Op::PopDebug
        && r.op != Op::Marker)
        return reject("RHI-PROTOTYPE-TEXTURE-UPLOAD-DOMAIN", message);
    switch (r.op) {
    case Op::TextureUpload:
        if (domain() != Domain::TextureUpload || pass_ != Pass::None || !r.upload)
            return reject("RHI-PROTOTYPE-TEXTURE-UPLOAD-DOMAIN", message);
        break;
    case Op::BufferCopy:
        if (!bufferCopies() || pass_ != Pass::None || !r.copy)
            return reject("RHI-PROTOTYPE-BATCH-TRANSFER-DOMAIN", message);
        break;
    case Op::RenderBegin:
        if (const auto* id =
                (owned() ? rhi::semantics::CommandBatchPassContract::validate(r.render)
                         : rhi::semantics::PrototypeCommandBatchPassContract::validate(r.render)))
            return reject(id, message);
        [[fallthrough]];
    case Op::ComputeBegin:
        if (pass_ != Pass::None)
            return reject("RHI-PROTOTYPE-BATCH-PASS-ORDER", message);
        pass_ = r.op == Op::RenderBegin ? Pass::Render : Pass::Compute;
        if (r.op == Op::RenderBegin)
            renderBeginIndex_ = records_.values().size();
        pipelineBound_ = false;
        remainingIndices_ = 0;
        break;
    case Op::RenderEnd:
    case Op::ComputeEnd:
        if (pass_ != (r.op == Op::RenderEnd ? Pass::Render : Pass::Compute))
            return reject("RHI-PROTOTYPE-BATCH-PASS-ORDER", message);
        pass_ = Pass::None;
        pipelineBound_ = false;
        remainingIndices_ = 0;
        break;
    case Op::GraphicsPipeline:
    case Op::ComputePipeline:
        if (pass_ != (r.op == Op::GraphicsPipeline ? Pass::Render : Pass::Compute)
            || (r.op == Op::GraphicsPipeline && !r.graphics)
            || (r.op == Op::ComputePipeline && !r.pipeline)
            || (r.graphics && !r.graphics->sharedOwnerMatches(r.graphics))
            || (r.pipeline && !r.pipeline->sharedOwnerMatches(r.pipeline)))
            return reject("RHI-PROTOTYPE-BATCH-PIPELINE-OWNER-OR-ORDER", message);
        if (r.op == Op::GraphicsPipeline) {
            const auto& pass = records_.values()[renderBeginIndex_];
            const auto& pipeline = *r.graphics;
            if (pipeline.colorFormats.size() != pass.colors.size()
                || pipeline.depthStencilFormat
                    != (pass.texture ? pass.texture->rhiFormat : rhi::TextureFormat::Unknown)
                || (pass.texture && pipeline.sampleCount != pass.texture->sampleCount))
                return reject("RHI-WEBGPU-PIPELINE-RENDER-PASS-ATTACHMENT-MISMATCH", message);
            for (std::size_t i = 0u; i < pass.colors.size(); ++i)
                if (!pass.colors[i] || pipeline.colorFormats[i] != pass.colors[i]->rhiFormat
                    || pipeline.sampleCount != pass.colors[i]->sampleCount)
                    return reject("RHI-WEBGPU-PIPELINE-RENDER-PASS-ATTACHMENT-MISMATCH", message);
        }
        if (owned() && !charge(0u, message))
            return false;
        pipelineBound_ = true;
        break;
    case Op::RenderDescriptors:
    case Op::ComputeDescriptors:
        if (!pipelineBound_ || !r.descriptors || r.descriptors->tableBacked
            || !r.descriptors->sharedOwnerMatches(r.descriptors)
            || pass_ != (r.op == Op::RenderDescriptors ? Pass::Render : Pass::Compute))
            return reject("RHI-PROTOTYPE-BATCH-DESCRIPTOR-OWNER-OR-ORDER", message);
        if (!chargeDescriptorGroup(*r.descriptors, message))
            return false;
        break;
    case Op::BufferBarrier:
    case Op::TextureBarrier:
        if (const auto* id = transitionDiagnostic(r.barrier, r.op == Op::TextureBarrier))
            return reject(id, message);
        if (pass_ != Pass::None)
            return reject("RHI-PROTOTYPE-BATCH-BARRIER-IN-PASS", message);
        break;
    case Op::BufferMemory:
    case Op::TextureMemory:
        if (const auto* id = memoryDiagnostic(r.memory, r.memoryState, r.op == Op::TextureMemory))
            return reject(id, message);
        if (pass_ != Pass::None)
            return reject("RHI-PROTOTYPE-BATCH-BARRIER-IN-PASS", message);
        break;
    case Op::VertexBuffer:
    case Op::IndexBuffer:
        if (!graphics() || pass_ != Pass::Render || !r.buffer
            || r.offsetBytes >= r.buffer->sizeBytes || r.offsetBytes % 4)
            return reject("RHI-PROTOTYPE-BATCH-GEOMETRY-BINDING", message);
        if (r.op == Op::IndexBuffer) {
            if (r.indexFormat != rhi::IndexFormat::Uint16
                && r.indexFormat != rhi::IndexFormat::Uint32)
                return reject("RHI-PROTOTYPE-BATCH-INDEX-FORMAT", message);
            remainingIndices_ = (r.buffer->sizeBytes - r.offsetBytes)
                / (r.indexFormat == rhi::IndexFormat::Uint16 ? 2 : 4);
        }
        break;
    case Op::DrawIndexed:
        if (!graphics() || !pipelineBound_ || pass_ != Pass::Render || !r.args[0] || !r.args[1]
            || r.args[2] > remainingIndices_ || r.args[0] > remainingIndices_ - r.args[2])
            return reject("RHI-PROTOTYPE-BATCH-INDEX-RANGE-OR-ORDER", message);
        break;
    case Op::Draw:
    case Op::Dispatch:
        if (!pipelineBound_ || pass_ != (r.op == Op::Draw ? Pass::Render : Pass::Compute))
            return reject("RHI-PROTOTYPE-BATCH-WORK-ORDER", message);
        break;
    case Op::RenderBundle: {
        if (!config_.renderBundles)
            return reject("RHI-OWNED-BATCH-RENDER-BUNDLES-NOT-ENABLED", message);
        if (pass_ != Pass::Render || !pipelineBound_ || !r.bundle || !r.bundle->finished
            || !r.bundle->nativeRuntimeBacked)
            return reject("RHI-WEBGPU-RENDER-BUNDLE-EXECUTE-STATE-INVALID", message);
        if (r.bundle->hasUntrackedIndexedDraw)
            return reject("RHI-INDEX-CONTENT-RETENTION-MISSING", message);
        if (!charge(0u, message))
            return false;
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        if (r.bundle->pushConstantBuffer && !charge(r.bundle->pushConstantCapacity, message))
            return false;
#endif
        for (const auto& pipeline : r.bundle->retainedPipelines) {
            if (!pipeline || !pipeline->sharedOwnerMatches(pipeline))
                return reject("RHI-PROTOTYPE-BATCH-PIPELINE-OWNER-OR-ORDER", message);
            if (!charge(0u, message))
                return false;
        }
        for (const auto& buffer : r.bundle->retainedBuffers) {
            if (!buffer || !buffer->sharedOwnerMatches(buffer))
                return reject("RHI-PROTOTYPE-BATCH-RESOURCE-IDENTITY", message);
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
            if (buffer->ownerDevice != device_)
                return reject("RHI-PROTOTYPE-BATCH-RESOURCE-DEVICE", message);
#endif
            if (!charge(buffer->sizeBytes, message))
                return false;
        }
        for (const auto& group : r.bundle->retainedDescriptorGroups) {
            if (!group || group->tableBacked || !group->sharedOwnerMatches(group))
                return reject("RHI-PROTOTYPE-BATCH-DESCRIPTOR-OWNER-OR-ORDER", message);
            if (!chargeDescriptorGroup(*group, message))
                return false;
        }
        for (const auto& content : r.bundle->consumedIndexContents) {
            const auto* id = indexRetention_ ? indexRetention_->retainIndexContent(content)
                                             : "RHI-INDEX-CONTENT-RETENTION-MISSING";
            if (id)
                return reject(id, message);
        }
        pipelineBound_ = false;
        remainingIndices_ = 0;
        break;
    }
    case Op::Viewport:
    case Op::Scissor:
        if (pass_ != Pass::Render)
            return reject("RHI-PROTOTYPE-BATCH-RASTER-ORDER", message);
        break;
    case Op::Push:
        if (!pipelineBound_ || pass_ == Pass::None)
            return reject("RHI-PROTOTYPE-BATCH-PUSH-ORDER", message);
        break;
    case Op::PushDebug:
        ++debugDepth_;
        break;
    case Op::PopDebug:
        if (!debugDepth_)
            return reject("RHI-PROTOTYPE-BATCH-DEBUG-ORDER", message);
        --debugDepth_;
        break;
    case Op::Marker:
        break;
    }
    if (r.op == Op::Draw || r.op == Op::DrawIndexed) {
        const auto& records = records_.values();
        const auto* pipeline = graphicsRecord_ ? records[*graphicsRecord_].graphics.get() : nullptr;
        if (!pipeline)
            return reject("RHI-PROTOTYPE-BATCH-WORK-ORDER", message);
        rhi::IndexInputConsumptionContract::DrawRange fetch;
        const auto indexed = r.op == Op::DrawIndexed;
        const Record* index = indexed && indexRecord_ ? &records[*indexRecord_] : nullptr;
        if (indexed && !pipeline->vertexInputStreams.empty()) {
            if (index && index->ordinaryIndexContent) {
                if (const auto* id = index->ordinaryIndexContent->analyze(index->indexFormat,
                        index->offsetBytes,
                        r.args[2],
                        r.args[0],
                        r.vertexOffset,
                        fetch,
                        r.validationMode))
                    return reject(id, message);
            } else if (!index || !index->indexContent) {
                return reject("RHI-WEBGPU-INDEX-CONTENT-SOURCE-MISSING", message);
            } else if (const auto* id = WebGpuOriginalGeometryContent::analyzeInitializedIndices(
                           index->indexContent,
                           index->indexContent->originalLease(),
                           index->indexFormat,
                           index->offsetBytes,
                           r.args[2],
                           r.args[0],
                           r.vertexOffset,
                           fetch))
                return reject(id, message);
        }
        for (const auto& stream : pipeline->vertexInputStreams) {
            const auto found = std::find_if(
                vertexRecords_.begin(), vertexRecords_.end(), [&](const auto& binding) {
                    return binding.slot == stream.slot;
                });
            const Record* bound = found == vertexRecords_.end() ? nullptr : &records[found->record];
            if (!bound)
                return reject("RHI-VERTEX-INPUT-BINDING-MISSING", message);
            if (const auto* id = rhi::VertexInputValidation::validateStreamRange(stream,
                    bound->buffer->sizeBytes,
                    bound->offsetBytes,
                    indexed ? fetch.vertexCount : r.args[0],
                    indexed ? fetch.firstVertex : r.args[2],
                    r.args[1],
                    r.args[3]))
                return reject(id, message);
        }
        if (index && index->ordinaryIndexContent) {
            const auto* id = indexRetention_
                ? indexRetention_->retainIndexContent(*index->ordinaryIndexContent)
                : "RHI-INDEX-CONTENT-RETENTION-MISSING";
            if (id)
                return reject(id, message);
        }
    }
    const auto op = r.op;
    const auto slot = r.args[0];
    const auto index = records_.values().size();
    if (!records_.append(std::move(r)))
        return reject("RHI-PROTOTYPE-BATCH-COMMAND-CAPACITY-OR-STATE", message);
    // Publish binding indices only after the record owns its payload.
    if (op == Op::RenderBegin || op == Op::RenderEnd || op == Op::RenderBundle) {
        graphicsRecord_.reset();
        indexRecord_.reset();
        vertexRecords_.clear();
    } else if (op == Op::GraphicsPipeline) {
        graphicsRecord_ = index;
    } else if (op == Op::IndexBuffer) {
        indexRecord_ = index;
    } else if (op == Op::VertexBuffer) {
        const auto found =
            std::find_if(vertexRecords_.begin(), vertexRecords_.end(), [&](const auto& binding) {
                return binding.slot == slot;
            });
        if (found == vertexRecords_.end())
            vertexRecords_.push_back({slot, index});
        else
            found->record = index;
    }
    return true;
}

bool WebGpuCommandBatch::openScopes(
    WebGpuNativeCommandPayload& command, std::size_t first, core::pmr::String& message)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    device_ = command.impl_->device;
    queue_ = command.impl_->queue;
    if (failure_ || !device_ || !queue_ || webGpuNativeDeviceLost()
        || !Receipt::claimScopeTransaction(device_, this))
        return reject("RHI-PROTOTYPE-BATCH-NATIVE-SCOPE-UNAVAILABLE", message);
    scopeClaimed_ = true;
    for (std::size_t i = first; i < first + WebGpuErrorScopeContract::count; ++i) {
        auto& l = listeners_[i];
        auto prepared = Receipt::prepare(device_, queue_, Receipt::Kind::Scope, &l, &completed);
        l.receipt = prepared.release();
        if (!l.receipt)
            return reject("RHI-PROTOTYPE-BATCH-SCOPE-PREPARATION", message);
    }
    if (!Receipt::pushScopes(device_)) {
        nativeUncertain_ = true;
        return reject("RHI-PROTOTYPE-BATCH-SCOPE-INVOKE-UNCERTAIN", message);
    }
    scopesOpen_ = true;
    return true;
#else
    (void)command;
    (void)first;
    return reject("RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE", message);
#endif
}

bool WebGpuCommandBatch::closeScopes(std::size_t first, core::pmr::String& message)
{
    bool success = true;
    if (scopesOpen_) {
        for (std::size_t i = first; i < first + WebGpuErrorScopeContract::count; ++i) {
            if (!Receipt::bind(listeners_[i].receipt)) {
                listeners_[i].drained = true;
                nativeUncertain_ = true;
                success = reject("RHI-PROTOTYPE-BATCH-SCOPE-BIND", message);
            }
        }
        scopesOpen_ = false;
    }
    if (scopeClaimed_) {
        Receipt::releaseScopeTransaction(device_, this);
        scopeClaimed_ = false;
    }
    return success;
}

bool WebGpuCommandBatch::wait(std::size_t first, std::size_t count, core::pmr::String& message)
{
    const auto start = std::chrono::steady_clock::now();
    while (true) {
        bool ready = true;
        for (std::size_t i = first; i < first + count; ++i)
            ready = ready && listeners_[i].drained;
        if (ready)
            return !failure_ || reject(failure_, message);
        if (webGpuNativeDeviceLost())
            return reject("RHI-PROTOTYPE-BATCH-DEVICE-LOST", message);
        if (std::chrono::steady_clock::now() - start
            >= std::chrono::nanoseconds(config_.timeoutNanoseconds))
            return reject("RHI-PROTOTYPE-BATCH-DEADLINE", message);
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        emscripten_sleep(0);
#else
        return reject("RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE", message);
#endif
    }
}

void WebGpuCommandBatch::completed(void* userdata, Receipt::Outcome outcome) noexcept
{
    auto& l = *static_cast<Listener*>(userdata);
    auto& self = *l.owner;
    const auto lease = self.callbackLease_;
    const auto kind = &l == &self.listeners_[0] ? Receipt::Kind::Queue : Receipt::Kind::Scope;
    if (!Receipt::matchesDelivery(
            l.receipt, self.device_, self.queue_, kind, &l, &completed, outcome)) {
        self.failure_ = "RHI-PROTOTYPE-BATCH-CALLBACK-IDENTITY";
        return;
    }
    l.drained = true;
    if (outcome != Receipt::Outcome::Success)
        self.failure_ = "RHI-PROTOTYPE-BATCH-NATIVE-VALIDATION";
    if (self.failure_) {
        self.completion_->terminal = true;
        self.completion_->diagnostic = self.failure_;
    }
    self.releaseIfDrained();
}

void WebGpuCommandBatch::releaseIfDrained() noexcept
{
    bool drained = true;
    for (const auto& l : listeners_)
        drained = drained && (!l.receipt || l.drained);
    if ((nativeUncertain_ && !physicalLoss_) || !drained
        || (submitted_ && !listeners_[0].drained && !physicalLoss_))
        return;
    if (submitted_ && !completion_->terminal) {
        completion_->nativeSuccess = !failure_ && !physicalLoss_;
        completion_->diagnostic = failure_;
        completion_->terminal = true;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    // The queue and all native error scopes must succeed before mapping.
    // Hold the original batch and the device-loss listener until the map receipt drains.
    if (passTiming_ && passTiming_->publication) {
        auto& timing = *passTiming_;
        if (timing.mapTransition)
            return;
        if (!timing.started && !physicalLoss_ && completion_->nativeSuccess) {
            timing.started = true;
            timing.mapTransition = true;
            if (const auto* id = timing.map.start()) {
                timing.publish(nullptr, id);
                timing.delivered =
                    timing.map.phase() != WebGpuNativeBufferMapReceipt::Phase::Pending;
                if (!timing.delivered)
                    (void)timing.map.abortAndDrain();
            }
            timing.mapTransition = false;
        }
        if (timing.started && !timing.delivered)
            return;
    }
#endif
    passTiming_.reset();
    if (lossRegistration_) {
        detachWebGpuNativeDeviceLossRegistration(lossRegistration_);
        releaseWebGpuNativeDeviceLossRegistration(lossRegistration_);
        lossRegistration_ = 0;
    }
    if (indexRetention_) {
        if (submitted_)
            (void)indexRetention_->retireAfterCompletion(true);
        else
            (void)indexRetention_->abandonUnsubmitted();
    }
    callbackLease_.reset();
}

void WebGpuCommandBatch::lost(void* userdata) noexcept
{
    auto& self = *static_cast<WebGpuCommandBatch*>(userdata);
    const auto lease = self.callbackLease_;
    self.physicalLoss_ = true;
    if (self.scopeClaimed_) {
        Receipt::releaseScopeTransaction(self.device_, &self);
        self.scopeClaimed_ = false;
    }
    self.scopesOpen_ = false;
    self.failure_ = "RHI-PROTOTYPE-BATCH-DEVICE-LOST";
    self.completion_->terminal = true;
    self.completion_->diagnostic = self.failure_;
    for (auto& l : self.listeners_) {
        Receipt::release(l.receipt);
        l.receipt = 0;
        l.drained = true;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (auto* timing = self.passTiming_.get(); timing && !timing->mapTransition
        && timing->map.phase() == WebGpuNativeBufferMapReceipt::Phase::Pending) {
        timing->mapTransition = true;
        (void)timing->map.destroyAndDrainAfterNativeLoss();
        timing->mapTransition = false;
    }
#endif
    self.releaseIfDrained();
}

bool WebGpuCommandBatch::replay(WebGpuNativeCommandPayload& command, core::pmr::String& message)
{
    if (failure_ || sealed_ || pass_ != Pass::None || debugDepth_ || records_.values().empty())
        return reject("RHI-PROTOTYPE-BATCH-INCOMPLETE", message);
    if (!validateLeases(message))
        return false;
    core::CpuMemoryQuotaScope quota(quota_);
    sealed_ = true;
    if (indexRetention_)
        (void)indexRetention_->sealForSubmission();
    callbackLease_ = command_.lock();
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    device_ = command.nativeQueue() ? command.impl_->device : nullptr;
    queue_ = command.nativeQueue();
    lossRegistration_ = prepareWebGpuNativeDeviceLossRegistration(device_, this, &lost);
    if (!lossRegistration_) {
        cancelPrepared();
        return reject("RHI-PROTOTYPE-BATCH-LOSS-PREPARATION", message);
    }
    auto& l = listeners_[0];
    auto prepared = Receipt::prepare(device_, queue_, Receipt::Kind::Queue, &l, &completed);
    l.receipt = prepared.release();
    if (!l.receipt || !openScopes(command, 1, message)) {
        cancelPrepared();
        return reject("RHI-PROTOTYPE-BATCH-QUEUE-PREPARATION", message);
    }
#else
    callbackLease_.reset();
    return reject("RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE", message);
#endif
    replaying_ = true;
    bool success = true;
    try {
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        if (passTiming_) {
            success = passTiming_->prepare(
                *this, command.impl_->device, command.impl_->stats->passTiming, message);
            if (!success && message.empty())
                reject("RHI-WEBGPU-PASS-TIMING-PREPARATION", message);
        }
#endif
        const auto records =
            success ? core::ArrayView<Record>(records_.values()) : core::ArrayView<Record>{};
        for (const auto& r : records) {
            replayRecord_ = &r;
            switch (r.op) {
            case Op::TextureUpload: {
                const WebGpuNativeBufferInitializer initializer{&r.upload->bytes,
                    [](const void* input, void* mapped, std::uint64_t bytes) noexcept {
                        const auto& source = *static_cast<const core::ByteBuffer*>(input);
                        if (source.size() != bytes)
                            return false;
                        std::memcpy(mapped, source.data(), source.size());
                        return true;
                    }};
                auto created =
                    r.upload->pool->prepareMappedUpload(r.upload->bytes.size(), initializer);
                if (!created) {
                    message = created.status().diagnosticIdView();
                    success = false;
                    break;
                }
                r.upload->staging = std::move(created).takeValue();
                success = command.recordMappedTextureUpload(
                    *r.upload->staging, *r.upload->destination.texture, r.upload->desc, message);
                break;
            }
            case Op::BufferCopy:
                success = command.recordBufferCopy(
                    *r.copy->source.buffer, *r.copy->destination.buffer, r.copy->desc, message);
                break;
            case Op::BufferBarrier:
                success = command.recordBufferBarrier(*r.buffer, r.barrier, message);
                break;
            case Op::TextureBarrier:
                success = command.recordTextureBarrier(*r.texture, r.barrier, message);
                break;
            case Op::BufferMemory:
                success = command.recordBufferMemoryBarrier(*r.buffer, r.memory, message);
                break;
            case Op::TextureMemory:
                success = command.recordTextureMemoryBarrier(*r.texture, r.memory, message);
                break;
            case Op::RenderBegin: {
                core::pmr::Vector<const WebGpuNativeTexturePayload*> colors, resolves;
                for (const auto& v : r.colors)
                    colors.push_back(v.get());
                for (const auto& v : r.resolves)
                    resolves.push_back(v.get());
                success = command.recordRenderPassBegin(
                    r.render, colors, resolves, r.texture.get(), message);
                break;
            }
            case Op::RenderEnd:
                success = command.recordRenderPassEnd(message);
                break;
            case Op::ComputeBegin:
                success = command.recordComputePassBegin(r.compute, message);
                break;
            case Op::ComputeEnd:
                success = command.recordComputePassEnd(message);
                break;
            case Op::GraphicsPipeline:
                success = command.recordGraphicsPipelineBind(r.graphics, message);
                break;
            case Op::ComputePipeline:
                success = command.recordComputePipelineBind(r.pipeline, message);
                break;
            case Op::RenderDescriptors:
                success = command.recordRenderDescriptorSetBind(r.args[0],
                    r.descriptors,
                    r.args[1] ? descriptorOffsets_.data() + r.offsetBytes / sizeof(std::uint32_t)
                              : nullptr,
                    r.args[1],
                    message);
                break;
            case Op::ComputeDescriptors:
                success = command.recordDescriptorSetBind(r.args[0],
                    r.descriptors,
                    r.args[1] ? descriptorOffsets_.data() + r.offsetBytes / sizeof(std::uint32_t)
                              : nullptr,
                    r.args[1],
                    message);
                break;
            case Op::Viewport:
                success = command.recordSetViewport(r.viewport, message);
                break;
            case Op::Scissor:
                success = command.recordSetScissor(r.scissor, message);
                break;
            case Op::Push:
                success = command.recordPushConstants(
                    r.stages, r.args[0], r.args[1], pushBytes_.data() + r.offsetBytes, message);
                break;
            case Op::VertexBuffer:
                success = command.recordVertexBufferBind(
                    r.args[0], *r.buffer, r.offsetBytes, message, r.barrier.resource);
                break;
            case Op::IndexBuffer:
                success = command.recordIndexBufferBind(
                    *r.buffer, r.indexFormat, r.offsetBytes, message, r.barrier.resource);
                break;
            case Op::DrawIndexed:
                success = command.recordDrawIndexed(
                    r.args[0], r.args[1], r.args[2], r.vertexOffset, r.args[3], message);
                break;
            case Op::RenderBundle:
                success = command.recordRenderBundleExecute(r.bundle, message);
                break;
            case Op::Draw:
                success = command.recordDraw(r.args[0], r.args[1], r.args[2], r.args[3], message);
                break;
            case Op::Dispatch:
                success = command.recordDispatch(r.args[0], r.args[1], r.args[2], message);
                break;
            case Op::PushDebug:
                success = command.recordPushDebugGroup(r.label, message);
                break;
            case Op::PopDebug:
                success = command.recordPopDebugGroup(message);
                break;
            case Op::Marker:
                success = command.recordInsertDebugMarker(r.label, message);
                break;
            }
            if (!success) {
                std::fprintf(stderr,
                    "RHI-PROTOTYPE-BATCH-REPLAY-FAILED: op=%u: %s\n",
                    unsigned(r.op),
                    message.c_str());
                break;
            }
        }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        if (success && passTiming_ && passTiming_->queries) {
            auto& timing = *passTiming_;
            const auto encoder = command.impl_->encoder;
            wgpuCommandEncoderResolveQuerySet(
                encoder, timing.queries, 0u, timing.count * 2u, timing.resolve, 0u);
            wgpuCommandEncoderCopyBufferToBuffer(
                encoder, timing.resolve, 0u, timing.readback, 0u, timing.byteCount());
        }
#endif
        if (success)
            success = command.finish(message);
    } catch (const std::bad_alloc&) {
        success = reject("RHI-PROTOTYPE-BATCH-CPU-BUDGET", message);
    }
    replaying_ = false;
    replayRecord_ = nullptr;
    if (!success && !failure_)
        failure_ = "RHI-PROTOTYPE-BATCH-REPLAY-FAILED";
    if (!success) {
        Receipt::release(listeners_[0].receipt);
        listeners_[0].receipt = 0;
        closeScopes(1, message);
        if (!nonblocking())
            wait(1, WebGpuErrorScopeContract::count, message);
        releaseIfDrained();
    }
    // No yield here: a browser canvas texture expires at the task boundary.
    // Submit closes the same scope transaction before the first Asyncify wait.
    return success;
}

bool WebGpuCommandBatch::submit(
    const std::shared_ptr<WebGpuNativeCommandPayload>& command, core::pmr::String& message)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (webGpuNativeDeviceLost()) {
        reject("RHI-PROTOTYPE-BATCH-DEVICE-LOST", message);
        discard();
        return false;
    }
    if (failure_ || !sealed_ || !command || !command->impl_ || !command->impl_->finished
        || command->impl_->submitted || submitted_ || !command->impl_->commandBuffer)
        return reject("RHI-PROTOTYPE-BATCH-SUBMISSION-STATE", message);
    core::CpuMemoryQuotaScope quota(quota_);
    auto& l = listeners_[0];
    if (!lossRegistration_ || !scopesOpen_ || !l.receipt)
        return reject("RHI-PROTOTYPE-BATCH-SUBMISSION-PREPARATION", message);
    if (!validateLeases(message)) {
        discard();
        return false;
    }
    if (indexRetention_) {
        if (const auto* id = indexRetention_->prepareIndexContentSubmission()) {
            reject(id, message);
            discard();
            return false;
        }
        (void)indexRetention_->markSubmitted();
    }
    callbackLease_ = command;
    submitted_ = command->impl_->submitted = true;
    completion_->accepted = true;
    if (!Receipt::invoke(queue_, command->impl_->commandBuffer)) {
        nativeUncertain_ = true;
        reject("RHI-PROTOTYPE-BATCH-QUEUE-INVOKE-UNCERTAIN", message);
    }
    if (!Receipt::bind(l.receipt)) {
        nativeUncertain_ = true;
        reject("RHI-PROTOTYPE-BATCH-QUEUE-BIND", message);
    }
    closeScopes(1, message);
    const bool success = nonblocking() ? !failure_ : wait(0, listeners_.size(), message);
    releaseIfDrained();
    return success;
#else
    (void)command;
    return reject("RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE", message);
#endif
}

void WebGpuCommandBatch::cancelPrepared() noexcept
{
    // No submit or callback binding has occurred. A thrown scope invocation
    // quarantines the exact owners and transaction until physical device loss.
    if (nativeUncertain_)
        return;
    for (auto& l : listeners_) {
        Receipt::release(l.receipt);
        l.receipt = 0;
        l.drained = true;
    }
    if (scopeClaimed_) {
        Receipt::releaseScopeTransaction(device_, this);
        scopeClaimed_ = false;
    }
    releaseIfDrained();
}

void WebGpuCommandBatch::discard() noexcept
{
    if (!submitted_ && !completion_->terminal) {
        completion_->terminal = true;
        completion_->diagnostic = "RHI-PROTOTYPE-BATCH-DISCARDED";
    }
    if (!sealed_ || submitted_ || !scopesOpen_)
        return;
    core::pmr::String message;
    Receipt::release(listeners_[0].receipt);
    listeners_[0].receipt = 0;
    closeScopes(1, message);
    // Native scope listeners keep their original ownership until genuine drain.
    releaseIfDrained();
}

void WebGpuNativeCommandPayload::discardCommandBatch() noexcept
{
    if (commandBatchPrepared())
        impl_->commandBatch->discard();
}

bool WebGpuNativeCommandPayload::preparePrototypeBatch(
    const rhi::PrototypeCommandBatchContract::Decision& decision,
    std::shared_ptr<WebGpuRhiResourceRegistry> registry,
    core::pmr::String& message,
    const std::shared_ptr<WebGpuNativeCommandPayload>& self)
{
    const auto& b = decision.budget;
    // The device factory selected this decision from its published snapshot.
    // Installation checks custody; submit checks live availability/loss.
    if (!decision.executable || decision.mode != rhi::PrototypeCommandBatchMode::Prototype
        || decision.diagnostic) {
        message = "RHI-PROTOTYPE-BATCH-DECISION-REQUIRED";
        return false;
    }
#if !defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    message = "RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE";
    return false;
#endif
    if (!impl_ || impl_->commandBatch || !registry || self.get() != this
        || !sharedOwnerMatches(self)) {
        message = "RHI-PROTOTYPE-BATCH-PREPARATION-STATE";
        return false;
    }
    try {
        auto quota = core::makeShared<core::CpuMemoryQuota>(b.maxCpuBytes);
        core::CpuMemoryQuotaScope scope(quota);
        impl_->commandBatch = core::makeUnique<WebGpuCommandBatch>(b, quota, std::move(registry));
        if (const auto* id = impl_->commandBatch->diagnostic()) {
            message = id;
            impl_->commandBatch.reset();
            return false;
        }
        impl_->commandBatch->command_ = self;
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        impl_->commandBatch->device_ = impl_->device;
        impl_->commandBatch->queue_ = impl_->queue;
#endif
        return true;
    } catch (const std::bad_alloc&) {
        message = "RHI-PROTOTYPE-BATCH-CPU-BUDGET";
        return false;
    }
}

bool WebGpuNativeCommandPayload::prepareOwnedGraphicsBatch(
    const rhi::OwnedGraphicsCommandBatchContract::Decision& decision,
    std::shared_ptr<WebGpuRhiResourceRegistry> registry,
    core::pmr::String& message,
    const std::shared_ptr<WebGpuNativeCommandPayload>& self)
{
    const auto& b = decision.budget;
    // The device factory selected this decision from its published snapshot.
    // Installation checks custody; submit checks live availability/loss.
    if (!decision.executable || decision.mode != rhi::CapabilityMode::Native
        || decision.diagnostic) {
        message = "RHI-OWNED-BATCH-DECISION-REQUIRED";
        return false;
    }
#if !defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    message = "RHI-OWNED-BATCH-NATIVE-UNAVAILABLE";
    return false;
#endif
    if (!impl_ || impl_->commandBatch || !registry || self.get() != this
        || !sharedOwnerMatches(self)) {
        message = "RHI-OWNED-BATCH-PREPARATION-STATE";
        return false;
    }
    // Reject impossible fixed storage before vector::reserve can throw a
    // platform-specific length_error (notably for 32-bit browser capacities).
    if (!WebGpuCommandBatch::fixedStorageFits(b.maxCommands, b.maxCpuBytes)) {
        message = "RHI-OWNED-BATCH-CPU-BUDGET";
        return false;
    }
    try {
        auto quota = core::makeShared<core::CpuMemoryQuota>(b.maxCpuBytes);
        core::CpuMemoryQuotaScope scope(quota);
        impl_->commandBatch = core::makeUnique<WebGpuCommandBatch>(b, quota, std::move(registry));
        if (const auto* id = impl_->commandBatch->diagnostic()) {
            message = id;
            impl_->commandBatch.reset();
            return false;
        }
        impl_->commandBatch->command_ = self;
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        impl_->commandBatch->device_ = impl_->device;
        impl_->commandBatch->queue_ = impl_->queue;
#endif
        return true;
    } catch (const std::bad_alloc&) {
        message = "RHI-OWNED-BATCH-CPU-BUDGET";
        return false;
    }
}

bool WebGpuNativeCommandPayload::prepareOwnedTransferBatch(
    const rhi::OwnedTransferCommandBatchContract::Decision& decision,
    std::shared_ptr<WebGpuRhiResourceRegistry> registry,
    core::pmr::String& message,
    const std::shared_ptr<WebGpuNativeCommandPayload>& self)
{
    const auto& b = decision.budget;
    // The device factory selected this decision from its published snapshot.
    // Installation checks custody; submit checks live availability/loss.
    if (!decision.executable || decision.mode != rhi::CapabilityMode::Native
        || decision.diagnostic) {
        message = "RHI-OWNED-TRANSFER-DECISION-REQUIRED";
        return false;
    }
#if !defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    message = "RHI-OWNED-TRANSFER-NATIVE-UNAVAILABLE";
    return false;
#endif
    if (!impl_ || impl_->commandBatch || !registry || self.get() != this
        || !sharedOwnerMatches(self)) {
        message = "RHI-OWNED-TRANSFER-PREPARATION-STATE";
        return false;
    }
    // Reject impossible fixed storage before vector::reserve can throw a
    // platform-specific length_error (notably for 32-bit browser capacities).
    if (!WebGpuCommandBatch::fixedStorageFits(b.maxCommands, b.maxCpuBytes)) {
        message = "RHI-OWNED-TRANSFER-CPU-BUDGET";
        return false;
    }
    try {
        auto quota = core::makeShared<core::CpuMemoryQuota>(b.maxCpuBytes);
        core::CpuMemoryQuotaScope scope(quota);
        impl_->commandBatch = core::makeUnique<WebGpuCommandBatch>(b, quota, std::move(registry));
        if (const auto* id = impl_->commandBatch->diagnostic()) {
            message = id;
            impl_->commandBatch.reset();
            return false;
        }
        impl_->commandBatch->command_ = self;
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        impl_->commandBatch->device_ = impl_->device;
        impl_->commandBatch->queue_ = impl_->queue;
#endif
        return true;
    } catch (const std::bad_alloc&) {
        message = "RHI-OWNED-TRANSFER-CPU-BUDGET";
        return false;
    }
}

bool WebGpuNativeCommandPayload::passBoundaryTimingSupported() const noexcept
{
    return impl_ && impl_->stats && impl_->stats->passTiming && impl_->commandBatch
        && impl_->commandBatch->owned() && impl_->commandBatch->graphics()
        && impl_->commandBatch->capturing() && !webGpuNativeDeviceLost();
}

bool WebGpuNativeCommandPayload::commandBatchPrepared() const noexcept
{
    return impl_ && impl_->commandBatch;
}

bool WebGpuNativeCommandPayload::commandBatchSubmitted() const noexcept
{
    return commandBatchPrepared() && impl_->submitted;
}

std::shared_ptr<const rhi::GpuCompletion> WebGpuNativeCommandPayload::commandBatchCompletion() const
{
    return commandBatchPrepared() ? impl_->commandBatch->completion() : nullptr;
}

bool WebGpuNativeCommandPayload::submitCommandBatch(
    const std::shared_ptr<WebGpuNativeCommandPayload>& self,
    const std::shared_ptr<WebGpuNativeCommandStats>& stats,
    core::pmr::String& message)
{
    if (!commandBatchPrepared() || self.get() != this || !sharedOwnerMatches(self)
        || impl_->stats != stats) {
        message = "RHI-PROTOTYPE-BATCH-SUBMISSION-OWNER";
        return false;
    }
    return impl_->commandBatch->submit(self, message);
}

bool WebGpuNativeCommandPayload::recordPushDebugGroup(
    std::string_view label, core::pmr::String& diagnostic)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::PushDebug,
            [&](auto& r) {
                r.label = label;
                return true;
            },
            diagnostic);
    }
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostic = id;
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->encoder) {
        diagnostic = "RHI-PROTOTYPE-BATCH-MARKER-ENCODER";
        return false;
    }
    if (impl_->renderPass)
        wgpuRenderPassEncoderPushDebugGroup(impl_->renderPass, webGpuNativeStringView(label));
    else if (impl_->computePass)
        wgpuComputePassEncoderPushDebugGroup(impl_->computePass, webGpuNativeStringView(label));
    else
        wgpuCommandEncoderPushDebugGroup(impl_->encoder, webGpuNativeStringView(label));
#endif
    return true;
}

bool WebGpuNativeCommandPayload::recordPopDebugGroup(core::pmr::String& diagnostic)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::PopDebug,
            [&](auto& r) {
                return true;
            },
            diagnostic);
    }
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostic = id;
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->encoder) {
        diagnostic = "RHI-PROTOTYPE-BATCH-MARKER-ENCODER";
        return false;
    }
    if (impl_->renderPass)
        wgpuRenderPassEncoderPopDebugGroup(impl_->renderPass);
    else if (impl_->computePass)
        wgpuComputePassEncoderPopDebugGroup(impl_->computePass);
    else
        wgpuCommandEncoderPopDebugGroup(impl_->encoder);
#endif
    return true;
}

bool WebGpuNativeCommandPayload::recordInsertDebugMarker(
    std::string_view label, core::pmr::String& diagnostic)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()) {
        auto& b = *impl_->commandBatch;
        return b.capture(
            WebGpuCommandBatch::Op::Marker,
            [&](auto& r) {
                r.label = label;
                return true;
            },
            diagnostic);
    }
    if (const auto* id = restrictedRecordingDiagnostic()) {
        diagnostic = id;
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_ || !impl_->encoder) {
        diagnostic = "RHI-PROTOTYPE-BATCH-MARKER-ENCODER";
        return false;
    }
    if (impl_->renderPass)
        wgpuRenderPassEncoderInsertDebugMarker(impl_->renderPass, webGpuNativeStringView(label));
    else if (impl_->computePass)
        wgpuComputePassEncoderInsertDebugMarker(impl_->computePass, webGpuNativeStringView(label));
    else
        wgpuCommandEncoderInsertDebugMarker(impl_->encoder, webGpuNativeStringView(label));
#endif
    return true;
}
} // namespace arp::rhi_webgpu

// Webgpu native transfer commands
namespace arp::rhi_webgpu {

namespace {

#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
class WebGpuOrdinaryTransferRecording final {
public:
    explicit WebGpuOrdinaryTransferRecording(WebGpuNativeCommandPayload::Impl& impl) : impl_(impl)
    {}

    const char* preflight(rhi::GpuResourceId source, rhi::GpuResourceId destination) noexcept
    {
        if (!impl_.ordinaryTransfer || impl_.ordinaryUnsupported || impl_.finished
            || impl_.submitted || !impl_.encoder || !impl_.transferCompletion)
            return "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
        auto& callback = *impl_.transferCompletion;
        if (webGpuNativeDeviceLost() || !callback.owner->ordinaryTransfers.accepting())
            return "RHI-WEBGPU-TRANSFER-COMPLETION-CLOSED";
        root_ = callback.owner->ordinaryTransfers.get(callback.ticket);
        if (!root_
            || root_->storage().state() != rhi::common::CommandRetentionStorage::State::Recording)
            return "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
        if (!root_->matches()) {
            impl_.ordinaryUnsupported = true;
            return "RHI-WEBGPU-TRANSFER-IDENTITY-CHANGED";
        }
        source_ = root_->find(source);
        destination_ = root_->find(destination);
        if (!source_ || !destination_)
            return "RHI-WEBGPU-TRANSFER-RESOURCE-NOT-PREPARED";
        if (source == destination)
            return "RHI-WEBGPU-TRANSFER-SELF-COPY-UNSUPPORTED";
        if (destination_->writeSeal && destination_->writeSeal->transferWritesSealed())
            return "RHI-BUFFER-GPU-WRITES-SEALED";
        return nullptr;
    }

    const auto& source() const noexcept { return *source_; }

    const auto& destination() const noexcept { return *destination_; }

    template <class Desc, class NativeCall>
    bool execute(const Desc& incoming, NativeCall&& nativeCall, core::pmr::String& diagnostic)
    {
        Desc frozen;
        core::OrderedSpanCursor::Ticket ticket;
        if (impl_.frozenTransferUsage) {
            const char* id = nullptr;
            ticket = impl_.frozenTransferUsage->preflight(*root_, incoming, frozen, id);
            if (!ticket) {
                diagnostic = id;
                if (impl_.frozenTransferUsage->validate())
                    impl_.ordinaryUnsupported = true;
                return false;
            }
        }

        class DispatchScope final {
        public:
            explicit DispatchScope(bool& dispatch) : dispatch_(dispatch) { dispatch_ = true; }

            ~DispatchScope() { dispatch_ = false; }

        private:
            bool& dispatch_;
        } scope(impl_.ordinaryTransferDispatch);

        const bool recorded = nativeCall(impl_.frozenTransferUsage ? frozen : incoming);
        if (impl_.frozenTransferUsage) {
            const char* id = nullptr;
            if (!recorded || !impl_.frozenTransferUsage->commit(ticket, id)) {
                impl_.frozenTransferUsage->abort();
                impl_.ordinaryUnsupported = true;
                if (id)
                    diagnostic = id;
                return false;
            }
        }
        return recorded;
    }

private:
    WebGpuNativeCommandPayload::Impl& impl_;
    WebGpuOrdinaryTransferRetention* root_ = nullptr;
    const WebGpuTransferResourceObservation* source_ = nullptr;
    const WebGpuTransferResourceObservation* destination_ = nullptr;
};

void webgpuNativeTransferCommandsRecordCommand(
    const std::shared_ptr<WebGpuNativeCommandStats>& stats)
{
    if (stats) {
        ++stats->nativeCommandRecordCount;
    }
}

#endif

} // namespace

bool WebGpuNativeCommandPayload::recordRegisteredTransfer(
    const rhi::BufferCopyDesc& desc, core::pmr::String& diagnostic)
{
    if (const auto* id = preparedRecordingDiagnostic()) {
        diagnostic = id;
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_) {
        diagnostic = "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
        return false;
    }
    WebGpuOrdinaryTransferRecording recording(*impl_);
    if (const auto* id = recording.preflight(desc.sourceBuffer, desc.destinationBuffer)) {
        diagnostic = id;
        return false;
    }
    const auto& source = recording.source();
    const auto& destination = recording.destination();
    if (const auto* id = WebGpuTransferCopyValidation::validate(source, destination, desc)) {
        diagnostic = id;
        return false;
    }
    diagnostic.clear();
    return recording.execute(
        desc,
        [&](const rhi::BufferCopyDesc& original) {
            return recordBufferCopy(*source.buffer, *destination.buffer, original, diagnostic);
        },
        diagnostic);
#else
    (void)desc;
    diagnostic = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordRegisteredTransfer(
    const rhi::BufferToTextureCopyDesc& desc, core::pmr::String& diagnostic)
{
    if (const auto* id = preparedRecordingDiagnostic()) {
        diagnostic = id;
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_) {
        diagnostic = "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
        return false;
    }
    WebGpuOrdinaryTransferRecording recording(*impl_);
    if (const auto* id = recording.preflight(desc.sourceBuffer, desc.destinationTexture)) {
        diagnostic = id;
        return false;
    }
    const auto& source = recording.source();
    const auto& destination = recording.destination();
    if (const auto* id = WebGpuTransferCopyValidation::validate(source, destination, desc)) {
        diagnostic = id;
        return false;
    }
    diagnostic.clear();
    return recording.execute(
        desc,
        [&](const rhi::BufferToTextureCopyDesc& original) {
            return recordBufferToTextureCopy(
                *source.buffer, *destination.texture, original, diagnostic);
        },
        diagnostic);
#else
    (void)desc;
    diagnostic = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordRegisteredTransfer(
    const rhi::TextureToBufferCopyDesc& desc, core::pmr::String& diagnostic)
{
    if (const auto* id = preparedRecordingDiagnostic()) {
        diagnostic = id;
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_) {
        diagnostic = "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
        return false;
    }
    WebGpuOrdinaryTransferRecording recording(*impl_);
    if (const auto* id = recording.preflight(desc.sourceTexture, desc.destinationBuffer)) {
        diagnostic = id;
        return false;
    }
    const auto& source = recording.source();
    const auto& destination = recording.destination();
    if (const auto* id = WebGpuTransferCopyValidation::validate(source, destination, desc)) {
        diagnostic = id;
        return false;
    }
    diagnostic.clear();
    return recording.execute(
        desc,
        [&](const rhi::TextureToBufferCopyDesc& original) {
            return recordTextureToBufferCopy(
                *source.texture, *destination.buffer, original, diagnostic);
        },
        diagnostic);
#else
    (void)desc;
    diagnostic = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordRegisteredTransfer(
    const rhi::TextureToTextureCopyDesc& desc, core::pmr::String& diagnostic)
{
    if (const auto* id = preparedRecordingDiagnostic()) {
        diagnostic = id;
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_) {
        diagnostic = "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
        return false;
    }
    WebGpuOrdinaryTransferRecording recording(*impl_);
    if (const auto* id = recording.preflight(desc.sourceTexture, desc.destinationTexture)) {
        diagnostic = id;
        return false;
    }
    const auto& source = recording.source();
    const auto& destination = recording.destination();
    if (const auto* id = WebGpuTransferCopyValidation::validate(source, destination, desc)) {
        diagnostic = id;
        return false;
    }
    diagnostic.clear();
    return recording.execute(
        desc,
        [&](const rhi::TextureToTextureCopyDesc& original) {
            return recordTextureToTextureCopy(
                *source.texture, *destination.texture, original, diagnostic);
        },
        diagnostic);
#else
    (void)desc;
    diagnostic = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordBufferCopy(const WebGpuNativeBufferPayload& source,
    const WebGpuNativeBufferPayload& destination,
    const rhi::BufferCopyDesc& desc,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->commandBatch && impl_->commandBatch->capturing()
        && impl_->commandBatch->bufferCopies())
        return impl_->commandBatch->copy(source, destination, desc, diagnostics);
    if (const auto* id = preparedRecordingDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (ordinaryTransferOnly()
        && (!impl_->ordinaryTransferDispatch || impl_->finished || impl_->submitted)) {
        diagnostics = "RHI-WEBGPU-TRANSFER-UNSUPPORTED-COMMAND";
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_) {
        diagnostics = "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
        return false;
    }
    const char* copyDiagnostic = nullptr;
    if (!WebGpuNativeTransferCopyLowering::emit(
            impl_->encoder, source, destination, desc, copyDiagnostic)) {
        diagnostics = copyDiagnostic;
        return false;
    }
    webgpuNativeTransferCommandsRecordCommand(impl_->stats);
    if (impl_->stats)
        ++impl_->stats->nativeBufferCopyRecordCount;
    return true;
#else
    (void)source;
    (void)destination;
    (void)desc;
    diagnostics = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordBufferToTextureCopy(const WebGpuNativeBufferPayload& source,
    const WebGpuNativeTexturePayload& destination,
    const rhi::BufferToTextureCopyDesc& desc,
    std::pmr::string& diagnostics)
{
    if (const auto* id = destination.ordinaryContentAccessDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (const auto* id = preparedRecordingDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (ordinaryTransferOnly()
        && (!impl_->ordinaryTransferDispatch || impl_->finished || impl_->submitted)) {
        diagnostics = "RHI-WEBGPU-TRANSFER-UNSUPPORTED-COMMAND";
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_) {
        diagnostics = "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
        return false;
    }
    const char* copyDiagnostic = nullptr;
    if (!WebGpuNativeTransferCopyLowering::emit(
            impl_->encoder, source, destination, desc, copyDiagnostic)) {
        diagnostics = copyDiagnostic;
        return false;
    }
    webgpuNativeTransferCommandsRecordCommand(impl_->stats);
    if (impl_->stats)
        ++impl_->stats->nativeBufferToTextureCopyRecordCount;
    return true;
#else
    (void)source;
    (void)destination;
    (void)desc;
    diagnostics = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::owningTextureUpload() const noexcept
{
    return impl_ && impl_->commandBatch
        && impl_->commandBatch->domain() == WebGpuCommandBatch::Domain::TextureUpload;
}

bool WebGpuNativeCommandPayload::recordOwnedTextureUpload(
    const WebGpuNativeTexturePayload& destination,
    const rhi::UploadTextureDesc& desc,
    std::shared_ptr<WebGpuRhiStagingUploadPool> pool,
    core::pmr::String& diagnostics)
{
    if (!owningTextureUpload() || !impl_->commandBatch->capturing()) {
        diagnostics = "RHI-PROTOTYPE-TEXTURE-UPLOAD-DOMAIN";
        return false;
    }
    return impl_->commandBatch->upload(destination, desc, std::move(pool), diagnostics);
}

bool WebGpuNativeCommandPayload::recordMappedTextureUpload(const WebGpuNativeBufferPayload& source,
    const WebGpuNativeTexturePayload& destination,
    const rhi::UploadTextureDesc& desc,
    core::pmr::String& diagnostics)
{
    if (!owningTextureUpload() || !impl_->commandBatch->replaying()) {
        diagnostics = "RHI-PROTOTYPE-TEXTURE-UPLOAD-DOMAIN";
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE) && defined(WGPU_TEXEL_COPY_BUFFER_INFO_INIT)
    if (!impl_->encoder || !source.buffer || !destination.texture) {
        diagnostics = "RHI-PROTOTYPE-TEXTURE-UPLOAD-NATIVE";
        return false;
    }
    auto buffer = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    buffer.buffer = source.buffer;
    buffer.layout.offset = 0u;
    buffer.layout.bytesPerRow = desc.bytesPerRow;
    buffer.layout.rowsPerImage = desc.rowsPerImage;
    auto texture = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    texture.texture = destination.texture;
    texture.mipLevel = desc.subresources.baseMipLevel;
    texture.origin = {
        desc.destinationOffset.width, desc.destinationOffset.height, desc.destinationOffset.depth};
    texture.aspect = WGPUTextureAspect_All;
    const WGPUExtent3D extent{desc.extent.width, desc.extent.height, desc.extent.depth};
    wgpuCommandEncoderCopyBufferToTexture(impl_->encoder, &buffer, &texture, &extent);
    webgpuNativeTransferCommandsRecordCommand(impl_->stats);
    if (impl_->stats)
        ++impl_->stats->nativeBufferToTextureCopyRecordCount;
    return true;
#else
    diagnostics = "RHI-PROTOTYPE-TEXTURE-UPLOAD-NATIVE";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordTextureUpload(const WebGpuNativeTexturePayload& destination,
    const rhi::UploadTextureDesc& desc,
    std::pmr::string& diagnostics)
{
    if (const auto* id = destination.ordinaryContentAccessDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (const auto* id = preparedRecordingDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (ordinaryTransferOnly()
        && (!impl_->ordinaryTransferDispatch || impl_->finished || impl_->submitted)) {
        diagnostics = "RHI-WEBGPU-TRANSFER-UNSUPPORTED-COMMAND";
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE) && defined(WGPU_TEXEL_COPY_BUFFER_INFO_INIT)
    if (!impl_ || !impl_->device || !impl_->encoder || !destination.texture || !desc.pixelData
        || desc.pixelDataSize == 0
        || !WebGpuNativeTransferCopyLowering::validCopyExtent(desc.extent) || desc.bytesPerRow == 0
        || desc.rowsPerImage == 0) {
        diagnostics = "WebGPU RHI texture upload requires native encoder, texture, pixels, extent "
                      "and row pitch";
        return false;
    }
    // queue.writeTexture consumes the supplied data directly. Its row pitch
    // follows the source layout; the 256-byte rule applies to buffer copies.
    const auto queueBytesPerRow = static_cast<std::uint64_t>(desc.bytesPerRow);
    if (const auto* id = WebGpuNativeTransferCopyLowering::textureDiagnostic(
            destination, desc.subresources, desc.extent)) {
        diagnostics = id;
        return false;
    }
    // rowsPerImage is expressed in texel rows for the RHI/WebGPU copy
    // contract. A BC texture source, however, contains one physical row per
    // block row. Do not multiply the required source size by the block
    // height: a 1024x1024 BC7 mip has 256 rows of blocks, not 1024 rows.
    const auto blockExtent = rhi::blockExtent(desc.format);
    const auto sourceRowsPerImage = rhi::isBlockCompressed(desc.format)
        ? rhi::blocksForExtent(desc.extent.height, blockExtent)
        : desc.extent.height;
    const auto sliceCount = WebGpuNativeTransferCopyLowering::nativeCopySliceCount(
        destination, desc.subresources, desc.extent);
    const auto rowsPerImage = static_cast<std::uint64_t>(desc.rowsPerImage);
    const auto sourceRows = static_cast<std::uint64_t>(sourceRowsPerImage);
    const auto sliceCount64 = static_cast<std::uint64_t>(sliceCount);
    if (sliceCount64 == 0u || rowsPerImage == 0u || sourceRows == 0u
        || rowsPerImage > UINT64_MAX / sliceCount64) {
        diagnostics = "WebGPU RHI texture upload byte range is invalid";
        return false;
    }
    const auto uploadRows = rowsPerImage * sliceCount64;
    if ((sliceCount64 > 1u && rowsPerImage > UINT64_MAX / (sliceCount64 - 1u))
        || (sliceCount64 > 1u && rowsPerImage * (sliceCount64 - 1u) > UINT64_MAX - sourceRows)) {
        diagnostics = "WebGPU RHI texture upload byte range is invalid";
        return false;
    }
    const auto sourceRowsBeforeLast = rowsPerImage * (sliceCount64 - 1u);
    const auto sourceLastRow = sourceRowsBeforeLast + sourceRows;
    if (static_cast<std::uint64_t>(desc.bytesPerRow) > UINT64_MAX / sourceLastRow
        || queueBytesPerRow > UINT64_MAX / uploadRows) {
        diagnostics = "WebGPU RHI texture upload byte range is invalid";
        return false;
    }
    const auto sourceLastByte = static_cast<std::uint64_t>(desc.bytesPerRow) * sourceLastRow;
    const auto uploadBytes = queueBytesPerRow * uploadRows;
    if (uploadBytes == 0 || uploadBytes > UINT32_MAX || sourceLastByte > desc.pixelDataSize) {
        diagnostics = "WebGPU RHI texture upload byte range is invalid";
        return false;
    }
    const auto effectiveMipLevel =
        desc.mipLevel != 0 ? desc.mipLevel : desc.subresources.baseMipLevel;
    const auto effectiveArrayLayer =
        desc.arrayLayer != 0 ? desc.arrayLayer : desc.subresources.baseArrayLayer;
    auto destinationInfo = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    destinationInfo.texture = destination.texture;
    destinationInfo.mipLevel = effectiveMipLevel;
    destinationInfo.origin = {
        desc.destinationOffset.width,
        desc.destinationOffset.height,
        desc.destinationOffset.depth
            + (destination.dimension == WGPUTextureDimension_2D ? effectiveArrayLayer : 0u),
    };
    destinationInfo.aspect =
        WebGpuNativeTransferCopyLowering::nativeTextureAspect(desc.subresources.aspect);
    // WebGPU validates compressed copy extents in physical block units. The
    // RHI upload contract remains expressed in logical texels, so a tail mip
    // such as 2x2 or 1x1 must be rounded up to one complete 4x4 BC block at
    // the native boundary. The staging row/slice pitch already describes the
    // corresponding block footprint.
    WGPUExtent3D extent = WebGpuNativeTransferCopyLowering::nativeCopyExtent(
        destination, desc.subresources, desc.extent);
    if (rhi::isBlockCompressed(desc.format)) {
        const auto blockExtent = rhi::blockExtent(desc.format);
        if (blockExtent == 0u) {
            diagnostics = "WebGPU RHI compressed texture upload has no block extent";
            return false;
        }
        extent.width = ((extent.width + blockExtent - 1u) / blockExtent) * blockExtent;
        extent.height = ((extent.height + blockExtent - 1u) / blockExtent) * blockExtent;
    }
    // Queue writes copy the caller-owned bytes immediately into WebGPU's
    // queue. This avoids creating one mapped native staging buffer per
    // texture and keeps large startup batches out of the command encoder's
    // bounded transfer pool.
    auto dataLayout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    dataLayout.bytesPerRow = queueBytesPerRow;
    dataLayout.rowsPerImage = desc.rowsPerImage;
#if defined(__EMSCRIPTEN__)
    if (!writeWebGpuTextureFixed(reinterpret_cast<std::uintptr_t>(impl_->queue),
            reinterpret_cast<std::uintptr_t>(destination.texture),
            reinterpret_cast<std::uintptr_t>(desc.pixelData),
            desc.pixelDataSize,
            destinationInfo.mipLevel,
            destinationInfo.origin.x,
            destinationInfo.origin.y,
            destinationInfo.origin.z,
            static_cast<std::uint32_t>(destinationInfo.aspect),
            static_cast<std::uint32_t>(dataLayout.bytesPerRow),
            static_cast<std::uint32_t>(dataLayout.rowsPerImage),
            extent.width,
            extent.height,
            extent.depthOrArrayLayers)) {
        diagnostics = "RHI-WEBGPU-TEXTURE-QUEUE-WRITE-FAILED";
        return false;
    }
#else
    wgpuQueueWriteTexture(
        impl_->queue, &destinationInfo, desc.pixelData, desc.pixelDataSize, &dataLayout, &extent);
#endif
    webgpuNativeTransferCommandsRecordCommand(impl_->stats);
    if (impl_->stats)
        ++impl_->stats->nativeBufferToTextureCopyRecordCount;
    return true;
#else
    (void)destination;
    (void)desc;
    diagnostics = "WebGPU RHI texture upload requires texel-copy API support";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordTextureToBufferCopy(const WebGpuNativeTexturePayload& source,
    const WebGpuNativeBufferPayload& destination,
    const rhi::TextureToBufferCopyDesc& desc,
    std::pmr::string& diagnostics)
{
    if (const auto* id = source.ordinaryContentAccessDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (const auto* id = preparedRecordingDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (ordinaryTransferOnly()
        && (!impl_->ordinaryTransferDispatch || impl_->finished || impl_->submitted)) {
        diagnostics = "RHI-WEBGPU-TRANSFER-UNSUPPORTED-COMMAND";
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_) {
        diagnostics = "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
        return false;
    }
    const char* copyDiagnostic = nullptr;
    if (!WebGpuNativeTransferCopyLowering::emit(
            impl_->encoder, source, destination, desc, copyDiagnostic)) {
        diagnostics = copyDiagnostic;
        return false;
    }
    webgpuNativeTransferCommandsRecordCommand(impl_->stats);
    if (impl_->stats)
        ++impl_->stats->nativeTextureToBufferCopyRecordCount;
    return true;
#else
    (void)source;
    (void)destination;
    (void)desc;
    diagnostics = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
    return false;
#endif
}

bool WebGpuNativeCommandPayload::recordTextureToTextureCopy(
    const WebGpuNativeTexturePayload& source,
    const WebGpuNativeTexturePayload& destination,
    const rhi::TextureToTextureCopyDesc& desc,
    std::pmr::string& diagnostics)
{
    if (const auto* id = source.ordinaryContentAccessDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (const auto* id = destination.ordinaryContentAccessDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (const auto* id = preparedRecordingDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (ordinaryTransferOnly()
        && (!impl_->ordinaryTransferDispatch || impl_->finished || impl_->submitted)) {
        diagnostics = "RHI-WEBGPU-TRANSFER-UNSUPPORTED-COMMAND";
        return false;
    }
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!impl_) {
        diagnostics = "RHI-WEBGPU-TRANSFER-RECORDING-CLOSED";
        return false;
    }
    const char* copyDiagnostic = nullptr;
    if (!WebGpuNativeTransferCopyLowering::emit(
            impl_->encoder, source, destination, desc, copyDiagnostic)) {
        diagnostics = copyDiagnostic;
        return false;
    }
    webgpuNativeTransferCommandsRecordCommand(impl_->stats);
    if (impl_->stats)
        ++impl_->stats->nativeTextureCopyRecordCount;
    return true;
#else
    (void)source;
    (void)destination;
    (void)desc;
    diagnostics = "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
    return false;
#endif
}

const char* WebGpuTransferResourceObservation::capture(
    rhi::GpuResourceId resourceId, const WebGpuRhiRegisteredResource& resource) noexcept
{
    if (buffer || texture)
        return "RHI-WEBGPU-TRANSFER-OBSERVATION-ALREADY-CAPTURED";
    const bool isBuffer = resource.kind == rhi::DescriptorResourceKind::Buffer && resource.buffer
        && !resource.texture && !resource.textureView && !resource.sampler;
    const bool isTexture = resource.kind == rhi::DescriptorResourceKind::TextureView
        && resource.textureObject && resource.texture && !resource.buffer && !resource.textureView
        && !resource.sampler;
    if (!isBuffer && !isTexture)
        return "RHI-WEBGPU-TRANSFER-NATIVE-OWNER-MISSING";
    if ((isBuffer
            && (!resource.buffer->sharedOwnerMatches(resource.buffer)
                || resource.buffer->creationState() != resource.bufferDesc.initialState))
        || (isTexture
            && (!resource.texture->sharedOwnerMatches(resource.texture)
                || resource.texture->creationState() != resource.textureDesc.initialState)))
        return "RHI-WEBGPU-TRANSFER-ORIGINAL-STATE-OWNER";
    const auto& allocation = resource.allocationOwner;
    if (!allocation || !resource.allocationBytes)
        return "RHI-WEBGPU-TRANSFER-ALLOCATION-OWNER-MISSING";
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    const auto currentAllocation = isBuffer ? resource.buffer->allocationReleaseToken
                                            : resource.texture->allocationReleaseToken;
    const auto currentObject = isBuffer
        ? reinterpret_cast<std::uintptr_t>(resource.buffer->buffer)
        : reinterpret_cast<std::uintptr_t>(resource.texture->texture);
    const auto currentDevice = isBuffer
        ? reinterpret_cast<std::uintptr_t>(resource.buffer->ownerDevice)
        : reinterpret_cast<std::uintptr_t>(resource.texture->ownerDevice);
    if (!core::SharedOwnerProjection::sameOwner(allocation, currentAllocation)
        || resource.registeredNativeObject != currentObject
        || resource.registeredNativeDevice != currentDevice)
        return "RHI-WEBGPU-TRANSFER-REGISTERED-IDENTITY-CHANGED";
    if (isBuffer
        && (!resource.buffer->buffer || !resource.buffer->ownerDevice
            || resource.buffer->sizeBytes != resource.bufferDesc.sizeBytes))
        return "RHI-WEBGPU-TRANSFER-NATIVE-FACTS-MISMATCH";
    if (isTexture
        && (!resource.texture->texture || !resource.texture->ownerDevice
            || resource.texture->browserSurfaceTexture))
        return "RHI-WEBGPU-TRANSFER-NATIVE-FACTS-MISMATCH";
    if (isBuffer) {
        auto seal = resource.gpuWriteSeal.lock();
        if (!seal)
            return "RHI-WEBGPU-TRANSFER-WRITE-SEAL-MISSING";
        writeSeal = std::move(seal);
        buffer = resource.buffer;
        bufferDesc.sizeBytes = resource.bufferDesc.sizeBytes;
        bufferDesc.usage = resource.bufferDesc.usage;
        bufferDesc.memory = resource.bufferDesc.memory;
        bufferDesc.initialState = resource.bufferDesc.initialState;
        nativeBuffer_ = buffer->buffer;
        device_ = buffer->ownerDevice;
    } else {
        texture = resource.texture;
        textureDesc.extent = resource.textureDesc.extent;
        textureDesc.format = resource.textureDesc.format;
        textureDesc.usage = resource.textureDesc.usage;
        textureDesc.memory = resource.textureDesc.memory;
        textureDesc.initialState = resource.textureDesc.initialState;
        textureDesc.mipLevelCount = resource.textureDesc.mipLevelCount;
        textureDesc.arrayLayerCount = resource.textureDesc.arrayLayerCount;
        textureDesc.sampleCount = resource.textureDesc.sampleCount;
        textureDesc.cubeCompatible = resource.textureDesc.cubeCompatible;
        nativeTexture_ = texture->texture;
        device_ = texture->ownerDevice;
    }
    allocation_ = allocation;
    allocationBytes = resource.allocationBytes;
    id = resourceId;
    if (!matches())
        return "RHI-WEBGPU-TRANSFER-NATIVE-FACTS-MISMATCH";
    return nullptr;
#else
    (void)resourceId;
    return "RHI-WEBGPU-TRANSFER-NATIVE-UNAVAILABLE";
#endif
}

bool WebGpuTransferResourceObservation::sameOwnersAndLayout(
    const WebGpuTransferResourceObservation& other) const noexcept
{
    if (id != other.id || allocationBytes != other.allocationBytes
        || ownerCount() != other.ownerCount()
        || !core::SharedOwnerProjection::sameOwner(buffer, other.buffer)
        || !core::SharedOwnerProjection::sameOwner(texture, other.texture)
        || !core::SharedOwnerProjection::sameOwner(writeSeal, other.writeSeal)
        || !core::SharedOwnerProjection::sameOwner(allocation_, other.allocation_))
        return false;
    if (buffer)
        return bufferDesc.sizeBytes == other.bufferDesc.sizeBytes
            && bufferDesc.usage == other.bufferDesc.usage
            && bufferDesc.memory == other.bufferDesc.memory
            && bufferDesc.initialState == other.bufferDesc.initialState;
    return rhi::semantics::TextureUploadDestinationLayout::capture(textureDesc)
        .matches(other.textureDesc);
}

bool WebGpuTransferResourceObservation::matches() const noexcept
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (buffer)
        return !texture && writeSeal && buffer->sharedOwnerMatches(buffer)
            && buffer->creationState() == bufferDesc.initialState && buffer->buffer == nativeBuffer_
            && buffer->ownerDevice == device_ && buffer->sizeBytes == bufferDesc.sizeBytes
            && core::SharedOwnerProjection::sameOwner(allocation_, buffer->allocationReleaseToken);
    return texture && texture->sharedOwnerMatches(texture)
        && texture->creationState() == textureDesc.initialState && !texture->browserSurfaceTexture
        && texture->texture == nativeTexture_ && texture->ownerDevice == device_
        && texture->rhiFormat == textureDesc.format
        && texture->extent.width == textureDesc.extent.width
        && texture->extent.height == textureDesc.extent.height
        && texture->extent.depth == textureDesc.extent.depth
        && texture->mipLevelCount == textureDesc.mipLevelCount
        && texture->arrayLayerCount == textureDesc.arrayLayerCount
        && texture->sampleCount == textureDesc.sampleCount
        && texture->dimension
        == (textureDesc.extent.depth > 1u ? WGPUTextureDimension_3D : WGPUTextureDimension_2D)
        && core::SharedOwnerProjection::sameOwner(allocation_, texture->allocationReleaseToken);
#else
    return false;
#endif
}

const char* WebGpuOrdinaryResourceObservation::capture(rhi::GpuResourceId resourceId,
    const WebGpuRhiRegisteredResource& resource,
    const WebGpuRhiRegisteredResource* parent) noexcept
{
    if (id_.isValid())
        return "RHI-WEBGPU-ORDINARY-RESOURCE-ALREADY-CAPTURED";
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (resource.kind == rhi::DescriptorResourceKind::Buffer) {
        if (!resource.buffer || !resource.buffer->sharedOwnerMatches(resource.buffer))
            return "RHI-WEBGPU-ORDINARY-RESOURCE-ORIGINAL-OWNER";
        if (const auto* id = backing_.capture(resourceId, resource))
            return id;
        device_ = backing_.buffer->ownerDevice;
    } else if (resource.kind == rhi::DescriptorResourceKind::TextureView
        && !resource.textureObject) {
        if (!parent || !parent->textureObject || !parent->texture || !resource.textureView
            || !parent->texture->sharedOwnerMatches(parent->texture)
            || !resource.textureView->sharedOwnerMatches(resource.textureView)
            || !core::SharedOwnerProjection::sameOwner(resource.parentTextureOwner, parent->texture)
            || !core::SharedOwnerProjection::sameOwner(
                resource.textureView->parentTexture, parent->texture)
            || !core::SharedOwnerProjection::sameOwner(
                resource.allocationOwner, parent->allocationOwner)
            || resource.allocationBytes != parent->allocationBytes)
            return "RHI-WEBGPU-ORDINARY-RESOURCE-ORIGINAL-PARENT";
        if (!resource.textureView->view
            || !resource.textureView->matchesDescription(resource.textureViewDesc)
            || resource.registeredNativeObject
                != reinterpret_cast<std::uintptr_t>(resource.textureView->view)
            || resource.registeredNativeDevice
                != reinterpret_cast<std::uintptr_t>(parent->texture->ownerDevice))
            return "RHI-WEBGPU-ORDINARY-RESOURCE-REGISTERED-IDENTITY-CHANGED";
        if (const auto* id = backing_.capture(resource.parentTexture, *parent))
            return id;
        viewDesc_.format = resource.textureViewDesc.format;
        viewDesc_.usage = resource.textureViewDesc.usage;
        viewDesc_.dimension = resource.textureViewDesc.dimension;
        viewDesc_.baseMipLevel = resource.textureViewDesc.baseMipLevel;
        viewDesc_.mipLevelCount = resource.textureViewDesc.mipLevelCount;
        viewDesc_.baseArrayLayer = resource.textureViewDesc.baseArrayLayer;
        viewDesc_.arrayLayerCount = resource.textureViewDesc.arrayLayerCount;
        viewDesc_.aspect = resource.textureViewDesc.aspect;
        view_ = resource.textureView;
        nativeView_ = view_->view;
        device_ = backing_.texture->ownerDevice;
    } else if (resource.kind == rhi::DescriptorResourceKind::Sampler && resource.sampler) {
        if (!resource.sampler->sharedOwnerMatches(resource.sampler))
            return "RHI-WEBGPU-ORDINARY-RESOURCE-ORIGINAL-OWNER";
        if (!resource.sampler->sampler || !resource.sampler->ownerDevice
            || resource.registeredNativeObject
                != reinterpret_cast<std::uintptr_t>(resource.sampler->sampler)
            || resource.registeredNativeDevice
                != reinterpret_cast<std::uintptr_t>(resource.sampler->ownerDevice))
            return "RHI-WEBGPU-ORDINARY-RESOURCE-REGISTERED-IDENTITY-CHANGED";
        sampler_ = resource.sampler;
        nativeSampler_ = sampler_->sampler;
        device_ = sampler_->ownerDevice;
    } else
        return "RHI-WEBGPU-ORDINARY-RESOURCE-KIND-UNSUPPORTED";
    if (!device_)
        return "RHI-WEBGPU-ORDINARY-RESOURCE-DEVICE-MISSING";
    id_ = resourceId;
    return nullptr;
#else
    (void)resourceId;
    (void)resource;
    (void)parent;
    return "RHI-WEBGPU-ORDINARY-RESOURCE-NATIVE-UNAVAILABLE";
#endif
}

bool WebGpuOrdinaryResourceObservation::matches() const noexcept
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!id_.isValid() || !device_)
        return false;
    if (sampler_)
        return sampler_->sampler == nativeSampler_ && sampler_->ownerDevice == device_;
    if (!backing_.matches())
        return false;
    if (!view_)
        return backing_.buffer && backing_.buffer->ownerDevice == device_;
    return view_->view == nativeView_ && backing_.texture->ownerDevice == device_
        && core::SharedOwnerProjection::sameOwner(view_->parentTexture, backing_.texture)
        && view_->matchesDescription(viewDesc_);
#else
    return false;
#endif
}

} // namespace arp::rhi_webgpu
