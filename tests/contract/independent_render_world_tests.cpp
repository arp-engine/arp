#include "../fixtures/null_hidden_frame_fixture.h"
#include "core/concurrency/spsc_event_queue.h"
#include "core/concurrency/spsc_latest_value.h"
#include "renderer/scene/render_scene.h"
#include "renderer/scene/render_spatial_index.h"
#include "renderer/world/proxy_render_runtime.h"
#include "renderer/world/render_exchange.h"
#include "renderer/world/render_world.h"
#include "renderer/world/render_world_objects.h"
#include "rhi/backends/null/null_backend.h"

#include <atomic>
#include <cassert>
#include <cstring>
#include <iostream>
#include <limits>
#include <thread>

using namespace arp;

namespace {
void spatialActivation()
{
    using namespace renderer;
    RenderSpatialIndex index(2);
    const scene3d::Aabb inside{{0, 0, .25f}, {.5f, .5f, .5f}};
    const scene3d::Aabb outside{{2, 0, .25f}, {3, .5f, .5f}};
    const auto clip = core::Mat4::identity();
    const RenderObjectId first{0, 1}, retired{1, 1}, next{1, 2};
    index.insert(first, inside);
    index.insert(retired, outside);
    index.query(nullptr);
    index.update(first, outside);
    index.erase(retired);
    index.insert(next, inside);
    index.query(nullptr);
    assert(index.visible(first) && index.visible(next) && !index.visible(retired));
    assert(index.telemetry().dynamicUpdates == 0 && !index.telemetry().nodeTests);
    auto invalid = inside;
    invalid.min.x = 1;
    bool rejected = false;
    try {
        index.update(first, invalid);
    } catch (const core::DiagnosticError& error) {
        rejected = core::StringView(error.what()) == "SCENE3D-SPATIAL-BOUNDS-INVALID";
    }
    assert(rejected);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    index.query(&clip.m);
    assert(!index.visible(first) && index.visible(next) && index.telemetry().nodeTests);
    index.setOutsideView(first, true);
    index.query(&clip.m);
    assert(index.telemetry().cacheHits == 1 && index.extractable(first) && !index.visible(first));
    index.query(nullptr);
    assert(index.visible(first) && index.visible(next));
    index.update(first, inside);
    index.erase(next);
    index.query(&clip.m);
    assert(index.visible(first) && !index.visible(next) && index.telemetry().visible == 1);
    assert(index.telemetry().dynamicUpdates == 1);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
}

void transport()
{
    core::SpscLatestValue<int> mailbox;
    assert(!mailbox.tryAcquireLatest());
    for (int i = 1; i <= 100; ++i) {
        mailbox.writable() = i;
        mailbox.publish();
    }
    const auto* latest = mailbox.tryAcquireLatest();
    assert(latest && *latest == 100);
    mailbox.writable() = 101;
    mailbox.publish();
    assert(*latest == 100);
    assert(*mailbox.tryAcquireLatest() == 101);

    core::SpscEventQueue<int> events(2);
    *events.tryWritable() = 1;
    events.commitWrite();
    *events.tryWritable() = 2;
    events.commitWrite();
    assert(!events.tryWritable());
    assert(*events.tryFront() == 1);
    assert(*events.tryFront() == 1); // retry does not acknowledge
    events.pop();
    assert(*events.tryFront() == 2);
    events.pop();
    assert(!events.tryFront());
}

struct State {
    std::uint64_t revision = 0, checksum = 0;
};

void concurrent()
{
    core::SpscLatestValue<State> mailbox;
    std::atomic_bool done{false};
    std::thread producer([&] {
        for (std::uint64_t i = 1; i <= 100000; ++i) {
            mailbox.writable() = {i, i ^ UINT64_C(0xdeadbeef)};
            mailbox.publish([](State& state) noexcept {
                state = {};
            });
        }
        done.store(true, std::memory_order_release);
    });
    std::uint64_t previous = 0;
    while (!done.load(std::memory_order_acquire) || previous != 100000) {
        if (const auto* state = mailbox.tryAcquireLatest()) {
            assert(state->revision > previous);
            assert(state->checksum == (state->revision ^ UINT64_C(0xdeadbeef)));
            previous = state->revision;
            mailbox.releaseAcquired([](State& value) noexcept {
                value = {};
            });
        }
    }
    producer.join();
}

void proxyScene()
{
    using namespace renderer;
    RenderScene scene(4);
    RenderSceneUpdateBatch batch(4);
    RenderDrawPacket packet(4);
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.payload = LightProxy{};
    batch.revision = 1;
    batch.upserts.push_back(proxy);
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.size() == 1);
    batch.revision = 2;
    batch.upserts[0].properties.id = {1, 1};
    RenderProxy invalid;
    invalid.properties.id = {2, 1}; // mesh has no resource lease
    batch.upserts.push_back(invalid);
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    assert(scene.size() == 1 && scene.revision() == 1);
    assert(!scene.find({1, 1}) && scene.find({0, 1}));
    batch.upserts.clear();
    batch.removals.push_back({0, 1});
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    batch.revision = 3;
    batch.removals.clear();
    batch.upserts.push_back(proxy);
    assert(scene.apply(batch) == RenderSceneStatus::StaleIdentity);
    batch.upserts[0].properties.id.generation = 2;
    assert(scene.apply(batch) == RenderSceneStatus::Success);

    // Simulation is parked on a gate, not a timed sleep. Rendering cannot
    // accidentally pass by waking a producer or receiving another packet.
    std::atomic_bool stop{false}, parked{false};
    std::thread simulation([&] {
        parked.store(true, std::memory_order_release);
        while (!stop.load(std::memory_order_acquire))
            std::this_thread::yield();
    });
    while (!parked.load(std::memory_order_acquire))
        std::this_thread::yield();
    for (int frame = 0; frame < 30; ++frame) {
        RenderView view;
        view.cull = false;
        view.viewProjection.m[3] = float(frame);
        assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
        assert(packet.proxies.size() == 1 && packet.revision == 3);
    }
    stop.store(true, std::memory_order_release);
    simulation.join();
    RenderSceneStatus foreign{};
    std::thread thread([&] {
        foreign = scene.buildDrawPacket({}, packet);
    });
    thread.join();
    assert(foreign == RenderSceneStatus::WrongThread);
}

