#pragma once

#include "core/memory/cpu_allocator.h"

namespace arp::core {

// Non-transferable, stack-bound reservations for synchronous operations.
// The caller's enclosing scope must outlive this charge. Use CpuMemoryQuotaLease
// instead for escaping reservations, resizing or allocation transfer.
class ARP_API ScopedCpuCharge final {
public:
    ScopedCpuCharge(
        const CpuMemoryQuotaScope* enclosing, const SharedPtr<CpuMemoryQuota>& expected) noexcept;
    ScopedCpuCharge(const ScopedCpuCharge&) = delete;
    ScopedCpuCharge& operator=(const ScopedCpuCharge&) = delete;

    ~ScopedCpuCharge()
    {
        if (reserved_)
            quota_->release(reserved_);
    }

    bool active() const noexcept { return quota_ != nullptr; }

    bool add(std::size_t bytes) noexcept
    {
        if (!quota_ || !bytes)
            return true;
        if (bytes > SIZE_MAX - reserved_ || !quota_->tryReserve(bytes))
            return false;
        reserved_ += bytes;
        return true;
    }

private:
    SharedPtr<CpuMemoryQuota> pinned_;
    CpuMemoryQuota* quota_ = nullptr;
    std::size_t reserved_ = 0;
};

} // namespace arp::core
