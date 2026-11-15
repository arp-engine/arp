#pragma once

#include "core/math/unsigned_range.h"
#include "core/memory/cpu_allocator.h"
#include "rhi/frontend/model/transfer_policy.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <new>
#include <utility>

namespace arp::core {

struct FrameRetiredPageSliceAllocatorDesc {
    std::uint64_t pageSizeBytes = 0;
    std::uint32_t maxPageCount = 0;
    std::uint32_t maxLiveSlicesPerPage = 0;
};

struct FrameRetiredPageSliceRequest {
    std::uint64_t sizeBytes = 0;
    std::uint64_t alignmentBytes = 1;
    std::uint64_t frameSerial = 0;
    // Non-owning label supplied by the backend-owned upload intent. The
    // allocator uses it only during the request; backends retain any label
    // they need for post-call telemetry.
    const char* label = nullptr;
};

struct FrameRetiredPageSliceAllocation {
    bool success = false;
    const char* diagnostics = nullptr;
    std::uint32_t pageIndex = 0;
    std::uint64_t offsetBytes = 0;
    std::uint64_t sizeBytes = 0;
    std::uint64_t frameSerial = 0;
    const char* diagnosticId = nullptr;
};

struct FrameRetiredPageSliceAllocatorStats {
    std::uint32_t allocatedPageCount = 0;
    std::uint32_t successfulAllocationCount = 0;
    std::uint32_t liveSliceCount = 0;
    std::uint32_t retiredSliceCount = 0;
    std::uint32_t failedAllocationCount = 0;
    std::uint64_t allocatedBytes = 0;
    std::uint64_t liveBytes = 0;
    std::uint64_t peakLiveBytes = 0;
    bool boundedCapacity = true;
    // Last-request telemetry is scalar/non-owning so the L2 allocator does
    // not retain backend-owned labels or native objects.
    std::uint64_t lastRequestBytes = 0;
    std::uint64_t lastRequestAlignmentBytes = 0;
    std::uint64_t lastRequestFrameSerial = 0;
    std::uint64_t lastPageSizeBytes = 0;
    std::uint64_t lastAllocatedBytes = 0;
    std::uint32_t lastAllocatedPageCount = 0;
    std::uint32_t lastMaxPageCount = 0;
    const char* lastDiagnosticId = nullptr;
    bool lastRequestSucceeded = false;
};

class FrameRetiredPageSliceAllocator {
public:
    explicit FrameRetiredPageSliceAllocator(FrameRetiredPageSliceAllocatorDesc desc,
        std::pmr::memory_resource* resource = &defaultCpuMemoryResource())
        : desc_(desc), pages_(resource)
    {}

    template <typename PageFactory>
    const char* prepareCold(std::uint32_t maxLiveSlicesPerPage, PageFactory&& pageFactory) noexcept
    {
        if (coldPreparationAttempted_ || !pages_.empty() || stats_.successfulAllocationCount)
            return "RHI-STAGING-COLD-PREPARATION-STATE";
        coldPreparationAttempted_ = true;
        const auto failed = [&](const char* id) noexcept {
            pages_.clear();
            stats_ = {};
            coldFailure_ = id;
            return id;
        };
        if (!desc_.pageSizeBytes || !desc_.maxPageCount || !maxLiveSlicesPerPage
            || maxLiveSlicesPerPage > std::numeric_limits<std::uint32_t>::max() / desc_.maxPageCount
            || !canMultiplyUnsigned(desc_.pageSizeBytes, std::uint64_t{desc_.maxPageCount}))
            return failed("RHI-STAGING-COLD-STORAGE-SLICE-CAPACITY");
        try {
            pages_.reserve(desc_.maxPageCount);
            for (std::uint32_t index = 0u; index < desc_.maxPageCount; ++index) {
                Page page(pages_.get_allocator().resource());
                page.index = index;
                page.capacityBytes = desc_.pageSizeBytes;
                page.liveSlices.reserve(maxLiveSlicesPerPage);
                if (!pageFactory(index, desc_.pageSizeBytes))
                    return failed(kFrameRetiredPageSliceDiagnosticPageCreate);
                pages_.push_back(std::move(page));
            }
        } catch (const std::bad_alloc&) {
            return failed("RHI-STAGING-COLD-STORAGE-CPU-ALLOCATION");
        } catch (...) {
            return failed("RHI-STAGING-COLD-PAGE-CREATE-EXCEPTION");
        }
        desc_.maxLiveSlicesPerPage = maxLiveSlicesPerPage;
        coldReady_ = true;
        stats_.allocatedPageCount = desc_.maxPageCount;
        stats_.allocatedBytes = desc_.pageSizeBytes * desc_.maxPageCount;
        return nullptr;
    }

