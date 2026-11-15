#include "3d/light_render_capture.h"
#include "3d/scene_3d_render_extractor.h"
#include "renderer/world/proxy_render_runtime.h"
#include "renderer/world/render_world.h"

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

void sourceScopeAndAllLightValues()
{
    renderer::SceneRenderExchange exchange(4);
    {
        scene::Scene logical;
        auto& parent = logical.createObject("parent");
        parent.transform().setLocalTranslation({10, 20, 30});
        for (unsigned i = 0; i < 3; ++i) {
            auto& object = logical.createObject("light");
            assert(logical.reparent(object.id(), parent.id()).ok());
            object.transform().setLocalTranslation({float(i), 2, 3});
            LightComponentDesc desc;
            desc.type = i == 0 ? LightType::Directional
                : i == 1       ? LightType::Point
                               : LightType::Spot;
            desc.color = {.25f, .5f, .75f};
            desc.direction = {2, -3, 4};
            desc.intensity = float(i) + 3;
            desc.range = float(i) * 15;
            desc.decay = .5f;
            desc.spotConeAngle = 1.25f;
            desc.spotPenumbra = .625f;
            desc.castShadow = i != 1;
            object.addComponent<LightComponent>(desc);
        }
        const auto extracted =
            Scene3DRenderExtractor{}.extract(logical, logical.extractTraversalSnapshot({}));
        assert(extracted.ok() && extracted.queue().lightCount() == 3);
        LightRenderCapture capture({1, 3, 7});
        assert(!capture.capture(extracted.queue()));
        scene::SceneRenderPublisher publisher({111, 3, 5, 6}, exchange);
        assert(publisher.publishState(logical, capture.bindings(), 1, .05));
        parent.transform().setLocalTranslation({1000, 2000, 3000});
    }
    renderer::ProxyRenderRuntime runtime({3, 6, 12});
    World world({111, 4, 4}, exchange, runtime);
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    RenderDrawPacket packet(3);
    RenderView view;
    view.viewProjection = core::Mat4::identity();
    view.viewProjection.m[3] = 10000;
    assert(runtime.renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    // Light origins lie far outside the view. Capture explicitly bypasses
    // geometric frustum culling instead of masquerading as screen-space UI.
    assert(packet.proxies.size() == 3);
    for (unsigned i = 0; i < 3; ++i) {
        const auto& proxy = packet.proxies[i];
        const auto& light = std::get<LightProxy>(proxy.payload);
        assert(!proxy.properties.frustumCull && !proxy.properties.screenSpace);
        assert(core::transformPoint(proxy.properties.worldTransform, {}).x == 10 + float(i));
        assert(proxy.properties.boundsMin.x == 10 + float(i));
        assert(proxy.properties.castsShadow == (i != 1));
        assert(light.kind
            == (i == 0       ? LightKind::Directional
                    : i == 1 ? LightKind::Point
                             : LightKind::Spot));
        assert(light.color.x == .25f && light.color.y == .5f && light.color.z == .75f);
        assert(light.direction.x == 2 && light.direction.y == -3 && light.direction.z == 4);
        assert(light.intensity == i + 3 && light.range == i * 15);
        assert(light.decay == .5f && light.spotConeAngle == 1.25f && light.spotPenumbra == .625f);
    }
    for (unsigned display = 0; display < 30; ++display) {
        assert(world.update(.016) == renderer::RenderWorldUpdateStatus::NoNewState);
        assert(runtime.renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
        assert(packet.proxies.size() == 3 && world.committed().tick == 1);
        assert(runtime.simulationSeconds() == .05 && exchange.acknowledged() == 3);
    }
    // Frustum bypass must not bypass authored visibility or view layers.
    view.layers = 0;
    assert(runtime.renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.empty());
}

void rendererTransactionAndCullFlag()
{
    RenderScene scene(2);
    RenderSceneUpdateBatch batch(2);
    batch.revision = 1;
    for (unsigned i = 0; i < 2; ++i) {
        RenderProxy proxy;
        proxy.properties.id = {i, 1};
        proxy.properties.boundsMin = proxy.properties.boundsMax = {100, 100, 100};
        proxy.properties.frustumCull = false;
        LightProxy light;
        light.kind = i ? LightKind::Spot : LightKind::Point;
        proxy.payload = light;
        batch.upserts.push_back(proxy);
    }
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    RenderDrawPacket packet(2);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 2);
    std::get<LightProxy>(batch.upserts[0].payload).intensity = 100;
    std::get<LightProxy>(batch.upserts[1].payload).spotPenumbra = 2;
    batch.revision = 2;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    assert(
        scene.revision() == 1 && std::get<LightProxy>(scene.find({0, 1})->payload).intensity == 1);
    std::get<LightProxy>(batch.upserts[1].payload).spotPenumbra = 1;
    batch.upserts[0].properties.frustumCull = true;
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 1 && packet.proxies[0].properties.id.slot == 1);
    batch.revision = 3;
    batch.upserts[0].properties.frustumCull = false;
    batch.upserts[1].properties.visible = false;
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 1 && packet.proxies[0].properties.id.slot == 0);
    assert(std::get<LightProxy>(packet.proxies[0].payload).intensity == 100);
}

