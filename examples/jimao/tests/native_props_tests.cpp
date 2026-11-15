#include "../native/source_props.h"

#include <cassert>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

using namespace arp;
using namespace arp::jimao::native;

namespace {
constexpr GeometryBudget geometryBudget{200000, 1000000};
constexpr std::size_t partBudget = 256;

physics::PhysicsWorldConfig worldConfig(unsigned bodies = 64)
{
    physics::PhysicsWorldConfig config;
    config.maxBodies = bodies;
    config.maxBodyPairs = 64 * 64;
    config.maxContactConstraints = 64;
    config.collisionSteps = config.integrationSubSteps = 1;
    return config;
}

void validate(const SourceProp& prop)
{
    assert(!prop.parts.empty() && !prop.colliders.empty());
    assert(prop.parts.get_allocator().resource() == &core::defaultCpuMemoryResource());
    for (const auto& part : prop.parts) {
        assert(!part.mesh.vertices.empty() && part.colors.size() == part.mesh.vertices.size());
        assert(part.mesh.bounds.valid && !part.material.name.empty());
        for (const auto& color : part.colors)
            assert(std::isfinite(color.x) && std::isfinite(color.y) && std::isfinite(color.z));
    }
}

template <class Function> void rejects(std::string_view diagnostic, Function&& function)
{
    bool rejected = false;
    try {
        function();
    } catch (const std::exception& error) {
        rejected = diagnostic == error.what();
    }
    assert(rejected);
}

void unit()
{
    SourcePropFactory factory(geometryBudget, partBudget);
    for (auto name : {"jersey_barrier",
             "bollard_post",
             "bollard_mooring",
             "catwalk",
             "fence_panel",
             "stairs_metal",
             "tire_stack",
             "traffic_cone",
             "sandbags"})
        validate(factory.build(name, 7, true));
    rejects("JIMAO-PROP-RECIPE-NOT-MIGRATED", [&] {
        factory.build("unregistered_prop");
    });
    SourcePropFactory tiny(geometryBudget, 2);
    rejects("JIMAO-PROP-PART-BUDGET", [&] {
        tiny.build("bollard_post");
    });
    EnginePhysics world(worldConfig(), {.32f, .002f, .42f, .42f, .70710678f, .00011f, 3});
    auto prop = factory.build("jersey_barrier", 13);
    auto bodies = prop.createPhysics(world, {2, 0, 3}, float(3.14159265358979323846 / 2));
    assert(bodies.size() == 2 && world.colliders().size() == 2);
    const auto hit = world.raycast({-2, .15f, 3}, {1, 0, 0}, 10);
    assert(hit && hit->surface == "concrete" && std::abs(hit->position.x - 1.7f) < .0001f);
    for (auto body : bodies)
        world.remove(body);
    assert(world.colliders().empty());
    EnginePhysics small(worldConfig(1), {.32f, .002f, .42f, .42f, .70710678f, .00011f, 3});
    bool failed = false;
    try {
        prop.createPhysics(small);
    } catch (const std::exception&) {
        failed = true;
    }
    assert(failed && small.colliders().empty());
    std::puts(
        "PASS native props unit: procedural parts, vertex colors, real engine placement, rollback, no box fallback");
}

void smoke()
{
    SourcePropFactory factory(geometryBudget, partBudget);
    EnginePhysics world(worldConfig(), {.32f, .002f, .42f, .42f, .70710678f, .00011f, 3});
    std::size_t parts = 0;
    for (unsigned frame = 0; frame < 120; ++frame) {
        constexpr std::array<std::string_view, 9> names{"jersey_barrier",
            "bollard_post",
            "bollard_mooring",
            "catwalk",
            "fence_panel",
            "stairs_metal",
            "tire_stack",
            "traffic_cone",
            "sandbags"};
        const auto name = names[frame % names.size()];
        auto prop = factory.build(name, frame, frame % 2 == 0);
        validate(prop);
        parts += prop.parts.size();
        auto bodies = prop.createPhysics(world, {0, 0, 2});
        const auto hit = world.raycast({0, 5, 2}, {0, -1, 0}, 10);
        assert(hit);
        world.step(1.0f / 60);
        for (auto body : bodies)
            world.remove(body);
        assert(world.colliders().empty());
    }
    std::printf(
        "PASS native props hidden smoke: 120 frames, %zu procedural parts, real PhysicsWorld\n",
        parts);
}

bool same(PropMaterialBinding a, PropMaterialBinding b)
{
    return a.name == b.name && a.vertexColors == b.vertexColors && a.doubleSide == b.doubleSide
        && a.color == b.color;
}

void dump(const SourceProp& prop)
{
    core::pmr::Vector<PropMaterialBinding> materials{&core::defaultCpuMemoryResource()};
    for (const auto& part : prop.parts) {
        bool exists = false;
        for (const auto& material : materials)
            exists |= same(material, part.material);
        if (!exists)
            materials.push_back(part.material);
    }
    std::cout << materials.size();
    for (const auto material : materials) {
        std::size_t count = 0;
        for (const auto& part : prop.parts)
            if (same(material, part.material))
                count += part.mesh.indices.empty() ? part.mesh.vertices.size()
                                                   : part.mesh.indices.size();
        std::cout << ' ' << material.name << ' ' << material.vertexColors << ' '
                  << material.doubleSide << ' '
                  << (material.color ? std::int64_t(*material.color) : -1) << ' ' << count;
        for (const auto& part : prop.parts)
            if (same(material, part.material)) {
                const auto vertex = [&](std::size_t index) {
                    const auto& v = part.mesh.vertices[index];
                    const auto color = part.colors[index];
                    for (auto x : v.position)
                        std::cout << ' ' << x;
                    for (auto x : v.normal)
                        std::cout << ' ' << x;
                    for (auto x : v.uv)
                        std::cout << ' ' << x;
                    std::cout << ' ' << color.x << ' ' << color.y << ' ' << color.z;
                };
                if (part.mesh.indices.empty())
                    for (std::size_t i = 0; i < part.mesh.vertices.size(); ++i)
                        vertex(i);
                else
                    for (auto index : part.mesh.indices)
                        vertex(index);
            }
    }
    std::cout << ' ' << prop.size.x << ' ' << prop.size.y << ' ' << prop.size.z << ' '
              << prop.colliders.size();
    for (const auto& collider : prop.colliders)
        std::cout << ' ' << collider.minimum.x << ' ' << collider.minimum.y << ' '
                  << collider.minimum.z << ' ' << collider.maximum.x << ' ' << collider.maximum.y
                  << ' ' << collider.maximum.z << ' ' << collider.surface;
    std::cout << '\n';
}
} // namespace

int main(int argc, char** argv)
{
    try {
        const std::string_view mode = argc > 1 ? argv[1] : "";
        if (mode == "--oracle") {
            SourcePropFactory factory(geometryBudget, partBudget);
            std::cout << std::setprecision(9);
            std::string name;
            std::int32_t seed;
            unsigned stripe, rails, posts, lean, lying;
            int count, courses;
            while (std::cin >> name >> seed >> stripe >> rails >> posts >> lean >> count >> lying
                >> courses) {
                SourcePropOptions options;
                options.seed = seed;
                options.stripe = stripe;
                options.rails = static_cast<PropSides>(rails);
                options.posts = static_cast<PropSides>(posts);
                options.forwardLean = lean;
                options.count = count;
                options.lying = lying;
                options.courses = courses;
                dump(factory.build(name, options));
            }
            return 0;
        }
        if (mode != "--smoke")
            unit();
        if (mode != "--unit")
            smoke();
        std::puts("JIMAO_NATIVE_PROPS_PASS");
#if defined(__EMSCRIPTEN__)
        // clang-format off
        EM_ASM({if(typeof window!=='undefined')window.jimaoPropsResult=({success:true,originalJs:false});});
        // clang-format on
#endif
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