void exchange()
{
    renderer::RenderExchange<int, std::uint64_t> exchange(2);
    *exchange.writableEvents() = 1;
    exchange.publishEvents();
    *exchange.writableEvents() = 2;
    exchange.publishEvents();
    for (int i = 1; i <= 20; ++i) {
        exchange.writableState() = i;
        exchange.publishState();
    }
    assert(*exchange.tryAcquireLatest() == 20);
    assert(exchange.acknowledged() == 0 && *exchange.tryConsumeEvents() == 1);
    // Failed domain transactions simply retry the same prefix.
    assert(*exchange.tryConsumeEvents() == 1);
    exchange.acknowledgeEvents(1);
    assert(exchange.acknowledged() == 1 && *exchange.tryConsumeEvents() == 2);
    exchange.acknowledgeEvents(2);
    assert(!exchange.tryConsumeEvents());
    *exchange.writableEvents() = 3;
    exchange.publishEvents();
    *exchange.writableEvents() = 4;
    exchange.publishEvents();
    std::atomic_bool entered{false};
    std::thread producer([&] {
        entered.store(true, std::memory_order_release);
        assert(exchange.writableEvents() == nullptr);
    });
    while (!entered.load(std::memory_order_acquire))
        std::this_thread::yield();
    // Consumer remains usable with a producer back-pressured; shutdown cancels it.
    for (unsigned i = 0; i < 30; ++i)
        assert(*exchange.tryConsumeEvents() == 3);
    exchange.cancel();
    producer.join();
}

void presentationObjects()
{
    renderer::RenderWorldObjectStore objects(1);
    const auto old = objects.createObject().id();
    assert(objects.destroyObject(old));
    const auto current = objects.createObject().id();
    assert(current != old && !objects.findObject(old));
    assert(!objects.destroyObject(old) && objects.objects().size() == 1);
    bool rejected = false;
    std::thread thread([&] {
        try {
            objects.findObject(current);
        } catch (const core::DiagnosticError&) {
            rejected = true;
        }
    });
    thread.join();
    assert(rejected);
}

void spatialTransactions()
{
    using namespace renderer;
    RenderScene scene(4);
    RenderSceneUpdateBatch batch(4);
    RenderDrawPacket packet(4);
    RenderProxy visible, hidden, ui;
    visible.payload = hidden.payload = ui.payload = LightProxy{};
    visible.properties.id = {0, 1};
    visible.properties.boundsMin = {-.1f, -.1f, .1f};
    visible.properties.boundsMax = {.1f, .1f, .2f};
    hidden = visible;
    hidden.properties.id = {1, 1};
    hidden.properties.boundsMin.x = 5;
    hidden.properties.boundsMax.x = 6;
    ui = hidden;
    ui.properties.id = {2, 1};
    ui.properties.screenSpace = true;
    batch.revision = 1;
    batch.upserts = {visible, hidden, ui};
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 2);
    assert(packet.proxies[0].properties.id == visible.properties.id);
    assert(packet.proxies[1].properties.id == ui.properties.id);
    batch.revision = 2;
    batch.upserts = {hidden};
    batch.upserts[0].properties.boundsMin.x = -.1f;
    batch.upserts[0].properties.boundsMax.x = .1f;
    auto bad = visible;
    bad.properties.id = {3, 1};
    bad.properties.boundsMin.x = 2;
    batch.upserts.push_back(bad);
    assert(scene.apply(batch) == RenderSceneStatus::InvalidTransform);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success
        && packet.proxies.size() == 2);
    batch.upserts.pop_back();
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success
        && packet.proxies.size() == 3);
    batch.revision = 3;
    batch.upserts.clear();
    batch.removals = {{1, 1}};
    hidden.properties.id.generation = 2;
    batch.upserts = {hidden};
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(!scene.find({1, 1}) && scene.find({1, 2}));
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success
        && packet.proxies.size() == 2);
}

// High sparse slots exercise the overlay independently of its configured capacity.
void sparseSceneTransactions()
{
    using namespace renderer;
    RenderScene scene(16384);
    RenderSceneUpdateBatch batch(4);
    RenderDrawPacket packet(4);
    RenderView view;
    view.cull = false;
    RenderProxy a, b, c;
    a.payload = b.payload = c.payload = LightProxy{};
    a.properties.id = {16383, 1};
    b.properties.id = {8192, 1};
    c.properties.id = {5, 1};
    a.properties.sortKey = UINT64_MAX;
    b.properties.sortKey = 5;
    c.properties.sortKey = 5;
    batch.revision = 1;
    batch.upserts = {a, b, c};
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 3 && packet.proxies[0].properties.id == c.properties.id
        && packet.proxies[1].properties.id == b.properties.id
        && packet.proxies[2].properties.id == a.properties.id);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    // Candidate contains untouched b, removes a, and replaces c's generation.
    batch.revision = 2;
    batch.removals = {a.properties.id, c.properties.id};
    c.properties.id.generation = 2;
    c.properties.sortKey = 0;
    batch.upserts = {c};
    assert(scene.prepare(batch) == RenderSceneStatus::Success);
    assert(scene.buildPreparedDrawPacket(packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 2 && packet.proxies[0].properties.id == c.properties.id
        && packet.proxies[1].properties.id == b.properties.id);
    assert(scene.size() == 3 && scene.find(a.properties.id));
    RenderDrawPacket live(4);
    assert(scene.buildDrawPacket(view, live) == RenderSceneStatus::Success);
    assert(live.proxies.size() == 3 && live.proxies.front().properties.id.generation == 1
        && live.proxies.front().properties.sortKey == 5 && live.revision == 1);
    assert(packet.proxies.front().properties.sortKey == 0 && packet.revision == 2);
    scene.discardPrepared();
    assert(!scene.hasPrepared() && scene.find({5, 1}));
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success
        && packet.proxies.size() == 3);
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.size() == 2 && !scene.find(a.properties.id) && !scene.find({5, 1}));
    // Remove the object moved by dense swap/pop, and reuse the former high slot.
    batch.revision = 3;
    batch.removals = {b.properties.id};
    a.properties.id.generation = 2;
    batch.upserts = {a};
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success
        && packet.proxies.size() == 2 && packet.proxies[0].properties.id == c.properties.id
        && packet.proxies[1].properties.id == a.properties.id);
    // A rejected overlay must release touches and preserve both live objects.
    batch.revision = 4;
    batch.removals = {a.properties.id};
    b.properties.id.generation = 2;
    batch.upserts = {b, b};
    assert(scene.prepare(batch) == RenderSceneStatus::DuplicateIdentity && !scene.hasPrepared());
    assert(scene.find(a.properties.id) && !scene.find(b.properties.id));
    batch.upserts.pop_back();
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.find(b.properties.id) && scene.find(c.properties.id) && scene.size() == 2);
    batch.revision = 5;
    batch.upserts.clear();
    batch.removals = {b.properties.id, c.properties.id};
    assert(scene.apply(batch) == RenderSceneStatus::Success && scene.size() == 0);
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success
        && packet.proxies.empty());
}

class TestResource final : public renderer::RenderResourceData {
public:
    explicit TestResource(renderer::RenderResourceKind kind) : kind_(kind) {}

    renderer::RenderResourceKind kind() const noexcept override { return kind_; }

    std::size_t ownedBytes() const noexcept override { return 16; }

private:
    renderer::RenderResourceKind kind_;
};

