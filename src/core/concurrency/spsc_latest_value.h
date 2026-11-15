#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace arp::core {

// Three exclusively owned slots: producer, consumer and exchange. Only complete
// values may be published: an unread value may be replaced by a later value.
// Prepare nested storage in all three slots before starting either thread.
template <typename T> class SpscLatestValue final {
public:
    SpscLatestValue() = default;
    SpscLatestValue(const SpscLatestValue&) = delete;
    SpscLatestValue& operator=(const SpscLatestValue&) = delete;

    template <typename Prepare> void prepare(Prepare&& prepareValue)
    {
        for (auto& slot : slots_)
            prepareValue(slot);
    }

    T& writable() noexcept { return slots_[write_]; }

    void publish() noexcept
    {
        write_ = middle_.exchange(write_ | dirty, std::memory_order_acq_rel) & indexMask;
    }

    // Producer-only. Reclaim an overwritten unread value as soon as its slot
    // returns to this producer, including when no further publication follows.
    template <typename Reset> void publish(Reset&& reset) noexcept(noexcept(reset(slots_[write_])))
    {
        publish();
        reset(slots_[write_]);
    }

    // The result remains immutable until releaseAcquired or the next acquisition.
    // No mutex, spinning, notification wait or producer callback is involved.
    const T* tryAcquireLatest() noexcept
    {
        if ((middle_.load(std::memory_order_acquire) & dirty) == 0)
            return nullptr;
        read_ = middle_.exchange(read_, std::memory_order_acq_rel) & indexMask;
        return &slots_[read_];
    }

    // Consumer-only. Invalidate the acquired value after copying it into local
    // storage. Reset may release nested ownership while retaining capacity;
    // it runs before this slot can be returned to the producer by acquisition.
    template <typename Reset>
    void releaseAcquired(Reset&& reset) noexcept(noexcept(reset(slots_[read_])))
    {
        reset(slots_[read_]);
    }

private:
    static constexpr std::uint32_t dirty = 4;
    static constexpr std::uint32_t indexMask = 3;
    std::array<T, 3> slots_{};
    std::uint32_t write_ = 0;
    std::uint32_t read_ = 1;
    std::atomic<std::uint32_t> middle_{2};
};

} // namespace arp::core
