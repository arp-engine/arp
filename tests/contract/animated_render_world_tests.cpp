#include "3d/animated_scene_render_publisher.h"
#include "3d/animator_component.h"
#include "renderer/world/animation/animated_render_runtime.h"
#include "renderer/world/render_world.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/generated_shader_package_fixture.h"
#include "tests/fixtures/null_hidden_frame_fixture.h"
#include "tests/fixtures/prefab_runtime_package_fixture.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <thread>

namespace {
using namespace arp;
using namespace renderer;
using World = RenderWorld<AnimatedRenderState, AnimatedRenderEvents, AnimatedRenderRuntime>;
namespace fixture = tests::prefab_runtime_package_fixture;

// CPU material admission only, not native draw authority.
class AdmissionMaterial final : public RenderResourceData {
public:
    RenderResourceKind kind() const noexcept override { return RenderResourceKind::Material; }

    std::size_t ownedBytes() const noexcept override { return sizeof(*this); }
};

class OwnedMarker final : public CustomRenderResourceData {
public:
    std::uint64_t typeId() const noexcept override { return 73; }

    std::uint32_t contractVersion() const noexcept override { return 1; }

    std::size_t ownedBytes() const noexcept override { return sizeof(*this); }

    unsigned marker = 42;
};

AnimatedRenderRuntimeDesc descriptor()
{
    AnimatedRenderRuntimeDesc desc;
    desc.contractVersion = 1;
    desc.proxies = {4, 4, 32};
    desc.resources = {32, 64, 1024 * 1024};
    desc.firstPoseResourceSlot = 24;
    desc.maxEventBatchesPerCommit = 8;
    desc.maxAnimatedObjectsPerCommit = 4;
    desc.maxJointSamplesPerCommit = 16;
    desc.maxJointsPerObject = 4;
    desc.maxParametersPerObject = 4;
    desc.maxParameterAssignmentsPerCommit = 128;
    desc.maxRuntimeCpuBytes = desc.maxPlaybackCpuBytes = desc.maxPoseCpuBytes = 1024 * 1024;
    desc.runtimeQuota = core::makeShared<core::CpuMemoryQuota>(desc.maxRuntimeCpuBytes);
    desc.playbackQuota = core::makeShared<core::CpuMemoryQuota>(desc.maxPlaybackCpuBytes);
    desc.poseQuota = core::makeShared<core::CpuMemoryQuota>(desc.maxPoseCpuBytes);
    return desc;
}

core::UniquePtr<AnimatedRenderRuntime> makeRuntime(const AnimatedRenderRuntimeDesc& desc)
{
    core::UniquePtr<AnimatedRenderRuntime> runtime;
    assert(!AnimatedRenderRuntime::create(desc, runtime));
    return runtime;
}

struct Content {
    core::SharedPtr<const animation::AnimatorPlaybackAsset> asset;
    core::SharedPtr<const SkinMeshResource> mesh;
    core::SharedPtr<const SkinPoseResource> reference;

    Content(float end = 4, bool variant = false, bool rotation = false, bool reliable = false)
    {
        auto source =
            fixture::makeRuntimeAsset(rotation ? animation::ChannelInterpolation::GltfLinear
                                               : animation::ChannelInterpolation::LegacyLinear);
        source.clips[0].channels[0].keyframes.back().transform.translation.x = end;
        source.clips[1].channels[0].keyframes.back().transform.translation.x = end * 2;
        if (variant)
            source.skeleton.joints[0].name = "variant-root";
        auto controller = fixture::makeController();
        if (reliable) {
            controller.parameters.push_back({"stop", animation::AnimatorParameterType::Trigger});
            controller.parameters.push_back({"blend", animation::AnimatorParameterType::Float});
            controller.parameters.push_back({"mode", animation::AnimatorParameterType::Int});
            controller.transitions[0].durationSeconds = 0;
            animation::AnimatorTransition stop;
            stop.sourceState = "run";
            stop.destinationState = "idle";
            stop.conditions.push_back({"stop", animation::AnimatorConditionMode::If});
            controller.transitions.push_back(std::move(stop));
        }
        assert(!animation::AnimatorPlaybackAsset::capture(source,
            controller,
            {1, 3, 3, 4, 4, 4, 64, 4096, 65536, core::makeShared<core::CpuMemoryQuota>(65536)},
            asset));
        core::SharedPtr<const SkinRigResource> rig;
        assert(!AnimationRigCapture::capture(asset->mesh().skeleton,
            {1, 4, 1024, 65536, core::makeShared<core::CpuMemoryQuota>(65536)},
            rig));
        const BasicWorldMeshProfile profile{1,
            false,
            BasicWorldMeshIndexPolicy::Uint16Exact,
            3,
            3,
            1,
            1,
            1,
            3 * sizeof(assets::MeshVertex),
            6};
        auto surface = core::makeShared<SurfaceMeshResource>(source.mesh, profile);
        std::array<GpuSkinningInfluenceVertex, 3> influences;
        for (auto& vertex : influences)
            vertex.weights[0] = 1;
        assert(!SkinMeshResource::capture(surface,
            influences,
            1,
            {1, 3, 4, 65536, core::makeShared<core::CpuMemoryQuota>(65536), rig},
            mesh));
        animation::AnimatorPlayback playback(&asset->mesh(), &asset->controller());
        assert(playback.evaluate({}, {}, 0) == animation::AnimatorPlaybackStatus::Success);
        AnimationPoseCapture capture(
            {1, 4, 65536, core::makeShared<core::CpuMemoryQuota>(65536), rig});
        assert(!capture.capture(playback, reference));
    }

    AnimatedRenderProxyState publish(AnimatedRenderRuntime& runtime, std::uint32_t first = 0) const
    {
        const auto geometry = runtime.publishResource({first, 1, 1}, mesh);
        const auto material =
            runtime.publishResource({first + 1, 1, 1}, core::makeShared<AdmissionMaterial>());
        const auto pose = runtime.publishResource({first + 2, 1, 1}, reference);
        assert(geometry.status == RenderResourceStatus::Success
            && material.status == RenderResourceStatus::Success
            && pose.status == RenderResourceStatus::Success);
        AnimatedRenderProxyState object;
        object.proxy.id = {0, 1};
        object.proxy.payload = SkinnedMeshProxy{geometry.lease, material.lease, pose.lease};
        object.animation = RenderAnimationState{asset, 0, 1, 0};
        return object;
    }
};

void prepareExchange(AnimatedRenderExchange& exchange, AnimatedRenderRuntime& runtime)
{
    exchange.prepare(
        [&](auto& state) {
            runtime.prepareState(state);
        },
        [&](auto& events) {
            runtime.prepareEvents(events);
        });
}

class Producer {
public:
    explicit Producer(AnimatedRenderExchange& exchange) : exchange_(exchange) {}

