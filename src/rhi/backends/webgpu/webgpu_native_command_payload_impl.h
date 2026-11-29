#pragma once
#include "core/container/array_view.h"
#include "core/memory/cpu_allocator.h"
#include "core/runtime/completion_retention_pool.h"
#include "rhi/backends/webgpu/webgpu_command_batch.h"
#include "rhi/backends/webgpu/webgpu_command_inputs.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/backends/webgpu/webgpu_query_pool.h"
#include "rhi/backends/webgpu/webgpu_transfer_retention.h"

#include <array>
#include <atomic>
#include <memory>
#include <optional>

namespace arp::rhi_webgpu {

struct WebGpuProducerCompletionOwner {
    explicit WebGpuProducerCompletionOwner(std::uint32_t transferCapacity)
        : ordinaryTransfers(transferCapacity)
    {}

    ~WebGpuProducerCompletionOwner();
    core::runtime::CompletionRetentionPool<WebGpuOrdinaryTransferRetention> ordinaryTransfers;
    std::shared_ptr<core::CpuMemoryQuota> transferPreparationQuota;
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    WGPUDevice device = nullptr;
#endif
};

struct WebGpuOrdinaryTransferCompletionCallback {
    ~WebGpuOrdinaryTransferCompletionCallback()
    {
        if (owner)
            owner->ordinaryTransfers.cancel(ticket);
    }

    std::shared_ptr<WebGpuProducerCompletionOwner> owner;
    core::runtime::CompletionRetentionPool<WebGpuOrdinaryTransferRetention>::Ticket ticket;
};

struct WebGpuNativeCommandPayload::Impl {
    std::shared_ptr<WebGpuNativeCommandStats> stats;
    std::uint32_t pushConstantUploadRingByteCapacity = 0;
    std::uint32_t pushConstantMaxBindingSize = 0;
    std::uint32_t pushConstantOffsetAlignment = 0;
    std::uint32_t pushConstantDynamicBindingSize = 0;
    std::uint32_t pushConstantUploadRingOffset = 0;
    bool finished = false;
    bool submitted = false;
    bool ordinaryTransfer = false;
    bool ordinaryPrepared = false;

    core::UniquePtr<class WebGpuCommandBatch> commandBatch;
    // Lifetime/identity marker only. Distinct typed wrappers validate their own
    // authentic admission; this owner has no cast or execution interface.
    std::shared_ptr<const void> canonicalColdAdmission;
    std::shared_ptr<const class WebGpuOrdinaryScalarComputeRange> ordinaryScalarRange;
    std::shared_ptr<const class WebGpuOrdinaryGraphicsAttachments> ordinaryGraphicsAttachments;
    std::shared_ptr<const class WebGpuOriginalResourceStates> ordinaryOriginalStates;
    std::shared_ptr<class WebGpuOriginalStateTransaction> ordinaryOriginalStateTransaction;
    std::shared_ptr<class WebGpuOriginalTextureUploadTransaction>
        ordinaryOriginalTextureTransaction;
    std::shared_ptr<const class WebGpuOriginalTextureReadbackCopies> ordinaryOriginalReadbackCopies;
    std::shared_ptr<const class WebGpuOrdinaryGraphicsTriangleRange> ordinaryOriginalGraphicsRange;
    bool ordinaryUnsupported = false;
    bool ordinaryTransferDispatch = false;
    core::UniquePtr<WebGpuFrozenTransferArguments::Consumption> frozenTransferUsage;
    core::UniquePtr<WebGpuOrdinaryTransferCompletionCallback> transferCompletion;
    const std::uint64_t recordingIdentity = rhi::allocateGpuResourceId().value;
    std::uint64_t timingFrameSerial = 0u;
    bool timingResolved = false;
    core::ArrayView<WebGpuNativeDescriptorSetGroupLowering> activeDescriptorSetGroups;
    core::pmr::Vector<rhi::TextureFormat> activeRenderPassColorFormats;
    rhi::TextureFormat activeRenderPassDepthStencilFormat = rhi::TextureFormat::Unknown;
    std::uint32_t activeRenderPassSampleCount = 1u;
    bool activeInputAttachmentLoweringValidated = false;
    std::uint64_t activeShaderPackageHash = 0;
    std::shared_ptr<const void> activePipelineOwner;
    const WebGpuNativeRenderPipelinePayload* activeRenderPipeline = nullptr;
    // Bundles inherit these encoder values; pipeline descriptors alone cannot
    // describe a later explicit viewport/scissor update.
    std::optional<rhi::ViewportState> activeViewport;
    std::optional<rhi::ScissorState> activeScissor;

#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    WGPUDevice device = nullptr;
    WGPUQueue queue = nullptr;
    WGPUCommandEncoder encoder = nullptr;
    WGPUCommandBuffer commandBuffer = nullptr;
    WGPURenderPassEncoder renderPass = nullptr;
    WGPUComputePassEncoder computePass = nullptr;
    // Set by the logical RHI bindIndexBuffer command.  The previous scratch
    // buffer ignored the bound resource and made all uint16 indices read as
    // zero, so indexed PBR recorded successfully but rasterized no triangle.
    WGPUBuffer boundIndexBuffer = nullptr;
    WGPUIndexFormat boundIndexFormat = WGPUIndexFormat_Undefined;
    std::uint64_t boundIndexOffset = 0u;
    WGPUBuffer pushConstantUploadRing = nullptr;
    WGPUBindGroupLayout pushConstantBindGroupLayout = nullptr;
    WGPUBindGroup pushConstantBindGroup = nullptr;
    WGPUQuerySet timingQuerySet = nullptr;
    WGPUBuffer timingResolveBuffer = nullptr;
    WGPUBuffer timingReadbackBuffer = nullptr;
    // Supplied by the active pipeline's generated lowering artifact. This
    // must not be inferred from the historical group-3 convention.
    std::uint32_t pushConstantGroup = UINT32_MAX;
    // The physical binding is reflection-owned too; retaining only the group
    // would leave the native bind-group payload dependent on binding(0).
    std::uint32_t pushConstantBinding = UINT32_MAX;
    core::ArrayView<WGPUBindGroupLayout> activeDescriptorGroupLayouts;
    core::ArrayView<WebGpuNativeDescriptorBindingLowering> activeDescriptorBindings;
    core::ArrayView<WebGpuNativeDescriptorTableLowering> activeDescriptorTables;

