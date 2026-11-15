#pragma once

#include "core/memory/atomic_capacity.h"
#include "core/ownership/monotonic_id_sequence.h"
#include "rhi/frontend/resource/resource_device_lifetime.h"
#include "rhi/frontend/resource/resource_registration.h"

namespace arp::rhi {
class OriginalResourceRegistrationRegistry final {
    friend class GpuDevice;

    friend class OriginalResourceRegistration;

    class ConstructionKey {
        friend class GpuDevice;

        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };

public:
    OriginalResourceRegistrationRegistry(ConstructionKey,
        const GpuDevice* device,
        std::shared_ptr<OriginalDeviceLifetime> domain,
        OriginalDeviceLifetimeTicket lifetime,
        OriginalResourceRegistrationBudget budget,
        std::shared_ptr<core::CpuMemoryQuota> quota,
        std::weak_ptr<const OriginalDeviceNativeLossBinding> loss = {})
        : device_(device), domain_(std::move(domain)), lifetime_(std::move(lifetime)),
          budget_(budget), quota_(std::move(quota)), loss_(std::move(loss)),
          buffers_(budget.maxBuffers), textures_(budget.maxTextures),
          views_(budget.maxTextureViews), layouts_(budget.maxPipelineLayouts),
          graphics_(budget.maxGraphicsPipelines), compute_(budget.maxComputePipelines),
          arenas_(budget.maxDescriptorArenas), sets_(budget.maxDescriptorSets),
          tables_(budget.maxDescriptorTables), samplers_(budget.samplers.maxSamplers),
          heaps_(budget.heaps.maxHeaps), queries_(budget.queries.maxQueryPools),
          owners_(budget.maxRetainedOwners - OriginalResourceRegistrationContract::fixedOwnerCount)
    {}

    OriginalResourceRegistrationRegistry(const OriginalResourceRegistrationRegistry&) = delete;

    bool overlapsCpuQuota(const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
    {
        if (core::SharedOwnerProjection::overlapsOwner(quota_, quota)
            || domain_->overlapsCpuQuota(quota))
            return true;
        const auto loss = loss_.lock();
        return loss
            && core::SharedOwnerProjection::overlapsOwner(loss->originalMetadataQuota(), quota);
    }

private:
    const char* validate() const noexcept
    {
        if (const auto* id = lifetime_.diagnostic())
            return id;
        if (OriginalResourceRegistrationContract::observesNativeLoss(budget_.contractVersion)) {
            const auto loss = loss_.lock();
            if (!loss)
                return "RHI-ORIGINAL-TYPED-LOSS-SUBSCRIPTION-EXPIRED";
            if (!loss->hasQuotaBoundSharedOwner(loss))
                return "RHI-ORIGINAL-TYPED-LOSS-SUBSCRIPTION-OWNER";
            if (const auto* id = loss->diagnostic())
                return id;
        }
        return quota_ && quota_->limitBytes() == budget_.maxCpuMetadataBytes
            ? nullptr
            : "RHI-ORIGINAL-REGISTRATION-QUOTA";
    }

    core::AtomicCapacityBudget* capacity(OriginalRegisteredResourceKind kind) noexcept
    {
        switch (kind) {
        case OriginalRegisteredResourceKind::Buffer:
            return &buffers_;
        case OriginalRegisteredResourceKind::Texture:
            return &textures_;
        case OriginalRegisteredResourceKind::TextureView:
            return &views_;
        case OriginalRegisteredResourceKind::PipelineLayout:
            return &layouts_;
        case OriginalRegisteredResourceKind::GraphicsPipeline:
            return &graphics_;
        case OriginalRegisteredResourceKind::ComputePipeline:
            return &compute_;
        case OriginalRegisteredResourceKind::DescriptorArena:
            return &arenas_;
        case OriginalRegisteredResourceKind::Descriptor:
            return &sets_;
        case OriginalRegisteredResourceKind::DescriptorTable:
            return &tables_;
        case OriginalRegisteredResourceKind::Sampler:
            return &samplers_;
        case OriginalRegisteredResourceKind::MemoryHeap:
            return &heaps_;
        case OriginalRegisteredResourceKind::QueryPool:
            return &queries_;
        case OriginalRegisteredResourceKind::Unsupported:
            return nullptr;
        }
        return nullptr;
    }

    const GpuDevice* const device_;
    const std::shared_ptr<OriginalDeviceLifetime> domain_;
    const OriginalDeviceLifetimeTicket lifetime_;
    const OriginalResourceRegistrationBudget budget_;
    const std::shared_ptr<core::CpuMemoryQuota> quota_;
    // Device-issued weak custody: no extra strong owner, callback or facade.
    const std::weak_ptr<const OriginalDeviceNativeLossBinding> loss_;
    core::AtomicCapacityBudget buffers_, textures_, views_, layouts_, graphics_, compute_, arenas_,
        sets_, tables_, samplers_, heaps_, queries_, owners_;
    core::MonotonicIdSequence generations_;
};

class OriginalResourceRegistration final {
    friend class GpuDevice;

