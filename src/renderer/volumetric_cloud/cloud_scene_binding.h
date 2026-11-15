#pragma once

#include "assets/cloud/cloud_asset.h"
#include "renderer/scene/render_environment.h"
#include "renderer/volumetric_cloud/cloud_contract.h"

#include <thread>

namespace arp::resource {
class ResourceManager;
}

namespace arp::renderer::cloud {

// Owned, cold producer input. It never reaches GPU preparation.
struct CloudResourceRequest {
    bool enabled = false;
    scene3d::CloudLayerDesc layer;
    core::pmr::String densityResource;
};

enum class CloudSceneReferenceMode { Unspecified, ResourceId, Alias };

struct CloudSceneBindingDesc {
    std::uint32_t contractVersion = 0u;
    bool prototypeOptIn = false;
    CloudSceneReferenceMode referenceMode = CloudSceneReferenceMode::Unspecified;
    std::size_t maxReferenceBytes = 0u;
    std::uint64_t maxCpuBytes = 0u;
    std::shared_ptr<core::CpuMemoryQuota> quota;
};

// Immutable renderer-domain snapshot. Registry access is cold, owner-thread
// serialized; no borrowed manager/record/handle is retained. See binding /1.
class ARP_API CloudSceneBinding final : public CloudDensityResource {
public:
    CloudSceneBinding() = default;
    CloudSceneBinding(const CloudSceneBinding&) = delete;
    CloudSceneBinding& operator=(const CloudSceneBinding&) = delete;

    // Failure preserves the caller's previous output and registry state.
    static CloudResult create(const CloudResourceRequest&,
        const resource::ResourceManager&,
        const CloudSceneBindingDesc&,
        std::shared_ptr<const CloudSceneBinding>& output);
    CloudResult validateCurrent(
        const CloudResourceRequest&, const resource::ResourceManager&) const;

    const std::shared_ptr<const assets::cloud::CloudAsset>& asset() const noexcept override
    {
        return asset_;
    }

    const core::pmr::String& resourceId() const noexcept { return resourceId_; }

    const core::pmr::String& authoredReference() const noexcept { return reference_; }

    std::uint64_t generation() const noexcept { return generation_; }

    std::size_t ownedBytes() const noexcept override
    {
        return sizeof(*this) + reference_.capacity() + resourceId_.capacity()
            + (asset_ ? sizeof(*asset_) + asset_->cells.capacity() * sizeof(core::Vec4) : 0);
    }

    // Version identity includes both the registry lease and its immutable owner.
    static const CloudSceneBinding* from(const RenderCloudState& state) noexcept
    {
        return state.density.valid(RenderResourceKind::Cloud)
            ? dynamic_cast<const CloudSceneBinding*>(state.density.data.get())
            : nullptr;
    }

private:
    std::shared_ptr<core::CpuMemoryQuota> quota_;
    std::uint64_t maxCpuBytes_ = 0u;
    std::size_t maxReferenceBytes_ = 0u;
    CloudSceneReferenceMode mode_ = CloudSceneReferenceMode::Unspecified;
    std::thread::id ownerThread_;
    core::pmr::String reference_, resourceId_;
    std::uint64_t generation_ = 0u;
    std::shared_ptr<const assets::cloud::CloudAsset> asset_;
};

} // namespace arp::renderer::cloud
