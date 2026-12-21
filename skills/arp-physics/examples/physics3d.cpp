#include "3d/terrain/terrain_physics_binding.h"
#include "core/io/filesystem_path.h"
#include "resource/internal_asset_package.h"
#include "resource/terrain_asset_resource.h"

#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <numeric>

namespace {
using namespace arp;
using namespace physics;

// The callback may run on a physics worker. Consume the signal only after step.
class Landing final : public PhysicsEventListener {
public:
    PhysicsBodyHandle floor;
    std::atomic_bool touched = false;

    void onPhysicsEvent(const PhysicsContactEvent& event) override
    {
        if (event.kind == PhysicsEventKind::ContactBegin && event.other == floor)
            touched.store(true);
    }
};

int fail(const char* id, const char* reason = "")
{
    std::fprintf(stderr, "%s %s\n", id, reason);
    return 1;
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    using namespace arp;
    using namespace physics;
    auto package = std::filesystem::absolute(argv[0]).parent_path() / "assets/terrain.arpkg";
    core::pmr::String id{&core::defaultCpuMemoryResource()};
    float drop = 2;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--terrain" && i + 1 < argc)
            package = std::filesystem::absolute(argv[++i]);
        else if (arg == L"--terrain-id" && i + 1 < argc)
            id = core::FilePath::utf8(argv[++i]);
        else if (arg == L"--drop" && i + 1 < argc) {
            const auto value = core::FilePath::utf8(argv[++i]);
            const auto end = value.data() + value.size();
            const auto result = std::from_chars(value.data(), end, drop);
            if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(drop) || drop < 1
                || drop > 4)
                return fail("ARP-DROP-HEIGHT");
        } else
            return fail("ARP-DROP-ARGS");
    }
    if (!resource::isResourceUuid(id))
        return fail("ARP-DROP-TERRAIN-ID");
    resource::ResourceManager resources;
    const auto loaded = resource::InternalAssetPackageReader().load(package, resources);
    if (!loaded.success)
        return fail("ARP-DROP-PACKAGE", loaded.diagnostics.c_str());
    const auto handle = resources.find<resource::TerrainAssetResource>(id);
    if (!handle.ready())
        return fail("ARP-DROP-TERRAIN-ID");
    const auto& asset = *handle.get();
    const auto bounds = asset.bounds();
    const float x = std::midpoint(bounds.minX, bounds.maxX);
    const float z = std::midpoint(bounds.minZ, bounds.maxZ);
    const auto ground = asset.sample(x, z);
    if (!ground.ready())
        return fail("ARP-DROP-SURFACE");

    PhysicsWorldConfig config;
    config.maxBodies = 8;
    config.maxBodyPairs = 32;
    config.maxContactConstraints = 16;
    config.terrainGridResolution = asset.physicsGridResolution();
    config.maxTerrainSampleBytes = 256u * 256u * sizeof(float);
    if (config.terrainGridResolution < 2
        || config.terrainGridResolution
            > config.maxTerrainSampleBytes / sizeof(float) / config.terrainGridResolution)
        return fail("ARP-DROP-GRID-BUDGET");
    Landing landing;
    PhysicsWorldDiagnostic issue;
    auto world = createPhysicsWorld(issue);
    if (!world)
        return fail("ARP-DROP-BACKEND", issue.message.c_str());
    if (!world->init(config))
        return fail("ARP-DROP-INIT", world->lastDiagnostic().message.c_str());
    TerrainPhysicsBinding terrain(*world);
    const auto bound = terrain.bind(asset.snapshotSurface());
    if (!bound.success || !terrain.ready())
        return fail("ARP-DROP-BIND", bound.diagnostics.c_str());
    landing.floor = terrain.handle();
    RaycastQuery ray;
    ray.origin = {x, ground.sample.height + drop, z};
    ray.distance = 2 * drop;
    ray.filter.layerMask = 1u << static_cast<unsigned>(CollisionLayer::Static);
    RaycastHit hit;
    if (!world->raycast(ray, hit) || hit.body != landing.floor)
        return fail("ARP-DROP-RAY", world->lastDiagnostic().message.c_str());
    RigidBodyDesc ball;
    ball.shape.kind = ColliderShapeKind::Sphere;
    ball.shape.radius = .2f;
    ball.motionType = BodyMotionType::Dynamic;
    ball.layer = CollisionLayer::Dynamic;
    const auto body = world->createBody(ball, ray.origin, {0, 0, 0, 1});
    if (!body.valid())
        return fail("ARP-DROP-BODY", world->lastDiagnostic().message.c_str());
    world->registerEventListener(body, &landing);
    constexpr unsigned hz = 60;
    unsigned ticks = 0;
    while (!landing.touched.load() && ticks < 2 * hz) {
        if (!world->step(1.f / hz))
            return fail("ARP-DROP-STEP", world->lastDiagnostic().message.c_str());
        ++ticks;
    }
    core::Vec3 position{};
    core::Quat rotation{};
    world->getBodyTransform(body, position, rotation);
    if (world->lastDiagnostic().code != PhysicsWorldDiagnostic::Code::None)
        return fail("ARP-DROP-BODY", world->lastDiagnostic().message.c_str());
    world->registerEventListener(body, nullptr);
    world->destroyBody(body);
    if (!landing.touched.load() || !std::isfinite(position.y) || !(position.y < ray.origin.y))
        return fail("ARP-DROP-NO-CONTACT");
    if (!terrain.clear().success || world->terrainHeightFieldHandle().valid())
        return fail("ARP-DROP-CLEAR");
    RaycastHit after;
    if (world->raycast(ray, after)
        || world->lastDiagnostic().code != PhysicsWorldDiagnostic::Code::None)
        return fail("ARP-DROP-STILL-BOUND");
    std::printf("{\"contact\":true,\"cleared\":true,\"grid\":%u,\"ticks\":%u,"
                "\"surfaceY\":%.9g,\"rayY\":%.9g,\"ballY\":%.9g}\n",
        config.terrainGridResolution,
        ticks,
        ground.sample.height,
        hit.position.y,
        position.y);
    return 0;
}
