#pragma once

#include "core/memory/cpu_allocator.h"
#include "core/ownership/bounded_retainer.h"
#include "rhi/backends/vulkan/vulkan_native_commands.h"
#include "rhi/backends/vulkan/vulkan_query_pool.h"
#include "rhi/backends/vulkan/vulkan_recording_storage.h"
#include "rhi/backends/vulkan/vulkan_render_pass_cache.h"
#include "rhi/backends/vulkan/vulkan_render_pass_resources.h"
#include "rhi/backends/vulkan/vulkan_runtime.h"
#include "rhi/backends/vulkan/vulkan_staging_upload_pool.h"
#include "rhi/frontend/bindless/bindless_binding_preparation.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/frontend/command/command_retention_storage.h"
#include "rhi/frontend/transfer/transfer_recorded_staging_upload.h"

#include <algorithm>
#include <array>
#include <memory>
#include <utility>
#include <vector>

namespace arp::rhi_vulkan {

class VulkanRhiQueryPoolPayload;
class VulkanOriginalCommandCustody;

struct VulkanRhiOrdinaryRenderPassContent;

// Observation metadata on the existing prepared native pass. Canonical source
// identities remain in the original Program; command/operand positions select
// them directly. No resource inventory, journal or execution authority is owned.
struct VulkanRhiOrdinaryRenderPassContent {
    struct Attachment {
        rhi::GpuTexture::ContentRangeExpectation initialContent;
        rhi::GpuTexture::CommittedStateObservation initialState;
        bool finalStored = false;
        bool claimOwner = false;
        rhi::common::OriginalTextureContentControl::Value proposed;
        std::optional<rhi::common::OriginalTextureContentControl::Cells::PendingObservation>
            pending;
    };

    explicit VulkanRhiOrdinaryRenderPassContent(std::size_t command) : commandIndex(command) {}

    const std::size_t commandIndex;
    rhi::Extent3D extent{};
    bool began = false, ended = false;
    std::array<std::optional<Attachment>, VulkanRhiNativeRenderPassResources::kMaxImageViews>
        attachments;
};

struct VulkanRhiNativeCommandPayload::Impl {
    Impl(std::shared_ptr<VulkanRhiRuntime> deviceOwner,
        VulkanRhiAllocator* allocator,
        std::shared_ptr<VulkanRhiNativeResourceStats> stats,
        VkCommandPool commandPool,
        VkCommandBuffer commandBuffer,
        const rhi::CommandEncoderDesc& retention,
        const VulkanRhiRecordingStorageLimits* storage)
        : deviceOwner(std::move(deviceOwner)), device(*this->deviceOwner), allocator(allocator),
          stats(std::move(stats)), commandPool(commandPool), commandBuffer(commandBuffer),
          indexedPipelines(retention.maxBindlessPipelines),
          preparedBindings(retention.maxBindlessPipelines),
          indexedSnapshots(retention.maxBindlessSnapshots),
          indexedFaultLatches(retention.maxBindlessSnapshots)
    {
        maxResourceOwners = retention.maxResourceOwners;
        if (!device.syntheticRuntime() && !storage && !retention.retentionBudget
            && !retention.maxBindlessPipelines && !retention.maxBindlessSnapshots
            && !retention.maxBindlessIndirectAccesses && !retention.maxBindlessIndirectProcessors
            && !retention.maxBindlessGraphicsAccesses)
            maxResourceOwners = retention.maxResourceOwners.value_or(0u);
        if (maxResourceOwners)
            retainedResources.reserve(*maxResourceOwners);
        pendingBindlessFaults.reserve(retention.maxBindlessSnapshots);
        bindlessFaultOutcomes.reserve(retention.maxBindlessSnapshots);
        leasedBindlessFaultLatches.reserve(retention.maxBindlessSnapshots);
        maxRecordedCommands = retention.maxRecordedCommandCount;
        if (!storage && maxRecordedCommands) {
            // Each ordinary barrier command appends one entry to one array.
            // Reserve the declared command ceiling for each existing kind.
            pendingBufferBarriers.reserve(*maxRecordedCommands);
            pendingImageBarriers.reserve(*maxRecordedCommands);
            pendingMemoryBarriers.reserve(*maxRecordedCommands);
        }
        if (storage) {
            recordingStorage = *storage;
            pendingBufferBarriers.reserve(storage->bufferBarriers);
            pendingImageBarriers.reserve(storage->imageBarriers);
            pendingMemoryBarriers.reserve(storage->memoryBarriers);
            retainedResources.reserve(storage->resourceReferences);
            if (storage->originalQueries) {
                retainedTimingPools.reserve(storage->originalQueries->budget.maxQueryPools);
                recordedTimestampQueries.reserve(
                    storage->originalQueries->budget.maxTimestampWrites);
            }
        }
    }

