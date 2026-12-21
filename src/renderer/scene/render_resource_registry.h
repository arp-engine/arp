#pragma once
#include "core/container/array_view.h"
#include "core/diagnostics/diagnostic_error.h"
#include "core/memory/shared_storage.h"

#include <algorithm>
#include <thread>

namespace arp::renderer {
enum class RenderResourceKind {
    Mesh,
    Material,
    Texture,
    Pose,
    Terrain,
    Particles,
    UiDraws,
    Cloud,
    Fog,
    Custom
};

// Immutable CPU resource version. Derived domain resources own their data or an
// immutable asset lease. Destruction does not imply completion of GPU work;
// GPU adapters must retain leases through their existing RHI retirement path.
class RenderResourceData {
public:
    virtual ~RenderResourceData() = default;
    virtual RenderResourceKind kind() const noexcept = 0;
    virtual std::size_t ownedBytes() const noexcept = 0;
};

// Custom records must own their payload. Registration is local to the render
// owner; a captureless, noexcept validator defines the versioned data contract.
class CustomRenderResourceData : public RenderResourceData {
public:
    RenderResourceKind kind() const noexcept final { return RenderResourceKind::Custom; }

    virtual std::uint64_t typeId() const noexcept = 0;
    virtual std::uint32_t contractVersion() const noexcept = 0;
};

struct CustomRenderResourceType {
    std::uint64_t typeId = 0;
    std::uint32_t contractVersion = 0;
    bool (*validate)(const CustomRenderResourceData&) noexcept = nullptr;
};

struct RenderResourceId {
    std::uint32_t slot = 0, generation = 0;
    std::uint64_t version = 0;

    bool valid() const noexcept { return generation && version; }
};

struct RenderResourceLease {
    RenderResourceId id;
    core::SharedPtr<const RenderResourceData> data;
    std::size_t storageSlot = SIZE_MAX;

    bool valid(RenderResourceKind kind) const noexcept
    {
        return id.valid() && data && data->kind() == kind;
    }
};

struct RenderResourceRegistryDesc {
    std::size_t maxResources = 0, maxVersions = 0, maxCpuBytes = 0;
    std::size_t maxCustomTypes = 0;
};
enum class RenderResourceStatus {
    Success,
    WrongThread,
    InvalidIdentity,
    InvalidData,
    StaleIdentity,
    DuplicateVersion,
    CapacityExceeded,
    ByteBudgetExceeded,
    PreparationPending
};

enum class RenderResourceValidation { Published, PreparedOrPublished };

struct RenderResourceResult {
    RenderResourceStatus status = RenderResourceStatus::InvalidIdentity;
    RenderResourceLease lease;
};

struct RenderResourcePublication {
    RenderResourceId id;
    core::SharedPtr<const RenderResourceData> data;
};

struct RenderResourceCollection {
    std::size_t inspected = 0, reclaimed = 0;
};

// Render-owned immutable version registry. Retiring CPU lookup ownership never
// revokes an existing lease. RHI submission owners must retain their leases until
// real GPU completion; this class has no CPU-serial-based GPU reclamation API.
class RenderResourceRegistry final {
public:
    bool onOwnerThread() const noexcept { return owned(); }

    explicit RenderResourceRegistry(
        RenderResourceRegistryDesc desc, core::storage::Storage storage = {})
        : storage_(core::storage::cpuStorage(std::move(storage))), desc_(desc)
    {
        if (!desc.maxResources || desc.maxResources > UINT32_MAX || !desc.maxVersions
            || !desc.maxCpuBytes)
            throw core::DiagnosticError("RENDER-RESOURCE-BUDGET");
        slots_.resize(desc.maxResources);
        publicationTouched_.resize(desc.maxResources);
        versions_.resize(desc.maxVersions);
        freeVersions_.reserve(desc.maxVersions);
        for (std::size_t i = desc.maxVersions; i > 0; --i)
            freeVersions_.push_back(i - 1);
        customTypes_.reserve(desc.maxCustomTypes);
        preparedPublications_.reserve(desc.maxResources);
        publicationVersions_.reserve(desc.maxResources);
    }

