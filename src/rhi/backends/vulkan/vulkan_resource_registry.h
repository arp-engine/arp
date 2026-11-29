#pragma once

#include "core/diagnostics/cpu_trace.h"
#include "core/memory/cpu_allocator.h"
#include "core/ownership/shared_owner_projection.h"
#include "rhi/backends/vulkan/vulkan_native_resources.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <utility>

#if defined(_WIN32) && defined(__MINGW32__)
#include <synchapi.h>
#endif

namespace arp::rhi_vulkan {

class VulkanRhiResourceRegistry {
#if defined(_WIN32) && defined(__MINGW32__)
    // MinGW's pthread reader lock serializes bookkeeping even for concurrent
    // readers. Registry lock scopes are already non-recursive and never upgrade.
    class RegistryMutex final {
    public:
        RegistryMutex() = default;
        RegistryMutex(const RegistryMutex&) = delete;
        RegistryMutex& operator=(const RegistryMutex&) = delete;

        void lock() noexcept { AcquireSRWLockExclusive(&lock_); }

        void unlock() noexcept { ReleaseSRWLockExclusive(&lock_); }

        void lock_shared() noexcept { AcquireSRWLockShared(&lock_); }

        void unlock_shared() noexcept { ReleaseSRWLockShared(&lock_); }

    private:
        SRWLOCK lock_ = SRWLOCK_INIT;
    };
#else
    using RegistryMutex = std::shared_mutex;
#endif

public:
    // One synchronous registered-resource observation. Never cache this across writes,
    // commands or public-object destruction; each use obtains a fresh result.
    template <typename Resource> struct Observation {
        Resource resource{};
        bool textureViewParentLive = false;
        bool bufferGpuWritesSealed = false;
        bool bufferGpuTransferWritesSealed = false;
        // Synchronous borrowed observations, under the same serialized public
        // object/recording contract as native registry lookup. Destruction
        // unregisters the object; never cache these across command calls.
        const rhi::GpuBuffer* buffer = nullptr;
        const rhi::GpuTexture* texture = nullptr;
    };

    using ResourceObservation = Observation<std::shared_ptr<VulkanRhiNativeResourcePayload>>;
    using RetainedObservation = Observation<const VulkanRhiNativeResourcePayload*>;

    // A single synchronous draw inspection. Reuse the lock, not the observed
    // state or native owners. This scope must not reach recording or submission.
    class DrawReadScope final {
    public:
        void end() noexcept
        {
            lock_ = {};
            registry_ = nullptr;
        }

        ResourceObservation observe(
            const VulkanRhiResourceRegistry& registry, rhi::GpuResourceId id)
        {
            select(registry);
            return registry.observeLocked(id);
        }

        RetainedObservation observeRetained(const VulkanRhiResourceRegistry& registry,
            rhi::GpuResourceId id,
            const std::shared_ptr<VulkanRhiNativeResourcePayload>& retained,
            bool inspectBufferSeals)
        {
            select(registry);
            const auto* entry = registry.findObservedEntryLocked(id);
            if (!entry || !retained || entry->identity != retained.get()
                || retained.owner_before(entry->payload) || entry->payload.owner_before(retained))
                return {};
            RetainedObservation result;
            result.resource = retained.get();
            registry.observeFacts(*entry, result, inspectBufferSeals);
            return result;
        }

    private:
        void select(const VulkanRhiResourceRegistry& registry)
        {
            if (registry_ != &registry) {
                end();
                ARP_CPU_TRACE("vk.registry.draw_read_acquire");
                lock_ = std::shared_lock(registry.mutex_);
                registry_ = &registry;
            }
        }

        const VulkanRhiResourceRegistry* registry_ = nullptr;
        std::shared_lock<RegistryMutex> lock_;
    };

    /// Construct with an explicit CPU memory resource. When omitted, the
    /// process-wide default resource is used. Threaded through to the pmr
    /// entries map so a backend can bind a per-instance intent/budget
    /// instead of silently falling back to the global default.
    explicit VulkanRhiResourceRegistry(
        std::pmr::memory_resource* memoryResource = &core::defaultCpuMemoryResource())
        : entries_(memoryResource)
    {
        for (auto& slot : observedEntries_)
            std::atomic_init(&slot, static_cast<const Entry*>(nullptr));
    }

    void registerResource(rhi::GpuResourceId id,
        std::shared_ptr<VulkanRhiNativeResourcePayload> payload,
        rhi::GpuResourceId parentTexture = {},
        bool textureObject = false)
    {
        if (!id.isValid() || !payload) {
            return;
        }
        std::scoped_lock lock(mutex_);
        auto& entry = entries_[id.value];
        entry.id = id;
        entry.identity = payload.get();
        entry.payload = std::move(payload);
        entry.parentTexture = parentTexture;
        entry.textureObject = textureObject;
    }

