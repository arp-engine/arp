#pragma once

#include <cstdint>

namespace arp::rhi {
// DeviceAvailability/1 observes lifecycle, never GPU completion or capability.
enum class DeviceAvailabilityState { Initializing, Active, Lost, Retired };

struct DeviceAvailability {
    std::uint64_t generation = 0u;
    DeviceAvailabilityState state = DeviceAvailabilityState::Initializing;
    const char* diagnosticId = "RHI-DEVICE-NOT-PUBLISHED";

    bool active() const noexcept
    {
        return generation != 0u && state == DeviceAvailabilityState::Active && !diagnosticId;
    }
};
} // namespace arp::rhi
