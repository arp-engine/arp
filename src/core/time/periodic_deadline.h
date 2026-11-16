#pragma once

#include "core/diagnostics/diagnostic_error.h"

#include <chrono>
#include <optional>

namespace arp::core {
// Phase-preserving cadence. A late iteration can use the next iteration's
// spare time; a gap of a full period resets the phase instead of accumulating
// an unbounded catch-up debt. Does not wait or advance a simulation clock.
class PeriodicDeadline final {
public:
    using Clock = std::chrono::steady_clock;

    explicit PeriodicDeadline(Clock::duration period) : period_(period)
    {
        if (period <= Clock::duration::zero())
            throw DiagnosticError("CORE-PERIODIC-DEADLINE-PERIOD");
    }

    Clock::time_point advance(Clock::time_point started)
    {
        if (!deadline_ || started >= *deadline_ + period_)
            deadline_ = started + period_;
        else
            *deadline_ += period_;
        return *deadline_;
    }

    void reset() noexcept { deadline_.reset(); }

private:
    Clock::duration period_;
    std::optional<Clock::time_point> deadline_;
};
} // namespace arp::core