    void registerTexture(
        rhi::GpuResourceId id, std::shared_ptr<VulkanRhiNativeResourcePayload> payload)
    {
        registerResource(id, std::move(payload), {}, true);
    }

    void registerBufferObject(rhi::GpuResourceId id, const rhi::GpuBuffer& buffer)
    {
        std::scoped_lock lock(mutex_);
        if (auto entry = entries_.find(id.value); entry != entries_.end()) {
            entry->second.gpuWriteSeal = buffer.gpuWriteSealToken();
            entry->second.bufferObjectIdentity = &buffer;
        }
    }

    void registerTextureObject(rhi::GpuResourceId id, const rhi::GpuTexture& texture)
    {
        std::scoped_lock lock(mutex_);
        if (auto entry = entries_.find(id.value); entry != entries_.end()
            && entry->second.textureObject && !entry->second.textureObjectIdentity)
            entry->second.textureObjectIdentity = &texture;
    }

    bool textureObjectMatches(const rhi::GpuTexture& texture) const noexcept
    {
        std::shared_lock lock(mutex_);
        const auto entry = entries_.find(texture.id().value);
        return entry != entries_.end() && entry->second.textureObject
            && entry->second.textureObjectIdentity == &texture;
    }

    bool bufferGpuWritesSealed(rhi::GpuResourceId id) const
    {
        std::shared_lock lock(mutex_);
        if (auto entry = entries_.find(id.value); entry != entries_.end()) {
            const auto seal = entry->second.gpuWriteSeal.lock();
            return seal && seal->writableDescriptorSealed();
        }
        return false;
    }

    bool bufferObjectMatches(const rhi::GpuBuffer& buffer) const noexcept
    {
        std::shared_lock lock(mutex_);
        const auto entry = entries_.find(buffer.id().value);
        if (entry == entries_.end())
            return false;
        return matchesBufferOwner(entry->second, buffer);
    }

    // A single registry observation of both public identity and native ownership.
    std::shared_ptr<VulkanRhiNativeResourcePayload> bufferPayload(
        const rhi::GpuBuffer& buffer) const
    {
        ARP_CPU_TRACE("vk.registry.buffer_lookup");
        std::shared_lock lock(mutex_);
        const auto* entry = findObservedEntryLocked(buffer.id());
        if (!entry || !matchesBufferOwner(*entry, buffer))
            return {};
        return entry->payload.lock();
    }

    bool bufferGpuTransferWritesSealed(rhi::GpuResourceId id) const
    {
        std::shared_lock lock(mutex_);
        if (auto entry = entries_.find(id.value); entry != entries_.end()) {
            const auto seal = entry->second.gpuWriteSeal.lock();
            return seal && seal->transferWritesSealed();
        }
        return false;
    }

    bool textureViewParentIsLive(
        rhi::GpuResourceId id, rhi::GpuResourceId expectedParent = {}) const
    {
        std::shared_lock lock(mutex_);
        const auto entry = entries_.find(id.value);
        if (entry == entries_.end())
            return false;
        if (expectedParent.isValid() && entry->second.parentTexture != expectedParent)
            return false;
        const auto view = entry->second.payload.lock();
        if (!view || !view->backendVulkanTextureViewDescAvailable())
            return false;
        const auto parent = entries_.find(entry->second.parentTexture.value);
        if (parent == entries_.end())
            return false;
        // Object registration, not native handle presence, is public ID life.
        const auto texture = parent->second.payload.lock();
        return texture && parent->second.textureObject;
    }

    std::shared_ptr<VulkanRhiNativeResourcePayload> payload(rhi::GpuResourceId id) const
    {
        {
            std::shared_lock lock(mutex_);
            const auto* entry = findObservedEntryLocked(id);
            if (!entry)
                return {};
            if (auto resolved = entry->payload.lock())
                return resolved;
        }
        // Recheck after promotion. A writer may have replaced the entry.
        std::scoped_lock lock(mutex_);
        const auto found = entries_.find(id.value);
        if (found == entries_.end())
            return {};
        const auto& entry = found->second;
        auto resolved = entry.payload.lock();
        if (!resolved)
            eraseLocked(id);
        return resolved;
    }

    ResourceObservation observeResource(rhi::GpuResourceId id) const
    {
        {
            std::shared_lock lock(mutex_);
            const auto* entry = findObservedEntryLocked(id);
            if (!entry)
                return {};
            auto observed = observeLocked(*entry);
            if (observed.resource)
                return observed;
        }
        std::scoped_lock lock(mutex_);
        const auto* entry = findObservedEntryLocked(id);
        if (!entry)
            return {};
        auto observed = observeLocked(*entry);
        if (!observed.resource)
            eraseLocked(id);
        return observed;
    }

