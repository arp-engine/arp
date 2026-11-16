#include "core/memory/cpu_allocator.h"
#include "core/time/deadline_waiter.h"
#include "core/time/periodic_deadline.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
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

int main()
{
    try {
        {
            using Cadence = arp::core::PeriodicDeadline;
            using namespace std::chrono_literals;
            const Cadence::Clock::time_point origin{};
            Cadence cadence(10ms);
            if (cadence.advance(origin) != origin + 10ms
                || cadence.advance(origin + 14ms) != origin + 20ms
                || cadence.advance(origin + 20ms) != origin + 30ms
                || cadence.advance(origin + 65ms) != origin + 75ms)
                throw std::runtime_error("Periodic cadence drifted or retained a long-gap debt");
            cadence.reset();
            if (cadence.advance(origin + 100ms) != origin + 110ms)
                throw std::runtime_error("Periodic cadence reset failed");
            bool rejected = false;
            try {
                Cadence invalid(0ms);
            } catch (const std::exception&) {
                rejected = true;
            }
            if (!rejected)
                throw std::runtime_error("Periodic cadence accepted a zero period");
        }
        using Waiter = arp::core::DeadlineWaiter;
        using Clock = Waiter::Clock;
        Waiter waiter;
        const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        waiter.waitUntil(Clock::time_point{});
        waiter.waitUntil(Clock::now() - std::chrono::seconds(1));
        std::array<double, 80> samples{};
        for (auto& sample : samples) {
            const auto start = Clock::now();
            const auto deadline = start + std::chrono::milliseconds(4);
            waiter.waitUntil(deadline);
            const auto end = Clock::now();
            if (end < deadline)
                throw std::runtime_error("Deadline waiter returned before its monotonic deadline");
            sample = std::chrono::duration<double, std::milli>(end - start).count();
        }
        if (arp::core::defaultCpuAllocator().stats().allocationCount != allocations)
            throw std::runtime_error("Deadline wait allocated in the hot path");
#if defined(_WIN32)
        DWORD before = 0, after = 0;
        if (!GetProcessHandleCount(GetCurrentProcess(), &before))
            throw std::runtime_error("Cannot inspect timer lifetime");
        for (unsigned i = 0; i < 32; ++i) {
            Waiter temporary;
            temporary.waitUntil(Clock::now() + std::chrono::nanoseconds(1));
        }
        if (!GetProcessHandleCount(GetCurrentProcess(), &after) || before != after)
            throw std::runtime_error("Deadline waiter leaked native timer handles");
#endif
        std::sort(samples.begin(), samples.end());
        double total = 0;
        for (const auto sample : samples)
            total += sample;
        std::cout << "Deadline waiter passed; high_resolution=" << waiter.highResolutionAvailable()
                  << "; requested_ms=4; mean_ms=" << total / samples.size()
                  << "; p95_ms=" << samples[76] << "; max_ms=" << samples.back() << '\n';
        // Accuracy is measured, not asserted: scheduler contention can delay a
        // correct native wait. The gate verifies no early wake and ownership.
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
