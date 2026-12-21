#include "core/io/filesystem_path.h"
#include "resource/resource_manager.h"
#include "scene/main_scene_registry.h"
#include "scene/scene_asset_resource.h"
#include "scene/scene_component_persistence.h"

#include <cstdio>
#include <filesystem>

namespace {
using namespace arp;

// Project manifest. A document UUID and a runtime scene ID are separate identities.
struct Level {
    const char* uuid;
    const char* file;
    unsigned instance;
};

constexpr Level station{"90373d07-9322-49d0-8e69-13e7933ff9cd", "station.yaml", 1};
constexpr Level garden{"59a2f2c3-6937-4f93-ba01-377654a8edfb", "garden.yaml", 2};
constexpr std::size_t maxBytes = 64 * 1024;
constexpr unsigned maxObjects = 32;

core::UniquePtr<scene::Scene> prepare(const Level& level,
    const std::filesystem::path& root,
    resource::ResourceManager& resources,
    const scene::SceneComponentFactory& factory)
{
    const auto loaded = resources.load<scene::SceneAssetResource>(
        {}, level.uuid, core::FilePath::utf8(root / level.file), maxBytes, maxObjects);
    if (!loaded.success) {
        std::fprintf(stderr, "ARP-LEVEL-LOAD %s %s\n", level.file, loaded.diagnostics.c_str());
        return {};
    }
    const auto asset = resources.find<scene::SceneAssetResource>(level.uuid);
    auto candidate =
        core::makeUnique<scene::Scene>("Candidate", scene::SceneId::fromValue(level.instance));
    core::pmr::String diagnostic;
    if (!asset.ready()
        || !asset.get()->restoreRuntimeRoot(*candidate, resources, factory, diagnostic)) {
        std::fprintf(stderr, "ARP-LEVEL-RESTORE %s %s\n", level.file, diagnostic.c_str());
        return {};
    }
    // This project requires exactly one Spawn, active in the restored hierarchy.
    unsigned count = 0;
    for (const auto& object : candidate->objects())
        if (object->name() == "Spawn")
            ++count;
    if (candidate->name() == "Spawn" || count != 1
        || !candidate->findObjectByName("Spawn")->activeInHierarchy()) {
        std::fprintf(stderr, "ARP-LEVEL-SPAWN %s\n", level.file);
        return {};
    }
    return candidate;
}
} // namespace

int wmain(int, wchar_t** argv)
{
    using namespace arp;
    const auto root = std::filesystem::absolute(argv[0]).parent_path() / "assets";
    resource::ResourceManager resources;
    scene::SceneComponentFactory factory;
    if (!scene::registerScenePersistence(factory)) {
        std::fputs("ARP-LEVEL-SCHEMA\n", stderr);
        return 1;
    }
    auto first = prepare(station, root, resources, factory);
    scene::MainSceneRegistry scenes;
    if (!first || !scenes.registerScene(*first)
        || !first->update({0.25f, 0, maxObjects + 1, 64}).ok())
        return 1;
    const float from = first->findObjectByName("Spawn")->world_transform().translation.x;
    const auto initial = scenes.generation();
    // Do not request a switch until resource, scene and game contracts have all passed.
    auto next = prepare(garden, root, resources, factory);
    if (!next) {
        if (scenes.active() != first.get() || scenes.pending() || scenes.generation() != initial
            || !first->update({0.25f, 1, maxObjects + 1, 64}).ok())
            return 1;
        std::fprintf(stderr,
            "ARP-LEVEL-RETAINED active=%s x=%g generation=%llu\n",
            first->name().c_str(),
            first->findObjectByName("Spawn")->world_transform().translation.x,
            static_cast<unsigned long long>(scenes.generation()));
        scenes.unregisterScene(*first);
        return 2;
    }
    if (!scenes.registerScene(*next) || !scenes.request(*next) || scenes.active() != first.get()
        || !scenes.commit() || scenes.active() != next.get() || !scenes.unregisterScene(*first)) {
        std::fputs("ARP-LEVEL-SWITCH\n", stderr);
        return 1;
    }
    first.reset();
    if (!resources.unload(station.uuid).success
        || !next->update({0.25f, 1, maxObjects + 1, 64}).ok())
        return 1;
    const float to = next->findObjectByName("Spawn")->world_transform().translation.x;
    const auto generation = scenes.generation();
    if (!scenes.unregisterScene(*next))
        return 1;
    next.reset();
    if (!resources.unload(garden.uuid).success)
        return 1;
    std::printf("ARP-LEVELS-READY from=%g to=%g generation=%llu released=2\n",
        from,
        to,
        static_cast<unsigned long long>(generation));
    return 0;
}
