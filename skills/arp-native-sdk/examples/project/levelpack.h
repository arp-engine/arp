#pragma once
#include "3d/components.h"
#include "3d/scene_component_persistence.h"
#include "resource/asset_package_closure.h"
#include "resource/prefab_asset_resources.h"
#include "scene/scene_asset_package.h"
#include "scene/scene_asset_resource.h"
#include "scene/scene_component_persistence.h"

#include <cstdio>

// Author and game must agree on entry identity, reflected types and file limits.
struct LevelPackage {
    static constexpr const char* sceneId = "c302acfb-4151-4cf9-89ae-937fd150f35c";
    static constexpr const char* materialId = "08abdc25-c17e-41a8-9725-ff29ac44eac6";
    static constexpr arp::resource::AssetPackageClosureBudget limits{
        2, 8, 64 * 1024, 256 * 1024, 256 * 1024};
    arp::core::SharedPtr<arp::scene::SceneComponentFactory> factory =
        arp::core::makeShared<arp::scene::SceneComponentFactory>();
    arp::core::SharedPtr<arp::resource::AssetPackageCodecRegistry> codecs =
        arp::core::makeShared<arp::resource::AssetPackageCodecRegistry>(2);
    arp::core::pmr::String diagnostic;

    bool initialize()
    {
        using namespace arp;
        resource::registerPrefabAssetReflection();
        return scene::registerScenePersistence(*factory)
            && scene3d::registerScene3DPersistence(*factory)
            && scene::registerSceneAssetPackageCodecs(*codecs, factory, diagnostic)
            && codecs->freeze(diagnostic);
    }
};
