#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/frontend/memory/completion_page_slice_allocator.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <utility>

namespace arp::rhi {

// Backend-private lowering describes only the exact allocator reservation.
// It deliberately carries no native handle, mapped address or payload label.
struct RecordedStagingUploadSlice {
    std::uint32_t pageIndex = 0u;
    std::uint64_t offsetBytes = 0u;
    std::uint64_t sizeBytes = 0u;
    std::uint64_t frameSerial = 0u;
};

// Staging allocations belong to command recording until queue acceptance.
// The journal is transferred from encoder to command buffer. Destruction
// before acceptance cancels exact slices in reverse allocation order; queue
// acceptance commits ownership to the backend completion/retirement path.
class RecordedStagingUploadJournal final {
public:
    RecordedStagingUploadJournal() = default;

    ~RecordedStagingUploadJournal() { rollback(); }

    RecordedStagingUploadJournal(const RecordedStagingUploadJournal&) = delete;
    RecordedStagingUploadJournal& operator=(const RecordedStagingUploadJournal&) = delete;

    // Metadata only: the caller must separately admit pool/page storage and
    // initialized byte provenance before allocating a slice. Failed preparation
    // is sticky; a second preparation cannot reopen this journal.
    static constexpr std::uint64_t metadataBytesRequired(std::size_t maxEntries) noexcept
    {
        return maxEntries > std::numeric_limits<std::uint64_t>::max() / sizeof(Entry)
            ? std::numeric_limits<std::uint64_t>::max()
            : std::uint64_t{maxEntries} * sizeof(Entry);
    }

    const char* prepareBounded(std::size_t maxEntries, std::uint64_t maxCpuMetadataBytes) noexcept
    {
        if (prepared_)
            return "RHI-STAGING-JOURNAL-PREPARATION-STATE";
        prepared_ = true;
        if (maxEntries > entries_.max_size()) {
            preparationFailure_ = "RHI-STAGING-JOURNAL-ENTRY-RANGE";
            return preparationFailure_;
        }
        if (maxCpuMetadataBytes < metadataBytesRequired(maxEntries)) {
            preparationFailure_ = "RHI-STAGING-JOURNAL-CPU-CAPACITY";
            return preparationFailure_;
        }
        try {
            entries_.reserve(maxEntries);
        } catch (const std::bad_alloc&) {
            preparationFailure_ = "RHI-STAGING-JOURNAL-COLD-ALLOCATION";
            return preparationFailure_;
        }
        maxEntries_ = maxEntries;
        return nullptr;
    }

    const char* preflightEnlist() const noexcept
    {
        if (!prepared_)
            return "RHI-STAGING-JOURNAL-PREPARATION-STATE";
        if (preparationFailure_)
            return preparationFailure_;
        return entries_.size() >= maxEntries_ ? "RHI-STAGING-JOURNAL-ENTRY-CAPACITY" : nullptr;
    }

    // The allocator ledger and native page survive the pool facade. Only an
    // exact-completion backend may enlist; a borrowed pool cannot provide custody.
    template <typename Pool>
    bool enlist(std::shared_ptr<Pool> pool,
        const RecordedStagingUploadSlice& slice,
        std::shared_ptr<void> resourceOwner = {})
    {
        if (!pool || slice.sizeBytes == 0u || preflightEnlist())
            return false;
        Entry entry;
        entry.pool = pool.get();
        entry.owner = std::move(pool);
        entry.resourceOwner = std::move(resourceOwner);
        entry.pageIndex = slice.pageIndex;
        entry.offsetBytes = slice.offsetBytes;
        entry.sizeBytes = slice.sizeBytes;
        entry.frameSerial = slice.frameSerial;
        entry.cancel = [](void* owner, const Entry& value) noexcept {
            return static_cast<Pool*>(owner)->cancel(RecordedStagingUploadSlice{
                value.pageIndex,
                value.offsetBytes,
                value.sizeBytes,
                value.frameSerial,
            });
        };
        entry.complete = [](void* owner, const Entry& value) noexcept {
            return static_cast<Pool*>(owner)->retire(RecordedStagingUploadSlice{
                value.pageIndex, value.offsetBytes, value.sizeBytes, value.frameSerial});
        };
        entries_.push_back(std::move(entry));
        return true;
    }

    // Exact immutable tokens already carry their slice identity. Retain them
    // directly instead of allocating a per-upload forwarding pool wrapper.
    bool enlist(std::shared_ptr<core::CompletionPageSliceReservation> reservation,
        std::shared_ptr<void> resourceOwner = {})
    {
        if (!reservation || !reservation->allocation().success
            || reservation->state() != core::CompletionPageSliceReservation::State::Pending
            || preflightEnlist())
            return false;
        const auto& allocation = reservation->allocation();
        Entry entry;
        entry.pool = reservation.get();
        entry.owner = std::move(reservation);
        entry.resourceOwner = std::move(resourceOwner);
        entry.pageIndex = allocation.pageIndex;
        entry.offsetBytes = allocation.offsetBytes;
        entry.sizeBytes = allocation.sizeBytes;
        entry.frameSerial = allocation.frameSerial;
        entry.cancel = [](void* owner, const Entry&) noexcept {
            return static_cast<core::CompletionPageSliceReservation*>(owner)->cancel();
        };
        entry.complete = [](void* owner, const Entry&) noexcept {
            return static_cast<core::CompletionPageSliceReservation*>(owner)->complete();
        };
        entries_.push_back(std::move(entry));
        return true;
    }

    // Queue acceptance must retain this journal. Invoke only after the issuing
    // command's real completion; unrelated completion cannot consume entries.
    bool retireCompleted() noexcept
    {
        bool success = true;
        while (!entries_.empty()) {
            auto entry = std::move(entries_.back());
            entries_.pop_back();
            success = entry.complete(entry.pool, entry) && success;
        }
        return success;
    }

    bool rollbackLast() noexcept
    {
        if (entries_.empty())
            return false;
        auto entry = std::move(entries_.back());
        entries_.pop_back();
        return entry.cancel(entry.pool, entry);
    }

    bool rollback() noexcept
    {
        bool success = true;
        while (!entries_.empty()) {
            success = rollbackLast() && success;
        }
        return success;
    }

    void commit() noexcept { entries_.clear(); }

    bool empty() const noexcept { return entries_.empty(); }

    std::size_t size() const noexcept { return entries_.size(); }

    bool prepared() const noexcept { return prepared_ && !preparationFailure_; }

private:
    struct Entry {
        std::shared_ptr<void> owner;
        std::shared_ptr<void> resourceOwner;
        void* pool = nullptr;
        std::uint32_t pageIndex = 0u;
        std::uint64_t offsetBytes = 0u;
        std::uint64_t sizeBytes = 0u;
        std::uint64_t frameSerial = 0u;
        bool (*cancel)(void*, const Entry&) noexcept = nullptr;
        bool (*complete)(void*, const Entry&) noexcept = nullptr;
    };

    core::pmr::Vector<Entry> entries_{&core::defaultCpuMemoryResource()};
    std::size_t maxEntries_ = 0u;
    const char* preparationFailure_ = nullptr;
    bool prepared_ = false;
};

} // namespace arp::rhi
