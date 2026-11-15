#include "rhi/frontend/memory/completion_page_slice_allocator.h"
#include "rhi/frontend/memory/memory_upload_staging_budget.h"
#include "rhi/frontend/memory/page_slice_allocator.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <limits>
#include <memory_resource>
#include <optional>
#include <string_view>
#include <thread>

void exactCallbackReservations()
{
    using namespace arp::core;
    CompletionPageSliceAllocator allocator({512u, 1u, 2u});
    const auto factory = [](std::uint32_t, std::uint64_t) {
        return true;
    };
    const auto first = allocator.allocate({256u, 1u, 1u}, factory);
    const auto second = allocator.allocate({256u, 1u, 1u}, factory);
    auto firstToken = allocator.find(first);
    auto secondToken = allocator.find(second);
    assert(firstToken && secondToken && first.frameSerial != second.frameSerial);
    std::atomic<bool> started{false};
    std::thread callback([&] {
        started.store(true, std::memory_order_release);
        assert(secondToken->complete());
    });
    while (!started.load(std::memory_order_acquire)) {
    }
    // Concurrent collection never mutates callback-owned data or infers a prefix.
    allocator.collect();
    callback.join();
    assert(allocator.stats().liveSliceCount == 1u);
    const auto tail = allocator.allocate({256u, 1u, 1u}, factory);
    assert(tail.success && tail.offsetBytes == 256u);
    assert(!secondToken->cancel() && !secondToken->complete());
    assert(!allocator.cancel(second));
    CompletionPageSliceAllocator foreign({512u, 1u, 1u});
    const auto foreignAllocation = foreign.allocate({256u, 1u, 1u}, factory);
    assert(foreignAllocation.success && !foreign.find(first) && !allocator.find(foreignAllocation));
    auto stale = tail;
    stale.frameSerial = second.frameSerial;
    assert(!allocator.find(stale));
    assert(firstToken->cancel());
    assert(allocator.cancel(tail));
    assert(allocator.stats().liveSliceCount == 0u);
    assert(allocator.stats().retiredSliceCount == 1u);
    std::shared_ptr<CompletionPageSliceReservation> survivor;
    {
        CompletionPageSliceAllocator temporary({1u, 1u, 1u});
        const auto a = temporary.allocate({1u, 1u, 0u}, factory);
        survivor = temporary.find(a);
    }
    assert(survivor->cancel());
}

