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
#include <functional>
#include <memory>
#include <stdexcept>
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
        maxSectionIndexObservations = retention.maxIndexContentObservations;
        if (!device.syntheticRuntime() && !storage && !retention.retentionBudget
            && !retention.maxBindlessPipelines && !retention.maxBindlessSnapshots
            && !retention.maxBindlessIndirectAccesses && !retention.maxBindlessIndirectProcessors
            && !retention.maxBindlessGraphicsAccesses)
            maxResourceOwners = retention.maxResourceOwners.value_or(0u);
        if (maxResourceOwners)
            reserveResourceOwners(*maxResourceOwners);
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
            reserveResourceOwners(storage->resourceReferences);
            if (storage->originalQueries) {
                retainedTimingPools.reserve(storage->originalQueries->budget.maxQueryPools);
                recordedTimestampQueries.reserve(
                    storage->originalQueries->budget.maxTimestampWrites);
            }
        }
    }

    // An append-only owner array keeps indices stable. Its bounded open-address
    // index hashes addresses but compares both address and shared control block.
    // Two slots per admitted owner plus one empty slot bound every probe and
    // avoid hot allocation in explicitly reserved recording profiles.
    static constexpr std::size_t noResourceOwner = SIZE_MAX;

    std::size_t resourceOwnerBucket(const VulkanRhiNativeResourcePayload* object) const noexcept
    {
        return std::hash<const VulkanRhiNativeResourcePayload*>{}(object)
            % resourceOwnerIndex.size();
    }

    std::size_t findResourceOwner(
        const std::shared_ptr<VulkanRhiNativeResourcePayload>& owner) const noexcept
    {
        if (resourceOwnerIndex.empty())
            return noResourceOwner;
        auto bucket = resourceOwnerBucket(owner.get());
        for (std::size_t visit = 0u; visit < resourceOwnerIndex.size(); ++visit) {
            const auto index = resourceOwnerIndex[bucket];
            if (index == noResourceOwner)
                return noResourceOwner;
            const auto& stored = retainedResources[index];
            if (stored.get() == owner.get() && !stored.owner_before(owner)
                && !owner.owner_before(stored))
                return index;
            bucket = (bucket + 1u) % resourceOwnerIndex.size();
        }
        return noResourceOwner;
    }

    std::size_t findUniqueResourceOwner(const VulkanRhiNativeResourcePayload* object) const noexcept
    {
        if (resourceOwnerIndex.empty())
            return noResourceOwner;
        auto bucket = resourceOwnerBucket(object);
        auto found = noResourceOwner;
        for (std::size_t visit = 0u; visit < resourceOwnerIndex.size(); ++visit) {
            const auto index = resourceOwnerIndex[bucket];
            if (index == noResourceOwner)
                return found;
            if (retainedResources[index].get() == object) {
                if (found != noResourceOwner)
                    return noResourceOwner;
                found = index;
            }
            bucket = (bucket + 1u) % resourceOwnerIndex.size();
        }
        return found;
    }

    void indexResourceOwner(std::size_t index) noexcept
    {
        auto bucket = resourceOwnerBucket(retainedResources[index].get());
        while (resourceOwnerIndex[bucket] != noResourceOwner)
            bucket = (bucket + 1u) % resourceOwnerIndex.size();
        resourceOwnerIndex[bucket] = index;
    }

    void reserveResourceOwners(std::size_t count)
    {
        if (!count || count <= resourceOwnerCapacity)
            return;
        if (count > (resourceOwnerIndex.max_size() - 1u) / 2u)
            throw std::length_error("Vulkan command resource owner index capacity");
        core::pmr::Vector<std::size_t> index(
            count * 2u + 1u, noResourceOwner, resourceOwnerIndex.get_allocator());
        retainedResources.reserve(count);
        resourceOwnerIndex.swap(index);
        resourceOwnerCapacity = count;
        for (std::size_t i = 0u; i < retainedResources.size(); ++i)
            indexResourceOwner(i);
    }

    void prepareGraphicsSectionStorage(std::uint32_t maxOwners, std::uint32_t maxObservations);
    void recycleGraphicsSectionStorage() noexcept;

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
    // Sections borrow the active pass from their primary. A submitted primary
    // owns every executed section through its existing retirement slot.
    std::weak_ptr<VulkanRhiNativeCommandPayload> sectionParent;
    const core::MutationJournal* sectionJournal = nullptr;
    core::pmr::Vector<rhi::GpuBuffer::InitializedIndexContent> sectionIndexContents{
        &core::defaultCpuMemoryResource()};
    std::array<std::shared_ptr<VulkanRhiNativeCommandPayload>, maxGraphicsSections>
        graphicsSections;
    std::size_t retainedGraphicsSectionCount = 0u;
    std::size_t issuedGraphicsSectionCount = 0u;
    std::uint32_t maxSectionIndexObservations = 0u;
    std::uint64_t sectionEpoch = 0u;
    bool secondaryContents = false;
    bool graphicsSection = false;
    bool sectionConsumed = false;
    bool sectionRetired = false;
    bool sectionStorageCacheable = false;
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
    core::pmr::Vector<std::shared_ptr<VulkanRhiNativeResourcePayload>> retainedResources{
        &core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::size_t> resourceOwnerIndex{&core::defaultCpuMemoryResource()};
    std::size_t resourceOwnerCapacity = 0u;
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
    // Cross-thread readers can consume a published result. Native fence
    // queries and retirement stay on the Vulkan command owner.
    std::atomic<rhi::GpuCompletionState> publishedCompletion{rhi::GpuCompletionState::Pending};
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
