#pragma once

#include "core/ownership/monotonic_id_sequence.h"
#include "rhi/frontend/memory/page_slice_allocator.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>

namespace arp::core {

// An exact reservation is resolved once by its original completion owner.
// Resolving may run on a callback thread; allocator mutation stays on the
// serialized allocating thread. Retaining this token never retains a facade.
class CompletionPageSliceReservation final {
public:
    enum class State : std::uint8_t { Pending, Cancelled, Completed };

    const FrameRetiredPageSliceAllocation& allocation() const noexcept { return allocation_; }

    State state() const noexcept { return state_.load(std::memory_order_acquire); }

    bool cancel() noexcept { return resolve(State::Cancelled); }

    bool complete() noexcept { return resolve(State::Completed); }

private:
    friend class CompletionPageSliceAllocator;

    bool resolve(State resolved) noexcept
    {
        auto expected = State::Pending;
        return state_.compare_exchange_strong(
            expected, resolved, std::memory_order_release, std::memory_order_relaxed);
    }

    FrameRetiredPageSliceAllocation allocation_;
    std::atomic<State> state_{State::Pending};
};

class CompletionPageSliceAllocator final {
public:
    explicit CompletionPageSliceAllocator(FrameRetiredPageSliceAllocatorDesc desc,
        std::pmr::memory_resource* resource = &defaultCpuMemoryResource())
        : slices_(desc, resource), reservations_(resource),
          maxReservations_(std::uint64_t{desc.maxPageCount} * desc.maxLiveSlicesPerPage)
    {}

    CompletionPageSliceAllocator(const CompletionPageSliceAllocator&) = delete;
    CompletionPageSliceAllocator& operator=(const CompletionPageSliceAllocator&) = delete;

    template <typename PageFactory>
    FrameRetiredPageSliceAllocation allocate(
        FrameRetiredPageSliceRequest request, PageFactory&& factory)
    {
        collect();
        if (!maxReservations_ || maxReservations_ > std::numeric_limits<std::uint32_t>::max())
            return reject(
                "RHI-STAGING-METADATA-SLICE-CAPACITY", "RHI-STAGING-METADATA-SLICE-CAPACITY");
        if (reservations_.size() >= maxReservations_)
            return reject(kFrameRetiredPageSliceDiagnosticSliceCount,
                kFrameRetiredPageSliceDiagnosticSliceCount);
        // Admit the complete directory before a token or native page exists.
        // Subsequent appends cannot grow it beyond the declared live count.
        reservations_.reserve(static_cast<std::size_t>(maxReservations_));
        // Generation is non-recycling across allocator instances. An external
        // frame/recording serial cannot make an old reservation current again.
        const auto generation = generations_.tryAcquire();
        if (!generation)
            return reject(
                "exact slice generation exhausted", "ARP-RHI-STAGING-GENERATION-EXHAUSTED");
        auto reservation = makeShared<CompletionPageSliceReservation>();
        reservations_.push_back(reservation);
        request.frameSerial = generation;
        try {
            reservation->allocation_ =
                slices_.allocate(request, std::forward<PageFactory>(factory));
        } catch (...) {
            reservations_.pop_back();
            throw;
        }
        if (!reservation->allocation_.success)
            reservations_.pop_back();
        return reservation->allocation_;
    }

    std::shared_ptr<CompletionPageSliceReservation> find(
        const FrameRetiredPageSliceAllocation& allocation) const noexcept
    {
        if (!allocation.success)
            return {};
        for (const auto& reservation : reservations_) {
            const auto& a = reservation->allocation();
            if (a.pageIndex == allocation.pageIndex && a.offsetBytes == allocation.offsetBytes
                && a.sizeBytes == allocation.sizeBytes && a.frameSerial == allocation.frameSerial
                && reservation->state() == CompletionPageSliceReservation::State::Pending)
                return reservation;
        }
        return {};
    }

    bool cancel(const FrameRetiredPageSliceAllocation& allocation) noexcept
    {
        const auto reservation = find(allocation);
        if (!reservation || !reservation->cancel())
            return false;
        collect();
        return true;
    }

    void collect() noexcept
    {
        auto end = std::remove_if(
            reservations_.begin(), reservations_.end(), [this](const auto& reservation) {
                switch (reservation->state()) {
                case CompletionPageSliceReservation::State::Pending:
                    return false;
                case CompletionPageSliceReservation::State::Cancelled:
                    return slices_.cancelAllocation(reservation->allocation());
                case CompletionPageSliceReservation::State::Completed:
                    return slices_.retireAllocation(reservation->allocation());
                }
                return false;
            });
        reservations_.erase(end, reservations_.end());
    }

    FrameRetiredPageSliceAllocatorStats stats() noexcept
    {
        collect();
        auto result = slices_.stats();
        result.failedAllocationCount += std::min(reservationRejections_,
            std::numeric_limits<std::uint32_t>::max() - result.failedAllocationCount);
        return result;
    }

private:
    FrameRetiredPageSliceAllocation reject(const char* diagnostic, const char* id) noexcept
    {
        if (reservationRejections_ != std::numeric_limits<std::uint32_t>::max())
            ++reservationRejections_;
        return {false, diagnostic, 0u, 0u, 0u, 0u, id};
    }

    FrameRetiredPageSliceAllocator slices_;
    pmr::Vector<std::shared_ptr<CompletionPageSliceReservation>> reservations_;
    std::uint64_t maxReservations_ = 0u;
    std::uint32_t reservationRejections_ = 0u;
    inline static MonotonicIdSequence generations_;
};

} // namespace arp::core
