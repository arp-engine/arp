#pragma once

#include "core/concurrency/spsc_event_queue.h"
#include "core/concurrency/spsc_latest_value.h"
#include "core/diagnostics/diagnostic_error.h"

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace arp::renderer {

struct RenderStamp {
    std::uint64_t epoch = 0, revision = 0, tick = 0, eventWatermark = 0;
    double simulationTime = 0;
    std::chrono::steady_clock::time_point publishedAt{};
};

// Domain State and Events own their data. The transport never calls into a
// scene or invokes domain code on another thread. A producer reserves event
// capacity before publishing the corresponding complete state. Publish a state
// covering each event batch before reserving further batches: otherwise a
// producer could fill its unacknowledged budget without a commit-able state.
template <typename State, typename Events> class RenderExchange {
public:
    explicit RenderExchange(std::size_t eventCapacity, core::storage::Storage storage = {})
        : events_(eventCapacity, std::move(storage))
    {}

    template <typename PrepareState, typename PrepareEvents>
    void prepare(PrepareState&& state, PrepareEvents&& events)
    {
        states_.prepare(std::forward<PrepareState>(state));
        events_.prepare(std::forward<PrepareEvents>(events));
    }

    State& writableState() noexcept { return states_.writable(); }

    void publishState() noexcept { states_.publish(); }

    template <typename Reset>
    void publishState(Reset&& reset) noexcept(noexcept(states_.publish(reset)))
    {
        states_.publish(reset);
    }

    const State* tryAcquireLatest() noexcept { return states_.tryAcquireLatest(); }

    template <typename Reset>
    void releaseLatestState(Reset&& reset) noexcept(noexcept(states_.releaseAcquired(reset)))
    {
        states_.releaseAcquired(reset);
    }

    // Producer-only back-pressure. Timed notification wait handles a notify
    // racing the check without ever taking this mutex on the display thread.
    Events* writableEvents()
    {
        if (producedBatches_ == UINT64_MAX)
            throw core::DiagnosticError("PRESENTATION-EVENT-BATCH-SEQUENCE-EXHAUSTED");
        while (!cancelled_.load(std::memory_order_acquire)) {
            // Staging releases the ring slot, but not semantic credit. Bound
            // all uncommitted batches as well as queued batches, so replacing
            // complete states cannot require unbounded transaction staging.
            if (producedBatches_ - acknowledgedBatches_.load(std::memory_order_acquire)
                < events_.capacity())
                if (auto* slot = events_.tryWritable())
                    return slot;
            std::unique_lock lock(producerMutex_);
            backpressureWaits_.fetch_add(1, std::memory_order_relaxed);
            producerWake_.wait_for(lock, std::chrono::milliseconds(1));
        }
        return nullptr;
    }

    void publishEvents() noexcept
    {
        ++producedBatches_;
        events_.commitWrite();
    }

    const Events* tryConsumeEvents() const noexcept { return events_.tryFront(); }

    // Copy the event into display-owned staging before releasing this slot.
    // Releasing capacity is deliberately distinct from semantic acknowledgement.
    void releaseEventsForStaging() noexcept
    {
        events_.pop();
        ++stagedBatches_;
        producerWake_.notify_one();
    }

    template <typename Reset>
    void releaseEventsForStaging(Reset&& reset) noexcept(noexcept(events_.pop(reset)))
    {
        events_.pop(reset);
        ++stagedBatches_;
        producerWake_.notify_one();
    }

    void acknowledgeStagedEvents(std::uint64_t watermark) noexcept
    {
        acknowledged_.store(watermark, std::memory_order_release);
        acknowledgedBatches_.store(stagedBatches_, std::memory_order_release);
        producerWake_.notify_one();
    }

    void acknowledgeEvents(std::uint64_t watermark) noexcept
    {
        releaseEventsForStaging();
        acknowledgeStagedEvents(watermark);
    }

    std::size_t eventCapacity() const noexcept { return events_.capacity(); }

    std::uint64_t acknowledged() const noexcept
    {
        return acknowledged_.load(std::memory_order_acquire);
    }

    std::uint64_t backpressureWaitCount() const noexcept
    {
        return backpressureWaits_.load(std::memory_order_relaxed);
    }

    void cancel() noexcept
    {
        cancelled_.store(true, std::memory_order_release);
        producerWake_.notify_all();
    }

    bool cancelled() const noexcept { return cancelled_.load(std::memory_order_acquire); }

private:
    core::SpscLatestValue<State> states_;
    core::SpscEventQueue<Events> events_;
    std::atomic<std::uint64_t> acknowledged_{0};
    std::atomic<std::uint64_t> acknowledgedBatches_{0};
    std::atomic<std::uint64_t> backpressureWaits_{0};
    std::uint64_t producedBatches_ = 0, stagedBatches_ = 0;
    std::atomic_bool cancelled_{false};
    std::mutex producerMutex_;
    std::condition_variable producerWake_;
};

} // namespace arp::renderer
