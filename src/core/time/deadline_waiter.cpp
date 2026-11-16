#include "core/time/deadline_waiter.h"

#include "core/diagnostics/diagnostic_error.h"

#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace arp::core {
DeadlineWaiter::DeadlineWaiter()
{
#if defined(_WIN32)
    timer_ = CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (!timer_ && GetLastError() != ERROR_INVALID_PARAMETER)
        throw DiagnosticError("CORE-DEADLINE-TIMER-CREATE-FAILED");
#endif
}

DeadlineWaiter::~DeadlineWaiter()
{
#if defined(_WIN32)
    if (timer_)
        CloseHandle(static_cast<HANDLE>(timer_));
#endif
}

void DeadlineWaiter::waitUntil(Clock::time_point deadline)
{
#if defined(_WIN32)
    if (timer_) {
        // Relative NT timer units are 100 ns. Round up, then recheck the
        // monotonic deadline after waking; an early wake must not spin.
        using TimerTick = std::chrono::duration<long long, std::ratio<1, 10000000>>;
        for (;;) {
            const auto now = Clock::now();
            if (now >= deadline)
                return;
            LARGE_INTEGER due{};
            due.QuadPart = -std::chrono::ceil<TimerTick>(deadline - now).count();
            if (!SetWaitableTimerEx(
                    static_cast<HANDLE>(timer_), &due, 0, nullptr, nullptr, nullptr, 0)
                || WaitForSingleObject(static_cast<HANDLE>(timer_), INFINITE) != WAIT_OBJECT_0)
                throw DiagnosticError("CORE-DEADLINE-TIMER-WAIT-FAILED");
        }
    }
#endif
    std::this_thread::sleep_until(deadline);
}
} // namespace arp::core
