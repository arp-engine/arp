#pragma once

#include "resource/asset_package_payload.h"
#include "scene/component_factory.h"

namespace arp::scene {
// Build the root scene.yaml entry for a single-scene package. Derived bindings
// still require matching typed entries in the package. No files are written.
ARP_API bool buildSceneAssetPackageEntry(const core::pmr::String& id,
    const core::pmr::String& document,
    const SceneComponentFactory& factory,
    std::size_t maxBytes,
    std::uint32_t maxObjects,
    resource::InternalAssetPackageEntry& destination,
    core::pmr::String& diagnostic);

// Registers exactly SceneAssetResource and ScenePrefabResource. The retained
// factory supplies immutable value schemas, never runtime construction here.
ARP_API bool registerSceneAssetPackageCodecs(resource::AssetPackageCodecRegistry&,
    core::SharedPtr<const SceneComponentFactory>,
    core::pmr::String& diagnostic);
} // namespace arp::scene