    friend class OriginalResourceRegistrationTicket;

    class ConstructionKey {
        friend class GpuDevice;

        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };

public:
    OriginalResourceRegistration(ConstructionKey,
        std::shared_ptr<OriginalResourceRegistrationRegistry> registry,
        const void* object,
        std::uint64_t id,
        OriginalRegisteredResourceKind kind,
        std::uint64_t generation,
        std::weak_ptr<OriginalResourceRegistration> parent,
        core::LifetimeEpoch::Ticket allocationEpoch = {})
        : registry_(std::move(registry)), object_(object), id_(id), kind_(kind),
          generation_(generation), parent_(std::move(parent)),
          allocationEpoch_(std::move(allocationEpoch)),
          kindCapacity_(
              std::shared_ptr<core::AtomicCapacityBudget>(registry_, registry_->capacity(kind)),
              1u),
          ownerCapacity_(
              std::shared_ptr<core::AtomicCapacityBudget>(registry_, &registry_->owners_),
              OriginalResourceRegistrationContract::ownerCount(
                  kind, registry_->budget_.contractVersion))
    {}

    OriginalResourceRegistration(const OriginalResourceRegistration&) = delete;

private:
    const char* validate() const noexcept
    {
        if (!object_)
            return "RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING";
        if (const auto* id = registry_->validate())
            return id;
        if (!kindCapacity_.charged())
            return "RHI-ORIGINAL-REGISTRATION-KIND-CAPACITY";
        if (!ownerCapacity_.charged())
            return "RHI-ORIGINAL-REGISTRATION-OWNER-CAPACITY";
        if (!generation_)
            return "RHI-ORIGINAL-REGISTRATION-GENERATION-EXHAUSTED";
        if (kind_ == OriginalRegisteredResourceKind::TextureView
            || OriginalResourceRegistrationContract::isPipeline(kind_)
            || OriginalResourceRegistrationContract::isDescriptor(kind_)) {
            const auto parent = parent_.lock();
            if (!parent)
                return "RHI-ORIGINAL-REGISTRATION-PARENT-EXPIRED";
            const auto parentKind = kind_ == OriginalRegisteredResourceKind::TextureView
                ? OriginalRegisteredResourceKind::Texture
                : OriginalResourceRegistrationContract::isDescriptor(kind_)
                ? OriginalRegisteredResourceKind::DescriptorArena
                : OriginalRegisteredResourceKind::PipelineLayout;
            if (parent->registry_.get() != registry_.get() || parent->kind_ != parentKind)
                return "RHI-ORIGINAL-REGISTRATION-PARENT-FOREIGN";
            if (const auto* id = parent->validate())
                return id;
            if (OriginalResourceRegistrationContract::isDescriptor(kind_)
                && !allocationEpoch_.isCurrent())
                return "RHI-ORIGINAL-REGISTRATION-ALLOCATION-STALE";
        }
        return nullptr;
    }

    const std::shared_ptr<OriginalResourceRegistrationRegistry> registry_;
    // Null only while privately reserved before the native factory call.
    const void* object_;
    // Filled once by the private heap publisher after a pre-reserved factory.
    std::uint64_t id_;
    const OriginalRegisteredResourceKind kind_;
    const std::uint64_t generation_;
    const std::weak_ptr<OriginalResourceRegistration> parent_;
    const core::LifetimeEpoch::Ticket allocationEpoch_;
    core::AtomicCapacityLease kindCapacity_, ownerCapacity_;
};

} // namespace arp::rhi
