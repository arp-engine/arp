#pragma once

#include "core/api.h"
#include "core/ownership/lifetime_epoch.h"

#include <memory>

namespace arp::rhi {
class GpuDevice;
class OriginalDeviceLifetime;
class OriginalSubmittedBufferReadPins;

// Weak observation only. No device/native ownership, issuer, registry or GPU
// completion authority is exposed by this receipt.
class ARP_API OriginalDeviceLifetimeTicket final {
    friend class GpuDevice;
    friend class OriginalSubmittedBufferReadPins;

public:
    OriginalDeviceLifetimeTicket() = default;
    const char* diagnostic() const noexcept;

    bool nativeExecutionProven() const noexcept { return false; }

    bool terminallyRevoked() const noexcept;

private:
    explicit OriginalDeviceLifetimeTicket(
        const std::shared_ptr<OriginalDeviceLifetime>& domain) noexcept;
    std::weak_ptr<OriginalDeviceLifetime> domain_;
    core::LifetimeEpoch::Ticket epoch_;
    bool issued_ = false;
};
} // namespace arp::rhi