    bool coldStoragePrepared() const noexcept { return coldReady_; }

    template <typename PageFactory>
    FrameRetiredPageSliceAllocation allocate(
        const FrameRetiredPageSliceRequest& request, PageFactory&& pageFactory)
    {
        beginRequestTelemetry(request);
        if (coldPreparationAttempted_ && !coldReady_)
            return fail(coldFailure_, coldFailure_);
        if (request.sizeBytes == 0) {
            return fail("page slice allocation size must be greater than zero",
                kFrameRetiredPageSliceDiagnosticSizeZero);
        }
        if (desc_.pageSizeBytes == 0 || desc_.maxPageCount == 0) {
            return fail("page slice allocator has no bounded capacity",
                kFrameRetiredPageSliceDiagnosticNoCapacity);
        }
        if (!desc_.maxLiveSlicesPerPage
            || desc_.maxLiveSlicesPerPage
                > std::numeric_limits<std::uint32_t>::max() / desc_.maxPageCount)
            return fail(
                "RHI-STAGING-METADATA-SLICE-CAPACITY", "RHI-STAGING-METADATA-SLICE-CAPACITY");
        if (request.sizeBytes > desc_.pageSizeBytes) {
            return fail("page slice allocation exceeds bounded page capacity",
                kFrameRetiredPageSliceDiagnosticRequestExceedsPage);
        }
        if (request.alignmentBytes
            > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
            return fail("page slice allocation alignment exceeds addressable range",
                kFrameRetiredPageSliceDiagnosticAlignmentRange);
        }
        if (!isValidCpuAllocationAlignment(static_cast<std::size_t>(request.alignmentBytes))) {
            return fail("allocation alignment must be a non-zero power of two",
                kFrameRetiredPageSliceDiagnosticAlignmentInvalid);
        }

        auto* page = findPage(request.sizeBytes, request.alignmentBytes);
        if (!page) {
            if (coldReady_) {
                const auto* id = findPage(request.sizeBytes, request.alignmentBytes, true)
                    ? "RHI-STAGING-COLD-SLICE-CAPACITY"
                    : kFrameRetiredPageSliceDiagnosticPageCount;
                return fail(id, id);
            }
            if (pages_.size() >= desc_.maxPageCount) {
                if (findPage(request.sizeBytes, request.alignmentBytes, true))
                    return fail(kFrameRetiredPageSliceDiagnosticSliceCount,
                        kFrameRetiredPageSliceDiagnosticSliceCount);
                return fail("page slice allocation exceeds bounded page capacity",
                    kFrameRetiredPageSliceDiagnosticPageCount);
            }

            const auto pageIndex = static_cast<std::uint32_t>(pages_.size());
            Page newPage(pages_.get_allocator().resource());
            newPage.index = pageIndex;
            newPage.capacityBytes = desc_.pageSizeBytes;
            // The backend page factory can publish native storage. Reserve
            // both metadata entries first so publication cannot then allocate.
            newPage.liveSlices.reserve(desc_.maxLiveSlicesPerPage);
            pages_.reserve(desc_.maxPageCount);
            if (!pageFactory(pageIndex, desc_.pageSizeBytes)) {
                return fail("page slice allocator page creation failed",
                    kFrameRetiredPageSliceDiagnosticPageCreate);
            }

            pages_.push_back(std::move(newPage));
            stats_.allocatedPageCount = static_cast<std::uint32_t>(pages_.size());
            stats_.allocatedBytes += desc_.pageSizeBytes;
            page = &pages_.back();
        }

        const auto offset = alignedOffset(*page, request.alignmentBytes);
        if (!offset.success) {
            return fail(offset.diagnostics, kFrameRetiredPageSliceDiagnosticOffsetInvalid);
        }
        if (offset.value > page->capacityBytes
            || request.sizeBytes > page->capacityBytes - offset.value) {
            return fail("page slice allocation exceeds bounded page capacity",
                kFrameRetiredPageSliceDiagnosticPageCapacity);
        }

        if (coldReady_
            && stats_.successfulAllocationCount == std::numeric_limits<std::uint32_t>::max())
            return fail("RHI-STAGING-COLD-ALLOCATION-COUNTER-EXHAUSTED",
                "RHI-STAGING-COLD-ALLOCATION-COUNTER-EXHAUSTED");
        page->liveSlices.push_back(Slice{offset.value, request.sizeBytes, request.frameSerial});
        page->cursorBytes = offset.value + request.sizeBytes;
        ++stats_.successfulAllocationCount;
        ++stats_.liveSliceCount;
        stats_.liveBytes += request.sizeBytes;
        stats_.peakLiveBytes = std::max(stats_.peakLiveBytes, stats_.liveBytes);
        stats_.lastAllocatedBytes = stats_.allocatedBytes;
        stats_.lastAllocatedPageCount = stats_.allocatedPageCount;
        stats_.lastDiagnosticId = nullptr;
        stats_.lastRequestSucceeded = true;

        return FrameRetiredPageSliceAllocation{
            true,
            nullptr,
            page->index,
            offset.value,
            request.sizeBytes,
            request.frameSerial,
            nullptr,
        };
    }