void ordinaryMetadataCapacity()
{
    using namespace arp::core;
    using namespace arp::rhi::semantics;
    constexpr UploadStagingMetadataBudget budget{2u, 65536u};
    static_assert(!validateUploadStagingMetadataBudget(budget, 1u));
    assert(validateUploadStagingMetadataBudget({}, 1u));
    assert(validateUploadStagingMetadataBudget(budget, 0u));
    assert(validateUploadStagingMetadataBudget({0u, budget.maxCpuMetadataBytes}, 1u));
    assert(validateUploadStagingMetadataBudget({budget.maxLiveSlicesPerPage, 0u}, 1u));
    assert(validateUploadStagingMetadataBudget(
        {std::numeric_limits<std::uint32_t>::max(), budget.maxCpuMetadataBytes}, 2u));
    std::uint32_t nativePages = 0u;
    const auto factory = [&](auto, auto) {
        ++nativePages;
        return true;
    };
    FrameRetiredPageSliceAllocator missing({64u, 1u});
    const auto absent = missing.allocate({8u, 8u, 1u}, factory);
    assert(!absent.success
        && std::string_view(absent.diagnosticId) == "RHI-STAGING-METADATA-SLICE-CAPACITY"
        && !nativePages);

    auto quota = makeShared<CpuMemoryQuota>(budget.maxCpuMetadataBytes);
    {
        CpuMemoryQuotaScope scope(quota);
        FrameRetiredPageSliceAllocator allocator({64u, 1u, budget.maxLiveSlicesPerPage});
        const auto first = allocator.allocate({8u, 8u, 1u}, factory);
        const auto second = allocator.allocate({8u, 8u, 2u}, factory);
        assert(first.success && second.success && nativePages == 1u);
        CpuMemoryQuotaLease pressure(quota, quota->limitBytes() - quota->liveBytes());
        assert(pressure.charged());
        const auto allocations = defaultCpuAllocator().stats().allocationCount;
        const auto refused = allocator.allocate({8u, 8u, 3u}, factory);
        assert(
            !refused.success && refused.diagnosticId == kFrameRetiredPageSliceDiagnosticSliceCount);
        assert(allocator.stats().liveBytes == 16u && nativePages == 1u);
        assert(allocator.cancelAllocation(first));
        const auto reused = allocator.allocate({8u, 8u, 4u}, factory);
        assert(reused.success && reused.offsetBytes == 16u && !allocator.cancelAllocation(first));
        assert(allocator.retireAllocation(second) && allocator.cancelAllocation(reused));
        assert(defaultCpuAllocator().stats().allocationCount == allocations);
    }
    assert(!quota->liveBytes());

    CompletionPageSliceAllocator completion({64u, 1u, 2u});
    const auto first = completion.allocate({8u, 8u, 0u}, factory);
    const auto second = completion.allocate({8u, 8u, 0u}, factory);
    assert(first.success && second.success);
    auto firstToken = completion.find(first);
    const auto allocations = defaultCpuAllocator().stats().allocationCount;
    const auto pages = nativePages;
    const auto refused = completion.allocate({8u, 8u, 0u}, factory);
    assert(!refused.success && refused.diagnosticId == kFrameRetiredPageSliceDiagnosticSliceCount
        && nativePages == pages && defaultCpuAllocator().stats().allocationCount == allocations);
    assert(firstToken->complete());
    const auto reused = completion.allocate({8u, 8u, 0u}, factory);
    assert(reused.success && reused.frameSerial != first.frameSerial && !completion.cancel(first));
    assert(completion.cancel(second) && completion.cancel(reused));
}

void coldStorageContract()
{
    using namespace arp::rhi;
    using namespace arp::rhi::semantics;
    const UploadStagingColdStorageBudget budget{1u, true, {1u, 64u, 64u, 2u, 128u, 8u}, 2u, 65536u};
    using Contract = UploadStagingColdStorageContract;
    assert(!Contract::validate(budget));
    for (const auto backend : {Backend::Null,
             Backend::Vulkan,
             Backend::Metal,
             Backend::WebGPU,
             Backend::WebGL,
             static_cast<Backend>(255u)}) {
        const auto decision = Contract::lowering(backend, budget);
        assert(!decision.originalExecutionAvailable);
        assert(decision.coldPreparationImplemented == (backend == Backend::Vulkan));
        assert(decision.disposition
            == (backend == Backend::Null         ? Contract::Disposition::ValidatorOnly
                    : backend == Backend::Vulkan ? Contract::Disposition::Prototype
                                                 : Contract::Disposition::DiagnosticFailure));
        assert((decision.diagnostic == nullptr) == (backend == Backend::Vulkan));
    }
    auto bad = budget;
    bad.contractVersion = 0u;
    assert(std::string_view(Contract::validate(bad)) == "RHI-STAGING-COLD-STORAGE-VERSION");
    bad = budget;
    bad.prototypeOptIn = false;
    assert(std::string_view(Contract::validate(bad)) == "RHI-STAGING-COLD-STORAGE-OPT-IN");
    bad = budget;
    bad.maxLiveSlicesPerPage = 0u;
    assert(std::string_view(Contract::validate(bad)) == "RHI-STAGING-COLD-STORAGE-SLICE-CAPACITY");
    bad.maxLiveSlicesPerPage = std::numeric_limits<std::uint32_t>::max();
    assert(std::string_view(Contract::validate(bad)) == "RHI-STAGING-COLD-STORAGE-SLICE-CAPACITY");
    bad = budget;
    bad.maxCpuMetadataBytes = 0u;
    assert(std::string_view(Contract::validate(bad)) == "RHI-STAGING-COLD-STORAGE-CPU-CAPACITY");
    bad = budget;
    bad.capacity.totalCapacityBytes = 127u;
    assert(Contract::validate(bad));
    assert(!Contract::lowering(Backend::Vulkan, bad).coldPreparationImplemented);
}