    struct BoundDescriptorSet {
        std::uint32_t logicalSet = 0u;
        std::shared_ptr<WebGpuNativeDescriptorGroupPayload> payload;
        core::pmr::Vector<std::uint32_t> dynamicOffsets{&core::defaultCpuMemoryResource()};
    };

    // Encoder-local cache for physical groups sourced from one immutable set.
    // Weak identities keep cache entries from extending logical object lifetime.
    struct CompactDescriptorGroup {
        std::weak_ptr<const void> pipeline;
        std::weak_ptr<const WebGpuNativeDescriptorGroupPayload> descriptor;
        const WebGpuNativeIssuedPipelineContract* graphicsContract = nullptr;
        const void* pipelineIdentity = nullptr;
        const WebGpuNativeDescriptorGroupPayload* descriptorIdentity = nullptr;
        std::uint32_t physicalGroup = 0u;
        WGPUBindGroup native = nullptr;
    };

    std::array<CompactDescriptorGroup, 32> compactDescriptorGroups{};
    std::size_t nextCompactDescriptorGroup = 0u;

    core::pmr::Vector<BoundDescriptorSet> boundDescriptorSets;
    core::ArrayView<WebGpuNativePhysicalDescriptorBinding> activePhysicalBindings;
    core::pmr::Vector<WGPUBindGroupEntry> candidateDescriptorEntries;
    core::pmr::Vector<WGPUBindGroup> activeDescriptorGroups;
    core::pmr::Vector<core::pmr::Vector<std::uint32_t>> activeDescriptorOffsets;
    std::uint32_t missingDescriptorGroups = 0u;
    core::pmr::Vector<std::uint32_t> candidateDescriptorOffsets{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::shared_ptr<WebGpuRhiQueryPoolPayload>> retainedTimingPools;

    struct RecordedTimestampQuery {
        std::shared_ptr<WebGpuRhiQueryPoolPayload> pool;
        std::uint32_t queryIndex = 0u;
    };

    struct PendingTimestampReadback {
        WGPUBuffer resolveBuffer = nullptr;
        WGPUBuffer readbackBuffer = nullptr;
        std::shared_ptr<WebGpuRhiQueryPoolPayload> pool;
        std::uint32_t queryIndex = 0u;
    };

    core::pmr::Vector<RecordedTimestampQuery> recordedTimestampQueries;
    core::pmr::Vector<PendingTimestampReadback> pendingTimestampReadbacks;

    // Keep the shared native view payload alive until this command payload is
    // destroyed.  The encoder stores only the raw view handle in its native
    // attachment descriptor, so a transient frame resource must not release
    // the emdawn wrapper before submitted work has completed.
    core::pmr::Vector<std::shared_ptr<WebGpuNativeTextureViewPayload>> retainedTextureViews;
    // Transfer commands encode raw WGPUTexture handles. Retain the owning
    // payload alongside the command buffer so FrameGraph teardown cannot
    // destroy an attachment before queue completion.
    core::pmr::Vector<std::shared_ptr<WebGpuNativeTexturePayload>> retainedTextures;
    core::pmr::Vector<std::shared_ptr<WebGpuNativeRenderBundlePayload>> retainedRenderBundles;
#endif
};

} // namespace arp::rhi_webgpu
