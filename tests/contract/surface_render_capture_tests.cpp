#include "3d/scene_3d_render_extractor.h"
#include "3d/surface_render_capture.h"
#include "renderer/world/proxy_render_runtime.h"
#include "renderer/world/render_world.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/null_hidden_frame_fixture.h"
#include "tests/fixtures/scene_pbr_fixture.h"

#include <atomic>
#include <cassert>
#include <cstring>
#include <iostream>
#include <limits>

using namespace arp;
using namespace arp::renderer;
using namespace arp::scene3d;

namespace {
using World = renderer::
    RenderWorld<renderer::RenderState, renderer::RenderEvents, renderer::ProxyRenderRuntime>;

void expect(const char* actual, const char* expected)
{
    if (!actual || std::strcmp(actual, expected)) {
        std::cerr << "expected " << expected << ", got " << (actual ? actual : "success") << '\n';
        std::abort();
    }
}

SurfaceRenderResourceBinding resourceBinding(tests::SceneOpaqueFixture& source,
    RenderResourceRegistry& registry,
    Scene3DRenderItemKind kind,
    std::uint32_t slot)
{
    SurfaceResourceVersions versions;
    assert(source.mesh->recomputeBounds());
    assert(!SurfaceMeshResourceCapture::capture(*source.mesh,
        source.profile,
        source.materials,
        kind == Scene3DRenderItemKind::Mesh ? RenderResourceKind::Mesh
                                            : RenderResourceKind::Terrain,
        {1, 1, 65536, core::makeShared<core::CpuMemoryQuota>(65536)},
        versions));
    const auto geometry = registry.publish({slot, 1, 1}, versions.mesh);
    const auto material = registry.publish({slot + 1, 1, 1}, versions.material);
    assert(geometry.status == RenderResourceStatus::Success
        && material.status == RenderResourceStatus::Success);
    return {kind, 1, {1}, geometry.lease, material.lease};
}

void extractedOwnershipAndAffineBounds()
{
    RenderResourceRegistry resources({4, 8, 262144, 0});
    renderer::SceneRenderExchange exchange(4);
    resource::ShaderPackageResource shader;
    std::weak_ptr<assets::MeshAsset> sourceMesh;
    std::weak_ptr<resource::MaterialResource> sourceMaterial;
    core::Mat4 expected;
    assets::MeshBounds localBounds;
    {
        tests::ScenePbrFixture source;
        shader = source.opaque.shader;
        sourceMesh = source.opaque.mesh;
        sourceMaterial = source.opaque.material;
        std::array catalog{
            resourceBinding(source.opaque, resources, Scene3DRenderItemKind::Mesh, 0),
            resourceBinding(source.opaque, resources, Scene3DRenderItemKind::Terrain, 2)};
        localBounds = source.opaque.mesh->bounds;
        scene::Scene logical;
        auto& parent = logical.createObject("scaled-parent");
        scene::Transform scale;
        scale.translation = {3, 4, 0};
        scale.scale = {-2, 1, 1};
        parent.set_local_transform(scale);
        auto& object = logical.createObject("mesh-and-terrain");
        assert(logical.reparent(object.id(), parent.id()).ok());
        scene::Transform rotate;
        rotate.rotation = {0, 0, std::sin(.4f), std::cos(.4f)};
        object.set_local_transform(rotate);
        expected = core::multiply(core::multiply(core::Mat4::translation(scale.translation),
                                      core::Mat4::scale(scale.scale)),
            core::Mat4::rotation(rotate.rotation));
        const auto bounds = Bounds3D::explicitBounds({0, 0, 0}, {1, 1, 1});
        object.addComponent<MeshComponent>(MeshComponentDesc{{1}, {1}, bounds, {.5f, 1, 1, 1}});
        object.addComponent<TerrainComponent>(
            TerrainComponentDesc{{1}, {1}, bounds, TerrainMetadata::explicitGrid(1, 1, 1)});
        const auto extracted =
            Scene3DRenderExtractor{}.extract(logical, logical.extractTraversalSnapshot({}));
        assert(extracted.ok() && extracted.queue().items().size() == 2);
        SurfaceRenderCapture capture({1, 2, 2, 10, 11});
        assert(!capture.capture(extracted.queue(), {catalog.data(), catalog.size()}));
        assert(capture.bindings().size() == 2);
        scene::SceneRenderPublisher publisher({91, 2, 3, 4}, exchange);
        assert(publisher.publishState(logical, capture.bindings(), 1, .05));
        // Both queue/component/scene and mutable authoring assets die before
        // the display runtime receives its first full state or lifecycle event.
        source.opaque.mesh->vertices.clear();
        source.opaque.material->roughnessFactor = .125f;
        object.transform().setLocalTranslation({10000, 10000, 10000});
    }
    assert(sourceMesh.expired() && sourceMaterial.expired());
    renderer::ProxyRenderRuntime runtime({2, 4, 8}, &resources);
    World world({91, 4, 4}, exchange, runtime);
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    assert(exchange.acknowledged() == 2);
    RenderDrawPacket packet(2);
    RenderView view;
    view.cull = false;
    assert(runtime.renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 2);
    for (const auto& proxy : packet.proxies) {
        for (std::size_t i = 0; i < expected.m.size(); ++i)
            assert(std::abs(proxy.properties.worldTransform.m[i] - expected.m[i]) < 1.e-6f);
        for (unsigned corner = 0; corner < 8; ++corner) {
            const auto p = core::transformPoint(expected,
                {corner & 1 ? localBounds.max[0] : localBounds.min[0],
                    corner & 2 ? localBounds.max[1] : localBounds.min[1],
                    corner & 4 ? localBounds.max[2] : localBounds.min[2]});
            const auto& lo = proxy.properties.boundsMin;
            const auto& hi = proxy.properties.boundsMax;
            assert(lo.x <= p.x && lo.y <= p.y && lo.z <= p.z);
            assert(hi.x >= p.x && hi.y >= p.y && hi.z >= p.z);
        }
    }
    std::shared_ptr<const ScenePbrGeometry> geometry;
    ScenePbrGeometryBudget budget{
        1, true, 2, 12, 4, 65536, core::makeShared<core::CpuMemoryQuota>(65536)};
    assert(!ScenePbrGeometry::create(
        packet, shader, tests::SceneOpaqueFixture::shaderId, budget, geometry));
    assert(geometry->vertices().size() == 6 && geometry->sections().size() == 2);
    assert(geometry->sections()[0].material->roughnessFactor == 1);
    // Culling uses the published affine world bounds after all source owners die.
    view.cull = true;
    view.viewProjection = core::Mat4::identity();
    view.viewProjection.m[3] = -3;
    view.viewProjection.m[7] = -4;
    assert(runtime.renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 2);
    view.viewProjection.m[3] = 100;
    assert(runtime.renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.empty());
    for (unsigned display = 0; display < 30; ++display) {
        assert(world.update(.01) == renderer::RenderWorldUpdateStatus::NoNewState);
        assert(world.committed().tick == 1 && runtime.simulationSeconds() == .05);
        view.cull = false;
        assert(runtime.renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
        assert(packet.proxies.size() == 2);
        assert(!geometry->validateCurrent(packet));
    }
    assert(runtime.displayFrames() == 31);
}

void captureTransactionsAndVersions()
{
    tests::SceneOpaqueFixture source;
    RenderResourceRegistry registry({4, 8, 262144, 0});
    auto first = resourceBinding(source, registry, Scene3DRenderItemKind::Mesh, 0);
    source.mesh->vertices[0].position[0] = 7;
    const auto second = resourceBinding(source, registry, Scene3DRenderItemKind::Mesh, 2);
    SurfaceRenderCapture capture({1, 1, 2, 0, 1});
    auto queue = source.queue();
    assert(!capture.capture(queue, {&first, 1}));
    const auto retained = std::get<MeshProxy>(capture.bindings()[0].payload).mesh.data;
    const auto fail = [&](const auto& q, auto catalog, const char* diagnostic) {
        expect(capture.capture(q, catalog), diagnostic);
        assert(capture.bindings().size() == 1);
        assert(std::get<MeshProxy>(capture.bindings()[0].payload).mesh.data == retained);
    };
    const std::array duplicate{first, first};
    fail(queue,
        core::ArrayView<const SurfaceRenderResourceBinding>{duplicate.data(), duplicate.size()},
        "SURFACE-PRESENTATION-DUPLICATE-RESOURCE");
    auto invalid = first;
    invalid.geometry.id.generation = 0;
    fail(queue,
        core::ArrayView<const SurfaceRenderResourceBinding>{&invalid, 1},
        "SURFACE-PRESENTATION-RESOURCE");
    invalid = first;
    invalid.geometryHandle = 2;
    fail(queue,
        core::ArrayView<const SurfaceRenderResourceBinding>{&invalid, 1},
        "SURFACE-PRESENTATION-RESOURCE-MISSING");
    auto item = source.item;
    item.baseColorTint.x = std::numeric_limits<float>::quiet_NaN();
    Scene3DRenderQueue badTint;
    badTint.addItem(item);
    fail(badTint,
        core::ArrayView<const SurfaceRenderResourceBinding>{&first, 1},
        "SURFACE-PRESENTATION-TINT");
    auto animated = queue;
    animated.addAnimation({source.item.objectId, nullptr, nullptr});
    fail(animated,
        core::ArrayView<const SurfaceRenderResourceBinding>{&first, 1},
        "SURFACE-PRESENTATION-POSE-REQUIRED");
    auto overflow = queue;
    overflow.addItem(source.item);
    fail(overflow,
        core::ArrayView<const SurfaceRenderResourceBinding>{&first, 1},
        "SURFACE-PRESENTATION-CAPACITY");
    SurfaceRenderCapture duplicateObjects({1, 2, 2, 0, 1});
    expect(
        duplicateObjects.capture(overflow, {&first, 1}), "SURFACE-PRESENTATION-DUPLICATE-OBJECT");
    assert(duplicateObjects.bindings().empty());
    source.profile.worldSpaceStatic = true;
    // A typed frozen resource can still have the wrong coordinate contract.
    SurfaceResourceVersions worldSpace;
    assert(!SurfaceMeshResourceCapture::capture(*source.mesh,
        source.profile,
        source.materials,
        RenderResourceKind::Mesh,
        {1, 1, 65536, core::makeShared<core::CpuMemoryQuota>(65536)},
        worldSpace));
    invalid = first;
    invalid.geometry.data = worldSpace.mesh;
    fail(queue,
        core::ArrayView<const SurfaceRenderResourceBinding>{&invalid, 1},
        "SURFACE-PRESENTATION-LOCAL-GEOMETRY-REQUIRED");
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0; i < 30; ++i) {
        const auto& version = i % 2 ? first : second;
        assert(!capture.capture(queue, {&version, 1}));
        assert(
            std::get<MeshProxy>(capture.bindings()[0].payload).mesh.data == version.geometry.data);
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    bool wrongThread = false;
    std::thread other([&] {
        expect(capture.capture(queue, {&first, 1}), "SURFACE-PRESENTATION-WRONG-THREAD");
        try {
            capture.bindings();
        } catch (const core::DiagnosticError& e) {
            wrongThread = std::string_view(e.what()) == "SURFACE-PRESENTATION-WRONG-THREAD";
        }
    });
    other.join();
    assert(wrongThread);
    assert(!capture.capture({}, {}));
    assert(capture.bindings().empty());
}

void boundsFailureDoesNotPublish()
{
    renderer::SceneRenderExchange exchange(4);
    scene::Scene logical;
    auto& object = logical.createObject("local-bounds");
    scene::SceneRenderPublisher publisher({93, 1, 2, 2}, exchange);
    scene::SceneRenderBinding binding;
    binding.object = object.id();
    binding.payload = LightProxy{};
    binding.properties.boundsMin = {-1, -1, -1};
    binding.properties.boundsMax = {1, 1, 1};
    binding.boundsSpace = scene::RenderBoundsSpace::Local;
    assert(publisher.publishState(logical, {&binding, 1}, 1, .05));
    renderer::ProxyRenderRuntime runtime({1, 2, 4});
    World world({93, 4, 4}, exchange, runtime);
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    const auto reject = [&](const char* diagnostic) {
        bool failed = false;
        try {
            publisher.publishState(logical, {&binding, 1}, 2, .10);
        } catch (const core::DiagnosticError& error) {
            failed = std::string_view(error.what()) == diagnostic;
        }
        assert(failed && !exchange.tryAcquireLatest() && !exchange.tryConsumeEvents());
        assert(world.committed().revision == 1 && exchange.acknowledged() == 1);
        assert(runtime.renderScene().find({0, 1})->properties.boundsMax.x == 1);
    };
    binding.boundsSpace = static_cast<scene::RenderBoundsSpace>(99);
    reject("SCENE-PRESENTATION-BOUNDS-SPACE");
    binding.boundsSpace = scene::RenderBoundsSpace::Local;
    scene::Transform large;
    large.scale = {std::numeric_limits<float>::max(), 1, 1};
    object.set_local_transform(large);
    binding.properties.boundsMin.x = -2;
    reject("SCENE-PRESENTATION-BOUNDS");
    binding.properties.boundsMin.x = -1;
    binding.properties.boundsMax.x = 2;
    reject("SCENE-PRESENTATION-BOUNDS");
    object.set_local_transform({});
    assert(publisher.publishState(logical, {&binding, 1}, 2, .10));
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    assert(world.committed().revision == 2 && exchange.acknowledged() == 1);
    assert(runtime.renderScene().find({0, 1})->properties.boundsMax.x == 2);
}

void frozenProducerAndSkippedVersions()
{
    tests::SceneOpaqueFixture source;
    RenderResourceRegistry registry({4, 8, 262144, 0});
    const auto first = resourceBinding(source, registry, Scene3DRenderItemKind::Mesh, 0);
    source.mesh->vertices[0].position[0] = 7;
    const auto second = resourceBinding(source, registry, Scene3DRenderItemKind::Mesh, 2);
    renderer::SceneRenderExchange exchange(4);
    std::atomic<unsigned> phase{0};
    std::thread producer([&] {
        scene::Scene logical;
        auto* object = &logical.createObject("surface");
        scene::SceneRenderPublisher publisher({95, 1, 3, 2}, exchange);
        SurfaceRenderCapture capture({1, 1, 1});
        Scene3DRenderItem item;
        item.objectId = object->id();
        item.mesh = {1};
        item.material = {1};
        const auto publish = [&](const auto& version, std::uint64_t tick) {
            Scene3DRenderQueue queue;
            queue.addItem(item);
            assert(!capture.capture(queue, {&version, 1}));
            assert(publisher.publishState(logical, capture.bindings(), tick, double(tick) * .05));
        };
        publish(first, 1);
        phase.store(1, std::memory_order_release);
        while (phase.load(std::memory_order_acquire) != 2)
            std::this_thread::yield();
        publish(second, 2);
        publish(first, 3);
        assert(logical.destroyObject(item.objectId).ok());
        assert(!capture.capture({}, {}));
        assert(publisher.publishState(logical, capture.bindings(), 4, .20));
        object = &logical.createObject("replacement");
        object->transform().setLocalTranslation({8, 0, 0});
        item.objectId = object->id();
        publish(second, 5);
        phase.store(3, std::memory_order_release);
        // Scene, publisher and scratch storage may be destroyed before display
        // receives the replacement. Only owned snapshot/event values survive.
    });
    while (phase.load(std::memory_order_acquire) != 1)
        std::this_thread::yield();
    renderer::ProxyRenderRuntime runtime({1, 2, 8}, &registry);
    World world({95, 4, 1}, exchange, runtime);
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    const auto initialId = runtime.lifecycleEvents()[0].object.id;
    RenderView view;
    view.cull = false;
    RenderDrawPacket packet(1);
    for (unsigned frame = 0; frame < 30; ++frame) {
        view.viewProjection.m[3] = float(frame);
        assert(world.update(.016) == renderer::RenderWorldUpdateStatus::NoNewState);
        assert(runtime.renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
        assert(packet.proxies.size() == 1);
        assert(std::get<MeshProxy>(packet.proxies[0].payload).mesh.data == first.geometry.data);
        assert(world.committed().tick == 1 && exchange.acknowledged() == 1);
    }
    phase.store(2, std::memory_order_release);
    producer.join();
    assert(phase.load(std::memory_order_acquire) == 3);
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::BudgetExhausted);
    assert(world.committed().tick == 1 && exchange.acknowledged() == 1);
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    assert(world.committed().tick == 5 && exchange.acknowledged() == 3);
    const auto events = runtime.lifecycleEvents();
    assert(
        events.size() == 3 && events[0].object.id == initialId && events[1].object.id == initialId);
    assert(events[2].object.id.slot == initialId.slot
        && events[2].object.id.generation > initialId.generation);
    assert(runtime.renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 1 && packet.proxies[0].properties.id.generation == 2);
    assert(std::get<MeshProxy>(packet.proxies[0].payload).mesh.data == second.geometry.data);
    assert(core::transformPoint(packet.proxies[0].properties.worldTransform, {}).x == 8);
    assert(exchange.backpressureWaitCount() == 0);
}
} // namespace

int main(int argc, char** argv)
{
    extractedOwnershipAndAffineBounds();
    captureTransactionsAndVersions();
    boundsFailureDoesNotPublish();
    frozenProducerAndSkippedVersions();
    if (argc == 2 && !std::strcmp(argv[1], "--null-hidden-frame")) {
        auto device = rhi::createNullDevice();
        assert(device);
        const auto report = test::NullHiddenFrameFixture::run(*device);
        assert(report.success && report.submittedFrameCount == 2);
        std::cout << "Null scheduling checked; no native surface draw claim\n";
    }
    std::cout
        << "Surface producer capture, affine bounds, source destruction and 30 displays passed\n";
}