void invalidInputAndStableAllocations()
{
    LightRenderCapture capture({1, 1, 4});
    Scene3DLightBinding light;
    light.objectId = scene::GameObjectId::fromValue(1);
    Scene3DRenderQueue original;
    original.addLight(light);
    assert(!capture.capture(original));
    const auto fail = [&](auto invalid, const char* diagnostic) {
        Scene3DRenderQueue queue;
        queue.addLight(invalid);
        expect(capture.capture(queue), diagnostic);
        assert(capture.bindings().size() == 1);
        assert(std::get<LightProxy>(capture.bindings()[0].payload).intensity == 1);
    };
    auto invalid = light;
    invalid.type = static_cast<LightType>(99);
    fail(invalid, "LIGHT-PROXY-KIND");
    invalid = light;
    invalid.color.x = -1;
    fail(invalid, "LIGHT-PROXY-COLOR");
    invalid = light;
    invalid.worldDirection = {};
    fail(invalid, "LIGHT-PROXY-DIRECTION");
    invalid = light;
    invalid.worldDirection.x = std::numeric_limits<float>::max();
    fail(invalid, "LIGHT-PROXY-DIRECTION");
    invalid = light;
    invalid.decay = std::numeric_limits<float>::quiet_NaN();
    fail(invalid, "LIGHT-PROXY-ATTENUATION");
    invalid = light;
    invalid.spotConeAngle = std::acos(-1.f);
    fail(invalid, "LIGHT-PROXY-CONE");
    invalid = light;
    invalid.spotPenumbra = 1.01f;
    fail(invalid, "LIGHT-PROXY-CONE");
    invalid = light;
    invalid.objectId = {};
    fail(invalid, "LIGHT-PRESENTATION-IDENTITY");
    auto duplicate = original;
    duplicate.addLight(light);
    expect(capture.capture(duplicate), "LIGHT-PRESENTATION-CAPACITY");
    LightRenderCapture larger({1, 2, 4});
    expect(larger.capture(duplicate), "LIGHT-PRESENTATION-DUPLICATE-IDENTITY");
    assert(larger.bindings().empty());
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned frame = 0; frame < 30; ++frame)
        assert(!capture.capture(original));
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    bool rejected = false;
    std::thread other([&] {
        expect(capture.capture(original), "LIGHT-PRESENTATION-WRONG-THREAD");
        try {
            capture.bindings();
        } catch (const core::DiagnosticError& e) {
            rejected = std::string_view(e.what()) == "LIGHT-PRESENTATION-WRONG-THREAD";
        }
    });
    other.join();
    assert(rejected);
    assert(!capture.capture({}) && capture.bindings().empty());
}
} // namespace

int main()
{
    sourceScopeAndAllLightValues();
    rendererTransactionAndCullFlag();
    invalidInputAndStableAllocations();
    std::cout
        << "Light proxy values, source destruction, 30 displays, culling and transactions passed\n";
}
