#include "../fixtures/null_hidden_frame_fixture.h"
#include "renderer/world/proxy_render_runtime.h"
#include "renderer/world/render_world.h"
#include "rhi/backends/null/null_backend.h"
#include "scene/scene_render_publisher.h"

#include <atomic>
#include <cassert>
#include <cstring>
#include <thread>

using namespace arp;

namespace {
using World = renderer::
    RenderWorld<renderer::RenderState, renderer::RenderEvents, renderer::ProxyRenderRuntime>;

scene::SceneRenderBinding light(scene::GameObjectId id, std::uint32_t channel = 0)
{
    scene::SceneRenderBinding binding;
    binding.object = id;
    binding.channel = channel;
    binding.payload = renderer::LightProxy{};
    return binding;
}

void sourceLifetimeAndHierarchy()
{
    renderer::SceneRenderExchange exchange(4);
    {
        scene::Scene scene("published");
        auto& parent = scene.createObject("parent");
        auto& child = scene.createObject("child");
        assert(scene.reparent(child.id(), parent.id()).ok());
        parent.transform().setLocalTranslation({10, 20, 30});
        child.transform().setLocalTranslation({1, 2, 3});
        scene::SceneRenderPublisher publisher({7, 2, 4, 4}, exchange);
        const auto binding = light(child.id());
        assert(publisher.publishState(scene, {&binding, 1}, 1, .05));
        child.transform().setLocalTranslation({1000, 2000, 3000});
    }
    renderer::ProxyRenderRuntime runtime({2, 4, 8});
    World world({7, 4, 4}, exchange, runtime);
    assert(world.update(.01) == renderer::RenderWorldUpdateStatus::Committed);
    const auto* proxy = runtime.renderScene().find({0, 1});
    assert(proxy);
    const auto position = core::transformPoint(proxy->properties.worldTransform, {});
    assert(position.x == 11 && position.y == 22 && position.z == 33);
    assert(runtime.lifecycleEvents().size() == 1);
    assert(runtime.lifecycleEvents()[0].object.id == (renderer::RenderWorldObjectId{0, 1}));
    assert(exchange.acknowledged() == 1);
}

void affineHierarchyAndQuaternionValidation()
{
    renderer::SceneRenderExchange exchange(4);
    {
        scene::Scene logical("affine");
        logical.transform().setLocalTranslation({3, 4, 5});
        auto& parent = logical.createObject("nonuniform");
        scene::Transform scaled;
        scaled.scale = {2, 1, 1};
        parent.transform().setLocalTransform(scaled);
        auto& child = logical.createObject("rotated");
        assert(logical.reparent(child.id(), parent.id()).ok());
        scene::Transform rotated;
        rotated.translation = {1, 2, 0};
        rotated.rotation = {0,
            0,
            std::sin(3.14159265358979323846f / 8) * 1e-30f,
            std::cos(3.14159265358979323846f / 8) * 1e-30f};
        child.transform().setLocalTransform(rotated);
        auto& attached = logical.createObject("attached");
        assert(logical.reparent(attached.id(), child.id()).ok());
        attached.transform().setLocalTranslation({1, 0, 0});
        scene::SceneRenderPublisher publisher({33, 1, 4, 2}, exchange);
        const auto binding = light(attached.id());
        assert(publisher.publishState(logical, {&binding, 1}, 1, .05));
    }
    renderer::ProxyRenderRuntime runtime({1, 2, 4});
    World world({33, 4, 4}, exchange, runtime);
    assert(world.update(.01) == renderer::RenderWorldUpdateStatus::Committed);
    const auto* proxy = runtime.renderScene().find({0, 1});
    assert(proxy);
    const auto& matrix = proxy->properties.worldTransform;
    const auto origin = core::transformPoint(matrix, {});
    const auto point = core::transformPoint(matrix, {1, 0, 0});
    const auto diagonal = std::sqrt(.5f);
    assert(std::abs(origin.x - (5 + 2 * diagonal)) < 1e-4f);
    assert(std::abs(origin.y - (6 + diagonal)) < 1e-4f && origin.z == 5);
    assert(std::abs(point.x - (5 + 4 * diagonal)) < 1e-4f);
    assert(std::abs(point.y - (6 + 2 * diagonal)) < 1e-4f && point.z == 5);
    // The transformed axes are deliberately nonorthogonal. A TRS collapse
    // would erase this shear and misplace attached geometry.
    const core::Vec3 x{matrix.m[0], matrix.m[4], matrix.m[8]};
    const core::Vec3 y{matrix.m[1], matrix.m[5], matrix.m[9]};
    assert(std::abs(core::dot(x, y) + 1.5f) < 1e-4f);

    renderer::SceneRenderExchange invalidExchange(2);
    scene::Scene logical;
    auto& object = logical.createObject("invalid-rotation");
    object.transform().setLocalRotation({0, 0, 0, 0});
    scene::SceneRenderPublisher publisher({34, 1, 2, 2}, invalidExchange);
    const auto binding = light(object.id());
    bool rejected = false;
    try {
        publisher.publishState(logical, {&binding, 1}, 1, .05);
    } catch (const core::DiagnosticError& error) {
        rejected = std::string_view(error.what()) == "SCENE-PRESENTATION-TRANSFORM";
    }
    assert(rejected && !invalidExchange.tryAcquireLatest() && !invalidExchange.tryConsumeEvents());
    object.transform().setLocalRotation({});
    assert(publisher.publishState(logical, {&binding, 1}, 1, .05));
    const auto* accepted = invalidExchange.tryAcquireLatest();
    assert(accepted && accepted->stamp.revision == 1 && accepted->stamp.eventWatermark == 1);
}

void skippedLifecycleAndRenderIdentity()
{
    renderer::SceneRenderExchange exchange(4);
    scene::Scene scene("lifecycle");
    scene::SceneRenderPublisher publisher({9, 1, 4, 2}, exchange);
    auto binding = light(scene.createObject("short-lived").id());
    assert(publisher.publishState(scene, {&binding, 1}, 1, .05));
    assert(scene.destroyObject(binding.object).ok());
    assert(publisher.publishState(scene, {}, 2, .10));
    binding = light(scene.createObject("replacement").id());
    assert(publisher.publishState(scene, {&binding, 1}, 3, .15));

    renderer::ProxyRenderRuntime runtime({1, 2, 4});
    World world({9, 4, 1}, exchange, runtime);
    assert(world.update(.01) == renderer::RenderWorldUpdateStatus::BudgetExhausted);
    assert(world.update(.01) == renderer::RenderWorldUpdateStatus::BudgetExhausted);
    assert(world.committed().revision == 0 && runtime.renderScene().size() == 0);
    assert(exchange.acknowledged() == 0);
    assert(world.update(.01) == renderer::RenderWorldUpdateStatus::Committed);
    assert(world.committed().revision == 3 && world.committed().tick == 3);
    const auto events = runtime.lifecycleEvents();
    assert(events.size() == 3);
    assert(events[0].kind == renderer::RenderLifecycleKind::Created);
    assert(events[1].kind == renderer::RenderLifecycleKind::Removed);
    assert(events[0].object.id == events[1].object.id);
    assert(events[2].object.id.slot == events[0].object.id.slot);
    assert(events[2].object.id.generation > events[0].object.id.generation);
    assert(world.telemetry().committedStates == 1);
    assert(world.telemetry().skippedStateRevisions == 2);
    assert(world.telemetry().budgetExhaustedFrames == 2);
    assert(world.telemetry().peakStagedEventBatches == 3);
    // Only the final visible object needs a render allocation. Presentation and
    // render generations are separate ownership domains.
    assert(runtime.renderScene().find({0, 1}));
    assert(!runtime.renderScene().find({0, 2}));
    runtime.acknowledgeLifecycleEvents(3);
    assert(runtime.lifecycleEvents().empty());
    assert(exchange.acknowledged() == 3);
    assert(publisher.publishState(scene, {}, 4, .20));
    binding = light(scene.createObject("next-generation").id());
    assert(publisher.publishState(scene, {&binding, 1}, 5, .25));
    assert(world.update(.01) == renderer::RenderWorldUpdateStatus::BudgetExhausted);
    assert(runtime.renderScene().find({0, 1}));
    assert(world.update(.01) == renderer::RenderWorldUpdateStatus::Committed);
    assert(!runtime.renderScene().find({0, 1}) && runtime.renderScene().find({0, 2}));
    assert(runtime.lifecycleEvents().size() == 2 && exchange.acknowledged() == 5);
}

void rejectedCommitKeepsDisplay()
{
    renderer::SceneRenderExchange exchange(2);
    scene::Scene scene("transaction");
    scene::SceneRenderPublisher publisher({11, 1, 4, 2}, exchange);
    renderer::ProxyRenderRuntime runtime({1, 2, 1});
    World world({11, 2, 2}, exchange, runtime);
    auto binding = light(scene.createObject("light").id());
    assert(publisher.publishState(scene, {&binding, 1}, 1, .05));
    assert(world.update(.01) == renderer::RenderWorldUpdateStatus::Committed);
    const auto revision = runtime.renderScene().revision();
    assert(publisher.publishState(scene, {}, 2, .10));
    renderer::RenderDrawPacket packet(1);
    for (unsigned frame = 0; frame < 30; ++frame) {
        assert(world.update(.01) == renderer::RenderWorldUpdateStatus::RuntimeRejected);
        renderer::RenderView view;
        view.cull = false;
        view.viewProjection.m[3] = float(frame);
        assert(runtime.renderScene().buildDrawPacket(view, packet)
            == renderer::RenderSceneStatus::Success);
        assert(packet.proxies.size() == 1 && packet.revision == revision);
        assert(world.committed().tick == 1 && runtime.simulationSeconds() == .05);
        assert(exchange.acknowledged() == 1 && runtime.lifecycleEvents().size() == 1);
    }
    runtime.acknowledgeLifecycleEvents(1);
    assert(world.update(.01) == renderer::RenderWorldUpdateStatus::Committed);
    assert(runtime.renderScene().size() == 0 && exchange.acknowledged() == 2);
    assert(runtime.lifecycleEvents().size() == 1);
}

void publisherValidationAndChannels()
{
    renderer::SceneRenderExchange exchange(2);
    scene::Scene scene("channels");
    scene::SceneRenderPublisher publisher({13, 2, 4, 4}, exchange);
    const auto id = scene.createObject("light").id();
    std::array<scene::SceneRenderBinding, 2> bindings{light(id), light(id, 1)};
    assert(publisher.publishState(scene, {bindings.data(), bindings.size()}, 1, .05));
    const auto* initial = exchange.tryAcquireLatest();
    assert(initial && initial->objects.size() == 2);
    bindings[1].channel = 0;
    bool rejected = false;
    try {
        publisher.publishState(scene, {bindings.data(), bindings.size()}, 2, .10);
    } catch (const core::DiagnosticError&) {
        rejected = true;
    }
    assert(rejected && !exchange.tryAcquireLatest());
    bindings[1].channel = 1;
    assert(publisher.publishState(scene, {bindings.data(), bindings.size()}, 2, .10));
    assert(exchange.tryAcquireLatest()->stamp.revision == 2);
    bool wrongThread = false;
    std::thread other([&] {
        try {
            publisher.publishState(scene, {}, 3, .15);
        } catch (const core::DiagnosticError&) {
            wrongThread = true;
        }
    });
    other.join();
    assert(wrongThread);
    scene::Scene replacement("same-numeric-scene-id");
    rejected = false;
    try {
        publisher.publishState(replacement, {}, 3, .15);
    } catch (const core::DiagnosticError&) {
        rejected = true;
    }
    assert(rejected);
}

void inputOrderDoesNotChangeIdentity()
{
    constexpr std::size_t count = 128;
    renderer::SceneRenderExchange exchange(2);
    scene::Scene scene("reordered");
    scene.configureObjectCapacity(count + 1);
    scene::SceneRenderPublisher publisher({19, count, count + 1, count * 2}, exchange);
    core::pmr::Vector<scene::SceneRenderBinding> bindings{&core::defaultCpuMemoryResource()};
    for (std::size_t i = 0; i < count; ++i)
        bindings.push_back(light(scene.createObject("light").id()));
    assert(publisher.publishState(scene, {bindings.data(), bindings.size()}, 1, .05));
    const auto original = *exchange.tryAcquireLatest();
    std::reverse(bindings.begin(), bindings.end());
    assert(publisher.publishState(scene, {bindings.data(), bindings.size()}, 2, .10));
    const auto reordered = *exchange.tryAcquireLatest();
    assert(reordered.stamp.eventWatermark == count && original.objects.size() == count);
    for (std::size_t i = 0; i < count; ++i)
        assert(original.objects[i].id == reordered.objects[i].id);
}

void transientInvalidResourceIsNotHidden()
{
    renderer::SceneRenderExchange exchange(2);
    scene::Scene scene("invalid");
    scene::SceneRenderPublisher publisher({15, 1, 4, 2}, exchange);
    auto binding = light(scene.createObject("invalid-mesh").id());
    binding.payload = renderer::MeshProxy{};
    assert(publisher.publishState(scene, {&binding, 1}, 1, .05));
    assert(publisher.publishState(scene, {}, 2, .10));
    renderer::ProxyRenderRuntime runtime({1, 2, 2});
    World world({15, 2, 2}, exchange, runtime);
    assert(world.update(.01) == renderer::RenderWorldUpdateStatus::InvalidEvent);
    assert(world.committed().revision == 0 && exchange.acknowledged() == 0);
}

void boundedHierarchyAndSteadyStateAllocations()
{
    constexpr std::size_t count = 128;
    renderer::SceneRenderExchange exchange(2);
    scene::Scene scene("bounded-hierarchy");
    scene.configureObjectCapacity(count + 1);
    auto parent = scene.id();
    for (std::size_t i = 0; i < count; ++i) {
        auto& object = scene.createObject("child");
        assert(scene.reparent(object.id(), parent).ok());
        object.transform().setLocalTranslation({1, 2, 3});
        parent = object.id();
    }
    scene::SceneRenderPublisher publisher({23, 1, count + 1, 2}, exchange);
    const auto binding = light(parent);
    renderer::ProxyRenderRuntime runtime({1, 2, 2});
    World world({23, 2, 2}, exchange, runtime);
    renderer::RenderDrawPacket packet(1);
    renderer::RenderView view;
    view.cull = false;
    assert(publisher.publishState(scene, {&binding, 1}, 1, .05));
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    runtime.acknowledgeLifecycleEvents(1);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (std::uint64_t tick = 2; tick <= 61; ++tick) {
        assert(publisher.publishState(scene, {&binding, 1}, tick, tick * .05));
        assert(world.update(.016) == renderer::RenderWorldUpdateStatus::Committed);
        assert(runtime.renderScene().buildDrawPacket(view, packet)
            == renderer::RenderSceneStatus::Success);
        const auto position = core::transformPoint(packet.proxies[0].properties.worldTransform, {});
        assert(position.x == count && position.y == count * 2 && position.z == count * 3);
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    const auto extra = scene.createObject("over-budget").id();
    bool rejected = false;
    try {
        publisher.publishState(scene, {&binding, 1}, 62, 3.1);
    } catch (const core::DiagnosticError&) {
        rejected = true;
    }
    assert(rejected && !exchange.tryAcquireLatest());
    assert(runtime.renderScene().revision() == 61);
    assert(scene.destroyObject(extra).ok());
    scene.findObject(parent)->setActive(false);
    assert(publisher.publishState(scene, {&binding, 1}, 62, 3.1));
    assert(world.update(.016) == renderer::RenderWorldUpdateStatus::Committed);
    assert(runtime.renderScene().find({0, 1}));
    assert(runtime.renderScene().buildDrawPacket(view, packet)
        == renderer::RenderSceneStatus::Success);
    assert(packet.proxies.empty() && exchange.acknowledged() == 1);
}

void boundedTranslationPlayback()
{
    renderer::SceneRenderExchange exchange(2);
    scene::Scene scene("translation");
    auto& object = scene.createObject("moving");
    object.transform().setLocalTransform({{}, {2, 3, 4}, {}});
    scene::SceneRenderPublisher publisher({23, 1, 2, 2}, exchange);
    auto binding = light(object.id());
    binding.positionMode = renderer::RenderPositionMode::Interpolate;
    binding.properties.boundsMin = {-1, -1, -1};
    binding.properties.boundsMax = {1, 1, 1};
    renderer::ProxyRenderRuntime runtime({1, 2, 2});
    World world({23, 2, 2}, exchange, runtime);
    assert(publisher.publishState(scene, {&binding, 1}, 1, .05));
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    runtime.acknowledgeLifecycleEvents(1);
    renderer::RenderView view;
    renderer::RenderDrawPacket packet(1);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    const auto position = [&] {
        const auto* proxy = runtime.renderScene().find({0, 1});
        assert(proxy);
        assert(proxy->properties.worldTransform.m[0] == 2);
        assert(proxy->properties.worldTransform.m[5] == 3);
        assert(proxy->properties.worldTransform.m[10] == 4);
        assert(proxy->properties.worldTransform.m[15] == 1);
        return core::transformPoint(proxy->properties.worldTransform, {}).x;
    };
    const auto publish = [&](double time, float x) {
        object.transform().setLocalTranslation({x, 0, 0});
        binding.properties.boundsMin = {x - 1, -1, -1};
        binding.properties.boundsMax = {x + 1, 1, 1};
        assert(publisher.publishState(
            scene, {&binding, 1}, std::uint64_t(std::llround(time / .05)), time));
        assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    };
    publish(.15, 10);
    assert(position() == 0);
    assert(world.update(.025) == renderer::RenderWorldUpdateStatus::NoNewState);
    assert(std::abs(position() - 2.5f) < .0001f);
    const auto* proxy = runtime.renderScene().find({0, 1});
    assert(std::abs(proxy->properties.boundsMin.x - 1.5f) < .0001f);
    assert(std::abs(proxy->properties.boundsMax.x - 3.5f) < .0001f);
    // Culling must use the sampled bounds, not the final endpoint at x=10.
    view.viewProjection = core::Mat4::identity();
    view.viewProjection.m[0] = .25f;
    assert(runtime.renderScene().buildDrawPacket(view, packet)
        == renderer::RenderSceneStatus::Success);
    assert(packet.proxies.size() == 1);
    for (unsigned frame = 0; frame < 30; ++frame)
        assert(world.update(.02) == renderer::RenderWorldUpdateStatus::NoNewState);
    assert(position() == 10 && runtime.simulationSeconds() == .15);
    const auto stoppedRevision = runtime.renderScene().revision();
    assert(world.update(1000) == renderer::RenderWorldUpdateStatus::NoNewState);
    assert(position() == 10 && runtime.renderScene().revision() == stoppedRevision);
    publish(.35, 30);
    assert(position() == 10);
    assert(world.update(.05) == renderer::RenderWorldUpdateStatus::NoNewState);
    assert(std::abs(position() - 15.f) < .0001f);
    // A new motion epoch is an explicit teleport, including while the previous
    // segment has not reached its endpoint. It does not blend through the map.
    ++binding.motionEpoch;
    publish(.4, 100);
    assert(position() == 100);
    publish(.45, 110);
    assert(position() == 100);
    assert(world.update(1) == renderer::RenderWorldUpdateStatus::NoNewState);
    assert(position() == 110);
    // Same-time result changes and explicit snap mode are discrete.
    publish(.45, 120);
    assert(position() == 120);
    binding.positionMode = renderer::RenderPositionMode::Snap;
    publish(.5, 130);
    assert(position() == 130);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    // Skipping a removal state must not interpolate a recycled slot from the
    // retired object's position. Presentation and render generations advance.
    assert(scene.destroyObject(object.id()).ok());
    assert(publisher.publishState(scene, {}, 11, .55));
    auto& replacement = scene.createObject("replacement");
    replacement.transform().setLocalTranslation({500, 0, 0});
    binding.object = replacement.id();
    binding.positionMode = renderer::RenderPositionMode::Interpolate;
    binding.properties.boundsMin = {499, -1, -1};
    binding.properties.boundsMax = {501, 1, 1};
    const auto replacementAllocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(publisher.publishState(scene, {&binding, 1}, 12, .6));
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    assert(!runtime.renderScene().find({0, 1}));
    assert(core::transformPoint(runtime.renderScene().find({0, 2})->properties.worldTransform, {}).x
        == 500);
    assert(world.update(100) == renderer::RenderWorldUpdateStatus::NoNewState);
    assert(core::transformPoint(runtime.renderScene().find({0, 2})->properties.worldTransform, {}).x
        == 500);
    assert(core::defaultCpuAllocator().stats().allocationCount == replacementAllocations);
}

void producerFrozen()
{
    renderer::SceneRenderExchange exchange(2);
    std::atomic_bool published{false}, stop{false};
    std::thread producer([&] {
        scene::Scene scene("frozen");
        scene::SceneRenderPublisher publisher({17, 1, 4, 2}, exchange);
        const auto binding = light(scene.createObject("light").id());
        assert(publisher.publishState(scene, {&binding, 1}, 1, .05));
        published.store(true, std::memory_order_release);
        while (!stop.load(std::memory_order_acquire))
            std::this_thread::yield();
    });
    while (!published.load(std::memory_order_acquire))
        std::this_thread::yield();
    renderer::ProxyRenderRuntime runtime({1, 2, 2});
    World world({17, 2, 2}, exchange, runtime);
    assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
    renderer::RenderDrawPacket packet(1);
    for (unsigned frame = 0; frame < 30; ++frame) {
        assert(world.update(.01) == renderer::RenderWorldUpdateStatus::NoNewState);
        renderer::RenderView view;
        view.cull = false;
        view.viewProjection.m[3] = float(frame);
        assert(runtime.renderScene().buildDrawPacket(view, packet)
            == renderer::RenderSceneStatus::Success);
        assert(packet.proxies.size() == 1 && world.committed().tick == 1);
    }
    assert(runtime.displayFrames() == 31 && runtime.displaySeconds() > .29);
    assert(world.telemetry().displayFrames == 31 && world.telemetry().committedStates == 1);
    assert(world.telemetry().stateAgeKnown && world.telemetry().committedStateAgeSeconds >= 0);
    stop.store(true, std::memory_order_release);
    producer.join();
}
} // namespace

int main(int argc, char** argv)
{
    sourceLifetimeAndHierarchy();
    affineHierarchyAndQuaternionValidation();
    skippedLifecycleAndRenderIdentity();
    rejectedCommitKeepsDisplay();
    publisherValidationAndChannels();
    inputOrderDoesNotChangeIdentity();
    transientInvalidResourceIsNotHidden();
    boundedHierarchyAndSteadyStateAllocations();
    boundedTranslationPlayback();
    producerFrozen();
    if (argc == 2 && !std::strcmp(argv[1], "--null-hidden-frame")) {
        auto device = rhi::createNullDevice();
        assert(device);
        const auto report = test::NullHiddenFrameFixture::run(*device);
        assert(report.success && report.submittedFrameCount == 2);
    }
}