void transportResourceRetirement()
{
    using namespace renderer;
    using namespace renderer;
    for (bool consumeFirst : {false, true}) {
        RenderResourceRegistry resources({2, 2, 64});
        auto mesh =
            resources.publish({0, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Mesh));
        auto material = resources.publish(
            {1, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Material));
        assert(mesh.status == RenderResourceStatus::Success
            && material.status == RenderResourceStatus::Success);
        std::weak_ptr<const RenderResourceData> weak = mesh.lease.data;
        SceneRenderExchange exchange(2);
        ProxyRenderRuntime runtime({1, 1, 2}, &resources);
        exchange.prepare(
            [&](auto& state) {
                runtime.prepareState(state);
            },
            [&](auto& events) {
                runtime.prepareEvents(events);
            });
        RenderWorld<RenderState, RenderEvents, ProxyRenderRuntime> world(
            {29, 2, 2}, exchange, runtime);
        RenderProxyState object;
        object.id = {0, 1};
        object.payload = MeshProxy{mesh.lease, material.lease};
        const auto publish = [&](std::uint64_t sequence, RenderLifecycleKind kind) {
            auto* events = exchange.writableEvents();
            events->epoch = 29;
            events->firstSequence = events->lastSequence = events->tick = sequence;
            events->simulationTime = sequence * .05;
            events->records.push_back({kind, object});
            exchange.publishEvents();
            auto& state = exchange.writableState();
            state.stamp = {29, sequence, sequence, sequence, sequence * .05};
            if (kind == RenderLifecycleKind::Created)
                state.objects.push_back(object);
            exchange.publishState([&](auto& recycled) noexcept {
                runtime.resetState(recycled);
            });
        };
        publish(1, RenderLifecycleKind::Created);
        if (consumeFirst)
            assert(world.update(0) == RenderWorldUpdateStatus::Committed);
        assert(resources.retire(mesh.lease.id) == RenderResourceStatus::Success);
        assert(resources.retire(material.lease.id) == RenderResourceStatus::Success);
        publish(2, RenderLifecycleKind::Removed);
        assert(world.update(.016) == RenderWorldUpdateStatus::Committed);
        assert(runtime.renderScene().size() == 0);
        object = {};
        mesh.lease = material.lease = {};
        assert(!weak.expired()); // Reliable lifecycle consumers still own birth context.
        runtime.acknowledgeLifecycleEvents(2);
        resources.collect();
        // No further producer tick is needed to release transport/staging ownership.
        assert(weak.expired() && resources.liveBytes() == 0);
    }
}

void boundedResourceCollection()
{
    using namespace renderer;
    RenderResourceRegistry resources({2, 8, 128});
    auto first =
        resources.publish({0, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Mesh));
    auto retained =
        resources.publish({1, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Mesh));
    assert(first.status == RenderResourceStatus::Success
        && retained.status == RenderResourceStatus::Success);
    assert(resources.retire(first.lease.id) == RenderResourceStatus::Success);
    assert(resources.retire(retained.lease.id) == RenderResourceStatus::Success);
    first.lease = {};
    assert(resources.collect(0).inspected == 0 && resources.liveBytes() == 32);
    std::size_t reclaimed = 0;
    for (unsigned i = 0; i < 8; ++i) {
        const auto result = resources.collect(1);
        assert(result.inspected == 1 && result.reclaimed <= 1);
        reclaimed += result.reclaimed;
    }
    assert(reclaimed == 1 && resources.liveBytes() == 16);
    assert(resources.validates(retained.lease, RenderResourceKind::Mesh));
    retained.lease = {};
    const auto wrapped = resources.collect(99);
    assert(wrapped.inspected == 8 && wrapped.reclaimed == 1 && resources.liveBytes() == 0);
    for (std::uint64_t version = 2; version < 100; ++version) {
        auto next = resources.publish(
            {0, 1, version}, core::makeShared<TestResource>(RenderResourceKind::Mesh));
        assert(next.status == RenderResourceStatus::Success);
        assert(resources.retire(next.lease.id) == RenderResourceStatus::Success);
        next.lease = {};
        const auto result = resources.collect(3);
        assert(result.inspected == 3);
    }
    resources.collect();
    assert(resources.liveBytes() == 0);
}

void drawPacketReuse()
{
    using namespace renderer;
    RenderScene scene(3);
    RenderSceneUpdateBatch batch(3);
    RenderDrawPacket packet(3), small(1);
    RenderView view;
    view.cull = false;
    for (std::uint32_t i = 0; i < 3; ++i) {
        auto& proxy = batch.upserts.emplace_back();
        proxy.properties.id = {i, 1};
        proxy.properties.sortKey = (i + 1) % 3;
        proxy.payload = LightProxy{};
    }
    batch.revision = 1;
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 3);
    for (std::size_t i = 0; i < 3; ++i)
        assert(packet.proxies[i].properties.id.slot == (i + 2) % 3);
    // A collision after partial permutation still sorts ties by slot.
    batch.revision = 2;
    batch.upserts[2].properties.sortKey = 1;
    assert(scene.prepare(batch) == RenderSceneStatus::Success);
    small.revision = 7;
    assert(scene.buildPreparedDrawPacket(small) == RenderSceneStatus::CapacityExceeded);
    assert(small.proxies.empty() && small.revision == 7);
    assert(scene.buildPreparedDrawPacket(packet) == RenderSceneStatus::Success);
    assert(packet.revision == 2 && packet.proxies.size() == 3
        && packet.proxies[0].properties.id.slot == 0 && packet.proxies[1].properties.id.slot == 2
        && packet.proxies[2].properties.id.slot == 1);
    scene.discardPrepared();
    view.viewProjection.m[5] = std::numeric_limits<float>::quiet_NaN();
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::InvalidTransform);
    assert(scene.buildPreparedDrawPacket(packet) == RenderSceneStatus::PrepareRequired);
    assert(packet.revision == 2 && packet.proxies.size() == 3
        && packet.proxies[0].properties.id.slot == 0);
    view.viewProjection = core::Mat4::identity();
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(packet.revision == 1 && packet.proxies[0].properties.id.slot == 2);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
}