void coldStorageCapacity()
{
    using namespace arp::core;
    auto quota = makeShared<CpuMemoryQuota>(65536u);
    std::uint64_t bytes = 0u;
    {
        CpuMemoryQuotaScope scope(quota);
        FrameRetiredPageSliceAllocator allocator({64u, 2u});
        std::uint32_t created = 0u;
        assert(!allocator.prepareCold(2u, [&](auto index, auto size) {
            assert(index == created && size == 64u);
            ++created;
            return true;
        }));
        assert(created == 2u && allocator.coldStoragePrepared()
            && allocator.stats().allocatedPageCount == 2u
            && allocator.stats().allocatedBytes == 128u);
        bytes = quota->liveBytes();
        assert(bytes);
        CpuMemoryQuotaLease pressure(quota, quota->limitBytes() - bytes);
        assert(pressure.charged());
        auto* previous = std::pmr::set_default_resource(std::pmr::null_memory_resource());
        const auto allocations = defaultCpuAllocator().stats().allocationCount;
        const auto late = [&](auto, auto) {
            ++created;
            return false;
        };
        std::array<FrameRetiredPageSliceAllocation, 4u> slices;
        for (std::size_t index = 0u; index < slices.size(); ++index) {
            slices[index] = allocator.allocate({8u, 8u, index + 1u}, late);
            assert(slices[index].success && slices[index].pageIndex == index / 2u);
        }
        const auto full = allocator.allocate({8u, 8u, 5u}, late);
        assert(!full.success
            && std::string_view(full.diagnosticId) == "RHI-STAGING-COLD-SLICE-CAPACITY"
            && allocator.stats().liveSliceCount == 4u);
        assert(allocator.cancelAllocation(slices[1]));
        const auto reused = allocator.allocate({8u, 8u, 6u}, late);
        assert(reused.success && reused.pageIndex == 0u && reused.offsetBytes == 8u);
        assert(allocator.cancelAllocation(reused) && allocator.retireAllocation(slices[0]));
        const auto whole = allocator.allocate({64u, 8u, 7u}, late);
        assert(whole.success && whole.pageIndex == 0u && whole.offsetBytes == 0u);
        const auto noBytes = allocator.allocate({64u, 8u, 8u}, late);
        assert(
            !noBytes.success && noBytes.diagnosticId == kFrameRetiredPageSliceDiagnosticPageCount);
        assert(allocator.cancelAllocation(whole) && allocator.retireAllocation(slices[2])
            && allocator.retireAllocation(slices[3]) && !allocator.stats().liveSliceCount);
        assert(std::string_view(allocator.prepareCold(2u, late))
            == "RHI-STAGING-COLD-PREPARATION-STATE");
        assert(created == 2u && allocations == defaultCpuAllocator().stats().allocationCount);
        std::pmr::set_default_resource(previous);
    }
    assert(!quota->liveBytes());
    for (const auto available : {bytes, bytes - 1u, std::uint64_t{0u}}) {
        CpuMemoryQuotaLease pressure(quota, quota->limitBytes() - available);
        CpuMemoryQuotaScope scope(quota);
        FrameRetiredPageSliceAllocator allocator({64u, 2u});
        std::uint32_t created = 0u;
        const auto factory = [&](auto, auto) {
            ++created;
            return true;
        };
        const auto* diagnostic = allocator.prepareCold(2u, factory);
        assert((diagnostic == nullptr) == (available == bytes));
        if (available != bytes) {
            assert(!allocator.coldStoragePrepared() && !allocator.stats().allocatedPageCount);
            const auto before = created;
            assert(!allocator.allocate({8u, 8u, 1u}, factory).success && created == before);
        }
    }
    assert(!quota->liveBytes());
    for (const bool throws : {false, true}) {
        FrameRetiredPageSliceAllocator allocator({64u, 2u});
        std::uint32_t calls = 0u;
        assert(allocator.prepareCold(2u, [&](auto index, auto) {
            ++calls;
            if (!index)
                return true;
            if (throws)
                throw std::bad_alloc{};
            return false;
        }));
        assert(calls == 2u && !allocator.coldStoragePrepared()
            && !allocator.stats().allocatedPageCount);
        assert(!allocator
                   .allocate({8u, 8u, 1u},
                       [&](auto, auto) {
                           ++calls;
                           return true;
                       })
                   .success
            && calls == 2u);
    }
}