    RenderResourceStatus registerCustomType(CustomRenderResourceType type)
    {
        if (!owned())
            return RenderResourceStatus::WrongThread;
        if (prepared_)
            return RenderResourceStatus::PreparationPending;
        if (!type.typeId || !type.contractVersion || !type.validate)
            return RenderResourceStatus::InvalidData;
        for (const auto& registered : customTypes_)
            if (registered.typeId == type.typeId
                && registered.contractVersion == type.contractVersion)
                return RenderResourceStatus::DuplicateVersion;
        if (customTypes_.size() == desc_.maxCustomTypes)
            return RenderResourceStatus::CapacityExceeded;
        customTypes_.push_back(type);
        return RenderResourceStatus::Success;
    }

    RenderResourceResult publish(
        RenderResourceId id, core::SharedPtr<const RenderResourceData> data)
    {
        if (!owned())
            return {RenderResourceStatus::WrongThread, {}};
        if (prepared_)
            return {RenderResourceStatus::PreparationPending, {}};
        const auto status = validatePublication(id, data);
        if (status != RenderResourceStatus::Success)
            return {status, {}};
        const auto bytes = data->ownedBytes();
        if (freeVersions_.empty() || bytes > desc_.maxCpuBytes - liveBytes_)
            collect();
        if (bytes > desc_.maxCpuBytes - liveBytes_)
            return {RenderResourceStatus::ByteBudgetExceeded, {}};
        if (freeVersions_.empty())
            return {RenderResourceStatus::CapacityExceeded, {}};
        return {RenderResourceStatus::Success, commitPublication(id, ownVersion(std::move(data)))};
    }

    // All identities, validators and aggregate capacity are checked before any
    // lookup changes. Failure leaves both caller output and registry ownership
    // untouched. Reclaiming expired version metadata is not GPU retirement.
    RenderResourceStatus publishBatch(core::ArrayView<const RenderResourcePublication> input,
        core::pmr::Vector<RenderResourceLease>& output)
    {
        if (prepared_ && owned())
            return RenderResourceStatus::PreparationPending;
        const auto status = prepareBatch(input, output);
        if (status == RenderResourceStatus::Success)
            commitPrepared();
        return status;
    }

    // Reserve owned immutable versions without changing acquire(). Only an
    // explicit prepared validation scope can admit these leases into a candidate
    // scene. Both preparation and publication are confined to the render owner.
    RenderResourceStatus prepareBatch(core::ArrayView<const RenderResourcePublication> input,
        core::pmr::Vector<RenderResourceLease>& output)
    {
        if (!owned())
            return RenderResourceStatus::WrongThread;
        discardPrepared();
        if (input.size() > slots_.size() || output.capacity() < input.size())
            return RenderResourceStatus::CapacityExceeded;
        if (input.empty()) {
            output.clear();
            prepared_ = true;
            return RenderResourceStatus::Success;
        }
        std::fill(publicationTouched_.begin(), publicationTouched_.end(), false);
        std::size_t bytes = 0;
        for (const auto& publication : input) {
            const auto status = validatePublication(publication.id, publication.data);
            if (status != RenderResourceStatus::Success)
                return status;
            if (publicationTouched_[publication.id.slot])
                return RenderResourceStatus::DuplicateVersion;
            publicationTouched_[publication.id.slot] = true;
            const auto size = publication.data->ownedBytes();
            if (size > desc_.maxCpuBytes - bytes)
                return RenderResourceStatus::ByteBudgetExceeded;
            bytes += size;
        }
        if (input.size() > freeVersions_.size() || bytes > desc_.maxCpuBytes - liveBytes_)
            collect();
        if (bytes > desc_.maxCpuBytes - liveBytes_)
            return RenderResourceStatus::ByteBudgetExceeded;
        if (input.size() > freeVersions_.size())
            return RenderResourceStatus::CapacityExceeded;
        // The version control block is distinct from the source resource's
        // ownership. Keeping an immutable source alive must not keep discarded
        // reservation metadata alive after every version lease is released.
        publicationVersions_.clear();
        try {
            for (const auto& publication : input)
                publicationVersions_.push_back(ownVersion(publication.data));
        } catch (...) {
            publicationVersions_.clear();
            throw;
        }
        output.resize(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            output[i] = reserveVersion(input[i].id, std::move(publicationVersions_[i]), false);
            preparedPublications_.push_back(output[i]);
        }
        publicationVersions_.clear();
        prepared_ = true;
        return RenderResourceStatus::Success;
    }

