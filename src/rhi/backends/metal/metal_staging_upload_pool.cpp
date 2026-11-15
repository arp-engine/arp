#include "rhi/backends/metal/metal_staging_upload_pool.h"

#include "core/memory/cpu_allocator.h"
#include "rhi/frontend/memory/memory_staging_upload_pool.h"

#include <algorithm>
#include <utility>
// Shared owner-thread pool logic; platform files implement native page creation.
#include <limits>

namespace arp::rhi_metal {
MetalRhiStagingUploadPool::MetalRhiStagingUploadPool(MetalRhiStagingUploadPoolDesc desc)
    : desc_(std::move(desc)),
      metadataQuota_(desc_.metadata.maxCpuMetadataBytes
              ? core::makeShared<core::CpuMemoryQuota>(desc_.metadata.maxCpuMetadataBytes)
              : nullptr),
      metadataDiagnostic_(
          rhi::semantics::validateUploadStagingMetadataBudget(desc_.metadata, desc_.maxPageCount)),
      slices_({desc_.pageSizeBytes, desc_.maxPageCount, desc_.metadata.maxLiveSlicesPerPage}),
      pages_(&core::defaultCpuMemoryResource()),
      lastDiagnostics_(&core::defaultCpuMemoryResource()),
      completedSubmissionEpoch_(core::makeShared<std::atomic<std::uint64_t>>(0u))
{
    desc_.alignmentBytes = rhi::normalizeStagingAlignment(desc_.alignmentBytes);
}

MetalRhiStagingUploadSlice MetalRhiStagingUploadPool::allocate(
    const MetalRhiStagingUploadRequest& request)
{
    // Only exact resolved tokens can retire storage; public counters are telemetry.
    const auto rejectMetadata = [&](const char* id) {
        if (metadataRejections_ != std::numeric_limits<std::uint32_t>::max())
            ++metadataRejections_;
        MetalRhiStagingUploadSlice slice;
        slice.storageDiagnostic = id;
        return slice;
    };
    if (metadataDiagnostic_)
        return rejectMetadata(metadataDiagnostic_);
    lastDiagnostics_.clear();
    const auto alignment =
        rhi::resolveStagingAlignment(request.alignmentBytes, desc_.alignmentBytes);
    core::FrameRetiredPageSliceAllocation allocation;
    try {
        core::CpuMemoryQuotaScope scope(metadataQuota_);
        allocation = slices_.allocate(
            core::FrameRetiredPageSliceRequest{
                request.sizeBytes, alignment, 0u, request.label.c_str()},
            [this](std::uint32_t pageIndex, std::uint64_t capacityBytes) {
                return createPage(pageIndex, capacityBytes);
            });
    } catch (const std::bad_alloc&) {
        return rejectMetadata("RHI-STAGING-METADATA-CPU-ALLOCATION");
    }
    if (!allocation.success) {
        if (allocation.diagnosticId == core::kFrameRetiredPageSliceDiagnosticSliceCount) {
            MetalRhiStagingUploadSlice slice;
            slice.storageDiagnostic = allocation.diagnosticId;
            return slice;
        }
        const char* baseDiagnostic = request.sizeBytes == 0
            ? "Metal RHI upload staging allocation size must be greater than zero"
            : allocation.diagnostics != nullptr ? allocation.diagnostics
                                                : "Metal RHI upload staging allocation failed";
        rhi::appendStagingFailureTelemetry(lastDiagnostics_,
            baseDiagnostic,
            allocation.diagnosticId,
            std::string_view(request.label.data(), request.label.size()),
            slices_.stats());
        return fail(lastDiagnostics_.c_str(), allocation.diagnosticId);
    }

    auto& page = pages_[allocation.pageIndex];

    MetalRhiStagingUploadSlice slice;
    slice.success = true;
    slice.mappedData = rhi::stagingMappedDataAt(page.mappedData, allocation.offsetBytes);
    slice.offsetBytes = allocation.offsetBytes;
    slice.sizeBytes = request.sizeBytes;
    slice.frameSerial = allocation.frameSerial;
    slice.pageIndex = allocation.pageIndex;
    slice.nativeHandleExposedToUpperLayer = false;
    slice.payload = page.payload;
    return slice;
}

std::shared_ptr<std::atomic<std::uint64_t>>
MetalRhiStagingUploadPool::completedSubmissionEpoch() const
{
    return completedSubmissionEpoch_;
}

bool MetalRhiStagingUploadPool::cancel(const MetalRhiStagingUploadSlice& slice)
{
    if (!slice.success)
        return false;
    return cancel({
        slice.pageIndex,
        slice.offsetBytes,
        slice.sizeBytes,
        slice.frameSerial,
    });
}

bool MetalRhiStagingUploadPool::cancel(const rhi::RecordedStagingUploadSlice& slice)
{
    return slices_.cancel({
        true,
        nullptr,
        slice.pageIndex,
        slice.offsetBytes,
        slice.sizeBytes,
        slice.frameSerial,
        nullptr,
    });
}

MetalRhiStagingUploadPoolStats MetalRhiStagingUploadPool::stats() const
{
    return buildStats();
}

MetalRhiStagingUploadSlice MetalRhiStagingUploadPool::fail(
    const char* diagnostics, const char* diagnosticId)
{
    MetalRhiStagingUploadSlice slice;
    slice.diagnostics = diagnostics;
    if (diagnosticId != nullptr) {
        slice.diagnosticId = diagnosticId;
    }
    return slice;
}

bool MetalRhiStagingUploadPool::enlist(
    rhi::RecordedStagingUploadJournal& journal, const rhi::RecordedStagingUploadSlice& slice)
{
    if (slice.pageIndex >= pages_.size())
        return false;
    const auto reservation = slices_.find({true,
        nullptr,
        slice.pageIndex,
        slice.offsetBytes,
        slice.sizeBytes,
        slice.frameSerial,
        nullptr});
    return journal.enlist(reservation, pages_[slice.pageIndex].payload);
}

MetalRhiStagingUploadPoolStats MetalRhiStagingUploadPool::buildStats() const
{
    const auto coreStats = slices_.stats();
    MetalRhiStagingUploadPoolStats stats;
    rhi::fillStagingCommonStats(coreStats, stats);
    stats.failedAllocationCount += std::min(metadataRejections_,
        std::numeric_limits<std::uint32_t>::max() - stats.failedAllocationCount);
    stats.nativeHandlesHiddenFromUpperLayer = true;
    stats.sharedOrManagedUploadMemory = desc_.preferSharedMemory;
    return stats;
}

} // namespace arp::rhi_metal