    std::shared_ptr<VulkanRhiRuntime> deviceOwner;
    const VulkanRhiRuntime& device;
    VulkanRhiAllocator* allocator = nullptr;
    std::shared_ptr<VulkanRhiNativeResourceStats> stats;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    VkCommandBuffer bindlessFaultPreamble = VK_NULL_HANDLE;
    VkFence submitFence = VK_NULL_HANDLE;
    VkQueryPool timestampQueryPool = VK_NULL_HANDLE;
    float timestampPeriodNs = 0.0f;
    std::optional<rhi::CommandProfilingContract::Decision> internalProfiling;
    const char* internalTimingFailure = nullptr;
    VkSemaphore waitSemaphore = VK_NULL_HANDLE;
    VkSemaphore signalSemaphore = VK_NULL_HANDLE;
    VkPipelineStageFlags waitStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    std::shared_ptr<VulkanRhiSwapchainFrameSyncState> swapchainFrameSyncState;
    // Fixed two owners; admitted before queue invocation, released by actual
    // original completion only. Failed/unknown queue invocation stays retained.
    VulkanRhiTimelineSubmitInfo submittedTimeline;
    VkPipelineLayout boundComputePipelineLayout = VK_NULL_HANDLE;
    VkShaderStageFlags boundComputePushConstantStages = 0;
    VkPipelineLayout boundGraphicsPipelineLayout = VK_NULL_HANDLE;
    VkShaderStageFlags boundGraphicsPushConstantStages = 0;
    VulkanRhiNativeRenderPassResources activeRenderPass;
    // Original Graphics custody owns these cold resources until real drain.
    // An interrupted recording must not destroy the same borrowed handles.
    bool originalRenderPassBorrowed = false;
    std::array<VulkanRhiNativeRenderPassResources, 64> retainedRenderPasses{};
    std::uint32_t retainedRenderPassCount = 0;
    core::pmr::Vector<VkImageMemoryBarrier> pendingImageBarriers;
    core::pmr::Vector<VkBufferMemoryBarrier> pendingBufferBarriers;
    core::pmr::Vector<VkMemoryBarrier> pendingMemoryBarriers;
    std::optional<VulkanRhiRecordingStorageLimits> recordingStorage;
    std::optional<std::uint32_t> maxRecordedCommands;
    std::size_t recordedBufferBarriers = 0u, recordedImageBarriers = 0u,
                recordedMemoryBarriers = 0u;
    const char* recordingStorageFailure = nullptr;
    VkPipelineStageFlags pendingSourceStages = 0;
    VkPipelineStageFlags pendingDestinationStages = 0;
    core::pmr::Vector<std::shared_ptr<VulkanRhiNativeResourcePayload>> retainedResources;
    std::size_t lastRetainedResourceIndex = 0u;
    std::optional<std::uint32_t> maxResourceOwners;
    // Logical references remain charged per recording operation, even when
    // only one owner of an exact physical resource version needs to be pinned.
    std::size_t retainedResourceReferenceCount = 0u;

    core::UniquePtr<rhi::common::CommandRetentionStorage> recordingRetention;
    core::UniquePtr<core::MutationJournal> retainedResourceStates;
    // Finished ordinary wrappers alias this exact journal through this payload.
    // Preserve its empty object until the payload's last owner is destroyed.
    bool ordinaryJournalAliased = false;
    std::optional<rhi::CommandRecordingMeter> ordinaryAttachmentMeter;
    bool ordinaryAttachmentClaimed = false, ordinaryAttachmentSealed = false;
    bool ordinaryReadOnlyGraphics = false, ordinaryMixedPasses = false;
    bool ordinaryComputeActive = false, ordinaryTransferActive = false;
    const rhi::ComputePipeline* ordinaryComputePipeline = nullptr;
    const rhi::DescriptorSet* ordinaryComputeDescriptor = nullptr;
    const rhi::RenderPipeline* ordinaryGraphicsPipeline = nullptr;
    const rhi::DescriptorSet* ordinaryGraphicsDescriptor = nullptr;
    bool ordinaryGraphicsViewport = false, ordinaryGraphicsScissor = false;

    struct OrdinaryTextureUpload {
        std::size_t commandIndex;
        std::shared_ptr<const rhi::OriginalCommandTextureUploadPackingSource> packing;
        rhi::GpuTexture::ContentExpectation initial;
        rhi::GpuTexture::CommittedStateObservation initialState;
        VulkanRhiStagingUploadSlice slice;
        std::optional<rhi::common::OriginalTextureContentControl::PendingObservation> pending;
        std::shared_ptr<rhi::OriginalTextureUploadPublication> publication;
    };

