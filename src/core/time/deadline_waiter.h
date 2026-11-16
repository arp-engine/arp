#pragma once

#include "core/api.h"

#include <chrono>

namespace arp::core {
// Reusable, blocking monotonic deadline wait; no polling thread or busy spin.
// Windows uses a high-resolution waitable timer when supported. Unsupported
// systems retain scheduler-based waiting and expose that precision explicitly.
class ARP_API DeadlineWaiter final {
public:
    using Clock = std::chrono::steady_clock;

    DeadlineWaiter();
    ~DeadlineWaiter();
    DeadlineWaiter(const DeadlineWaiter&) = delete;
    DeadlineWaiter& operator=(const DeadlineWaiter&) = delete;

    void waitUntil(Clock::time_point deadline);

    bool highResolutionAvailable() const noexcept { return timer_ != nullptr; }

private:
    void* timer_ = nullptr;
};
} // namespace arp::core