void resourceLifetime()
{
    using namespace renderer;
    RenderResourceRegistry resources({2, 4, 64});
    auto mesh =
        resources.publish({0, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Mesh));
    auto material =
        resources.publish({1, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Material));
    assert(mesh.status == RenderResourceStatus::Success
        && material.status == RenderResourceStatus::Success);
    RenderScene scene(2, &resources);
    RenderSceneUpdateBatch batch(2);
    RenderDrawPacket packet(2);
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.payload = MeshProxy{mesh.lease, material.lease};
    batch.revision = 1;
    batch.upserts = {proxy};
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(resources.retire(mesh.lease.id) == RenderResourceStatus::Success);
    const auto reloaded =
        resources.publish({0, 2, 1}, core::makeShared<TestResource>(RenderResourceKind::Mesh));
    assert(reloaded.status == RenderResourceStatus::Success);
    assert(!resources.acquire(mesh.lease.id).data);
    assert(resources.validates(mesh.lease, RenderResourceKind::Mesh));
    // Existing proxies retain the precise old immutable version across unload/reload.
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(std::get<MeshProxy>(packet.proxies.front().payload).mesh.data == mesh.lease.data);
    auto forged = mesh.lease;
    forged.id.version = 99;
    batch.revision = 2;
    std::get<MeshProxy>(batch.upserts.front().payload).mesh = forged;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource && scene.revision() == 1);
    std::weak_ptr<const RenderResourceData> old = mesh.lease.data;
    // A retained packet must outlive replacement of the same output slot.
    RenderDrawPacket retained(packet);
    auto& next = batch.upserts.front();
    std::get<MeshProxy>(next.payload).mesh = reloaded.lease;
    next.properties.worldTransform = core::Mat4::translation({3, 0, 0});
    assert(scene.prepare(batch) == RenderSceneStatus::Success);
    assert(scene.buildPreparedDrawPacket(packet) == RenderSceneStatus::Success);
    assert(std::get<MeshProxy>(packet.proxies.front().payload).mesh.data == reloaded.lease.data
        && packet.proxies.front().properties.worldTransform.m[3] == 3);
    assert(std::get<MeshProxy>(retained.proxies.front().payload).mesh.data == mesh.lease.data
        && retained.proxies.front().properties.worldTransform.m[3] == 0);
    assert(scene.commitPrepared());
    mesh.lease = {};
    forged = {};
    proxy = {};
    batch.revision = 3;
    next.payload = LightProxy{};
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(std::holds_alternative<LightProxy>(packet.proxies.front().payload));
    batch.revision = 4;
    batch.upserts.clear();
    batch.removals = {{0, 1}};
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    resources.collect();
    assert(!old.expired());
    assert(scene.buildDrawPacket({}, retained) == RenderSceneStatus::Success);
    assert(retained.proxies.empty() && retained.revision == 4);
    resources.collect();
    assert(old.expired() && resources.liveBytes() == 32);
}

class TestCustomResource final : public renderer::CustomRenderResourceData {
public:
    std::uint32_t version = 1;
    bool accepted = true;

    std::uint64_t typeId() const noexcept override { return 42; }

    std::uint32_t contractVersion() const noexcept override { return version; }

    std::size_t ownedBytes() const noexcept override { return 16; }

    static bool validate(const renderer::CustomRenderResourceData& data) noexcept
    {
        const auto* typed = dynamic_cast<const TestCustomResource*>(&data);
        return typed && typed->accepted;
    }
};

void customResources()
{
    using namespace renderer;
    RenderResourceRegistry resources({2, 4, 64, 1});
    assert(resources.publish({0, 1, 1}, core::makeShared<TestCustomResource>()).status
        == RenderResourceStatus::InvalidData);
    assert(resources.registerCustomType({42, 1, TestCustomResource::validate})
        == RenderResourceStatus::Success);
    assert(resources.registerCustomType({42, 1, TestCustomResource::validate})
        == RenderResourceStatus::DuplicateVersion);
    assert(resources.registerCustomType({43, 1, TestCustomResource::validate})
        == RenderResourceStatus::CapacityExceeded);
    auto invalid = core::makeShared<TestCustomResource>();
    invalid->version = 2;
    assert(resources.publish({0, 1, 1}, invalid).status == RenderResourceStatus::InvalidData);
    invalid->version = 1;
    invalid->accepted = false;
    assert(resources.publish({0, 1, 1}, invalid).status == RenderResourceStatus::InvalidData);
    const auto first = resources.publish({0, 1, 1}, core::makeShared<TestCustomResource>());
    assert(first.status == RenderResourceStatus::Success);
    RenderScene scene(2, &resources);
    RenderSceneUpdateBatch update(2);
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.payload = CustomRenderProxy{first.lease};
    update.upserts.push_back(proxy);
    update.revision = 1;
    assert(scene.apply(update) == RenderSceneStatus::Success);
    auto forged = first.lease;
    forged.storageSlot = SIZE_MAX;
    std::get<CustomRenderProxy>(update.upserts[0].payload).data = forged;
    update.revision = 2;
    assert(scene.apply(update) == RenderSceneStatus::InvalidResource && scene.revision() == 1);
    for (std::uint64_t version = 2; version <= 50; ++version) {
        const auto current =
            resources.publish({1, 1, version}, core::makeShared<TestCustomResource>());
        assert(current.status == RenderResourceStatus::Success);
        assert(resources.validates(first.lease, RenderResourceKind::Custom));
        assert(resources.validates(current.lease, RenderResourceKind::Custom));
    }
}

void resourceBatchTransaction()
{
    using namespace renderer;
    RenderResourceRegistry registry({3, 4, 64});
    const auto original =
        registry.publish({0, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Mesh));
    assert(original.status == RenderResourceStatus::Success);
    std::array<RenderResourcePublication, 2> input{
        {{{0, 1, 2}, core::makeShared<TestResource>(RenderResourceKind::Mesh)}, {{1, 1, 1}, {}}}};
    core::pmr::Vector<RenderResourceLease> output{&core::defaultCpuMemoryResource()};
    output.assign(2, original.lease);
    const auto unchanged = [&] {
        assert(registry.acquire(original.lease.id).data == original.lease.data);
        assert(!registry.acquire({0, 1, 2}).data);
        assert(output[0].data == original.lease.data && output[1].data == original.lease.data);
    };
    assert(registry.publishBatch({input.data(), input.size()}, output)
        == RenderResourceStatus::InvalidData);
    unchanged();
    input[1] = {{0, 1, 3}, input[0].data};
    assert(registry.publishBatch({input.data(), input.size()}, output)
        == RenderResourceStatus::DuplicateVersion);
    unchanged();
    input[1] = {{1, 1, 1}, input[0].data};
    assert(registry.publishBatch({input.data(), input.size()}, output)
        == RenderResourceStatus::Success);
    assert(output[0].id.version == 2 && output[1].id.slot == 1);
    assert(registry.validates(original.lease, RenderResourceKind::Mesh));
    assert(registry.validates(output[0], RenderResourceKind::Mesh));
    const auto retained = output;
    input[0].id.version = 3;
    input[1].id.version = 2;
    // The aggregate exceeds the remaining byte budget although either record
    // alone would fit. No partial version becomes discoverable.
    assert(registry.publishBatch({input.data(), input.size()}, output)
        == RenderResourceStatus::ByteBudgetExceeded);
    assert(output[0].data == retained[0].data && output[1].data == retained[1].data);
    assert(registry.acquire(retained[0].id).data == retained[0].data);
    assert(registry.acquire(retained[1].id).data == retained[1].data);
    assert(!registry.acquire({0, 1, 3}).data);

    RenderResourceRegistry slots({3, 2, 1024});
    assert(
        slots.publishBatch({input.data(), input.size()}, output) == RenderResourceStatus::Success);
    const auto previous = output;
    ++input[0].id.version;
    ++input[1].id.version;
    assert(slots.publishBatch({input.data(), input.size()}, output)
        == RenderResourceStatus::CapacityExceeded);
    assert(slots.acquire(previous[0].id).data == previous[0].data);
    assert(slots.acquire(previous[1].id).data == previous[1].data);
}

