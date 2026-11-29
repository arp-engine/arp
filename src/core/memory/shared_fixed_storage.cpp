#include "core/memory/shared_fixed_storage.h"

#include "core/memory/cpu_allocator.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>

namespace arp::core::storage {
namespace core = arp::core;

struct alignas(std::max_align_t) SharedFixedStorage::Block {
    std::size_t bytes;
    Block* previous;
    Block* next;
    // Null for live blocks, self for the free-list head. Free links reuse
    // the owner slot rather than consuming any of the arena's free space.
    Block* previousFree = nullptr;

    union {
        SharedFixedStorage* owner = nullptr;
        Block* nextFree;
    };
};

std::shared_ptr<SharedFixedStorage> SharedFixedStorage::create(
    std::size_t bytes, std::shared_ptr<SharedFixedStorage> upstream)
{
    auto* resource = upstream ? static_cast<std::pmr::memory_resource*>(upstream.get())
                              : &core::defaultCpuMemoryResource();
    auto* raw = resource->allocate(sizeof(SharedFixedStorage), alignof(SharedFixedStorage));
    SharedFixedStorage* value;
    try {
        value = ::new (raw) SharedFixedStorage(bytes, upstream);
    } catch (...) {
        resource->deallocate(raw, sizeof(SharedFixedStorage), alignof(SharedFixedStorage));
        throw;
    }
    // On control-block allocation failure shared_ptr calls this deleter too.
    return std::shared_ptr<SharedFixedStorage>(
        value,
        [](SharedFixedStorage* p) noexcept {
            p->releaseLease();
        },
        std::pmr::polymorphic_allocator<SharedFixedStorage>{resource});
}

SharedFixedStorage::SharedFixedStorage(
    std::size_t bytes, std::shared_ptr<SharedFixedStorage> upstream)
    : upstream_(std::move(upstream))
{
    if (bytes < sizeof(Block) + alignof(Block) || bytes > std::size_t(1024) * 1024 * 1024
        || bytes % alignof(Block))
        throw std::invalid_argument("IMBA-TRANSPORT-STORAGE-SIZE");
    auto* resource = upstream_ ? static_cast<std::pmr::memory_resource*>(upstream_.get())
                               : &core::defaultCpuMemoryResource();
    storage_ = resource->allocate(bytes, alignof(Block));
    pushFree(*::new (storage_) Block{bytes, nullptr, nullptr});
    stats_.reservedBytes = bytes;
}

SharedFixedStorage::~SharedFixedStorage()
{
    // Allocated blocks own this resource, so only the completely free region
    // can reach destruction.
    auto* resource = upstream_ ? static_cast<std::pmr::memory_resource*>(upstream_.get())
                               : &core::defaultCpuMemoryResource();
    static_cast<Block*>(storage_)->~Block();
    resource->deallocate(storage_, stats_.reservedBytes, alignof(Block));
}

void SharedFixedStorage::pushFree(Block& block) noexcept
{
    block.previousFree = &block;
    block.nextFree = firstFree_;
    if (firstFree_)
        firstFree_->previousFree = &block;
    firstFree_ = &block;
}

void SharedFixedStorage::replaceFree(Block& block, Block* replacement) noexcept
{
    auto* previous = block.previousFree;
    auto* next = block.nextFree;
    const bool head = previous == &block;
    if (replacement) {
        replacement->previousFree = head ? replacement : previous;
        replacement->nextFree = next;
    }
    if (head)
        firstFree_ = replacement ? replacement : next;
    else
        previous->nextFree = replacement ? replacement : next;
    if (next)
        next->previousFree = replacement ? replacement : head ? next : previous;
    block.previousFree = nullptr;
}

void SharedFixedStorage::releaseLease() noexcept
{
    if (leases_.fetch_sub(1, std::memory_order_acq_rel) != 1)
        return;
    auto upstream = upstream_;
    auto* resource = upstream ? static_cast<std::pmr::memory_resource*>(upstream.get())
                              : &core::defaultCpuMemoryResource();
    this->~SharedFixedStorage();
    resource->deallocate(this, sizeof(SharedFixedStorage), alignof(SharedFixedStorage));
}

void* SharedFixedStorage::do_allocate(std::size_t bytes, std::size_t alignment)
{
    std::lock_guard lock(mutex_);
    const auto deny = [&]() -> void* {
        ++stats_.failures;
        throw std::bad_alloc();
    };
    if (!alignment || (alignment & (alignment - 1)))
        return deny();
    bytes = std::max(bytes, std::size_t(1));
    for (auto* block = firstFree_; block; block = block->nextFree) {
        const auto base = reinterpret_cast<std::uintptr_t>(block);
        constexpr auto prefix = sizeof(Block) + sizeof(Block*);
        if (alignment - 1 > std::numeric_limits<std::uintptr_t>::max() - base - prefix)
            return deny();
        const auto address = (base + prefix + alignment - 1) & ~(alignment - 1);
        const auto offset = address - base;
        if (offset > block->bytes || bytes > block->bytes - offset)
            continue;
        const auto consumed = offset + bytes;
        constexpr auto a = alignof(Block);
        const auto padding = (a - consumed % a) % a;
        const auto total = padding <= block->bytes - consumed ? consumed + padding : block->bytes;
        Block* suffix = nullptr;
        if (block->bytes - total >= sizeof(Block) + a) {
            suffix = ::new (reinterpret_cast<std::byte*>(block) + total)
                Block{block->bytes - total, block, block->next};
            if (suffix->next)
                suffix->next->previous = suffix;
            block->next = suffix;
            block->bytes = total;
        }
        replaceFree(*block, suffix);
        leases_.fetch_add(1, std::memory_order_relaxed);
        block->owner = this;
        *reinterpret_cast<Block**>(address - sizeof(Block*)) = block;
        stats_.usedBytes += block->bytes;
        stats_.peakBytes = std::max(stats_.peakBytes, stats_.usedBytes);
        ++stats_.allocations;
        return reinterpret_cast<void*>(address);
    }
    return deny();
}

void SharedFixedStorage::release(void* data) noexcept
{
    if (!data)
        return;
    auto* block = *(reinterpret_cast<Block**>(data) - 1);
    block->owner->do_deallocate(data, 0, 0);
}

void SharedFixedStorage::do_deallocate(void* data, std::size_t, std::size_t)
{
    if (!data)
        return;
    auto* block = *(reinterpret_cast<Block**>(data) - 1);
    // Drop the allocation pin only after unlocking: it can destroy the resource.
    {
        std::lock_guard lock(mutex_);
        stats_.usedBytes -= block->bytes;
        if (block->next && block->next->previousFree) {
            auto* next = block->next;
            replaceFree(*next, nullptr);
            block->bytes += next->bytes;
            block->next = next->next;
            next->~Block();
            if (block->next)
                block->next->previous = block;
        }
        if (block->previous && block->previous->previousFree) {
            auto* previous = block->previous;
            previous->bytes += block->bytes;
            previous->next = block->next;
            block->~Block();
            if (previous->next)
                previous->next->previous = previous;
        } else
            pushFree(*block);
    }
    releaseLease();
}

bool SharedFixedStorage::do_is_equal(const std::pmr::memory_resource& other) const noexcept
{
    return this == &other;
}

SharedFixedStorageStats SharedFixedStorage::stats() const noexcept
{
    std::lock_guard lock(mutex_);
    return stats_;
}
} // namespace arp::core::storage