void pageCreationAdmitsMetadataBeforeFactory()
{
    using namespace arp::core;
    auto quota = makeShared<CpuMemoryQuota>(65536u);
    std::uint64_t metadataBytes = 0u;
    {
        FrameRetiredPageSliceAllocator allocator({64u, 1u, 1u});
        CpuMemoryQuotaScope scope(quota);
        std::optional<CpuMemoryQuotaLease> pressure;
        std::uint32_t calls = 0u;
        const auto allocation = allocator.allocate({8u, 8u, 1u}, [&](auto index, auto bytes) {
            assert(index == 0u && bytes == 64u);
            ++calls;
            metadataBytes = quota->liveBytes();
            // Publishing a backend-created page must need no further CPU
            // allocation, including the first slice's metadata.
            pressure.emplace(quota, quota->limitBytes() - metadataBytes);
            return true;
        });
        assert(allocation.success && calls == 1u);
        assert(
            allocator.stats().allocatedPageCount == 1u && allocator.stats().liveSliceCount == 1u);
        assert(allocator.cancelAllocation(allocation));
    }
    assert(metadataBytes && !quota->liveBytes());
    for (const auto available : {std::uint64_t{0u}, metadataBytes - 1u}) {
        FrameRetiredPageSliceAllocator allocator({64u, 1u, 1u});
        std::uint32_t calls = 0u;
        const auto factory = [&](auto index, auto bytes) {
            assert(index == 0u && bytes == 64u);
            ++calls;
            return true;
        };
        {
            CpuMemoryQuotaLease pressure(quota, quota->limitBytes() - available);
            CpuMemoryQuotaScope scope(quota);
            bool failed = false;
            try {
                allocator.allocate({8u, 8u, 1u}, factory);
            } catch (const std::bad_alloc&) {
                failed = true;
            }
            assert(failed && calls == 0u);
            assert(!allocator.stats().allocatedPageCount && !allocator.stats().liveSliceCount
                && !allocator.stats().successfulAllocationCount);
        }
        const auto retry = allocator.allocate({8u, 8u, 1u}, factory);
        assert(retry.success && calls == 1u && retry.pageIndex == 0u && retry.offsetBytes == 0u);
        assert(allocator.cancelAllocation(retry));
    }
    assert(!quota->liveBytes());
}