    bool containsAllocation(const FrameRetiredPageSliceAllocation& allocation) const noexcept
    {
        if (!allocation.success || allocation.pageIndex >= pages_.size())
            return false;
        const auto& slices = pages_[allocation.pageIndex].liveSlices;
        return std::any_of(slices.begin(), slices.end(), [&](const Slice& slice) {
            return slice.matches(allocation);
        });
    }

    // Cancels one exact unaccepted allocation, including when a later recording allocated another slice on
    // the same page. Holes are not reused while newer slices remain live;
    // only the contiguous tail is reclaimed, preserving the linear allocator
    // and preventing overlap with accepted or independently recorded work.
    bool cancelAllocation(const FrameRetiredPageSliceAllocation& allocation)
    {
        if (!allocation.success || allocation.pageIndex >= pages_.size()) {
            return false;
        }
        auto& page = pages_[allocation.pageIndex];
        const auto found =
            std::find_if(page.liveSlices.begin(), page.liveSlices.end(), [&](const Slice& slice) {
                return slice.matches(allocation);
            });
        if (found == page.liveSlices.end() || stats_.liveSliceCount == 0u
            || allocation.sizeBytes > stats_.liveBytes) {
            return false;
        }
        page.liveSlices.erase(found);
        page.cursorBytes = 0u;
        for (const auto& slice : page.liveSlices) {
            if (slice.sizeBytes > std::numeric_limits<std::uint64_t>::max() - slice.offsetBytes) {
                return false;
            }
            page.cursorBytes = std::max(page.cursorBytes, slice.offsetBytes + slice.sizeBytes);
        }
        --stats_.liveSliceCount;
        stats_.liveBytes -= allocation.sizeBytes;
        return true;
    }