void preparedResourceAndProxyTransaction()
{
    using namespace renderer;
    RenderResourceRegistry resources({2, 8, 128});
    const auto original =
        resources.publish({0, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Mesh));
    const auto material =
        resources.publish({1, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Material));
    assert(original.status == RenderResourceStatus::Success
        && material.status == RenderResourceStatus::Success);
    RenderScene scene(1, &resources);
    RenderSceneUpdateBatch batch(1);
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.payload = MeshProxy{original.lease, material.lease};
    batch.revision = 1;
    batch.upserts = {proxy};
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    std::array<RenderResourcePublication, 1> input{
        {{{0, 1, 2}, core::makeShared<TestResource>(RenderResourceKind::Mesh)}}};
    core::pmr::Vector<RenderResourceLease> leases{&core::defaultCpuMemoryResource()};
    leases.reserve(1);
    RenderDrawPacket candidate(1), live(1);
    for (unsigned attempt = 0; attempt < 12; ++attempt) {
        assert(resources.prepareBatch({input.data(), input.size()}, leases)
            == RenderResourceStatus::Success);
        assert(resources.hasPrepared() && !resources.acquire(leases[0].id).data
            && resources.acquire(original.lease.id).data == original.lease.data);
        assert(!resources.validates(leases[0], RenderResourceKind::Mesh)
            && resources.validates(leases[0],
                RenderResourceKind::Mesh,
                RenderResourceValidation::PreparedOrPublished));
        auto forged = leases[0];
        forged.data = input[0].data;
        assert(!resources.validates(
            forged, RenderResourceKind::Mesh, RenderResourceValidation::PreparedOrPublished));
        // An alias may share the published control block but point at another
        // valid object of the same kind. Check ownership and address separately.
        forged.data = {leases[0].data, original.lease.data.get()};
        assert(!resources.validates(
            forged, RenderResourceKind::Mesh, RenderResourceValidation::PreparedOrPublished));
        forged = {};
        assert(resources.publish({0, 1, 3}, input[0].data).status
            == RenderResourceStatus::PreparationPending);
        assert(resources.retire(original.lease.id) == RenderResourceStatus::PreparationPending);
        batch.revision = 2;
        batch.upserts = {proxy};
        std::get<MeshProxy>(batch.upserts[0].payload).mesh = leases[0];
        batch.upserts[0].properties.worldTransform = core::Mat4::translation({2, 0, 0});
        assert(scene.prepare(batch, RenderResourceValidation::PreparedOrPublished)
            == RenderSceneStatus::Success);
        assert(scene.hasPrepared() && scene.revision() == 1);
        assert(scene.buildPreparedDrawPacket(candidate) == RenderSceneStatus::Success);
        assert(scene.buildDrawPacket({}, live) == RenderSceneStatus::Success);
        assert(std::get<MeshProxy>(candidate.proxies[0].payload).mesh.data == input[0].data);
        assert(std::get<MeshProxy>(live.proxies[0].payload).mesh.data == original.lease.data);
        assert(scene.find({0, 1})->properties.worldTransform.m[3] == 0);
        assert(!scene.commitPrepared()); // Reserved resources are not published yet.
        scene.discardPrepared();
        resources.discardPrepared();
        assert(!scene.commitPrepared() && !resources.commitPrepared());
        assert(!resources.validates(
            leases[0], RenderResourceKind::Mesh, RenderResourceValidation::PreparedOrPublished));
        assert(resources.liveBytes() >= 48); // A retained candidate still owns bytes.
        candidate.proxies.clear();
        batch.upserts.clear();
        leases.clear();
        resources.collect();
        assert(resources.liveBytes() == 32);
    }
    assert(resources.prepareBatch({input.data(), input.size()}, leases)
        == RenderResourceStatus::Success);
    batch.upserts = {proxy};
    std::get<MeshProxy>(batch.upserts[0].payload).mesh = leases[0];
    assert(scene.prepare(batch, RenderResourceValidation::PreparedOrPublished)
        == RenderSceneStatus::Success);
    bool foreignResourceCommit = true, foreignSceneCommit = true;
    std::thread outsider([&] {
        foreignResourceCommit = resources.commitPrepared();
        foreignSceneCommit = scene.commitPrepared();
        resources.discardPrepared();
        scene.discardPrepared();
    });
    outsider.join();
    assert(!foreignResourceCommit && !foreignSceneCommit && resources.hasPrepared()
        && scene.hasPrepared());
    batch.upserts.clear(); // No caller storage is borrowed by either candidate.
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(resources.commitPrepared() && scene.commitPrepared());
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(!resources.commitPrepared() && !scene.commitPrepared());
    assert(scene.revision() == 2 && resources.acquire(leases[0].id).data == input[0].data);
    assert(scene.buildDrawPacket({}, live) == RenderSceneStatus::Success);
    assert(std::get<MeshProxy>(live.proxies[0].payload).mesh.data == input[0].data);

    // Invalid later preparation cancels the old candidate, never the live scene.
    batch.revision = 3;
    batch.upserts = {proxy};
    assert(scene.prepare(batch) == RenderSceneStatus::Success);
    batch.upserts[0].properties.boundsMin.x = std::numeric_limits<float>::quiet_NaN();
    assert(scene.prepare(batch) == RenderSceneStatus::InvalidTransform);
    assert(!scene.commitPrepared() && scene.revision() == 2);
    input[0].id.version = 3;
    assert(resources.prepareBatch({input.data(), input.size()}, leases)
        == RenderResourceStatus::Success);
    input[0].data = {};
    assert(resources.prepareBatch({input.data(), input.size()}, leases)
        == RenderResourceStatus::InvalidData);
    assert(!resources.commitPrepared() && resources.acquire({0, 1, 2}).data);

    // Reuse the same slot within one revision. Neither failed validation
    // nor discarding a candidate may retire the previous live lease.
    batch.removals = {{0, 1}};
    batch.upserts = {proxy};
    assert(live.proxies.size() == 1);
    const auto& prior = std::get<MeshProxy>(live.proxies.front().payload).mesh;
    const auto retained = prior.data.use_count();
    assert(scene.prepare(batch) == RenderSceneStatus::StaleIdentity);
    assert(prior.data.use_count() == retained && scene.find({0, 1}));
    batch.upserts[0].properties.id = {0, 2};
    assert(scene.prepare(batch) == RenderSceneStatus::Success);
    assert(scene.buildPreparedDrawPacket(candidate) == RenderSceneStatus::Success);
    assert(
        candidate.proxies.size() == 1 && candidate.proxies.front().properties.id.generation == 2);
    assert(!scene.find({0, 2}) && prior.data.use_count() == retained);
    scene.discardPrepared();
    assert(scene.find({0, 1}) && scene.size() == 1 && prior.data.use_count() == retained);
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(!scene.find({0, 1}) && scene.find({0, 2}) && scene.size() == 1);
    assert(prior.data.use_count() == retained - 1);
}