    bool hasPrepared() const noexcept { return owned() && prepared_; }

    bool commitPrepared() noexcept
    {
        if (!hasPrepared())
            return false;
        for (auto& lease : preparedPublications_) {
            versions_[lease.storageSlot].published = true;
            versions_[lease.storageSlot].prepared = false;
            auto& slot = slots_[lease.id.slot];
            slot = {
                lease.id.generation, lease.id.version, std::move(lease.data), lease.storageSlot};
        }
        preparedPublications_.clear();
        prepared_ = false;
        return true;
    }

    void discardPrepared() noexcept
    {
        if (!owned())
            return;
        // Do not recycle reserved version metadata here: a candidate packet or
        // an input-preparation owner may still pin the data. collect() counts
        // those bytes until the last CPU/GPU owner releases them.
        for (const auto& lease : preparedPublications_)
            versions_[lease.storageSlot].prepared = false;
        preparedPublications_.clear();
        prepared_ = false;
    }

    RenderResourceLease acquire(RenderResourceId id) const
    {
        if (!owned() || !id.valid() || id.slot >= slots_.size())
            return {};
        const auto& slot = slots_[id.slot];
        return slot.generation == id.generation && slot.version == id.version
            ? RenderResourceLease{id, slot.current, slot.storageSlot}
            : RenderResourceLease{};
    }

    RenderResourceStatus retire(RenderResourceId id)
    {
        if (!owned())
            return RenderResourceStatus::WrongThread;
        if (prepared_)
            return RenderResourceStatus::PreparationPending;
        if (!id.valid() || id.slot >= slots_.size())
            return RenderResourceStatus::InvalidIdentity;
        auto& slot = slots_[id.slot];
        if (slot.generation != id.generation || slot.version != id.version || !slot.current)
            return RenderResourceStatus::StaleIdentity;
        slot.current.reset();
        return RenderResourceStatus::Success;
    }

    bool validates(const RenderResourceLease& lease,
        RenderResourceKind kind,
        RenderResourceValidation validation = RenderResourceValidation::Published) const
    {
        if (!owned() || !lease.id.valid() || !lease.data || lease.storageSlot >= versions_.size())
            return false;
        const auto& version = versions_[lease.storageSlot];
        const auto id = version.id;
        if (!version.active || id.slot != lease.id.slot || id.generation != lease.id.generation
            || id.version != lease.id.version || version.data.owner_before(lease.data)
            || lease.data.owner_before(version.data) || version.identity != lease.data.get())
            return false;
        if (lease.data->kind() != kind || !validData(*lease.data))
            return false;
        if (version.published)
            return true;
        return validation == RenderResourceValidation::PreparedOrPublished && prepared_
            && version.prepared;
    }

    void collect() { collect(versions_.size()); }

    // Bounded owner maintenance. Only expired CPU version control blocks can
    // be reclaimed; a retained submission lease remains authoritative. The
    // cursor wraps so repeated bounded calls eventually visit every version.
    RenderResourceCollection collect(std::size_t maximumVersions)
    {
        if (!owned())
            throw core::DiagnosticError("RENDER-RESOURCE-WRONG-THREAD");
        RenderResourceCollection result;
        const auto count = std::min(maximumVersions, versions_.size());
        for (; result.inspected < count; ++result.inspected) {
            const auto slot = collectionCursor_;
            auto& version = versions_[slot];
            if (++collectionCursor_ == versions_.size())
                collectionCursor_ = 0;
            if (version.active && version.data.expired()) {
                liveBytes_ -= version.bytes;
                version = {};
                freeVersions_.push_back(slot);
                ++result.reclaimed;
            }
        }
        return result;
    }

