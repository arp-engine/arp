#pragma once

#include "core/api.h"
#include "core/memory/cpu_allocator.h"

#include <chrono>
#include <cstdint>
#include <string_view>

namespace arp::script {

// Exclusive elapsed time on the calling thread. A nested scope pauses its
// parent. Each caller owns its counters and reads them after the scope ends.
class ARP_API VmTimingScope final {
public:
    struct Phase {
        std::uint64_t visits = 0;
        std::uint64_t nanoseconds = 0;
    };

    struct Totals {
        Phase outside, entry, bytecode, reflection, host;
    };

    // A host may prepare one row per program function before sampling.
    // Attribute script-internal calls to the entry that triggered them.
    struct Entry {
        core::pmr::String id;
        Totals totals;
    };

    using Entries = core::pmr::Vector<Entry>;

    explicit VmTimingScope(Totals&, Entries* entries = nullptr) noexcept;
    ~VmTimingScope();
    VmTimingScope(const VmTimingScope&) = delete;
    VmTimingScope& operator=(const VmTimingScope&) = delete;

private:
    friend class Vm;
    class Zone;
    using Clock = std::chrono::steady_clock;
    void record(Clock::time_point now) noexcept;
    Totals& totals_;
    Phase Totals::* current_ = &Totals::outside;
    Entries* entries_;
    Totals* activeEntry_ = nullptr;
    VmTimingScope* previous_;
    Clock::time_point start_;
};

// The scope covers synchronous VM calls on the current thread, including host
// reentry. A worker thread that executes scripts opts in independently.
class VmProfilingScope final {
public:
    explicit VmProfilingScope(bool enabled, std::string_view rootFilter = {}) noexcept;
    ~VmProfilingScope();

    VmProfilingScope(const VmProfilingScope&) = delete;
    VmProfilingScope& operator=(const VmProfilingScope&) = delete;

    static bool available() noexcept;
    static bool active() noexcept;

private:
    bool previous_ = false;
    std::string_view previousFilter_;
};

} // namespace arp::script
