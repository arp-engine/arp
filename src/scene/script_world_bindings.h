#pragma once
#include "scene/scene.h"
#include "script/plugin/plugin_runtime_scope.h"

namespace arp::physics2d {
class PhysicsWorld2D;
}

bool arp_add_arp_core_static_plugin(arp::script::StaticPluginCatalog&);
bool arp_add_arp_scene_static_plugin(arp::script::StaticPluginCatalog&);
bool arp_add_arp_scene2d_static_plugin(arp::script::StaticPluginCatalog&);

namespace arp::scene {
// Keep the static plugin references separate: a scene-only host does not link
// the 2D plugin. On failure discard the candidate world and its entire scope.
class ScriptWorldBindings final {
public:
    static bool install(
        script::ScriptPluginRuntimeScope& scope, Scene& scene, MainSceneRegistry& scenes)
    {
        auto& services = scope.services();
        if (!services.provide(kMainSceneService, kMainSceneServiceVersion, &scene)
            || !services.provide(
                kMainSceneRegistryService, kMainSceneRegistryServiceVersion, &scenes)
            || !arp_add_arp_scene_static_plugin(scope.staticCatalog()))
            return false;
        scope.modules().setStaticPluginCatalog(&scope.staticCatalog(), &services);
        return bool(scope.modules().loadModule("arp_scene"));
    }

    static bool installWithCore(
        script::ScriptPluginRuntimeScope& scope, Scene& scene, MainSceneRegistry& scenes)
    {
        return install(scope, scene, scenes)
            && arp_add_arp_core_static_plugin(scope.staticCatalog())
            && bool(scope.modules().loadModule("arp_core"));
    }

    static bool install2D(script::ScriptPluginRuntimeScope& scope,
        Scene& scene,
        MainSceneRegistry& scenes,
        physics2d::PhysicsWorld2D& world)
    {
        return install(scope, scene, scenes)
            && scope.services().provide("arp.physics2d.world", 1, &world)
            && arp_add_arp_scene2d_static_plugin(scope.staticCatalog())
            && bool(scope.modules().loadModule("arp_scene2d"));
    }
};
} // namespace arp::scene