    std::size_t liveBytes() const noexcept { return liveBytes_; }

private:
    struct VersionOwner {
        explicit VersionOwner(core::SharedPtr<const RenderResourceData> value)
            : data(std::move(value))
        {}

        core::SharedPtr<const RenderResourceData> data;
    };

    core::SharedPtr<const RenderResourceData> ownVersion(
        core::SharedPtr<const RenderResourceData> data) const
    {
        auto owner = core::storage::makeStored<VersionOwner>(storage_, std::move(data));
        return {owner, owner->data.get()};
    }

    RenderResourceStatus validatePublication(
        RenderResourceId id, const core::SharedPtr<const RenderResourceData>& data) const
    {
        if (!id.valid() || id.slot >= slots_.size())
            return RenderResourceStatus::InvalidIdentity;
        if (!data || !validData(*data))
            return RenderResourceStatus::InvalidData;
        const auto& slot = slots_[id.slot];
        if (id.generation < slot.generation
            || (id.generation == slot.generation && id.version < slot.version)
            || (slot.current && id.generation != slot.generation))
            return RenderResourceStatus::StaleIdentity;
        if (id.generation == slot.generation && id.version == slot.version)
            return RenderResourceStatus::DuplicateVersion;
        return RenderResourceStatus::Success;
    }

    RenderResourceLease commitPublication(
        RenderResourceId id, core::SharedPtr<const RenderResourceData> data) noexcept
    {
        auto lease = reserveVersion(id, std::move(data), true);
        auto& slot = slots_[id.slot];
        slot = {id.generation, id.version, lease.data, lease.storageSlot};
        return lease;
    }

    RenderResourceLease reserveVersion(RenderResourceId id,
        core::SharedPtr<const RenderResourceData> data,
        bool published) noexcept
    {
        const auto storage = freeVersions_.back();
        freeVersions_.pop_back();
        const auto bytes = data->ownedBytes();
        versions_[storage] = {id, data, data.get(), bytes, true, published, !published};
        liveBytes_ += bytes;
        return {id, std::move(data), storage};
    }

    bool validData(const RenderResourceData& data) const noexcept
    {
        if (data.kind() != RenderResourceKind::Custom)
            return true;
        const auto* custom = dynamic_cast<const CustomRenderResourceData*>(&data);
        if (!custom)
            return false;
        for (const auto& type : customTypes_)
            if (type.typeId == custom->typeId()
                && type.contractVersion == custom->contractVersion())
                return type.validate(*custom);
        return false;
    }

    struct Slot {
        std::uint32_t generation = 0;
        std::uint64_t version = 0;
        core::SharedPtr<const RenderResourceData> current;
        std::size_t storageSlot = SIZE_MAX;
    };

    struct Version {
        RenderResourceId id;
        std::weak_ptr<const RenderResourceData> data;
        // Comparison only. A matching strong owner in the lease proves
        // liveness without acquiring and releasing a second strong reference.
        const RenderResourceData* identity = nullptr;
        std::size_t bytes = 0;
        bool active = false;
        bool published = false;
        bool prepared = false;
    };

    bool owned() const noexcept { return owner_ == std::this_thread::get_id(); }

    core::storage::Storage storage_;
    RenderResourceRegistryDesc desc_;
    std::thread::id owner_ = std::this_thread::get_id();
    core::storage::Vector<Slot> slots_{storage_};
    core::storage::Vector<std::uint8_t> publicationTouched_{storage_};
    core::storage::Vector<Version> versions_{storage_};
    core::storage::Vector<std::size_t> freeVersions_{storage_};
    core::storage::Vector<CustomRenderResourceType> customTypes_{storage_};
    core::storage::Vector<RenderResourceLease> preparedPublications_{storage_};
    core::storage::Vector<core::SharedPtr<const RenderResourceData>> publicationVersions_{storage_};
    bool prepared_ = false;
    std::size_t liveBytes_ = 0, collectionCursor_ = 0;
};
} // namespace arp::renderer