    // The reader is valid only in the callback. Do not re-enter the registry.
    template <class Inspect> auto inspectResources(Inspect&& inspect) const
    {
        std::shared_lock lock(mutex_);
        return inspect([this](rhi::GpuResourceId id) {
            return observeLocked(id);
        });
    }

    void unregisterResource(rhi::GpuResourceId id)
    {
        std::scoped_lock lock(mutex_);
        eraseLocked(id);
    }

private:
    struct Entry;

    ResourceObservation observeLocked(rhi::GpuResourceId id) const
    {
        const auto* entry = findObservedEntryLocked(id);
        return entry ? observeLocked(*entry) : ResourceObservation{};
    }

    ResourceObservation observeLocked(const Entry& entry) const
    {
        ResourceObservation result;
        result.resource = entry.payload.lock();
        if (result.resource)
            observeFacts(entry, result, true);
        return result;
    }

    template <typename Resource>
    void observeFacts(
        const Entry& entry, Observation<Resource>& result, bool inspectBufferSeals) const
    {
        result.buffer = entry.bufferObjectIdentity;
        if (inspectBufferSeals) {
            if (const auto seal = entry.gpuWriteSeal.lock()) {
                result.bufferGpuWritesSealed = seal->writableDescriptorSealed();
                result.bufferGpuTransferWritesSealed = seal->transferWritesSealed();
            }
        }
        if (entry.textureObject)
            result.texture = entry.textureObjectIdentity;
        if (entry.parentTexture.isValid()
            && result.resource->backendVulkanTextureViewDescAvailable()) {
            const auto* parent = findObservedEntryLocked(entry.parentTexture);
            if (parent && parent->textureObject) {
                result.textureViewParentLive = !parent->payload.expired();
                result.texture = parent->textureObjectIdentity;
            }
        }
    }

    struct Entry {
        rhi::GpuResourceId id{};
        const VulkanRhiNativeResourcePayload* identity = nullptr;
        std::weak_ptr<VulkanRhiNativeResourcePayload> payload;
        rhi::GpuResourceId parentTexture;
        bool textureObject = false;
        const rhi::GpuBuffer* bufferObjectIdentity = nullptr;
        const rhi::GpuTexture* textureObjectIdentity = nullptr;
        std::weak_ptr<const rhi::GpuBufferWriteSealState> gpuWriteSeal;
    };

    std::atomic<const Entry*>& observationSlot(rhi::GpuResourceId id) const noexcept
    {
        return observedEntries_[(id.value ^ (id.value >> 6u)) % observedEntries_.size()];
    }

    const Entry* findObservedEntryLocked(rhi::GpuResourceId id) const
    {
        auto& cached = observationSlot(id);
        const auto* entry = cached.load(std::memory_order_relaxed);
        if (entry && entry->id == id)
            return entry;
        const auto it = entries_.find(id.value);
        if (it == entries_.end())
            return nullptr;
        cached.store(&it->second, std::memory_order_relaxed);
        return &it->second;
    }

    void eraseLocked(rhi::GpuResourceId id) const
    {
        auto& cached = observationSlot(id);
        const auto* entry = cached.load(std::memory_order_relaxed);
        if (entry && entry->id == id)
            cached.store(nullptr, std::memory_order_relaxed);
        entries_.erase(id.value);
    }

    static bool matchesBufferOwner(const Entry& entry, const rhi::GpuBuffer& buffer) noexcept
    {
        const auto registered = entry.gpuWriteSeal.lock();
        const auto actual = buffer.gpuWriteSealToken().lock();
        return registered && registered == actual
            && core::SharedOwnerProjection::sameOwner(registered, actual);
    }

    // Preserve weak ownership and atomic lookup/unregistration. Per-draw
    // descriptor validation must resolve only the requested ID, not scan and
    // prune every live resource. Registration also occurs for frame-local views
    // and swapchain wrappers: it must not sweep the live set under this lock.
    // Every owned wrapper unregisters its exact node on destruction, including
    // failed creation. Standalone lookups also prune expired IDs defensively.
    mutable RegistryMutex mutex_;
    // The lock pins map nodes during observation. The atomic pointer lets
    // readers update a cache slot without publishing any mutable resource state.
    mutable std::array<std::atomic<const Entry*>, 64> observedEntries_{};
    // Each cold registration owns its node; removal returns its exact CPU
    // charge without retaining capacity under a retired resource quota.
    mutable core::pmr::Map<std::uint64_t, Entry> entries_;
};

} // namespace arp::rhi_vulkan
