#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/frontend/memory/completion_page_slice_allocator.h"
#include "rhi/frontend/memory/memory_upload_staging_budget.h"
#include "rhi/frontend/transfer/transfer_recorded_staging_upload.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace arp::rhi_metal {

struct MetalRhiStagingUploadPoolDesc {
    std::pmr::string label;
    // Zero means no workload-owned staging budget was supplied.
    std::uint64_t pageSizeBytes = 0u;
    std::uint32_t maxPageCount = 0u;
    std::uint64_t alignmentBytes = 256;
    bool preferSharedMemory = true;
    rhi::semantics::UploadStagingMetadataBudget metadata;
};

struct MetalRhiStagingUploadRequest {
    std::pmr::string label;
    std::uint64_t sizeBytes = 0;
    std::uint64_t alignmentBytes = 256;
};

struct MetalRhiStagingUploadSlice {
    bool success = false;
    std::pmr::string diagnostics;
    std::pmr::string diagnosticId;
    void* mappedData = nullptr;
    std::uint64_t offsetBytes = 0;
    std::uint64_t sizeBytes = 0;
    std::uint64_t frameSerial = 0;
    std::uint32_t pageIndex = 0;
    bool nativeHandleExposedToUpperLayer = false;
    std::shared_ptr<void> payload;
    const char* storageDiagnostic = nullptr;
};

struct MetalRhiStagingUploadPoolStats {
    std::uint32_t allocatedPageCount = 0;
    std::uint32_t liveSliceCount = 0;
    std::uint32_t retiredSliceCount = 0;
    std::uint32_t failedAllocationCount = 0;
    std::uint64_t allocatedBytes = 0;
    std::uint64_t peakAllocatedBytes = 0;
    bool boundedCapacity = true;
    bool nativeHandlesHiddenFromUpperLayer = true;
    bool sharedOrManagedUploadMemory = true;
};

struct MetalRhiNativeStagingBufferInfo {
    std::shared_ptr<void> nativeDevice;
    std::shared_ptr<void> nativeBuffer;
    std::uint64_t sizeBytes = 0;
    bool nativeRuntimeBacked = false;
    bool managedStorage = false;
};

/// Backend-private inspection used by Metal command lowering. The opaque
/// payload never crosses the RHI boundary.
MetalRhiNativeStagingBufferInfo inspectMetalRhiNativeStagingBuffer(
    const std::shared_ptr<void>& payload);

/// Publish CPU writes to a managed staging buffer before a blit encoder reads
/// it. Shared staging buffers require no explicit flush.
bool prepareMetalRhiNativeStagingBufferForGpu(const std::shared_ptr<void>& payload,
    std::uint64_t offsetBytes,
    std::uint64_t sizeBytes,
    std::pmr::string& diagnostics);

class MetalRhiStagingUploadPool {
public:
    explicit MetalRhiStagingUploadPool(MetalRhiStagingUploadPoolDesc desc);

    MetalRhiStagingUploadSlice allocate(const MetalRhiStagingUploadRequest& request);
    // Retry telemetry only. Even a forged epoch never authorizes storage reuse.
    // The native handler publishes after resolving its exact reservations.
    std::shared_ptr<std::atomic<std::uint64_t>> completedSubmissionEpoch() const;
    bool cancel(const MetalRhiStagingUploadSlice& slice);
    bool cancel(const rhi::RecordedStagingUploadSlice& slice);
    bool enlist(
        rhi::RecordedStagingUploadJournal& journal, const rhi::RecordedStagingUploadSlice& slice);
    MetalRhiStagingUploadPoolStats stats() const;

private:
    struct Page {
        void* mappedData = nullptr;
        std::shared_ptr<void> payload;
    };

    MetalRhiStagingUploadSlice fail(const char* diagnostics, const char* diagnosticId = nullptr);
    bool createPage(std::uint32_t pageIndex, std::uint64_t capacityBytes);
    MetalRhiStagingUploadPoolStats buildStats() const;

    MetalRhiStagingUploadPoolDesc desc_;
    std::shared_ptr<core::CpuMemoryQuota> metadataQuota_;
    const char* metadataDiagnostic_ = nullptr;
    mutable core::CompletionPageSliceAllocator slices_;
    core::pmr::Vector<Page> pages_;
    std::pmr::string lastDiagnostics_;
    std::shared_ptr<std::atomic<std::uint64_t>> completedSubmissionEpoch_;
    std::uint32_t metadataRejections_ = 0u;
};

} // namespace arp::rhi_metal
