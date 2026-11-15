#pragma once

#include "3d/cloud_types.h"
#include "assets/cloud/cloud_asset.h"
#include "renderer/scene/render_fog_resource.h"
#include "renderer/scene/render_resource_registry.h"

#include <optional>

namespace arp::renderer {

// Typed density version. Cold source adapters provide this immutable owner;
// validation and drawing never need a ResourceManager or scene queue.
class CloudDensityResource : public RenderResourceData {
public:
    RenderResourceKind kind() const noexcept final { return RenderResourceKind::Cloud; }

    virtual const core::SharedPtr<const assets::cloud::CloudAsset>& asset() const noexcept = 0;
};

// Final value state. Density pins an immutable asset version; source identity
// resolution and resource-manager queries belong to the publishing owner.
struct RenderCloudState {
    scene3d::CloudLayerDesc layer;
    RenderResourceLease density;
};

struct RenderEnvironment {
    std::optional<RenderCloudState> cloud;
    // Complete immutable global/local fog state, admitted through the registry.
    std::optional<RenderResourceLease> fog;
};

} // namespace arp::renderer