void preparedPresentationTransaction()
{
    using namespace renderer;
    using namespace renderer;
    RenderResourceRegistry resources({2, 8, 128});
    const auto mesh =
        resources.publish({0, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Mesh));
    const auto material =
        resources.publish({1, 1, 1}, core::makeShared<TestResource>(RenderResourceKind::Material));
    assert(mesh.status == RenderResourceStatus::Success
        && material.status == RenderResourceStatus::Success);
    ProxyRenderRuntime runtime({1, 4, 4}, &resources);
    RenderState state;
    state.stamp.simulationTime = .05;
    RenderProxyState object;
    object.id = {0, 1};
    object.payload = MeshProxy{mesh.lease, material.lease};
    object.positionMode = RenderPositionMode::Interpolate;
    state.objects.push_back(object);
    RenderEvents birth;
    birth.firstSequence = birth.lastSequence = 1;
    birth.records.push_back({RenderLifecycleKind::Created, object});
    assert(runtime.prepare(state, {&birth, 1}));
    assert(runtime.hasPrepared() && runtime.renderScene().size() == 0
        && runtime.simulationSeconds() == 0);
    assert(runtime.lifecycleEvents().empty());
    birth.records.clear(); // No event-batch borrowing.
    state.objects.clear();
    assert(runtime.commitPrepared());
    assert(!runtime.hasPrepared() && !runtime.commitPrepared());
    assert(runtime.lifecycleEvents().size() == 1 && runtime.simulationSeconds() == .05);
    runtime.acknowledgeLifecycleEvents(1);
    state.objects.push_back(object);
    state.stamp.simulationTime = .15;
    // The endpoint is invalid, but subtracting the large translation at
    // alpha zero rounds both bounds to the same representable float.
    auto& target = state.objects.front();
    target.properties.worldTransform.m[3] = 1.0e12f;
    target.properties.boundsMin.x = 2;
    target.properties.boundsMax.x = 1;
    assert(!runtime.prepare(state, {}) && !runtime.commitPrepared());
    target = object;
    target.positionMode = RenderPositionMode::Snap;
    target.properties.worldTransform.m[3] = std::numeric_limits<float>::infinity();
    assert(!runtime.prepare(state, {}) && !runtime.commitPrepared());
    assert(runtime.lastSceneStatus() == RenderSceneStatus::Success);
    target = object;
    target.properties.worldTransform.m[3] = -std::numeric_limits<float>::max();
    target.properties.boundsMax.x = std::numeric_limits<float>::max();
    assert(runtime.validateState(state));
    assert(!runtime.prepare(state, {}) && !runtime.commitPrepared());
    assert(runtime.lastSceneStatus() == RenderSceneStatus::InvalidTransform);
    target = object;
    target.id.slot = 1;
    assert(!runtime.prepare(state, {}) && !runtime.commitPrepared());
    target = object;
    target.properties.id = {0, 1};
    assert(!runtime.prepare(state, {}) && !runtime.commitPrepared());
    assert(runtime.renderScene().revision() == 1 && runtime.simulationSeconds() == .05);
    target = object;
    target.properties.worldTransform.m[3] = 10;
    std::array<RenderResourcePublication, 1> input{
        {{{0, 1, 2}, core::makeShared<TestResource>(RenderResourceKind::Mesh)}}};
    core::pmr::Vector<RenderResourceLease> leases{&core::defaultCpuMemoryResource()};
    leases.reserve(1);
    RenderDrawPacket candidate(1), live(1);
    for (unsigned attempt = 0; attempt < 30; ++attempt) {
        assert(resources.prepareBatch({input.data(), input.size()}, leases)
            == RenderResourceStatus::Success);
        std::get<MeshProxy>(state.objects[0].payload).mesh = leases[0];
        assert(!runtime.validateState(state));
        assert(runtime.validateState(state, RenderResourceValidation::PreparedOrPublished));
        assert(runtime.prepare(state, {}, RenderResourceValidation::PreparedOrPublished));
        assert(
            runtime.renderScene().buildPreparedDrawPacket(candidate) == RenderSceneStatus::Success);
        assert(!runtime.commitPrepared());
        assert(runtime.renderScene().revision() == 1 && runtime.simulationSeconds() == .05);
        assert(runtime.lifecycleEvents().empty());
        bool pending = false;
        try {
            runtime.updateDisplay(.01, {});
        } catch (const core::DiagnosticError& error) {
            pending = core::StringView(error.what()) == "PROXY-PRESENTATION-PREPARATION-PENDING";
        }
        assert(pending && runtime.displayFrames() == attempt);
        bool foreignPrepared = true, foreignRejected = false;
        std::thread outsider([&] {
            foreignPrepared = runtime.hasPrepared();
            runtime.discardPrepared();
            try {
                runtime.commitPrepared();
            } catch (const core::DiagnosticError& error) {
                foreignRejected =
                    core::StringView(error.what()) == "PROXY-PRESENTATION-WRONG-THREAD";
            }
        });
        outsider.join();
        assert(!foreignPrepared && foreignRejected && runtime.hasPrepared());
        runtime.discardPrepared();
        resources.discardPrepared();
        assert(!runtime.commitPrepared());
        candidate.proxies.clear();
        state.objects[0].payload = object.payload;
        leases.clear();
        resources.collect();
        assert(resources.liveBytes() == 32);
        RenderStamp committed;
        committed.simulationTime = .05;
        runtime.updateDisplay(.01, committed);
        assert(runtime.renderScene().buildDrawPacket({}, live) == RenderSceneStatus::Success);
        assert(live.proxies[0].properties.worldTransform.m[3] == 0);
        assert(runtime.simulationSeconds() == .05 && runtime.lifecycleEvents().empty());
    }
    assert(resources.prepareBatch({input.data(), input.size()}, leases)
        == RenderResourceStatus::Success);
    std::get<MeshProxy>(state.objects[0].payload).mesh = leases[0];
    assert(runtime.prepare(state, {}, RenderResourceValidation::PreparedOrPublished));
    assert(resources.commitPrepared());
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(runtime.commitPrepared());
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(runtime.simulationSeconds() == .15 && runtime.renderScene().revision() == 2);
    runtime.updateDisplay(0, state.stamp);
    assert(runtime.renderScene().revision() == 2);
    // A discarded candidate must not become the interpolation start endpoint.
    runtime.updateDisplay(.05, state.stamp);
    assert(
        std::abs(runtime.renderScene().find({0, 1})->properties.worldTransform.m[3] - 5) < .0001f);

    const auto displayRevision = runtime.renderScene().revision();
    const auto displayTime = runtime.displaySeconds();
    auto invalidPayload = state.objects[0].payload;
    std::get<MeshProxy>(invalidPayload).mesh.id.version = 999;
    RenderDisplayOverride edit{object.id, {}, invalidPayload};
    assert(!runtime.prepareDisplay(.025, state.stamp, {&edit, 1}));
    assert(runtime.lastSceneStatus() == RenderSceneStatus::InvalidResource);
    assert(!runtime.commitDisplayPrepared());
    edit.payload = state.objects[0].payload;
    edit.id.generation = 2;
    assert(!runtime.prepareDisplay(.025, state.stamp, {&edit, 1}));
    assert(runtime.lastSceneStatus() == RenderSceneStatus::InvalidIdentity);
    edit.id = object.id;
    std::array<RenderDisplayOverride, 2> duplicate{edit, edit};
    assert(!runtime.prepareDisplay(.025, state.stamp, {duplicate.data(), duplicate.size()}));
    assert(runtime.renderScene().revision() == displayRevision
        && runtime.displaySeconds() == displayTime);
    runtime.updateDisplay(.025, state.stamp);
    assert(std::abs(runtime.renderScene().find({0, 1})->properties.worldTransform.m[3] - 7.5f)
        < .0001f);

    // A valid later candidate superseded by invalid preparation cannot commit.
    state.stamp.simulationTime = .2;
    assert(runtime.prepare(state, {}));
    state.objects[0].id.generation = 0;
    assert(!runtime.prepare(state, {}) && !runtime.hasPrepared() && !runtime.commitPrepared());
    state.objects[0].id.generation = 1;
    // Rejecting a snap candidate must not cancel the live interval.
    state.stamp.simulationTime = .15;
    assert(runtime.prepareDisplay(.1, state.stamp));
    runtime.discardPrepared();
    runtime.updateDisplay(.1, state.stamp);
    assert(runtime.renderScene().find({0, 1})->properties.worldTransform.m[3] == 10);
    const auto revision = runtime.renderScene().revision();
    const auto frames = runtime.displayFrames();
    const auto seconds = runtime.displaySeconds();
    assert(runtime.prepareDisplay(.125, state.stamp));
    runtime.discardPrepared();
    assert(!runtime.commitDisplayPrepared() && runtime.displayFrames() == frames);
    runtime.updateDisplay(.125, state.stamp);
    assert(runtime.renderScene().revision() == revision && runtime.displayFrames() == frames + 1
        && runtime.displaySeconds() == seconds + .125);
    edit.properties = state.objects.front().properties;
    edit.properties->worldTransform.m[3] = 11;
    assert(runtime.prepareDisplay(0, state.stamp, {&edit, 1}) && runtime.commitDisplayPrepared());
    runtime.updateDisplay(.01, state.stamp);
    assert(runtime.renderScene().revision() == revision + 1
        && runtime.renderScene().find({0, 1})->properties.worldTransform.m[3] == 11);
    state.stamp.simulationTime = .2;
    // Death/birth/death between skipped snapshots retains full birth context.
    RenderEvents skipped;
    skipped.firstSequence = 2;
    skipped.lastSequence = 4;
    skipped.records.push_back({RenderLifecycleKind::Removed, object});
    auto transient = object;
    transient.id.generation = 2;
    skipped.records.push_back({RenderLifecycleKind::Created, transient});
    skipped.records.push_back({RenderLifecycleKind::Removed, transient});
    state.objects.clear();
    assert(runtime.prepare(state, {&skipped, 1}));
    runtime.discardPrepared();
    assert(runtime.renderScene().size() == 1 && runtime.lifecycleEvents().empty());
    assert(runtime.prepare(state, {&skipped, 1}));
    skipped.records.clear();
    assert(runtime.commitPrepared());
    assert(runtime.renderScene().size() == 0 && runtime.lifecycleEvents().size() == 3);
    assert(runtime.lifecycleEvents()[1].object.id.generation == 2);
}

