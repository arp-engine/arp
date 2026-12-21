#include "2d/sprite_resources.h"
#include "core/io/filesystem_path.h"
#include "physics/2d/physics_world_2d.h"

#include <cstdio>
#include <string_view>

int wmain(int argc, wchar_t** argv)
{
    using namespace arp;
    using namespace arp::physics2d;
    constexpr std::uint64_t actorLayer = 1u << 0;
    constexpr std::uint64_t terrainLayer = 1u << 1;
    constexpr std::uint64_t probeLayer = 1u << 2;
    const std::wstring_view layer = argc == 3 ? argv[2] : L"actor";
    if (argc != 1
        && (argc != 3 || std::wstring_view(argv[1]) != L"--query-layer"
            || (layer != L"actor" && layer != L"terrain"))) {
        std::fputs("ARP-GAME-QUERY-LAYER expected --query-layer actor|terrain\n", stderr);
        return 2;
    }
    const auto assets = std::filesystem::absolute(argv[0]).parent_path() / "assets";
    constexpr auto atlasId = "00000000-0000-4000-8000-000000000001";
    constexpr std::size_t imageBudget = 16u * 1024 * 1024;
    resource::ResourceManager resources;
    resource::ResourceLoadContext context;
    context.maxDecodedBytes = imageBudget;
    const auto load = resources.load<scene2d::SpriteAtlasResource>(context,
        atlasId,
        core::FilePath::utf8(assets / "atlas.yaml"),
        core::FilePath::utf8(assets / "atlas.png"),
        imageBudget);
    const auto atlas = resources.find<scene2d::SpriteAtlasResource>(atlasId);
    if (!load.success || !atlas.ready() || !atlas.get()->slice("left")) {
        std::fprintf(stderr, "ARP-GAME-ATLAS %s\n", load.diagnostics.c_str());
        return 1;
    }
    WorldConfig config{{0, 0}, 32, 32, 8, 32, 64, 32, 16, 4, 1.f / 60};
    PhysicsWorld2D world(config);
    BodyDesc actor;
    actor.type = BodyType::Dynamic;
    const auto body = world.createBody(actor);
    ShapeDesc shape;
    shape.radius = 0.25f;
    shape.filter = {actorLayer, probeLayer};
    const auto collider = body ? world.createCollider(body, shape) : ColliderHandle{};
    BodyState state;
    if (!collider || !world.setVelocity(body, {6, 0}) || !world.step()
        || !world.state(body, state)) {
        std::fprintf(stderr, "ARP-GAME-PHYSICS %s\n", world.diagnostic());
        return 1;
    }
    // The same circle and position isolate the effect of the query mask.
    const CollisionFilter probe{probeLayer, layer == L"actor" ? actorLayer : terrainLayer};
    if (!world.overlap(shape, state.position, 0, probe)) {
        std::fprintf(stderr, "ARP-GAME-OVERLAP %s\n", world.diagnostic());
        return 1;
    }
    const auto& hits = world.queryResults();
    if (!(state.position.x > 0)
        || (layer == L"actor" ? hits.size() != 1 || hits.front().collider != collider
                              : !hits.empty())) {
        std::fputs("ARP-GAME-PHYSICS-STATE\n", stderr);
        return 1;
    }
    std::printf("ARP-GAME-READY physics2d x=%g pixels=%zu hits=%zu\n",
        state.position.x,
        atlas.get()->processedByteCount() / 4,
        hits.size());
    return 0;
}
