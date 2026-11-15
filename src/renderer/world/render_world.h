#pragma once

#include "core/container/array_view.h"
#include "core/diagnostics/diagnostic_error.h"
#include "renderer/world/render_exchange.h"

#include <algorithm>
#include <cmath>
#include <thread>
#include <utility>

namespace arp::renderer {

struct RenderWorldDesc {
    std::uint64_t epoch = 0;
    std::size_t maxStagedEventBatches = 0, eventBatchesPerDisplayFrame = 0;
};
enum class RenderWorldUpdateStatus {
    NoNewState,
    WaitingForEvents,
    BudgetExhausted,
    Committed,
    WrongThread,
    InvalidClock,
    InvalidState,
    InvalidEvent,
    RuntimeRejected
};

struct RenderWorldTelemetry {
    std::uint64_t displayFrames = 0, committedStates = 0, skippedStateRevisions = 0;
    std::uint64_t eventWaitFrames = 0, budgetExhaustedFrames = 0, rejectedCommitFrames = 0;
    std::size_t peakStagedEventBatches = 0;
    std::chrono::nanoseconds receiveCost{}, displayUpdateCost{};
    double committedStateAgeSeconds = 0;
    bool stateAgeKnown = false;
    RenderWorldUpdateStatus lastStatus = RenderWorldUpdateStatus::NoNewState;
};

// Render-world receive/update coordinator. Runtime performs presentation work
// and owns the persistent RenderScene; both run on the same display owner.
// State has a RenderStamp stamp. Events owns its payload and carries
// epoch, firstSequence, lastSequence, tick and simulationTime. Runtime owns
// ordinary presentation objects and players, never a logical-world reference.
// Runtime's commit(state, events) must be transactional: false preserves all
// previously committed objects, clocks and one-shot playback history.
// prepareState/prepareEvents and noexcept resetState/resetEvents maintain
// descriptor-sized storage. Resets release resource leases without allocating.
// updateDisplay runs for every valid display frame, including while logic stalls.
// These local runtime calls do not cross the publication boundary.
template <class State, class Events, class Runtime> class RenderWorld final {
    static_assert(noexcept(std::declval<Runtime&>().resetState(std::declval<State&>())),
        "Render state reset must preserve storage without throwing.");
    static_assert(noexcept(std::declval<Runtime&>().resetEvents(std::declval<Events&>())),
        "Render event reset must preserve storage without throwing.");

public:
    RenderWorld(RenderWorldDesc desc, RenderExchange<State, Events>& exchange, Runtime& runtime)
        : desc_(desc), exchange_(exchange), runtime_(runtime)
    {
        if (!desc.epoch || !desc.maxStagedEventBatches || !desc.eventBatchesPerDisplayFrame
            || desc.maxStagedEventBatches < exchange.eventCapacity())
            throw core::DiagnosticError("PRESENTATION-WORLD-BUDGET");
        staged_.resize(desc.maxStagedEventBatches);
        for (auto& events : staged_)
            runtime_.prepareEvents(events);
        runtime_.prepareState(pending_);
        committed_.epoch = desc.epoch;
    }

    RenderWorldUpdateStatus update(double displayDeltaSeconds)
    {
        if (owner_ != std::this_thread::get_id())
            return RenderWorldUpdateStatus::WrongThread;
        if (!std::isfinite(displayDeltaSeconds) || displayDeltaSeconds < 0)
            return RenderWorldUpdateStatus::InvalidClock;
        const auto begin = std::chrono::steady_clock::now();
        const auto previousRevision = committed_.revision;
        const auto status = receive();
        const auto received = std::chrono::steady_clock::now();
        // The runtime receives authoritative known time, never accumulated wall
        // time as a substitute for missing simulation progress.
        runtime_.updateDisplay(displayDeltaSeconds, committed_);
        const auto displayed = std::chrono::steady_clock::now();
        ++telemetry_.displayFrames;
        telemetry_.lastStatus = status;
        telemetry_.receiveCost =
            std::chrono::duration_cast<std::chrono::nanoseconds>(received - begin);
        telemetry_.displayUpdateCost =
            std::chrono::duration_cast<std::chrono::nanoseconds>(displayed - received);
        if (status == RenderWorldUpdateStatus::Committed) {
            ++telemetry_.committedStates;
            telemetry_.skippedStateRevisions += committed_.revision - previousRevision - 1;
        } else if (status == RenderWorldUpdateStatus::WaitingForEvents)
            ++telemetry_.eventWaitFrames;
        else if (status == RenderWorldUpdateStatus::BudgetExhausted)
            ++telemetry_.budgetExhaustedFrames;
        else if (status == RenderWorldUpdateStatus::RuntimeRejected)
            ++telemetry_.rejectedCommitFrames;
        telemetry_.stateAgeKnown =
            committed_.publishedAt != std::chrono::steady_clock::time_point{};
        telemetry_.committedStateAgeSeconds = telemetry_.stateAgeKnown
            ? std::max(
                  0., std::chrono::duration<double>(displayed - committed_.publishedAt).count())
            : 0;
        return status;
    }

    const RenderStamp& committed() const noexcept { return committed_; }

    std::size_t stagedEventBatches() const noexcept { return stagedCount_; }

    const RenderWorldTelemetry& telemetry() const noexcept { return telemetry_; }

private:
    RenderWorldUpdateStatus receive()
    {
        if (!pendingValid_) {
            const auto* state = exchange_.tryAcquireLatest();
            if (!state)
                return RenderWorldUpdateStatus::NoNewState;

            struct ReleaseState {
                RenderExchange<State, Events>& exchange;
                Runtime& runtime;

                ~ReleaseState()
                {
                    exchange.releaseLatestState([this](State& value) noexcept {
                        runtime.resetState(value);
                    });
                }
            } release{exchange_, runtime_};

            const auto& stamp = state->stamp;
            if (stamp.epoch != desc_.epoch || stamp.revision <= committed_.revision
                || stamp.tick < committed_.tick || stamp.eventWatermark < committed_.eventWatermark
                || !std::isfinite(stamp.simulationTime)
                || stamp.simulationTime < committed_.simulationTime
                || !runtime_.validateState(*state))
                return RenderWorldUpdateStatus::InvalidState;
            pending_ = *state;
            pendingValid_ = true;
            stagedThrough_ = committed_.eventWatermark;
            stagedTick_ = committed_.tick;
            stagedTime_ = committed_.simulationTime;
        }
        std::size_t work = 0;
        while (stagedThrough_ < pending_.stamp.eventWatermark) {
            if (work == desc_.eventBatchesPerDisplayFrame)
                return RenderWorldUpdateStatus::BudgetExhausted;
            const auto* events = exchange_.tryConsumeEvents();
            if (!events)
                return RenderWorldUpdateStatus::WaitingForEvents;
            if (events->epoch != desc_.epoch || stagedThrough_ == UINT64_MAX
                || events->firstSequence != stagedThrough_ + 1
                || events->lastSequence < events->firstSequence
                || events->lastSequence > pending_.stamp.eventWatermark
                || events->tick < stagedTick_ || events->tick > pending_.stamp.tick
                || !std::isfinite(events->simulationTime) || events->simulationTime < stagedTime_
                || events->simulationTime > pending_.stamp.simulationTime
                || !runtime_.validateEvents(*events))
                return RenderWorldUpdateStatus::InvalidEvent;
            if (stagedCount_ == staged_.size())
                return RenderWorldUpdateStatus::BudgetExhausted;
            staged_[stagedCount_++] = *events;
            telemetry_.peakStagedEventBatches =
                std::max(telemetry_.peakStagedEventBatches, stagedCount_);
            stagedThrough_ = events->lastSequence;
            stagedTick_ = events->tick;
            stagedTime_ = events->simulationTime;
            exchange_.releaseEventsForStaging([this](Events& value) noexcept {
                runtime_.resetEvents(value);
            });
            ++work;
        }
        if (!runtime_.commit(pending_, core::ArrayView<const Events>(staged_.data(), stagedCount_)))
            return RenderWorldUpdateStatus::RuntimeRejected;
        committed_ = pending_.stamp;
        exchange_.acknowledgeStagedEvents(committed_.eventWatermark);
        runtime_.resetState(pending_);
        for (std::size_t i = 0; i < stagedCount_; ++i)
            runtime_.resetEvents(staged_[i]);
        stagedCount_ = 0;
        pendingValid_ = false;
        return RenderWorldUpdateStatus::Committed;
    }

    RenderWorldDesc desc_;
    RenderExchange<State, Events>& exchange_;
    Runtime& runtime_;
    std::thread::id owner_ = std::this_thread::get_id();
    State pending_;
    RenderStamp committed_;
    RenderWorldTelemetry telemetry_;
    core::pmr::Vector<Events> staged_{&core::defaultCpuMemoryResource()};
    std::size_t stagedCount_ = 0;
    std::uint64_t stagedThrough_ = 0;
    std::uint64_t stagedTick_ = 0;
    double stagedTime_ = 0;
    bool pendingValid_ = false;
};
} // namespace arp::renderer