    // The caller must own completion evidence for this exact allocation.
    // Completion is not a serial prefix and cannot retire other recordings.
    bool retireAllocation(const FrameRetiredPageSliceAllocation& allocation)
    {
        if (!cancelAllocation(allocation))
            return false;
        ++stats_.retiredSliceCount;
        return true;
    }

    const FrameRetiredPageSliceAllocatorStats& stats() const { return stats_; }

private:
    struct Slice {
        std::uint64_t offsetBytes = 0;
        std::uint64_t sizeBytes = 0;
        std::uint64_t frameSerial = 0;

        bool matches(const FrameRetiredPageSliceAllocation& allocation) const noexcept
        {
            return offsetBytes == allocation.offsetBytes && sizeBytes == allocation.sizeBytes
                && frameSerial == allocation.frameSerial;
        }
    };

    struct Page {
        explicit Page(std::pmr::memory_resource* resource) : liveSlices(resource) {}

        std::uint32_t index = 0;
        std::uint64_t capacityBytes = 0;
        std::uint64_t cursorBytes = 0;
        pmr::Vector<Slice> liveSlices;
    };

    struct OffsetResult {
        bool success = false;
        std::uint64_t value = 0;
        const char* diagnostics = nullptr;
    };

    void beginRequestTelemetry(const FrameRetiredPageSliceRequest& request)
    {
        stats_.lastRequestBytes = request.sizeBytes;
        stats_.lastRequestAlignmentBytes = request.alignmentBytes;
        stats_.lastRequestFrameSerial = request.frameSerial;
        stats_.lastPageSizeBytes = desc_.pageSizeBytes;
        stats_.lastAllocatedBytes = stats_.allocatedBytes;
        stats_.lastAllocatedPageCount = stats_.allocatedPageCount;
        stats_.lastMaxPageCount = desc_.maxPageCount;
        stats_.lastDiagnosticId = nullptr;
        stats_.lastRequestSucceeded = false;
    }

    FrameRetiredPageSliceAllocation fail(const char* diagnostics, const char* diagnosticId)
    {
        ++stats_.failedAllocationCount;
        stats_.lastAllocatedBytes = stats_.allocatedBytes;
        stats_.lastAllocatedPageCount = stats_.allocatedPageCount;
        stats_.lastDiagnosticId = diagnosticId;
        stats_.lastRequestSucceeded = false;
        return FrameRetiredPageSliceAllocation{
            false,
            diagnostics,
            0,
            0,
            0,
            0,
            diagnosticId,
        };
    }

    Page* findPage(
        std::uint64_t sizeBytes, std::uint64_t alignmentBytes, bool ignoreSliceLimit = false)
    {
        for (auto& page : pages_) {
            if (!ignoreSliceLimit && page.liveSlices.size() >= desc_.maxLiveSlicesPerPage)
                continue;
            const auto offset = alignedOffset(page, alignmentBytes);
            if (offset.success && offset.value <= page.capacityBytes
                && sizeBytes <= page.capacityBytes - offset.value) {
                return &page;
            }
        }
        return nullptr;
    }

    OffsetResult alignedOffset(const Page& page, std::uint64_t alignmentBytes) const
    {
        if (page.cursorBytes
            > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
            return {
                false, page.cursorBytes, "page slice allocation cursor exceeds addressable range"};
        }
        const auto aligned = alignCpuAllocationOffsetUp(
            static_cast<std::size_t>(page.cursorBytes), static_cast<std::size_t>(alignmentBytes));
        if (!aligned.success) {
            return {false, page.cursorBytes, aligned.diagnostics};
        }
        return {true, static_cast<std::uint64_t>(aligned.alignedValue), nullptr};
    }

    FrameRetiredPageSliceAllocatorDesc desc_;
    pmr::Vector<Page> pages_;
    FrameRetiredPageSliceAllocatorStats stats_;
    const char* coldFailure_ = nullptr;
    bool coldPreparationAttempted_ = false, coldReady_ = false;
};

} // namespace arp::core