void explicitMetadataResourceOwnsNestedStorage()
{
    using namespace arp::core;
    auto pressure = makeShared<CpuMemoryQuota>(1u);
    std::array<std::byte, 4096u> storage{};
    std::pmr::monotonic_buffer_resource resource(
        storage.data(), storage.size(), std::pmr::null_memory_resource());
    const auto allocations = defaultCpuAllocator().stats().allocationCount;
    std::uint32_t created = 0u;
    const auto factory = [&](auto, auto) {
        ++created;
        return true;
    };
    {
        CpuMemoryQuotaScope scope(pressure);
        FrameRetiredPageSliceAllocator ordinary({64u, 2u, 3u}, &resource);
        const auto first = ordinary.allocate({8u, 8u, 1u}, factory);
        const auto second = ordinary.allocate({8u, 8u, 2u}, factory);
        const auto third = ordinary.allocate({8u, 8u, 3u}, factory);
        const auto nextPage = ordinary.allocate({64u, 8u, 4u}, factory);
        assert(first.success && second.success && third.success && nextPage.success);
        assert(created == 2u && ordinary.stats().liveSliceCount == 4u);
        assert(ordinary.cancelAllocation(first) && ordinary.cancelAllocation(second)
            && ordinary.cancelAllocation(third) && ordinary.cancelAllocation(nextPage));

        FrameRetiredPageSliceAllocator cold({64u, 2u}, &resource);
        assert(!cold.prepareCold(2u, factory));
        assert(created == 4u);
        for (std::uint64_t serial = 1u; serial <= 4u; ++serial)
            assert(cold.allocate({8u, 8u, serial}, factory).success);
        const auto exhausted = cold.allocate({8u, 8u, 5u}, factory);
        assert(!exhausted.success
            && std::string_view(exhausted.diagnosticId) == "RHI-STAGING-COLD-SLICE-CAPACITY");
        assert(created == 4u);
    }
    assert(defaultCpuAllocator().stats().allocationCount == allocations);
    assert(!pressure->liveBytes());

    auto tokenQuota = makeShared<CpuMemoryQuota>(65536u);
    std::uint64_t tokenBytes = 0u;
    {
        CpuMemoryQuotaScope scope(tokenQuota);
        auto probe = makeShared<CompletionPageSliceReservation>();
        tokenBytes = tokenQuota->liveBytes();
    }
    assert(tokenBytes && !tokenQuota->liveBytes());
    std::shared_ptr<CompletionPageSliceReservation> survivor;
    {
        CpuMemoryQuotaLease occupied(tokenQuota, tokenQuota->limitBytes() - tokenBytes);
        CpuMemoryQuotaScope scope(tokenQuota);
        CompletionPageSliceAllocator completion({64u, 1u, 1u}, &resource);
        // Only the independently retained completion token may use core storage.
        // Every owner-thread metadata array must fit the supplied resource.
        const auto admitted = completion.allocate({8u, 8u, 1u}, factory);
        assert(admitted.success && tokenQuota->liveBytes() == tokenQuota->limitBytes());
        survivor = completion.find(admitted);
        assert(survivor);
    }
    assert(tokenQuota->liveBytes() == tokenBytes);
    resource.release();
    assert(survivor->complete());
    survivor.reset();
    assert(!tokenQuota->liveBytes());

    const auto beforeRefusal = created;
    FrameRetiredPageSliceAllocator refused({64u, 1u, 1u}, std::pmr::null_memory_resource());
    bool allocationFailed = false;
    try {
        refused.allocate({8u, 8u, 1u}, factory);
    } catch (const std::bad_alloc&) {
        allocationFailed = true;
    }
    assert(allocationFailed && created == beforeRefusal && !refused.stats().allocatedPageCount);

    FrameRetiredPageSliceAllocator coldRefused({64u, 1u}, std::pmr::null_memory_resource());
    assert(std::string_view(coldRefused.prepareCold(2u, factory))
        == "RHI-STAGING-COLD-STORAGE-CPU-ALLOCATION");
    assert(created == beforeRefusal && !coldRefused.stats().allocatedPageCount);

    CompletionPageSliceAllocator completionRefused({64u, 1u, 1u}, std::pmr::null_memory_resource());
    allocationFailed = false;
    try {
        completionRefused.allocate({8u, 8u, 1u}, factory);
    } catch (const std::bad_alloc&) {
        allocationFailed = true;
    }
    assert(allocationFailed && created == beforeRefusal
        && !completionRefused.stats().allocatedPageCount);
}