    core::pmr::Vector<OrdinaryTextureUpload> ordinaryTextureUploads;
    std::uint64_t originalQueryRecordingIdentity = 0u;
    rhi::FallbackMode originalQueryFallback = rhi::FallbackMode::DiagnosticFailure;
    std::optional<rhi::CommandRecordingMeter> originalQueryMeter;
    core::UniquePtr<rhi::RecordedStagingUploadJournal> stagingUploads;
    // Populated only by indexed recording after semantic authorization. Opaque
    // objects own the typed snapshot/state, native storage and budget leases.
    core::BoundedRetainer<void> indexedPipelines;
    core::BoundedRetainer<rhi::BindlessPreparedBinding> preparedBindings;
    core::BoundedRetainer<void> indexedSnapshots;
    core::BoundedRetainer<void> indexedFaultLatches;

    struct PendingBindlessFault {
        std::shared_ptr<VulkanRhiNativeResourcePayload> latch;
        std::shared_ptr<VulkanRhiNativeResourcePayload> destination;
        std::shared_ptr<VulkanRhiBindlessFaultReadback> result;
        std::shared_ptr<const rhi::BindlessSnapshot> snapshot;
        rhi::BindlessFaultSubmissionLease lease;
    };

    core::pmr::Vector<PendingBindlessFault> pendingBindlessFaults;

    struct BindlessFaultOutcome {
        std::uint64_t snapshotGeneration = 0u;
        std::shared_ptr<VulkanRhiBindlessFaultReadback> result;
    };

    core::pmr::Vector<BindlessFaultOutcome> bindlessFaultOutcomes;

    struct LeasedBindlessFaultLatch {
        std::shared_ptr<const rhi::BindlessSnapshot> snapshot;
        rhi::BindlessFaultSubmissionLease lease;
        std::shared_ptr<VulkanRhiNativeResourcePayload> latch;
    };

    core::pmr::Vector<LeasedBindlessFaultLatch> leasedBindlessFaultLatches;
    core::pmr::Vector<std::shared_ptr<VulkanRhiQueryPoolPayload>> retainedTimingPools;

    struct RecordedTimestampQuery {
        std::shared_ptr<VulkanRhiQueryPoolPayload> pool;
        std::uint32_t queryIndex = 0u;
        std::optional<VulkanRhiQueryPoolPayload::SlotObservation> originalSlot;
        bool recorded = true;
        std::size_t commandOrdinal = SIZE_MAX;
    };

    core::pmr::Vector<RecordedTimestampQuery> recordedTimestampQueries;

    bool hasRecordedTimestampQueries() const noexcept
    {
        for (const auto& query : recordedTimestampQueries)
            if (query.recorded)
                return true;
        return false;
    }

    core::pmr::Vector<VkQueryPool> resetTimestampPools;
    std::uint64_t frameSerial = 0;
    bool indexBufferBound = false;
    bool recording = false;
    bool ended = false;
    bool submitted = false;
    bool submitFenceCompleted = false;
    bool timestampResolved = false;
    bool hasSwapchainFrameSync = false;
    std::shared_ptr<VulkanOriginalCommandCustody> originalBindlessCustody;

    // Unknown queue invocation is retained; an unsignalled fence is not a
    // completion proof. Explicit drain reports the quarantine until resolved.
    bool originalSubmissionUnproven = false;
};

void destroyVulkanRhiNativeRenderPassResources(
    const VulkanRhiRuntime& device, VulkanRhiNativeRenderPassResources& resources);

// Cold native mapping shared by authenticated Graphics and storage Clear/Store.
// Callers validate L2 intent, exact original views, format/extent and capacity;
// this factory neither records commands nor publishes content/completion.
class VulkanRhiNativeClearStorePassFactory final {
public:
    struct Attachment {
        VkImage image = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageSubresourceRange range{};
    };

    static bool create(const VulkanRhiRuntime&,
        const Attachment*,
        std::uint32_t colorCount,
        bool depth,
        rhi::Extent3D,
        VulkanRhiNativeRenderPassResources&) noexcept;

    static bool create(const VulkanRhiRuntime&,
        const Attachment*,
        const rhi::RenderPassDesc&,
        rhi::Extent3D,
        VulkanRhiNativeRenderPassResources&) noexcept;

private:
    static bool createImpl(const VulkanRhiRuntime&,
        const Attachment*,
        std::uint32_t colorCount,
        bool depth,
        rhi::Extent3D,
        const rhi::RenderPassDesc*,
        VulkanRhiNativeRenderPassResources&) noexcept;
};

} // namespace arp::rhi_vulkan
