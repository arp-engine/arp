#pragma once

#include "core/memory/shared_storage.h"

#include <atomic>
#include <limits>
#include <stdexcept>

namespace arp::core {

// Fixed storage, one producer and one consumer. The consumer peeks then releases
// the slot after copying or consuming its contents. Semantic acknowledgement and
// waiting/back-pressure policy belong to the domain, not this container.
template <typename T> class SpscEventQueue final {
public:
    explicit SpscEventQueue(std::size_t capacity, storage::Storage owner = {})
        : slots_(storage::StorageAllocator<T>{storage::cpuStorage(std::move(owner))})
    {
        if (!capacity || capacity == std::numeric_limits<std::size_t>::max())
            throw std::invalid_argument("CORE-SPSC-EVENT-CAPACITY");
        slots_.resize(capacity + 1);
    }

    template <typename Prepare> void prepare(Prepare&& prepareValue)
    {
        for (auto& slot : slots_)
            prepareValue(slot);
    }

    T* tryWritable() noexcept
    {
        const auto tail = tail_.load(std::memory_order_relaxed);
        return next(tail) == head_.load(std::memory_order_acquire) ? nullptr : &slots_[tail];
    }

    // Exactly one successful tryWritable must precede commitWrite.
    void commitWrite() noexcept
    {
        tail_.store(next(tail_.load(std::memory_order_relaxed)), std::memory_order_release);
    }

    const T* tryFront() const noexcept
    {
        const auto head = head_.load(std::memory_order_relaxed);
        return head == tail_.load(std::memory_order_acquire) ? nullptr : &slots_[head];
    }

    void pop() noexcept
    {
        head_.store(next(head_.load(std::memory_order_relaxed)), std::memory_order_release);
    }

    // Consumer-only, after a successful peek. Clear owned data before release
    // makes this slot writable on the producer; preserve nested reservations.
    template <typename Reset> void pop(Reset&& reset) noexcept(noexcept(reset(slots_[0])))
    {
        reset(slots_[head_.load(std::memory_order_relaxed)]);
        pop();
    }

    std::size_t capacity() const noexcept { return slots_.size() - 1; }

private:
    std::size_t next(std::size_t value) const noexcept
    {
        return value + 1 == slots_.size() ? 0 : value + 1;
    }

    storage::Vector<T> slots_;
    std::atomic<std::size_t> head_{0};
    std::atomic<std::size_t> tail_{0};
};

} // namespace arp::core
