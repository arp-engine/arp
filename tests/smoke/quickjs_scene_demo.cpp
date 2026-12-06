#include "reflection/reflection.h"
#include "scene/scene.h"
#include "scene/script_behavior_component.h"
#include "script/bindings/quickjs_binding.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace arp::script {
class ModuleRegistration;
}

namespace arp::reflection::generated {
bool register_arp_core_reflection(script::ModuleRegistration*);
bool register_arp_scene_reflection(script::ModuleRegistration*);
} // namespace arp::reflection::generated

namespace {
using namespace arp;
using script::QuickJsBinding;
using namespace std::chrono_literals;

void require(bool condition, std::string_view diagnostic)
{
    if (!condition)
        throw std::runtime_error(
            core::pmr::String(diagnostic, &core::defaultCpuMemoryResource()).c_str());
}

QuickJsBinding makeBinding()
{
    auto& db = reflection::db::instance();
    return QuickJsBinding(
        {
            {db.find_class("GameObject"),
                true,
                {{"object_id"},
                    {"object_name"},
                    {"set_object_name"},
                    {"is_active"},
                    {"set_active"},
                    {"remove_component"},
                    {"parent_object", true},
                    {"child_at", true},
                    {"local_transform"},
                    {"set_local_transform"}}},
            {db.find_class("Transform"), false, {{"translation"}, {"set_translation"}}},
            {db.find_class("Vec3"), false, {{"x"}, {"y"}, {"z"}}},
        },
        8 * 1024 * 1024,
        100ms);
}

void contract(QuickJsBinding& binding)
{
    scene::Scene world(
        "contract", scene::SceneId::fromValue(1), scene::SceneExecutionMode::Passive);
    auto& next = world.createObject("next");
    const auto id = scene::GameObjectId::fromValue(9007199254740993ULL);
    {
        scene::Scene::IdentityRestoration restore(world, {1, 1});
        restore.restoreObject(
            id, scene::ComponentId::fromValue(100), "contract", world.rootId(), 1);
        restore.prepare();
        restore.commit();
    }
    auto* entity = world.findObject(id);
    require(entity != nullptr, "contract entity was not restored");
    const bool updated = binding.update(entity->nativeReflectionObject(), 0);
    require(updated, binding.diagnostic());
    require(entity->local_transform().translation.x == 10, "native pose mismatch");
    require(world.destroyObject(id).ok(), "failed to destroy the contract entity");
    const bool checkedExpiry = binding.update(next.nativeReflectionObject(), 1);
    require(checkedExpiry, binding.diagnostic());
    require(!binding.update(next.nativeReflectionObject(), 2)
            && binding.diagnostic().find("ARP_TS_TIMEOUT") == 0,
        "expected QuickJS to interrupt the loop");
    std::cout << "QuickJS TypeScript binding contract passed\n";
}

void smoke(QuickJsBinding& binding)
{
    scene::Scene world;
    auto& entity = world.createObject("TS mover");
    auto& behavior = entity.addComponent<scene::ScriptBehaviorComponent>(
        [&](const char* hook, const scene::SceneUpdateContext& frame) {
            return std::string_view(hook) != "on_update"
                || binding.update(entity.nativeReflectionObject(), frame.deltaSeconds);
        });
    for (std::uint64_t frame = 1; frame <= 3; ++frame) {
        const auto tick = world.update({0.25f, frame});
        require(tick.ok() && !behavior.failed(), binding.diagnostic());
        const auto position = entity.local_transform().translation;
        require(
            position.x == static_cast<float>(frame) * 0.5f && position.y == 1 && position.z == 0,
            "TypeScript update did not reach the native scene");
        std::cout << "frame " << frame << "  " << entity.name() << "  position=(" << position.x
                  << ", " << position.y << ", " << position.z << ")\n";
    }
}
} // namespace

int main(int argc, char** argv)
{
    try {
        const bool emit = argc == 3 && std::string_view(argv[1]) == "--emit-types";
        const bool runContract = argc == 3 && std::string_view(argv[1]) == "--contract";
        require(emit || runContract || argc == 2,
            "usage: arp_quickjs_scene_demo [--emit-types | --contract] <path>");
        require(arp::reflection::generated::register_arp_core_reflection(nullptr)
                && arp::reflection::generated::register_arp_scene_reflection(nullptr),
            "failed to register core and scene reflection");
        auto binding = makeBinding();
        if (emit) {
            std::ofstream output(argv[2], std::ios::binary);
            output << binding.declarations();
            output.close();
            require(output.good(), "failed to write TypeScript declarations");
        } else {
            const char* path = argv[argc - 1];
            std::ifstream input(path, std::ios::binary);
            require(input.good(), "failed to open compiled TypeScript module");
            const arp::core::pmr::String source(std::istreambuf_iterator<char>(input),
                std::istreambuf_iterator<char>(),
                &arp::core::defaultCpuMemoryResource());
            const bool loaded = binding.load(source, path);
            require(loaded, binding.diagnostic());
            if (runContract)
                contract(binding);
            else
                smoke(binding);
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
