#pragma once

#include "rhi/frontend/resource/resource_registration.h"

#include <utility>

namespace arp::rhi {

// Device-bound CPU accounting identity. It grants no native execution authority
// and cannot be copied, rebound or recycled after its owner's destruction.
class OriginalAllocationAccountingDomain final {
    friend class GpuDevice;
    friend class OriginalPoolAllocationReceipt;

    OriginalAllocationAccountingDomain(
        OriginalDeviceLifetimeTicket device, std::uint64_t identity) noexcept
        : device_(std::move(device)), identity_(identity)
    {}

public:
    OriginalAllocationAccountingDomain(const OriginalAllocationAccountingDomain&) = delete;
    OriginalAllocationAccountingDomain& operator=(
        const OriginalAllocationAccountingDomain&) = delete;

    OriginalAllocationAccountingDomain(OriginalAllocationAccountingDomain&& other) noexcept
        : device_(std::move(other.device_)), identity_(std::exchange(other.identity_, 0u))
    {}

    OriginalAllocationAccountingDomain& operator=(OriginalAllocationAccountingDomain&&) = delete;

private:
    const OriginalDeviceLifetimeTicket device_;
    std::uint64_t identity_;
    inline static core::MonotonicIdSequence identities_;
};

// Only GpuDevice can issue this exact resource/domain join. Moving consumes the
// source; even a receipt built from the moved source cannot pass publication.
class OriginalAllocationAccountingRegistration final {
    friend class GpuDevice;
    friend class OriginalPoolAllocationReceipt;

    OriginalAllocationAccountingRegistration(
        OriginalResourceRegistrationTicket registration, std::uint64_t domainIdentity) noexcept
        : registration_(std::move(registration)), domainIdentity_(domainIdentity)
    {}

public:
    OriginalAllocationAccountingRegistration(
        const OriginalAllocationAccountingRegistration&) = delete;
    OriginalAllocationAccountingRegistration& operator=(
        const OriginalAllocationAccountingRegistration&) = delete;

    OriginalAllocationAccountingRegistration(
        OriginalAllocationAccountingRegistration&& other) noexcept
        : registration_(std::move(other.registration_)),
          domainIdentity_(std::exchange(other.domainIdentity_, 0u))
    {}

    OriginalAllocationAccountingRegistration& operator=(
        OriginalAllocationAccountingRegistration&&) = delete;

private:
    const OriginalResourceRegistrationTicket registration_;
    std::uint64_t domainIdentity_;
};

// CPU accounting custody only. The weak registration observes factory identity
// without retaining a wrapper. Derived receipts own their domain's budget policy.
class OriginalPoolAllocationReceipt : public core::SharedObjectIdentity {
public:
    virtual ~OriginalPoolAllocationReceipt() = default;
    OriginalPoolAllocationReceipt(const OriginalPoolAllocationReceipt&) = delete;
    OriginalPoolAllocationReceipt& operator=(const OriginalPoolAllocationReceipt&) = delete;

    bool nativeExecutionProven() const noexcept { return false; }

    bool belongsToAccountingDomain(const OriginalAllocationAccountingDomain& domain) const noexcept
    {
        return domainIdentity_ && domainIdentity_ == domain.identity_
            && !domain.device_.diagnostic();
    }

protected:
    explicit OriginalPoolAllocationReceipt(
        OriginalAllocationAccountingRegistration registration) noexcept
        : registration_(std::move(registration.registration_)),
          domainIdentity_(registration.domainIdentity_)
    {}

private:
    friend class GpuDevice;
    const OriginalResourceRegistrationTicket registration_;
    const std::uint64_t domainIdentity_;
};

// One fixed, non-rebindable owner slot in the original allocation charge token
// or logical placement lease. It grants no native execution permission.
class OriginalAllocationLifetime {
public:
    OriginalAllocationLifetime() = default;

    bool hasPoolCharge() const noexcept { return bool(poolCharge_); }

    OriginalAllocationLifetime(const OriginalAllocationLifetime&) = delete;
    OriginalAllocationLifetime& operator=(const OriginalAllocationLifetime&) = delete;

protected:
    ~OriginalAllocationLifetime() = default;

private:
    friend class GpuDevice;
    std::shared_ptr<const OriginalPoolAllocationReceipt> poolCharge_;
};

} // namespace arp::rhi