struct WorldState {
    renderer::RenderStamp stamp;
    float x = 0;
};

struct WorldEvents {
    std::uint64_t epoch = 0, firstSequence = 0, lastSequence = 0, tick = 0;
    double simulationTime = 0;
};

class TestPresentationRuntime final {
public:
    void prepareState(WorldState&) {}

    void resetState(WorldState& state) noexcept { state = {}; }

    void prepareEvents(WorldEvents&) {}

    void resetEvents(WorldEvents& events) noexcept { events = {}; }

    bool validateState(const WorldState& state) const { return std::isfinite(state.x); }

    bool validateEvents(const WorldEvents&) const { return true; }

    bool commit(const WorldState& state, core::ArrayView<const WorldEvents> events)
    {
        if (reject)
            return false;
        for (const auto& batch : events)
            played += batch.lastSequence - batch.firstSequence + 1;
        x = state.x;
        return true;
    }

    void updateDisplay(double delta, const renderer::RenderStamp& known)
    {
        displayTime += delta;
        knownTime = known.simulationTime;
        renderer::RenderProxy object, ui;
        object.properties.id = {0, 1};
        object.properties.worldTransform.m[3] = x;
        object.payload = renderer::LightProxy{};
        ui.properties.id = {1, 1};
        ui.properties.screenSpace = true;
        renderer::LightProxy value;
        value.intensity = float(displayTime);
        ui.payload = value;
        batch.upserts = {object, ui};
        batch.revision = ++revision;
        assert(scene.apply(batch) == renderer::RenderSceneStatus::Success);
    }

    renderer::RenderScene scene{2};
    renderer::RenderSceneUpdateBatch batch{2};
    bool reject = false;
    std::uint64_t played = 0, revision = 0;
    float x = 0;
    double displayTime = 0, knownTime = 0;
};