int main()
{
    exactCallbackReservations();
    ordinaryMetadataCapacity();
    coldStorageContract();
    coldStorageCapacity();
    pageCreationAdmitsMetadataBeforeFactory();
    explicitMetadataResourceOwnsNestedStorage();
    using arp::core::FrameRetiredPageSliceAllocator;
    using arp::core::FrameRetiredPageSliceAllocatorDesc;
    using arp::core::FrameRetiredPageSliceRequest;

    FrameRetiredPageSliceAllocator allocator({64, 2, 2});
    std::uint32_t createdPages = 0;
    auto createPage = [&](std::uint32_t pageIndex, std::uint64_t capacityBytes) {
        assert(pageIndex == createdPages);
        assert(capacityBytes == 64);
        ++createdPages;
        return true;
    };

    auto first = allocator.allocate({8, 8, 1}, createPage);
    assert(first.success);
    assert(first.pageIndex == 0);
    assert(first.offsetBytes == 0);
    assert(first.sizeBytes == 8);
    assert(first.frameSerial == 1);

    auto second = allocator.allocate({8, 16, 2}, createPage);
    assert(second.success);
    assert(second.pageIndex == 0);
    assert(second.offsetBytes == 16);
    assert(second.sizeBytes == 8);

    auto third = allocator.allocate({48, 8, 3}, createPage);
    assert(third.success);
    assert(third.pageIndex == 1);
    assert(third.offsetBytes == 0);
    assert(createdPages == 2);

    auto tooLarge = allocator.allocate({65, 8, 4, "oversized-upload"}, createPage);
    assert(!tooLarge.success);
    assert(tooLarge.diagnostics != nullptr);
    assert(tooLarge.diagnosticId == arp::core::kFrameRetiredPageSliceDiagnosticRequestExceedsPage);
    assert(allocator.stats().lastRequestBytes == 65);
    assert(allocator.stats().lastPageSizeBytes == 64);
    assert(allocator.stats().lastAllocatedBytes == 128);
    assert(allocator.stats().lastRequestFrameSerial == 4);
    assert(allocator.stats().lastRequestAlignmentBytes == 8);
    assert(allocator.stats().lastAllocatedPageCount == 2);
    assert(allocator.stats().lastMaxPageCount == 2);
    assert(!allocator.stats().lastRequestSucceeded);

    auto exhausted = allocator.allocate({48, 8, 5}, createPage);
    assert(!exhausted.success);
    assert(allocator.stats().failedAllocationCount == 2);

    assert(allocator.stats().allocatedPageCount == 2);
    assert(allocator.stats().successfulAllocationCount == 3);
    assert(allocator.stats().liveSliceCount == 3);
    assert(allocator.stats().allocatedBytes == 128);
    assert(allocator.stats().peakLiveBytes == 64);

    // A later generation may finish first; only its exact allocation retires.
    assert(allocator.retireAllocation(second));
    assert(!allocator.retireAllocation(second) && allocator.stats().liveSliceCount == 2u);
    assert(allocator.retireAllocation(first));
    assert(allocator.stats().liveSliceCount == 1);
    assert(allocator.stats().retiredSliceCount == 2);

    auto afterRetire = allocator.allocate({32, 32, 6}, createPage);
    assert(afterRetire.success);
    assert(afterRetire.pageIndex == 0);
    assert(afterRetire.offsetBytes == 0);

    FrameRetiredPageSliceAllocator invalidAlignment({64, 1, 1});
    auto invalid = invalidAlignment.allocate({8, 3, 1}, createPage);
    assert(!invalid.success);
    assert(invalid.diagnosticId == arp::core::kFrameRetiredPageSliceDiagnosticAlignmentInvalid);

    FrameRetiredPageSliceAllocator failingFactory({64, 1, 1});
    auto failedPage = failingFactory.allocate(
        FrameRetiredPageSliceRequest{8, 8, 1}, [](std::uint32_t, std::uint64_t) {
            return false;
        });
    assert(!failedPage.success);
    assert(failedPage.diagnosticId == arp::core::kFrameRetiredPageSliceDiagnosticPageCreate);
    assert(failingFactory.stats().allocatedPageCount == 0);
    assert(failingFactory.stats().failedAllocationCount == 1);

    return 0;
}