    void publish(double time,
        core::ArrayView<AnimatedRenderProxyState> objects,
        core::ArrayView<AnimatedRenderLifecycleEvent> records = {})
    {
        ++revision_;
        if (!records.empty()) {
            auto* events = exchange_.writableEvents();
            assert(events);
            events->epoch = 7;
            events->firstSequence = sequence_ + 1;
            events->lastSequence = sequence_ + records.size();
            events->tick = revision_;
            events->simulationTime = time;
            events->records.assign(records.begin(), records.end());
            sequence_ = events->lastSequence;
            exchange_.publishEvents();
        }
        auto& state = exchange_.writableState();
        state.stamp = {7, revision_, revision_, sequence_, time};
        state.objects.assign(objects.begin(), objects.end());
        exchange_.publishState([](auto& previous) noexcept {
            previous.objects.clear();
            previous.environment = {};
            previous.stamp = {};
        });
    }

private:
    AnimatedRenderExchange& exchange_;
    std::uint64_t revision_ = 0, sequence_ = 0;
};

void near(float value, float expected)
{
    assert(std::isfinite(value) && std::abs(value - expected) < .0001f);
}

float position(const AnimatedRenderRuntime& runtime, RenderWorldObjectId id)
{
    const auto* object = runtime.findAnimation(id);
    assert(object && object->pose());
    return core::transformPoint(object->pose()->matrices()[0], {}).x;
}

const RenderProxy& drawn(const RenderDrawPacket& packet, std::uint32_t slot)
{
    const auto found =
        std::find_if(packet.proxies.begin(), packet.proxies.end(), [slot](const auto& proxy) {
            return proxy.properties.id.slot == slot;
        });
    assert(found != packet.proxies.end());
    return *found;
}

float displayedPosition(const RenderDrawPacket& packet, std::uint32_t slot)
{
    const auto& pose = std::get<SkinnedMeshProxy>(drawn(packet, slot).payload).pose;
    return core::transformPoint(static_cast<const SkinPoseResource&>(*pose.data).matrices()[0], {})
        .x;
}

void displayInterpolationAndAttachmentTransaction()
{
    auto desc = descriptor();
    auto runtime = makeRuntime(desc);
    auto parent = Content().publish(*runtime);
    parent.proxy.positionMode = RenderPositionMode::Interpolate;
    auto child = parent;
    child.animation.reset();
    child.proxy.id.slot = 1;
    child.attachment = AnimatedRenderProxyState::Attachment{parent.proxy.id, 0};
    child.attachment->localTransform.m[3] = 1;
    child.attachment->localBoundsMin = {-1, -2, -3};
    child.attachment->localBoundsMax = {1, 2, 3};
    auto grandchild = child;
    grandchild.proxy.id.slot = 2;
    grandchild.attachment->parent = child.proxy.id;
    grandchild.attachment->joint.reset();
    grandchild.attachment->localTransform.m[3] = 2;
    std::array<AnimatedRenderProxyState, 3> objects{grandchild, child, parent};
    const std::array<AnimatedRenderLifecycleEvent, 3> births{
        AnimatedRenderLifecycleEvent{RenderLifecycleKind::Created, grandchild},
        AnimatedRenderLifecycleEvent{RenderLifecycleKind::Created, child},
        AnimatedRenderLifecycleEvent{RenderLifecycleKind::Created, parent}};
    AnimatedRenderExchange exchange(8);
    prepareExchange(exchange, *runtime);
    World world({7, 8, 2}, exchange, *runtime);
    Producer producer(exchange);
    producer.publish(0, objects, births);
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    runtime->acknowledgeLifecycleEvents(3);
    objects[2].proxy.properties.worldTransform.m[3] = 8;
    producer.publish(.5, objects);
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    RenderDrawPacket packet(4);
    RenderView view;
    view.cull = false;
    assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    near(displayedPosition(packet, 0), 0);
    near(drawn(packet, 1).properties.worldTransform.m[3], 1);
    near(position(*runtime, parent.proxy.id), 2); // Accepted player stays at the upper endpoint.

    const auto revision = runtime->renderScene().revision();
    const auto frames = runtime->displayFrames();
    core::CpuMemoryQuotaLease exhausted;
    assert(exhausted.acquire(
        desc.poseQuota, desc.poseQuota->limitBytes() - desc.poseQuota->liveBytes()));
    for (unsigned display = 0; display < 30; ++display) {
        assert(world.update(.25) == RenderWorldUpdateStatus::NoNewState);
        assert(core::StringView(runtime->lastDisplayDiagnostic()) == "SKIN-POSE-CPU-BUDGET");
        assert(runtime->renderScene().revision() == revision && runtime->displayFrames() == frames);
        assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
        near(displayedPosition(packet, 0), 0);
        near(drawn(packet, 0).properties.worldTransform.m[3], 0);
        near(drawn(packet, 1).properties.worldTransform.m[3], 1);
    }
    exhausted.release();
    assert(world.update(.25) == RenderWorldUpdateStatus::NoNewState);
    assert(!runtime->lastDisplayDiagnostic());
    assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    near(displayedPosition(packet, 0), 1);
    near(drawn(packet, 0).properties.worldTransform.m[3], 4);
    near(drawn(packet, 1).properties.worldTransform.m[3], 6);
    near(drawn(packet, 1).properties.boundsMin.x, 5);
    near(drawn(packet, 1).properties.boundsMax.x, 7);
    near(drawn(packet, 2).properties.worldTransform.m[3], 8);
    const auto retained = std::get<SkinnedMeshProxy>(drawn(packet, 0).payload).pose;
    assert(world.update(100) == RenderWorldUpdateStatus::NoNewState);
    assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    near(displayedPosition(packet, 0), 2);
    near(drawn(packet, 1).properties.worldTransform.m[3], 11);
    near(drawn(packet, 2).properties.worldTransform.m[3], 13);
    near(
        core::transformPoint(static_cast<const SkinPoseResource&>(*retained.data).matrices()[0], {})
            .x,
        1);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned display = 0; display < 30; ++display)
        assert(world.update(1. / 60) == RenderWorldUpdateStatus::NoNewState);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(runtime->findAnimation(parent.proxy.id)->simulationTime() == .5);

    AnimatedRenderState invalid;
    invalid.stamp.simulationTime = .6;
    invalid.objects.assign(objects.begin(), objects.end());
    invalid.objects[1].attachment->parent.generation = 2;
    assert(!runtime->validateState(invalid));
    invalid.objects[1] = child;
    invalid.objects[1].attachment->joint = 1;
    assert(!runtime->validateState(invalid));
    invalid.objects[1] = child;
    invalid.objects[1].attachment->parent = grandchild.proxy.id;
    invalid.objects[1].attachment->joint.reset();
    assert(!runtime->validateState(invalid)); // Rootless cycle, no recursive stack walk.
    assert(runtime->findAnimation(parent.proxy.id)->simulationTime() == .5);
}