void watermarkAndDisplay()
{
    using namespace renderer;
    RenderExchange<WorldState, WorldEvents> exchange(3);
    TestPresentationRuntime runtime;
    RenderWorld<WorldState, WorldEvents, TestPresentationRuntime> world(
        {7, 3, 1}, exchange, runtime);
    for (std::uint64_t i = 1; i <= 3; ++i) {
        *exchange.writableEvents() = {7, i, i, i, double(i) * .05};
        exchange.publishEvents();
        exchange.writableState() = {{7, i, i, i, double(i) * .05}, float(i)};
        exchange.publishState();
    }
    // States 1/2 are replaced; their reliable events survive and are staged
    // across display budgets without becoming visible or acknowledged early.
    assert(world.update(.01) == RenderWorldUpdateStatus::BudgetExhausted);
    assert(exchange.acknowledged() == 0 && runtime.played == 0 && world.committed().revision == 0);
    assert(world.update(.01) == RenderWorldUpdateStatus::BudgetExhausted);
    runtime.reject = true;
    assert(world.update(.01) == RenderWorldUpdateStatus::RuntimeRejected);
    assert(exchange.acknowledged() == 0 && runtime.played == 0 && world.stagedEventBatches() == 3);
    runtime.reject = false;
    assert(world.update(.01) == RenderWorldUpdateStatus::Committed);
    assert(exchange.acknowledged() == 3 && runtime.played == 3 && runtime.x == 3);
    assert(world.committed().revision == 3);
    renderer::RenderDrawPacket packet(2);
    for (int frame = 0; frame < 30; ++frame) {
        const auto previous = runtime.displayTime;
        assert(world.update(.016) == RenderWorldUpdateStatus::NoNewState);
        renderer::RenderView view;
        view.cull = false;
        view.viewProjection.m[3] = float(frame);
        assert(runtime.scene.buildDrawPacket(view, packet) == renderer::RenderSceneStatus::Success);
        assert(runtime.displayTime > previous && runtime.knownTime == double(3) * .05
            && runtime.played == 3);
        assert(packet.proxies.size() == 2);
        assert(std::get<renderer::LightProxy>(packet.proxies.back().payload).intensity
            == float(runtime.displayTime));
        assert(packet.proxies.front().properties.worldTransform.m[3] == 3);
    }
    *exchange.writableEvents() = {7, 4, 4, 4, .2};
    exchange.publishEvents();
    exchange.writableState() = {{7, 4, 4, 4, .2}, 4};
    exchange.publishState();
    assert(world.update(.016) == RenderWorldUpdateStatus::Committed && runtime.played == 4);
    exchange.writableState() = {{8, 5, 5, 4, .25}, 9};
    exchange.publishState();
    assert(world.update(.016) == RenderWorldUpdateStatus::InvalidState && runtime.x == 4);
}

void stagedBackpressure()
{
    using namespace renderer;
    RenderExchange<WorldState, WorldEvents> exchange(2);
    TestPresentationRuntime runtime;
    RenderWorld<WorldState, WorldEvents, TestPresentationRuntime> world(
        {7, 2, 1}, exchange, runtime);
    for (std::uint64_t i = 1; i <= 2; ++i) {
        *exchange.writableEvents() = {7, i, i, i, double(i) * .05};
        exchange.publishEvents();
        exchange.writableState() = {{7, i, i, i, double(i) * .05}, float(i)};
        exchange.publishState();
    }
    assert(world.update(.01) == RenderWorldUpdateStatus::BudgetExhausted);
    runtime.reject = true;
    assert(world.update(.01) == RenderWorldUpdateStatus::RuntimeRejected);
    assert(!exchange.tryConsumeEvents() && exchange.acknowledged() == 0);
    // Both physical queue slots are free. A rejected transaction must retain
    // semantic credit, keeping the producer from overrunning staging storage.
    std::atomic_bool entered{false}, admitted{false}, published{false};
    std::thread producer([&] {
        entered.store(true, std::memory_order_release);
        auto* batch = exchange.writableEvents();
        assert(batch);
        admitted.store(true, std::memory_order_release);
        *batch = {7, 3, 3, 3, double(3) * .05};
        exchange.publishEvents();
        exchange.writableState() = {{7, 3, 3, 3, double(3) * .05}, 3};
        exchange.publishState();
        published.store(true, std::memory_order_release);
    });
    while (!entered.load(std::memory_order_acquire))
        std::this_thread::yield();
    while (!exchange.backpressureWaitCount())
        std::this_thread::yield();
    for (unsigned i = 0; i < 30; ++i) {
        assert(world.update(.01) == RenderWorldUpdateStatus::RuntimeRejected);
        assert(!admitted.load(std::memory_order_acquire));
    }
    runtime.reject = false;
    assert(world.update(.01) == RenderWorldUpdateStatus::Committed);
    producer.join();
    assert(published.load() && exchange.acknowledged() == 2);
    assert(world.update(.01) == RenderWorldUpdateStatus::Committed);
    assert(runtime.played == 3 && world.committed().revision == 3);

    // Cancellation also works when semantic credit, rather than a full ring,
    // is the reason for producer back-pressure.
    *exchange.writableEvents() = {7, 4, 4, 4, .2};
    exchange.publishEvents();
    *exchange.writableEvents() = {7, 5, 5, 5, .25};
    exchange.publishEvents();
    exchange.releaseEventsForStaging();
    exchange.releaseEventsForStaging();
    std::thread cancelled([&] {
        assert(!exchange.writableEvents());
    });
    exchange.cancel();
    cancelled.join();
}

void invalidEventClock()
{
    using namespace renderer;
    RenderExchange<WorldState, WorldEvents> exchange(2);
    TestPresentationRuntime runtime;
    RenderWorld<WorldState, WorldEvents, TestPresentationRuntime> world(
        {7, 2, 1}, exchange, runtime);
    *exchange.writableEvents() = {7, 1, 1, 2, .1};
    exchange.publishEvents();
    exchange.writableState() = {{7, 2, 2, 1, .1}, 2};
    exchange.publishState();
    *exchange.writableEvents() = {7, 2, 2, 1, .1};
    exchange.publishEvents();
    exchange.writableState() = {{7, 3, 3, 2, .15}, 3};
    exchange.publishState();
    assert(world.update(.01) == RenderWorldUpdateStatus::BudgetExhausted);
    for (unsigned frame = 0; frame < 30; ++frame) {
        const auto previous = runtime.displayTime;
        assert(world.update(.01) == RenderWorldUpdateStatus::InvalidEvent);
        assert(runtime.displayTime > previous && runtime.knownTime == 0);
        assert(exchange.acknowledged() == 0 && runtime.played == 0);
    }
}

} // namespace

int main(int argc, char** argv)
{
    transport();
    spatialActivation();
    concurrent();
    proxyScene();
    exchange();
    presentationObjects();
    spatialTransactions();
    sparseSceneTransactions();
    drawPacketReuse();
    resourceLifetime();
    boundedResourceCollection();
    transportResourceRetirement();
    customResources();
    resourceBatchTransaction();
    preparedResourceAndProxyTransaction();
    preparedPresentationTransaction();
    watermarkAndDisplay();
    stagedBackpressure();
    invalidEventClock();
    if (argc == 2 && !std::strcmp(argv[1], "--null-hidden-frame")) {
        auto device = rhi::createNullDevice();
        assert(device);
        const auto report = test::NullHiddenFrameFixture::run(*device);
        assert(report.success && report.submittedFrameCount == 2);
    }
    std::cout << "independent render world CPU contracts passed\n";
}
