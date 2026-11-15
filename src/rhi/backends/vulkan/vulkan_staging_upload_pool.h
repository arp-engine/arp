#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/backends/vulkan/vulkan_allocator.h"
#include "rhi/frontend/memory/memory_upload_staging_budget.h"
#include "rhi/frontend/memory/page_slice_allocator.h"
#include "rhi/frontend/transfer/transfer_recorded_staging_upload.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace arp::rhi::semantics {
struct UploadStagingColdStorageBudget;
}

namespace arp::rhi {
class GpuDevice;
class OriginalCommandInputs;
class OriginalCommandTextureUploadPackingSource;
struct OriginalCommandStreamBudget;
struct OriginalTexturePoolInitializationBudget;
} // namespace arp::rhi

namespace arp::rhi_vulkan {

struct VulkanRhiStagingUploadPoolDesc {
    core::pmr::String label{&core::defaultCpuMemoryResource()};
    std::uint64_t pageSizeBytes = 1024u * 1024u;
    std::uint32_t maxPageCount = 4;
    std::uint64_t alignmentBytes = 256;
    // Zero uses the explicit page-size bound for legacy backend callers.
    std::uint64_t maxRequestBytes = 0;
    rhi::semantics::UploadStagingMetadataBudget metadata;
};

struct VulkanRhiStagingUploadRequest {
    core::pmr::String label{&core::defaultCpuMemoryResource()};
    std::uint64_t sizeBytes = 0;
    std::uint64_t alignmentBytes = 256;
};

struct VulkanRhiStagingUploadSlice {
    bool success = false;
    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
    core::pmr::String diagnosticId{&core::defaultCpuMemoryResource()};
    VkBuffer buffer = VK_NULL_HANDLE;
    void* mappedData = nullptr;
    std::uint64_t offsetBytes = 0;
    std::uint64_t sizeBytes = 0;
    std::uint64_t frameSerial = 0;
    std::uint32_t pageIndex = 0;
    bool nativeHandleExposedToUpperLayer = false;
    std::shared_ptr<void> payload;
    std::shared_ptr<VulkanRhiMappedBufferWriteFlusher> writeFlusher;
    // Bounded refusal owns no diagnostic string and performs no hot allocation.
    const char* storageDiagnostic = nullptr;
};

struct VulkanRhiStagingUploadPoolStats {
    std::uint32_t allocatedPageCount = 0;
    std::uint32_t liveSliceCount = 0;
    std::uint32_t retiredSliceCount = 0;
    std::uint32_t failedAllocationCount = 0;
    std::uint64_t allocatedBytes = 0;
    std::uint64_t peakAllocatedBytes = 0;
    bool boundedCapacity = true;
    bool nativeHandlesHiddenFromUpperLayer = true;
};

class VulkanRhiStagingUploadPool {
public:
    VulkanRhiStagingUploadPool(VulkanRhiStagingUploadPoolDesc desc, VulkanRhiAllocator& allocator);
    ~VulkanRhiStagingUploadPool();

    static core::UniquePtr<VulkanRhiStagingUploadPool> prepareCold(
        const VulkanRhiStagingUploadPoolDesc& desc,
        VulkanRhiAllocator& allocator,
        const rhi::semantics::UploadStagingColdStorageBudget& budget,
        const std::shared_ptr<core::CpuMemoryQuota>& quota,
        const char*& diagnostic) noexcept;

    bool coldStoragePrepared() const noexcept;
    bool overlapsColdCpuQuota(const core::CpuMemoryQuota*) const noexcept;

    const char* prepareColdStorage(const rhi::semantics::UploadStagingColdStorageBudget&,
        const std::shared_ptr<core::CpuMemoryQuota>&) noexcept;

    VulkanRhiStagingUploadSlice allocate(const VulkanRhiStagingUploadRequest& request);
    VulkanRhiStagingUploadSlice initializeOriginalTexture(
        const std::shared_ptr<const rhi::OriginalCommandInputs>& inputs,
        const rhi::OriginalCommandStreamBudget& stream,
        std::size_t commandIndex,
        const std::shared_ptr<const rhi::OriginalCommandTextureUploadPackingSource>& packing,
        const rhi::OriginalTexturePoolInitializationBudget& budget,
        rhi::RecordedStagingUploadJournal& journal,
        rhi::GpuDevice* originalDevice = nullptr) noexcept;
    bool cancel(const VulkanRhiStagingUploadSlice& slice);
    bool cancel(const rhi::RecordedStagingUploadSlice& slice);
    bool enlist(
        rhi::RecordedStagingUploadJournal& journal, const rhi::RecordedStagingUploadSlice& slice);
    /// Backend-private completion observation. The returned counter advances
    /// after exact retirement. This is a retry epoch, never a serial prefix.
    std::uint64_t completedSubmissionEpoch() const noexcept;
    VulkanRhiStagingUploadPoolStats stats() const;

private:
    struct Page;
    struct Ledger;

    VulkanRhiStagingUploadSlice fail(
        const std::pmr::string& diagnostics, const char* diagnosticId = nullptr);
    bool createPage(std::uint32_t pageIndex, std::uint64_t capacityBytes);
    VulkanRhiStagingUploadPoolStats buildStats() const;

    VulkanRhiStagingUploadPoolDesc desc_;
    VulkanRhiAllocator& allocator_;
    std::shared_ptr<core::CpuMemoryQuota> metadataQuota_;
    const char* metadataDiagnostic_ = nullptr;
    std::shared_ptr<Ledger> ledger_;
    core::pmr::Vector<Page> pages_;
    std::uint32_t policyRejections_ = 0;
    bool coldStorage_ = false;
};

} // namespace arp::rhi_vulkan
