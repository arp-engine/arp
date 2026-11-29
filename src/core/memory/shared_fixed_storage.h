#pragma once

#include "core/api.h"

#include <atomic>
#include <cstddef>
#include <memory>
#include <memory_resource>
#include <mutex>

namespace arp::core::storage {
struct SharedFixedStorageStats {
    std::size_t reservedBytes = 0, usedBytes = 0, peakBytes = 0, allocations = 0, failures = 0;
};

// Explicit owner storage, including block metadata, padding and fragmentation.
// Every outstanding allocation pins this resource, including polled messages
// retained after their Host/Runtime has been destroyed. There is no fallback.
class ARP_API SharedFixedStorage final : public std::pmr::memory_resource {
public:
    static std::shared_ptr<SharedFixedStorage> create(
        std::size_t bytes, std::shared_ptr<SharedFixedStorage> upstream = {});
    ~SharedFixedStorage();
    SharedFixedStorageStats stats() const noexcept;
    static void release(void*) noexcept;

private:
    explicit SharedFixedStorage(std::size_t bytes, std::shared_ptr<SharedFixedStorage> upstream);
    struct Block;
    void pushFree(Block& block) noexcept;
    void replaceFree(Block& block, Block* replacement) noexcept;
    void releaseLease() noexcept;
    void* do_allocate(std::size_t, std::size_t) override;
    void do_deallocate(void*, std::size_t, std::size_t) override;
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override;

    std::shared_ptr<SharedFixedStorage> upstream_;
    // One lease for the external shared owner plus one per live allocation.
    // Allocation pins never promote weak_ptr on the allocation/free threads.
    std::atomic<std::size_t> leases_{1};
    void* storage_ = nullptr;
    Block* firstFree_ = nullptr;
    mutable std::mutex mutex_;
    SharedFixedStorageStats stats_;
};
} // namespace arp::core::storage