void displayRotationAndEpochBoundary()
{
    auto runtime = makeRuntime(descriptor());
    auto object = Content(4, false, true).publish(*runtime);
    AnimatedRenderExchange exchange(8);
    prepareExchange(exchange, *runtime);
    World world({7, 8, 2}, exchange, *runtime);
    Producer producer(exchange);
    const AnimatedRenderLifecycleEvent birth{RenderLifecycleKind::Created, object};
    producer.publish(0, {&object, 1}, {&birth, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    runtime->acknowledgeLifecycleEvents(1);
    producer.publish(.5, {&object, 1});
    assert(world.update(.25) == RenderWorldUpdateStatus::Committed);
    RenderDrawPacket packet(4);
    assert(runtime->renderScene().buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    const auto& pose = std::get<SkinnedMeshProxy>(packet.proxies[0].payload).pose;
    const auto point = core::transformVector(
        static_cast<const SkinPoseResource&>(*pose.data).matrices()[0], {1, 0, 0});
    near(point.x, std::sqrt(.5f));
    near(std::abs(point.z), std::sqrt(.5f));
    near(core::length(point), 1); // Matrix lerp would shorten this vector.
    object.animation->playbackEpoch = 2;
    object.animation->startSimulationTime = .5;
    producer.publish(.5, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    assert(runtime->renderScene().buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    const auto& restarted = std::get<SkinnedMeshProxy>(packet.proxies[0].payload).pose;
    near(core::transformVector(
             static_cast<const SkinPoseResource&>(*restarted.data).matrices()[0], {1, 0, 0})
             .x,
        1);
}

void sceneAttachmentMappingAndSourceDestruction()
{
    auto runtime = makeRuntime(descriptor());
    const auto contribution = Content().publish(*runtime);
    AnimatedRenderExchange exchange(8);
    {
        scene::Scene logical;
        auto& prop = logical.createObject("prop");
        auto& actor = logical.createObject("actor");
        scene3d::AnimatedSceneRenderBinding actorBinding;
        actorBinding.object = actor.id();
        actorBinding.payload = contribution.proxy.payload;
        actorBinding.animation = contribution.animation;
        scene3d::AnimatedSceneRenderBinding propBinding;
        propBinding.object = prop.id();
        propBinding.payload = contribution.proxy.payload;
        propBinding.attachment = AnimatedRenderProxyState::Attachment{};
        propBinding.attachment->joint = 0;
        propBinding.attachment->localTransform.m[3] = 3;
        propBinding.attachmentParent =
            scene3d::AnimatedSceneRenderBinding::AttachmentParent{actor.id(), 0};
        std::array<scene3d::AnimatedSceneRenderBinding, 2> bindings{propBinding, actorBinding};
        scene3d::AnimatedSceneRenderPublisher publisher({7, 4, 4, 8}, exchange);
        assert(publisher.publishState(logical, {bindings.data(), bindings.size()}, 1, .25));
        // Parent removal is invalid while a child still references its binding;
        // failed preparation must not emit a death or alter accepted mapping.
        bool rejected = false;
        try {
            publisher.publishState(logical, {&propBinding, 1}, 2, .3);
        } catch (const core::DiagnosticError& error) {
            rejected = core::StringView(error.what()) == "ANIMATED-SCENE-PRESENTATION-PARENT";
        }
        assert(rejected);
        assert(publisher.publishState(logical, {bindings.data(), bindings.size()}, 2, .5));
    }
    World world({7, 8, 2}, exchange, *runtime);
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    assert(exchange.acknowledged() == 2 && runtime->lifecycleEvents().size() == 2);
    RenderWorldObjectId propId{}, actorId{};
    for (const auto& birth : runtime->lifecycleEvents()) {
        if (birth.object.attachment) {
            propId = birth.object.proxy.id;
            actorId = birth.object.attachment->parent;
        }
    }
    assert(propId.valid() && actorId.valid() && propId != actorId);
    RenderDrawPacket packet(4);
    RenderView view;
    view.cull = false;
    assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    near(drawn(packet, propId.slot).properties.worldTransform.m[3], 5);
    for (unsigned display = 0; display < 30; ++display) {
        assert(world.update(1. / 60) == RenderWorldUpdateStatus::NoNewState);
        assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
        near(drawn(packet, propId.slot).properties.worldTransform.m[3], 5);
    }
}

void affineBoundsFailurePreservesOutputs()
{
    auto matrix = core::Mat4::scale({-2, 3, 1});
    matrix.m[1] = .5f;
    matrix.m[3] = 4;
    core::Vec3 low{}, high{};
    assert(core::tryTransformAffineBounds(matrix, {-1, -2, -3}, {1, 2, 3}, low, high));
    near(low.x, 1);
    near(high.x, 7);
    near(low.y, -6);
    near(high.y, 6);
    matrix.m[12] = 1;
    assert(!core::tryTransformAffineBounds(matrix, {-1, -2, -3}, {1, 2, 3}, low, high));
    near(low.x, 1);
    near(high.x, 7);
    matrix = core::Mat4::identity();
    matrix.m[0] = std::numeric_limits<float>::max();
    assert(!core::tryTransformAffineBounds(matrix, {-2, -2, -3}, {2, 2, 3}, low, high));
    near(low.x, 1);
    near(high.x, 7);
}

void frozenProducerAndResume()
{
    const auto desc = descriptor();
    auto runtime = makeRuntime(desc);
    auto object = Content().publish(*runtime);
    AnimatedRenderExchange exchange(8);
    prepareExchange(exchange, *runtime);
    World world({7, 8, 2}, exchange, *runtime);
    std::atomic_bool ready{false}, resume{false};
    std::thread logic([&] {
        Producer producer(exchange);
        const AnimatedRenderLifecycleEvent birth{RenderLifecycleKind::Created, object};
        producer.publish(.25, {&object, 1}, {&birth, 1});
        ready.store(true, std::memory_order_release);
        while (!resume.load(std::memory_order_acquire))
            std::this_thread::yield();
        producer.publish(.30, {&object, 1});
    });
    while (!ready.load(std::memory_order_acquire))
        std::this_thread::yield();
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    assert(exchange.acknowledged() == 1 && world.committed().simulationTime == .25);
    near(position(*runtime, object.proxy.id), 1);
    assert(runtime->lifecycleEvents().size() == 1);
    assert(runtime->lifecycleEvents()[0].object.animation->asset == object.animation->asset);
    runtime->acknowledgeLifecycleEvents(1);
    RenderDrawPacket packet(4);
    const auto revision = runtime->renderScene().revision();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned display = 0; display < 30; ++display) {
        assert(world.update(1. / 60) == RenderWorldUpdateStatus::NoNewState);
        RenderView view;
        view.cull = false;
        view.viewProjection.m[3] = float(display);
        assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
        assert(packet.proxies.size() == 1 && runtime->renderScene().revision() == revision);
        near(position(*runtime, object.proxy.id), 1);
        assert(runtime->findAnimation(object.proxy.id)->simulationTime() == .25);
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(runtime->displayFrames() == 31 && runtime->displaySeconds() > .49);
    resume.store(true, std::memory_order_release);
    logic.join();
    assert(world.update(.1) == RenderWorldUpdateStatus::Committed);
    near(position(*runtime, object.proxy.id), 1.2f);
    assert(world.committed().simulationTime == .3 && exchange.backpressureWaitCount() == 0);
    assert(runtime->renderScene().buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    const auto retained = std::get<SkinnedMeshProxy>(packet.proxies[0].payload).pose;
    runtime.reset();
    const auto* pose = dynamic_cast<const SkinPoseResource*>(retained.data.get());
    assert(pose);
    near(core::transformPoint(pose->matrices()[0], {}).x, 1.2f);
}

void skippedLifetimesAndEpochs()
{
    auto runtime = makeRuntime(descriptor());
    auto first = Content().publish(*runtime);
    auto modelB = Content(12, true).publish(*runtime, 3);
    AnimatedRenderExchange exchange(8);
    prepareExchange(exchange, *runtime);
    World world({7, 8, 1}, exchange, *runtime);
    Producer producer(exchange);
    const AnimatedRenderLifecycleEvent birth{RenderLifecycleKind::Created, first};
    producer.publish(.05, {&first, 1}, {&birth, 1});
    const AnimatedRenderLifecycleEvent death{RenderLifecycleKind::Removed, first};
    producer.publish(.10, {}, {&death, 1});
    auto object = first;
    object.proxy.id.generation = 2;
    object.animation->startSimulationTime = .15;
    const AnimatedRenderLifecycleEvent rebirth{RenderLifecycleKind::Created, object};
    producer.publish(.15, {&object, 1}, {&rebirth, 1});
    assert(world.update(.01) == RenderWorldUpdateStatus::BudgetExhausted);
    assert(world.update(.01) == RenderWorldUpdateStatus::BudgetExhausted);
    assert(exchange.acknowledged() == 0 && !runtime->findAnimation(object.proxy.id));
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    assert(exchange.acknowledged() == 3 && world.telemetry().skippedStateRevisions == 2);
    assert(!runtime->findAnimation(first.proxy.id));
    near(position(*runtime, object.proxy.id), 0);
    const auto lifecycle = runtime->lifecycleEvents();
    assert(lifecycle.size() == 3 && lifecycle[0].object.proxy.id == first.proxy.id);
    assert(lifecycle[0].object.animation->startSimulationTime == 0);
    assert(lifecycle[2].object.animation->startSimulationTime == .15);
    runtime->acknowledgeLifecycleEvents(3);
    producer.publish(.20, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    near(position(*runtime, object.proxy.id), .2f);
    // A -> B -> A is skipped as complete states, but epoch 3 restarts A.
    modelB.proxy.id = object.proxy.id;
    modelB.animation->playbackEpoch = 2;
    modelB.animation->startSimulationTime = .20;
    producer.publish(.25, {&modelB, 1});
    object.animation->playbackEpoch = 3;
    object.animation->startSimulationTime = .25;
    producer.publish(.30, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    near(runtime->findAnimation(object.proxy.id)->playback().clipTimeSeconds(), .05f);
    near(position(*runtime, object.proxy.id), .2f);
    auto invalid = object;
    invalid.animation->playbackEpoch = 2;
    producer.publish(.35, {&invalid, 1});
    assert(world.update(.01) == RenderWorldUpdateStatus::InvalidState);
    assert(world.committed().simulationTime == .30);
    producer.publish(.35, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    near(position(*runtime, object.proxy.id), .4f);
    object.animation->stateIndex = 1;
    const AnimatedRenderLifecycleEvent changed{RenderLifecycleKind::Updated, object};
    producer.publish(.40, {&object, 1}, {&changed, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    // Intent takes effect at .40; the preceding .05 belongs to the old state.
    near(runtime->findAnimation(object.proxy.id)->playback().clipTimeSeconds(), 0);
    producer.publish(.45, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    near(runtime->findAnimation(object.proxy.id)->playback().clipTimeSeconds(), .075f);
    near(position(*runtime, object.proxy.id), .6f);
    // Removing/re-enabling animation for a still-live identity needs a new epoch.
    auto staticObject = object;
    staticObject.animation.reset();
    producer.publish(.5, {&staticObject, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed
        && !runtime->findAnimation(object.proxy.id));
    producer.publish(.55, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::InvalidState);
    object.animation->playbackEpoch = 4;
    object.animation->startSimulationTime = .5;
    producer.publish(.55, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    near(runtime->findAnimation(object.proxy.id)->playback().clipTimeSeconds(), .075f);
}

void retainedPacketAndRetry()
{
    auto desc = descriptor();
    desc.resources.maxVersions = 5; // Three static + old pinned + current pose.
    auto runtime = makeRuntime(desc);
    auto object = Content().publish(*runtime);
    AnimatedRenderExchange exchange(8);
    prepareExchange(exchange, *runtime);
    World world({7, 8, 2}, exchange, *runtime);
    Producer producer(exchange);
    const AnimatedRenderLifecycleEvent birth{RenderLifecycleKind::Created, object};
    producer.publish(.05, {&object, 1}, {&birth, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    runtime->acknowledgeLifecycleEvents(1);
    RenderDrawPacket retained(4);
    assert(runtime->renderScene().buildDrawPacket({}, retained) == RenderSceneStatus::Success);
    const auto firstId = std::get<SkinnedMeshProxy>(retained.proxies[0].payload).pose.id;
    producer.publish(.10, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    producer.publish(.15, {&object, 1});
    const auto revision = runtime->renderScene().revision();
    for (unsigned display = 0; display < 30; ++display) {
        assert(world.update(.01) == RenderWorldUpdateStatus::RuntimeRejected);
        assert(runtime->lastResourceStatus() == RenderResourceStatus::CapacityExceeded);
        assert(runtime->renderScene().revision() == revision
            && world.committed().simulationTime == .10);
        near(position(*runtime, object.proxy.id), .4f);
    }
    retained.proxies.clear(); // CPU lease release, not a synthetic GPU completion.
    assert(world.update(.01) == RenderWorldUpdateStatus::Committed);
    near(position(*runtime, object.proxy.id), .6f);
    assert(runtime->renderScene().buildDrawPacket({}, retained) == RenderSceneStatus::Success);
    const auto currentId = std::get<SkinnedMeshProxy>(retained.proxies[0].payload).pose.id;
    assert(currentId.slot == firstId.slot && currentId.generation == firstId.generation
        && currentId.version >= firstId.version + 2);
}

void skippedLifetimeAndCommittedRigReplacement()
{
    auto runtime = makeRuntime(descriptor());
    auto object = Content().publish(*runtime);
    auto modelB = Content(12, true).publish(*runtime, 3);
    AnimatedRenderExchange exchange(8);
    prepareExchange(exchange, *runtime);
    World world({7, 8, 2}, exchange, *runtime);
    Producer producer(exchange);
    const AnimatedRenderLifecycleEvent birth{RenderLifecycleKind::Created, object};
    const AnimatedRenderLifecycleEvent death{RenderLifecycleKind::Removed, object};
    producer.publish(.05, {&object, 1}, {&birth, 1});
    producer.publish(.10, {}, {&death, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    assert(runtime->renderScene().size() == 0 && !runtime->findAnimation(object.proxy.id));
    assert(exchange.acknowledged() == 2 && runtime->lifecycleEvents().size() == 2);
    assert(runtime->lifecycleEvents()[0].object.animation->asset == object.animation->asset);
    runtime->acknowledgeLifecycleEvents(2);
    object.proxy.id.generation = 2;
    object.animation->startSimulationTime = .1;
    const AnimatedRenderLifecycleEvent rebirth{RenderLifecycleKind::Created, object};
    producer.publish(.15, {&object, 1}, {&rebirth, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    runtime->acknowledgeLifecycleEvents(1);
    RenderDrawPacket retained(4);
    assert(runtime->renderScene().buildDrawPacket({}, retained) == RenderSceneStatus::Success);
    const auto oldPose = std::get<SkinnedMeshProxy>(retained.proxies[0].payload).pose;
    const auto oldRig = static_cast<const SkinPoseResource&>(*oldPose.data).rig();
    modelB.proxy.id = object.proxy.id;
    modelB.animation->playbackEpoch = 2;
    modelB.animation->startSimulationTime = .15;
    producer.publish(.25, {&modelB, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    near(position(*runtime, object.proxy.id), 1.2f);
    assert(runtime->findAnimation(object.proxy.id)->pose()->rig() != oldRig);
    object.animation->playbackEpoch = 3;
    object.animation->startSimulationTime = .25;
    producer.publish(.30, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    near(position(*runtime, object.proxy.id), .2f);
    assert(runtime->findAnimation(object.proxy.id)->pose()->rig() == oldRig);
    near(core::transformPoint(static_cast<const SkinPoseResource&>(*oldPose.data).matrices()[0], {})
             .x,
        .2f);
    assert(runtime->lifecycleEvents().empty()); // Resource replacement is not a new object.
}

void worksetAdmissionAndMixedInterpolation()
{
    for (const bool jointBudget : {false, true}) {
        auto desc = descriptor();
        if (jointBudget)
            desc.maxJointSamplesPerCommit = 1;
        else
            desc.maxAnimatedObjectsPerCommit = 1;
        auto runtime = makeRuntime(desc);
        const auto first = Content().publish(*runtime);
        auto second = first;
        second.proxy.id.slot = 1;
        AnimatedRenderState state;
        state.stamp.simulationTime = .25;
        state.objects = {first, second};
        assert(!runtime->commit(state, {}));
        assert(std::strcmp(runtime->lastDiagnostic(), "ANIMATED-RUNTIME-WORKSET-BUDGET") == 0);
        assert(runtime->renderScene().size() == 0 && !runtime->findAnimation(first.proxy.id));
        assert(desc.playbackQuota->liveBytes() == 0 && desc.poseQuota->liveBytes() == 0);

        // The same runtime accepts its declared workset, mixed with a static
        // contribution. Only translation moves on the display clock.
        AnimatedRenderExchange exchange(8);
        prepareExchange(exchange, *runtime);
        World world({7, 8, 2}, exchange, *runtime);
        Producer producer(exchange);
        second.animation.reset();
        second.proxy.positionMode = RenderPositionMode::Interpolate;
        std::array<AnimatedRenderProxyState, 2> objects{first, second};
        const std::array<AnimatedRenderLifecycleEvent, 2> births{
            AnimatedRenderLifecycleEvent{RenderLifecycleKind::Created, first},
            AnimatedRenderLifecycleEvent{RenderLifecycleKind::Created, second}};
        producer.publish(.25, objects, births);
        assert(world.update(0) == RenderWorldUpdateStatus::Committed);
        runtime->acknowledgeLifecycleEvents(2);
        objects[1].proxy.properties.worldTransform.m[3] = 8;
        producer.publish(.5, objects);
        assert(world.update(0) == RenderWorldUpdateStatus::Committed);
        assert(world.update(.125) == RenderWorldUpdateStatus::NoNewState);
        RenderDrawPacket packet(4);
        RenderView view;
        view.cull = false;
        assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
        assert(packet.proxies.size() == 2);
        for (const auto& proxy : packet.proxies)
            if (proxy.properties.id.slot == second.proxy.id.slot)
                near(proxy.properties.worldTransform.m[3], 4);
        assert(world.update(10) == RenderWorldUpdateStatus::NoNewState);
        assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
        for (const auto& proxy : packet.proxies)
            if (proxy.properties.id.slot == second.proxy.id.slot)
                near(proxy.properties.worldTransform.m[3], 8);
        near(position(*runtime, first.proxy.id), 2);
        assert(runtime->findAnimation(first.proxy.id)->simulationTime() == .5);
    }
}

void sceneProducerComponentCaptureAndDestruction()
{
    auto runtime = makeRuntime(descriptor());
    auto reference = Content().publish(*runtime);
    AnimatedRenderExchange exchange(8);
    // Publication preallocates on its logic owner. The world independently
    // preallocates its own pending/staged values on the display owner.
    World world({7, 8, 2}, exchange, *runtime);
    std::atomic_bool ready{false}, resume{false};
    std::thread logic([&] {
        auto source = fixture::makeRuntimeAsset();
        source.clips[0].channels[0].keyframes.back().transform.translation.x = 4;
        const auto controller = fixture::makeController();
        scene::Scene logical("animated-source");
        auto& parent = logical.createObject("parent");
        parent.transform().setLocalTranslation({10, 2, 3});
        auto& child = logical.createObject("child");
        child.transform().setLocalTranslation({1, 0, 0});
        assert(logical.reparent(child.id(), parent.id()).ok());
        scene3d::AnimatorComponentDesc componentDesc;
        componentDesc.character = &source;
        componentDesc.controller = &controller;
        auto& component = child.addComponent<scene3d::AnimatorComponent>(componentDesc);
        core::SharedPtr<const animation::AnimatorPlaybackAsset> captured;
        const animation::AnimatorPlaybackAssetDesc captureDesc{
            1, 3, 3, 4, 4, 4, 64, 4096, 65536, core::makeShared<core::CpuMemoryQuota>(65536)};
        assert(!component.capturePlaybackAsset(captureDesc, captured));
        assert(captured && &captured->mesh() != &source);
        auto invalidDesc = captureDesc;
        invalidDesc.contractVersion = 0;
        const auto accepted = captured;
        assert(component.capturePlaybackAsset(invalidDesc, captured) && captured == accepted);
        component.clearResourceBinding();
        assert(std::strcmp(component.capturePlaybackAsset(captureDesc, captured),
                   "ANIMATOR-PRESENTATION-INPUT-MISSING")
                == 0
            && captured == accepted);
        scene3d::AnimatedSceneRenderBinding binding;
        binding.object = child.id();
        binding.payload = reference.proxy.payload;
        binding.animation = RenderAnimationState{captured, 0, 1, 0};
        binding.boundsSpace = scene::RenderBoundsSpace::Local;
        binding.properties.boundsMin = {-2, -2, -2};
        binding.properties.boundsMax = {2, 2, 2};
        scene3d::AnimatedSceneRenderPublisher publisher({7, 4, 4, 8}, exchange);
        assert(publisher.publishState(logical, {&binding, 1}, 1, .25));
        source.clips[0].channels[0].keyframes.back().transform.translation.x = 999;
        child.transform().setLocalTranslation({4, 0, 0});
        ready.store(true, std::memory_order_release);
        while (!resume.load(std::memory_order_acquire))
            std::this_thread::yield();
        assert(publisher.publishState(logical, {&binding, 1}, 2, .30));
        // Scene, component, publisher and mutable sources all die before display
        // accepts this second state. No component player clock was borrowed.
    });
    while (!ready.load(std::memory_order_acquire))
        std::this_thread::yield();
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    near(position(*runtime, {0, 1}), 1);
    runtime->acknowledgeLifecycleEvents(1);
    RenderDrawPacket packet(4);
    RenderView view;
    view.cull = false;
    for (unsigned display = 0; display < 30; ++display) {
        assert(world.update(1. / 60) == RenderWorldUpdateStatus::NoNewState);
        assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
        assert(packet.proxies.size() == 1);
        near(packet.proxies[0].properties.worldTransform.m[3], 11);
        near(packet.proxies[0].properties.boundsMin.x, 9);
        near(packet.proxies[0].properties.boundsMax.x, 13);
        near(position(*runtime, {0, 1}), 1);
    }
    resume.store(true, std::memory_order_release);
    logic.join();
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    near(position(*runtime, {0, 1}), 1.2f);
    assert(runtime->renderScene().buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    near(packet.proxies[0].properties.worldTransform.m[3], 14);
    assert(exchange.backpressureWaitCount() == 0);
}

void scenePublicationValidationAndSkippedLifetimes()
{
    auto runtime = makeRuntime(descriptor());
    const auto object = Content().publish(*runtime);
    AnimatedRenderExchange exchange(8);
    {
        scene::Scene logical;
        auto& actor = logical.createObject("actor");
        scene3d::AnimatedSceneRenderBinding binding;
        binding.object = actor.id();
        binding.payload = object.proxy.payload;
        binding.animation = object.animation;
        binding.animation->stateIndex = UINT32_MAX;
        scene3d::AnimatedSceneRenderPublisher publisher({7, 4, 4, 8}, exchange);
        bool rejected = false;
        try {
            publisher.publishState(logical, {&binding, 1}, 1, .05);
        } catch (const core::DiagnosticError& error) {
            rejected = std::strcmp(error.what(), "ANIMATED-SCENE-PRESENTATION-INTENT") == 0;
        }
        assert(rejected && !exchange.tryAcquireLatest() && !exchange.tryConsumeEvents());
        binding.animation = object.animation;
        assert(publisher.publishState(logical, {&binding, 1}, 1, .05));
        binding.animation->startSimulationTime = 1;
        rejected = false;
        try {
            publisher.publishState(logical, {&binding, 1}, 2, .10);
        } catch (const core::DiagnosticError&) {
            rejected = true;
        }
        assert(rejected);
        binding.animation = object.animation;
        assert(logical.destroyObject(binding.object).ok());
        assert(publisher.publishState(logical, {}, 2, .10));
        binding.object = logical.createObject("reuse").id();
        binding.animation->startSimulationTime = .15;
        assert(publisher.publishState(logical, {&binding, 1}, 3, .15));
    }
    World world({7, 8, 1}, exchange, *runtime);
    assert(world.update(0) == RenderWorldUpdateStatus::BudgetExhausted);
    assert(world.update(0) == RenderWorldUpdateStatus::BudgetExhausted);
    assert(exchange.acknowledged() == 0);
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    assert(world.committed().revision == 3 && exchange.acknowledged() == 3);
    const auto events = runtime->lifecycleEvents();
    assert(events.size() == 3 && events[0].object.proxy.id.generation == 1);
    assert(events[1].kind == RenderLifecycleKind::Removed);
    assert(events[1].object.animation->startSimulationTime == 0);
    assert(events[2].object.proxy.id.generation == 2);
    assert(events[2].object.animation->startSimulationTime == .15);
    near(position(*runtime, {0, 2}), 0);
}

void inboxAndPoseBudgetRetry()
{
    auto desc = descriptor();
    desc.proxies.maxCommittedEvents = 1;
    auto runtime = makeRuntime(desc);
    auto object = Content().publish(*runtime);
    AnimatedRenderExchange exchange(8);
    prepareExchange(exchange, *runtime);
    World world({7, 8, 2}, exchange, *runtime);
    Producer producer(exchange);
    const AnimatedRenderLifecycleEvent birth{RenderLifecycleKind::Created, object};
    core::CpuMemoryQuotaLease exhausted;
    assert(exhausted.acquire(desc.poseQuota, desc.maxPoseCpuBytes));
    producer.publish(.25, {&object, 1}, {&birth, 1});
    assert(world.update(.01) == RenderWorldUpdateStatus::RuntimeRejected);
    assert(std::strcmp(runtime->lastDiagnostic(), "SKIN-POSE-CPU-BUDGET") == 0);
    assert(exchange.acknowledged() == 0 && runtime->renderScene().size() == 0
        && runtime->lifecycleEvents().empty());
    exhausted.release();
    assert(world.update(.01) == RenderWorldUpdateStatus::Committed);
    near(position(*runtime, object.proxy.id), 1);
    const AnimatedRenderLifecycleEvent death{RenderLifecycleKind::Removed, object};
    producer.publish(.30, {}, {&death, 1});
    for (unsigned display = 0; display < 30; ++display) {
        assert(world.update(.01) == RenderWorldUpdateStatus::RuntimeRejected);
        assert(exchange.acknowledged() == 1 && runtime->findAnimation(object.proxy.id));
    }
    runtime->acknowledgeLifecycleEvents(1);
    assert(world.update(.01) == RenderWorldUpdateStatus::Committed);
    assert(exchange.acknowledged() == 2 && !runtime->findAnimation(object.proxy.id));
    assert(runtime->renderScene().size() == 0 && runtime->lifecycleEvents().size() == 1);
    assert(runtime->lifecycleEvents()[0].kind == RenderLifecycleKind::Removed);
}

void admissionAndThreads()
{
    const auto desc = descriptor();
    auto runtime = makeRuntime(desc);
    assert(runtime->publishResource({24, 1, 1}, core::makeShared<AdmissionMaterial>()).status
        == RenderResourceStatus::InvalidIdentity);
    assert(runtime->retireResource({24, 1, 1}) == RenderResourceStatus::InvalidIdentity);
    auto object = Content().publish(*runtime);
    auto variant = Content(12, true).publish(*runtime, 3);
    AnimatedRenderState state;
    state.stamp.simulationTime = .1;
    state.objects.push_back(object);
    const auto references = std::get<SkinnedMeshProxy>(object.proxy.payload).mesh.data.use_count();
    assert(runtime->validateState(state));
    assert(std::get<SkinnedMeshProxy>(object.proxy.payload).mesh.data.use_count() == references);
    state.objects[0].animation->asset = variant.animation->asset;
    assert(!runtime->validateState(state));
    state.objects[0] = object;
    state.objects[0].animation->stateIndex = UINT32_MAX;
    assert(!runtime->validateState(state));
    state.objects[0] = object;
    state.objects.push_back(object);
    assert(!runtime->validateState(state));
    state.objects.pop_back();
    AnimatedRenderEvents events;
    events.firstSequence = events.lastSequence = 1;
    events.simulationTime = .1;
    events.records.push_back({RenderLifecycleKind::Created, object});
    const auto eventReferences =
        std::get<SkinnedMeshProxy>(object.proxy.payload).mesh.data.use_count();
    assert(runtime->validateEvents(events));
    assert(
        std::get<SkinnedMeshProxy>(object.proxy.payload).mesh.data.use_count() == eventReferences);
    bool foreignValidation = true, foreignCommitRejected = false;
    std::thread outsider([&] {
        foreignValidation = runtime->validateState(state);
        try {
            runtime->commit(state, {});
        } catch (const core::DiagnosticError& error) {
            foreignCommitRejected = std::strcmp(error.what(), "ANIMATED-RUNTIME-WRONG-THREAD") == 0;
        }
    });
    outsider.join();
    assert(!foreignValidation && foreignCommitRejected);
    const auto* accepted = runtime.get();
    auto invalid = desc;
    invalid.firstPoseResourceSlot = 31;
    assert(
        std::strcmp(AnimatedRenderRuntime::create(invalid, runtime), "ANIMATED-RUNTIME-DESCRIPTOR")
            == 0
        && runtime.get() == accepted);
    invalid = desc;
    invalid.proxies.maxCommittedEvents = SIZE_MAX;
    assert(
        std::strcmp(AnimatedRenderRuntime::create(invalid, runtime), "ANIMATED-RUNTIME-DESCRIPTOR")
            == 0
        && runtime.get() == accepted);
    invalid = desc;
    invalid.maxRuntimeCpuBytes = sizeof(AnimatedRenderRuntime);
    invalid.runtimeQuota = core::makeShared<core::CpuMemoryQuota>(invalid.maxRuntimeCpuBytes);
    assert(
        std::strcmp(AnimatedRenderRuntime::create(invalid, runtime), "ANIMATED-RUNTIME-CPU-BUDGET")
            == 0
        && runtime.get() == accepted);
    assert(invalid.runtimeQuota->liveBytes() == 0);
}

core::SharedPtr<const AnimationParameterState> parameters(
    const core::SharedPtr<const animation::AnimatorPlaybackAsset>& asset,
    bool moving,
    float blend = .25f,
    std::int32_t mode = 7)
{
    std::array<animation::AnimatorParameterData, 4> values{moving, std::monostate{}, blend, mode};
    core::SharedPtr<const AnimationParameterState> output;
    assert(!AnimationParameterState::capture(asset,
        {values.data(), values.size()},
        {1, 4, 65536, core::makeShared<core::CpuMemoryQuota>(65536)},
        output));
    return output;
}

void parameterOwnershipAndAdmission()
{
    const Content content(4, false, false, true);
    const auto state = parameters(content.asset, false);
    auto output = state;
    std::array<animation::AnimatorParameterData, 4> values{
        true, std::monostate{}, .5f, std::int32_t(9)};
    const AnimationParameterStateDesc desc{
        1, 4, 65536, core::makeShared<core::CpuMemoryQuota>(65536)};
    assert(!AnimationParameterState::capture(
        content.asset, {values.data(), values.size()}, desc, output));
    values[0] = false;
    assert(std::get<bool>(output->values()[0]));
    const auto accepted = output;
    values[1] = true; // Trigger cannot be persisted as an armed bit.
    assert(AnimationParameterState::capture(
               content.asset, {values.data(), values.size()}, desc, output)
        && output == accepted);
    values[1] = std::monostate{};
    values[2] = std::numeric_limits<float>::quiet_NaN();
    assert(AnimationParameterState::capture(
               content.asset, {values.data(), values.size()}, desc, output)
        && output == accepted);
    values[2] = .5f;
    auto insufficient = desc;
    insufficient.maxParameters = 3;
    assert(AnimationParameterState::capture(
               content.asset, {values.data(), values.size()}, insufficient, output)
        && output == accepted);
    auto runtime = makeRuntime(descriptor());
    auto object = content.publish(*runtime);
    object.animation->parameters = parameters(Content(8, false, false, true).asset, true);
    AnimatedRenderState snapshot;
    snapshot.stamp.simulationTime = .1;
    snapshot.objects.push_back(object);
    assert(!runtime->validateState(snapshot));
    auto source = fixture::makeRuntimeAsset();
    auto controller = fixture::makeController();
    controller.parameters.push_back(controller.parameters[0]);
    auto captured = content.asset;
    const animation::AnimatorPlaybackAssetDesc assetDesc{
        1, 3, 3, 4, 4, 4, 64, 4096, 65536, core::makeShared<core::CpuMemoryQuota>(65536)};
    assert(animation::AnimatorPlaybackAsset::capture(source, controller, assetDesc, captured)
        && captured == content.asset);
    controller.parameters.pop_back();
    controller.parameters[0].type = animation::AnimatorParameterType::Float;
    controller.parameters[0].defaultFloat = std::numeric_limits<float>::infinity();
    assert(animation::AnimatorPlaybackAsset::capture(source, controller, assetDesc, captured)
        && captured == content.asset);
}

void reliableAnimationActionsAndRetry()
{
    auto desc = descriptor();
    auto runtime = makeRuntime(desc);
    auto object = Content(4, false, false, true).publish(*runtime);
    object.animation->parameters = parameters(object.animation->asset, false);
    AnimatedRenderExchange exchange(16);
    prepareExchange(exchange, *runtime);
    World world({7, 16, 2}, exchange, *runtime);
    Producer producer(exchange);
    const auto publish = [&](double time,
                             std::optional<RenderAnimationAction> action = {},
                             RenderLifecycleKind kind = RenderLifecycleKind::Updated) {
        AnimatedRenderLifecycleEvent event{kind, object, action};
        producer.publish(time, {&object, 1}, {&event, 1});
    };
    publish(.05, {}, RenderLifecycleKind::Created);
    object.animation->parameters = parameters(object.animation->asset, true, .75f, 99);
    publish(.10);
    object.animation->parameters = parameters(object.animation->asset, false, .5f, 11);
    publish(.15);
    publish(.20, RenderAnimationAction{AnimationActionKind::Trigger, 1});
    publish(.25, RenderAnimationAction{AnimationActionKind::PlayState, 1});
    producer.publish(.30, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::BudgetExhausted);
    assert(world.update(0) == RenderWorldUpdateStatus::BudgetExhausted);
    core::CpuMemoryQuotaLease exhausted;
    assert(exhausted.acquire(desc.poseQuota, desc.maxPoseCpuBytes));
    assert(world.update(0) == RenderWorldUpdateStatus::RuntimeRejected);
    assert(!runtime->findAnimation(object.proxy.id) && exchange.acknowledged() == 0);
    assert(runtime->lifecycleEvents().empty());
    exhausted.release();
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    assert(exchange.acknowledged() == 5 && runtime->lifecycleEvents().size() == 5);
    auto* player = runtime->findAnimation(object.proxy.id);
    near(player->playback().clipTimeSeconds(), .075f);
    assert(player->playback().clipName() == "run");
    const auto* controller = player->playback().controllerRuntime();
    assert(!controller->findBool("moving") && !controller->triggerArmed("stop"));
    near(controller->findFloat("blend"), .5f);
    assert(controller->findInt("mode") == 11);
    runtime->acknowledgeLifecycleEvents(5);
    // Consecutive same-state commands restart at their own simulation times.
    publish(.35, RenderAnimationAction{AnimationActionKind::PlayState, 1});
    publish(.40, RenderAnimationAction{AnimationActionKind::PlayState, 1});
    producer.publish(.45, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    near(player->playback().clipTimeSeconds(), .075f);
    assert(runtime->lifecycleEvents().size() == 2 && exchange.acknowledged() == 7);
    const auto playbackBytes = desc.playbackQuota->liveBytes();
    for (int display = 0; display < 30; ++display)
        assert(world.update(1. / 60) == RenderWorldUpdateStatus::NoNewState);
    near(player->playback().clipTimeSeconds(), .075f);
    assert(desc.playbackQuota->liveBytes() == playbackBytes);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (int display = 0; display < 30; ++display)
        assert(world.update(1. / 60) == RenderWorldUpdateStatus::NoNewState);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    publish(.50, RenderAnimationAction{AnimationActionKind::Trigger, 1});
    assert(exhausted.acquire(
        desc.poseQuota, desc.poseQuota->limitBytes() - desc.poseQuota->liveBytes()));
    assert(world.update(0) == RenderWorldUpdateStatus::RuntimeRejected);
    assert(exchange.acknowledged() == 7 && runtime->lifecycleEvents().size() == 2);
    assert(player->playback().clipName() == "run");
    near(player->playback().clipTimeSeconds(), .075f);
    exhausted.release();
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    assert(exchange.acknowledged() == 8 && runtime->lifecycleEvents().size() == 3);
    assert(player->playback().clipName() == "idle");
    assert(!player->playback().controllerRuntime()->triggerArmed("stop"));
    object.animation->parameters.reset();
    publish(.55);
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    controller = player->playback().controllerRuntime();
    near(controller->findFloat("blend"), 0);
    assert(controller->findInt("mode") == 0 && player->playback().clipName() == "idle");
    AnimatedRenderEvents invalid;
    invalid.simulationTime = .55;
    invalid.records.push_back({RenderLifecycleKind::Created,
        object,
        RenderAnimationAction{AnimationActionKind::Trigger, 1}});
    assert(!runtime->validateEvents(invalid));
    invalid.records[0].kind = RenderLifecycleKind::Updated;
    invalid.records[0].action->index = 0; // Bool is not a Trigger.
    assert(!runtime->validateEvents(invalid));
}

void reliableSceneProducerAndBudgets()
{
    auto runtime = makeRuntime(descriptor());
    const auto object = Content(4, false, false, true).publish(*runtime);
    AnimatedRenderExchange exchange(16);
    scene::Scene logical;
    scene3d::AnimatedSceneRenderBinding binding;
    binding.object = logical.createObject("actor").id();
    binding.payload = object.proxy.payload;
    binding.animation = object.animation;
    binding.animation->parameters = parameters(binding.animation->asset, false);
    scene3d::AnimatedSceneRenderPublisher publisher({7, 1, 2, 2}, exchange);
    World world({7, 16, 8}, exchange, *runtime);
    std::array<RenderAnimationAction, 3> actions{
        RenderAnimationAction{AnimationActionKind::PlayState, 1},
        RenderAnimationAction{AnimationActionKind::PlayState, 1},
        RenderAnimationAction{AnimationActionKind::Trigger, 1}};
    binding.actions = {actions.data(), actions.size()};
    bool rejected = false;
    try {
        publisher.publishState(logical, {&binding, 1}, 1, .05);
    } catch (const core::DiagnosticError& error) {
        rejected = std::strcmp(error.what(), "SCENE-PRESENTATION-EVENT-BUDGET") == 0;
    }
    assert(rejected && !exchange.tryAcquireLatest() && !exchange.tryConsumeEvents());
    binding.actions = {};
    assert(publisher.publishState(logical, {&binding, 1}, 1, .05));
    binding.animation->parameters = parameters(binding.animation->asset, true);
    assert(publisher.publishState(logical, {&binding, 1}, 2, .10));
    binding.animation->parameters = parameters(binding.animation->asset, false);
    assert(publisher.publishState(logical, {&binding, 1}, 3, .15));
    binding.actions = {actions.data() + 2, 1};
    assert(publisher.publishState(logical, {&binding, 1}, 4, .20));
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    const auto events = runtime->lifecycleEvents();
    assert(events.size() == 4 && exchange.acknowledged() == 4);
    assert(events[0].object.proxy.id == RenderWorldObjectId({0, 1}));
    assert(events[1].kind == RenderLifecycleKind::Updated && events[3].action);
    assert(runtime->findAnimation({0, 1})->playback().clipName() == "idle");
    assert(!runtime->findAnimation({0, 1})->playback().controllerRuntime()->triggerArmed("stop"));
    binding.actions = {};
    const auto originalIntent = binding.animation;
    binding.animation->asset = Content(8, false, false, true).asset;
    binding.animation->parameters.reset();
    rejected = false;
    try {
        publisher.publishState(logical, {&binding, 1}, 5, .25);
    } catch (const core::DiagnosticError& error) {
        rejected = std::strcmp(error.what(), "ANIMATED-SCENE-PRESENTATION-EPOCH") == 0;
    }
    assert(rejected && !exchange.tryAcquireLatest() && !exchange.tryConsumeEvents());
    binding.animation.reset();
    assert(publisher.publishState(logical, {&binding, 1}, 5, .25));
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    binding.animation = originalIntent;
    rejected = false;
    try {
        publisher.publishState(logical, {&binding, 1}, 6, .30);
    } catch (const core::DiagnosticError& error) {
        rejected = std::strcmp(error.what(), "ANIMATED-SCENE-PRESENTATION-EPOCH") == 0;
    }
    assert(rejected && !exchange.tryAcquireLatest() && !exchange.tryConsumeEvents());
    ++binding.animation->playbackEpoch;
    binding.animation->startSimulationTime = .30;
    assert(publisher.publishState(logical, {&binding, 1}, 6, .30));
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    AnimatedRenderState state;
    state.stamp = {7, 5, 5, 4, .25};
    state.objects.push_back(events[2].object);
    auto limitedDesc = descriptor();
    limitedDesc.maxParameterAssignmentsPerCommit = 3;
    auto limited = makeRuntime(limitedDesc);
    auto limitedObject = Content(4, false, false, true).publish(*limited);
    limitedObject.animation->parameters = parameters(limitedObject.animation->asset, false);
    state.objects[0] = limitedObject;
    assert(!limited->commit(state, {}));
    assert(std::strcmp(limited->lastDiagnostic(), "ANIMATED-RUNTIME-PARAMETER-BUDGET") == 0);
    assert(limited->renderScene().size() == 0);
    limitedObject.animation->parameters.reset();
    state.objects[0] = limitedObject;
    AnimatedRenderEvents updated;
    updated.firstSequence = updated.lastSequence = 1;
    updated.simulationTime = .25;
    updated.records.push_back({RenderLifecycleKind::Updated, limitedObject});
    assert(!limited->commit(state, {&updated, 1}) && limited->renderScene().size() == 0);
    updated.records[0].kind = RenderLifecycleKind::Created;
    assert(limited->commit(state, {&updated, 1}));
    updated.records[0].kind = RenderLifecycleKind::Updated;
    updated.records[0].object.proxy.id.generation = 2;
    assert(!limited->commit(state, {&updated, 1}));
    assert(limited->findAnimation(limitedObject.proxy.id));
}

void reliableEndedGenerationAndEpoch()
{
    auto runtime = makeRuntime(descriptor());
    auto object = Content(4, false, false, true).publish(*runtime);
    AnimatedRenderExchange exchange(16);
    prepareExchange(exchange, *runtime);
    World world({7, 16, 8}, exchange, *runtime);
    Producer producer(exchange);
    auto send = [&](double time,
                    RenderLifecycleKind kind,
                    std::optional<RenderAnimationAction> action = {}) {
        AnimatedRenderLifecycleEvent event{kind, object, action};
        producer.publish(time, {&object, 1}, {&event, 1});
    };
    send(.05, RenderLifecycleKind::Created);
    send(.10,
        RenderLifecycleKind::Updated,
        RenderAnimationAction{AnimationActionKind::PlayState, 1});
    const AnimatedRenderLifecycleEvent death{RenderLifecycleKind::Removed, object};
    producer.publish(.15, {}, {&death, 1});
    object.proxy.id.generation = 2;
    object.animation->startSimulationTime = .20;
    send(.20, RenderLifecycleKind::Created);
    auto modelB = Content(8, false, false, true).publish(*runtime, 3);
    modelB.proxy.id = object.proxy.id;
    modelB.animation->playbackEpoch = 2;
    modelB.animation->startSimulationTime = .25;
    const AnimatedRenderLifecycleEvent modelAction{RenderLifecycleKind::Updated,
        modelB,
        RenderAnimationAction{AnimationActionKind::PlayState, 1}};
    producer.publish(.25, {&modelB, 1}, {&modelAction, 1});
    object.animation->playbackEpoch = 3;
    object.animation->startSimulationTime = .30;
    send(.30, RenderLifecycleKind::Updated);
    producer.publish(.35, {&object, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    assert(exchange.acknowledged() == 6 && runtime->lifecycleEvents().size() == 6);
    const auto* player = runtime->findAnimation(object.proxy.id);
    assert(player && player->playback().clipName() == "idle");
    near(player->playback().clipTimeSeconds(), .05f);
    assert(runtime->lifecycleEvents()[1].action && runtime->lifecycleEvents()[4].action);
    assert(!runtime->findAnimation({0, 1}));
}

void rejectSkippedAssetEpochReuse()
{
    auto runtime = makeRuntime(descriptor());
    auto a = Content(4, false, false, true).publish(*runtime);
    auto b = Content(8, false, false, true).publish(*runtime, 3);
    std::array<AnimatedRenderEvents, 3> events;
    for (std::size_t i = 0; i < events.size(); ++i) {
        events[i].firstSequence = events[i].lastSequence = i + 1;
        events[i].simulationTime = .05 * (i + 1);
    }
    events[0].records.push_back({RenderLifecycleKind::Created, a});
    events[1].records.push_back({RenderLifecycleKind::Updated,
        b,
        RenderAnimationAction{AnimationActionKind::PlayState, 1}});
    events[2].records.push_back({RenderLifecycleKind::Updated, a});
    AnimatedRenderState state;
    state.stamp.simulationTime = .20;
    state.objects.push_back(a);
    assert(!runtime->commit(state, {events.data(), events.size()}));
    assert(std::strcmp(runtime->lastDiagnostic(), "ANIMATED-RUNTIME-EVENT-EPOCH") == 0);
    assert(runtime->renderScene().size() == 0 && runtime->lifecycleEvents().empty());
    b.animation->playbackEpoch = 2;
    b.animation->startSimulationTime = events[1].simulationTime;
    events[1].records[0].object = b;
    a.animation->playbackEpoch = 3;
    a.animation->startSimulationTime = events[2].simulationTime;
    events[2].records[0].object = state.objects[0] = a;
    assert(runtime->commit(state, {events.data(), events.size()}));
    assert(runtime->lifecycleEvents().size() == 3);
    near(runtime->findAnimation(a.proxy.id)->playback().clipTimeSeconds(), .05f);
}

void mixedCustomRegistration()
{
    auto desc = descriptor();
    desc.resources.maxCustomTypes = 1;
    auto runtime = makeRuntime(desc);
    const CustomRenderResourceType contract{
        73, 1, [](const CustomRenderResourceData& data) noexcept {
            const auto* marker = dynamic_cast<const OwnedMarker*>(&data);
            return marker && marker->marker == 42;
        }};
    auto data = core::makeShared<OwnedMarker>();
    assert(runtime->publishResource({0, 1, 1}, data).status == RenderResourceStatus::InvalidData);
    assert(runtime->registerCustomType(contract) == RenderResourceStatus::Success);
    assert(runtime->registerCustomType(contract) == RenderResourceStatus::DuplicateVersion);
    auto custom = runtime->publishResource({0, 1, 1}, std::move(data));
    assert(custom.status == RenderResourceStatus::Success);
    AnimatedRenderProxyState object;
    object.proxy.id = {0, 1};
    object.proxy.payload = CustomRenderProxy{custom.lease};
    AnimatedRenderExchange exchange(8);
    prepareExchange(exchange, *runtime);
    World world({7, 8, 2}, exchange, *runtime);
    Producer producer(exchange);
    const AnimatedRenderLifecycleEvent birth{RenderLifecycleKind::Created, object};
    producer.publish(.05, {&object, 1}, {&birth, 1});
    assert(world.update(0) == RenderWorldUpdateStatus::Committed);
    assert(runtime->renderScene().size() == 1 && !runtime->findAnimation(object.proxy.id));
}
} // namespace

int main(int argc, char** argv)
{
    frozenProducerAndResume();
    skippedLifetimesAndEpochs();
    retainedPacketAndRetry();
    skippedLifetimeAndCommittedRigReplacement();
    worksetAdmissionAndMixedInterpolation();
    sceneProducerComponentCaptureAndDestruction();
    scenePublicationValidationAndSkippedLifetimes();
    inboxAndPoseBudgetRetry();
    admissionAndThreads();
    mixedCustomRegistration();
    displayInterpolationAndAttachmentTransaction();
    displayRotationAndEpochBoundary();
    sceneAttachmentMappingAndSourceDestruction();
    affineBoundsFailurePreservesOutputs();
    parameterOwnershipAndAdmission();
    reliableAnimationActionsAndRetry();
    reliableSceneProducerAndBudgets();
    reliableEndedGenerationAndEpoch();
    rejectSkippedAssetEpochReuse();
    if (argc == 2 && std::strcmp(argv[1], "--null-hidden-frame") == 0) {
        auto device = rhi::createNullDevice();
        const auto package = rhi::test::GeneratedShaderPackageFixture::nullHiddenFrame();
        test::NullHiddenFrameSmokeConfig desc{
            "AnimatedRenderWorld.Scheduling", {32, 24}, rhi::TextureFormat::Bgra8Unorm, 2};
        desc.shaderPackage = &package;
        const auto report = test::NullHiddenFrameFixture(*device).run(desc);
        assert(report.success && report.submittedFrameCount == 2);
    }
    std::cout
        << "Animated RenderWorld: watermark, frozen producer, retry, rig, epoch and resource lifetime passed; native generic skin drawing not exercised\n";
}
