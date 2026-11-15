#include "renderer/scene/render_scene.h"
#include "renderer/scene/skin_mesh_resource.h"
#include "renderer/world/animation/animated_render_object.h"
#include "renderer/world/animation/animation_pose_capture.h"
#include "renderer/world/animation/animation_rig_capture.h"
#include "renderer/world/proxy_render_runtime.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/generated_shader_package_fixture.h"
#include "tests/fixtures/null_hidden_frame_fixture.h"
#include "tests/fixtures/prefab_runtime_package_fixture.h"

#include <cassert>
#include <cstring>
#include <iostream>
#include <limits>

namespace {
using namespace arp;
using namespace renderer;
namespace fixture = tests::prefab_runtime_package_fixture;

void expect(const char* actual, const char* expected)
{
    assert(actual && !std::strcmp(actual, expected));
}

core::SharedPtr<const SkinRigResource> rig(std::size_t count = 1)
{
    const auto source = fixture::makeRuntimeAsset();
    auto skeleton = source.skeleton;
    while (skeleton.jointCount() < count) {
        animation::Joint joint;
        joint.name = "child";
        joint.parentIndex = 0;
        skeleton.joints.push_back(std::move(joint));
    }
    core::SharedPtr<const SkinRigResource> result;
    assert(!renderer::AnimationRigCapture::capture(
        skeleton, {1, 4, 1024, 65536, core::makeShared<core::CpuMemoryQuota>(65536)}, result));
    return result;
}

SkinPoseCaptureDesc budget()
{
    return {1, 4, 65536, core::makeShared<core::CpuMemoryQuota>(65536), rig()};
}

// CPU admission fixtures only. They confer no native mesh/material authority.
class AdmissionResource final : public RenderResourceData {
public:
    explicit AdmissionResource(RenderResourceKind kind) : kind_(kind) {}

    RenderResourceKind kind() const noexcept override { return kind_; }

    std::size_t ownedBytes() const noexcept override { return sizeof(*this); }

private:
    RenderResourceKind kind_;
};

void owningPoseAndAdmission()
{
    const auto desc = budget();
    core::SharedPtr<const SkinPoseResource> pose;
    core::SharedPtr<const SkinMeshResource> skinMesh;
    {
        auto asset = fixture::makeRuntimeAsset();
        asset.clips[0].channels[0].keyframes.back().transform.translation = {4, 8, -12};
        const auto controller = fixture::makeController();
        animation::AnimatorPlayback playback(&asset, &controller);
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
        auto surface = core::makeShared<SurfaceMeshResource>(asset.mesh, profile);
        std::array<GpuSkinningInfluenceVertex, 3> influences;
        for (auto& vertex : influences)
            vertex.weights[0] = 1;
        assert(!SkinMeshResource::capture(surface,
            influences,
            1,
            {1, 3, 4, 65536, core::makeShared<core::CpuMemoryQuota>(65536), desc.rig},
            skinMesh));
        asset.mesh.vertices[0].position[0] = 99;
        influences[0].weights[0] = 0;
        renderer::AnimationPoseCapture capture(desc);
        expect(capture.capture(playback, pose), "SKIN-POSE-NOT-EVALUATED");
        assert(!pose);
        assert(playback.evaluate({}, {}, .25f) == animation::AnimatorPlaybackStatus::Success);
        assert(!capture.capture(playback, pose));
        assert(playback.evaluate({}, {}, .25f) == animation::AnimatorPlaybackStatus::Success);
        // Output does not alias the mutable player evaluation buffers.
        const auto p = core::transformPoint(pose->matrices()[0], {});
        assert(p.x == 1 && p.y == 2 && p.z == -3);
    }
    assert(pose->matrices().size() == 1 && desc.quota->liveBytes() > 0);
    const auto retained = pose;
    RenderResourceRegistry resources({3, 8, 131072, 0});
    const auto mesh = resources.publish({0, 1, 1}, skinMesh);
    const auto material = resources.publish(
        {1, 1, 1}, core::makeShared<AdmissionResource>(RenderResourceKind::Material));
    const auto published = resources.publish({2, 1, 1}, pose);
    assert(mesh.status == RenderResourceStatus::Success
        && material.status == RenderResourceStatus::Success
        && published.status == RenderResourceStatus::Success);
    RenderScene scene(1, &resources);
    RenderSceneUpdateBatch batch(1);
    batch.revision = 1;
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.payload = SkinnedMeshProxy{mesh.lease, material.lease, published.lease};
    batch.upserts.push_back(proxy);
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    RenderDrawPacket packet(1);
    for (unsigned display = 0; display < 30; ++display) {
        assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
        const auto& skin = std::get<SkinnedMeshProxy>(packet.proxies[0].payload);
        const auto* data = dynamic_cast<const SkinPoseResource*>(skin.pose.data.get());
        const auto* geometry = dynamic_cast<const SkinMeshResource*>(skin.mesh.data.get());
        assert(geometry && geometry->influences()[0].weights[0] == 1);
        assert(geometry->surface().mesh().vertices[0].position[0] != 99);
        assert(data == retained.get());
        const auto p = core::transformPoint(data->matrices()[0], {});
        assert(p.x == 1 && p.y == 2 && p.z == -3);
    }
    // Kind spoofing alone must not establish a valid skin-pose contract.
    const auto spoof =
        resources.publish({2, 1, 2}, core::makeShared<AdmissionResource>(RenderResourceKind::Pose));
    assert(spoof.status == RenderResourceStatus::Success);
    batch.revision = 2;
    std::get<SkinnedMeshProxy>(batch.upserts[0].payload).pose = spoof.lease;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    assert(scene.revision() == 1);
    const auto spoofMesh =
        resources.publish({0, 1, 2}, core::makeShared<AdmissionResource>(RenderResourceKind::Mesh));
    assert(spoofMesh.status == RenderResourceStatus::Success);
    auto& candidate = std::get<SkinnedMeshProxy>(batch.upserts[0].payload);
    candidate.mesh = spoofMesh.lease;
    candidate.pose = published.lease;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    assert(scene.revision() == 1);
    // Identical joint count and even identical rig bytes do not authorize a
    // pose captured for a separately owned immutable rig version.
    auto foreignDesc = desc;
    foreignDesc.rig = rig();
    core::SharedPtr<const SkinPoseResource> foreignPose;
    assert(!SkinPoseResource::capture(pose->matrices(), foreignDesc, foreignPose));
    const auto foreign = resources.publish({2, 1, 3}, foreignPose);
    assert(foreign.status == RenderResourceStatus::Success);
    candidate.mesh = mesh.lease;
    candidate.pose = foreign.lease;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource && scene.revision() == 1);
    std::array twoJoints{core::Mat4::identity(), core::Mat4::identity()};
    core::SharedPtr<const SkinPoseResource> mismatched;
    auto otherRig = desc;
    otherRig.rig = rig(2);
    assert(!SkinPoseResource::capture(twoJoints, otherRig, mismatched));
    const auto mismatch = resources.publish({2, 1, 4}, mismatched);
    assert(mismatch.status == RenderResourceStatus::Success);
    candidate.mesh = mesh.lease;
    std::get<SkinnedMeshProxy>(batch.upserts[0].payload).pose = mismatch.lease;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    assert(scene.revision() == 1);
    batch.upserts.clear();
    batch.removals.push_back({0, 1});
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(resources.retire({2, 1, 1}) == RenderResourceStatus::StaleIdentity);
    assert(resources.retire({2, 1, 4}) == RenderResourceStatus::Success);
    resources.collect();
    assert(std::get<SkinnedMeshProxy>(packet.proxies[0].payload).pose.data == retained);
}

void skinGeometryValidation()
{
    auto source = fixture::makeRuntimeAsset();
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
    const SkinMeshCaptureDesc desc{
        1, 3, 4, 65536, core::makeShared<core::CpuMemoryQuota>(65536), rig()};
    std::array<GpuSkinningInfluenceVertex, 3> influences;
    for (auto& vertex : influences)
        vertex.weights[0] = 1;
    core::SharedPtr<const SkinMeshResource> output;
    assert(!SkinMeshResource::capture(surface, influences, 1, desc, output));
    const auto accepted = output;
    const auto check = [&](const char* diagnostic) {
        expect(SkinMeshResource::capture(surface, influences, 1, desc, output), diagnostic);
        assert(output == accepted);
    };
    influences[0].joints[3] = 1;
    check("SKIN-MESH-JOINT-INDEX");
    influences[0].joints[3] = .5f;
    check("SKIN-MESH-JOINT-INDEX");
    influences[0].joints[3] = std::numeric_limits<float>::quiet_NaN();
    check("SKIN-MESH-JOINT-INDEX");
    influences[0].joints[3] = 0;
    influences[0].weights[0] = -.1f;
    check("SKIN-MESH-WEIGHT-RANGE");
    influences[0].weights[0] = std::numeric_limits<float>::infinity();
    check("SKIN-MESH-WEIGHT-RANGE");
    influences[0].weights[0] = .5f;
    check("SKIN-MESH-WEIGHT-SUM");
    influences[0].weights[0] = 1;
    expect(SkinMeshResource::capture(surface, {nullptr, 3}, 1, desc, output),
        "SKIN-MESH-VERTEX-CAPACITY");
    expect(SkinMeshResource::capture(surface, influences, 0, desc, output),
        "SKIN-MESH-JOINT-CAPACITY");
    expect(SkinMeshResource::capture({}, influences, 1, desc, output), "SKIN-MESH-BIND-GEOMETRY");
    auto invalid = desc;
    invalid.contractVersion = 2;
    expect(
        SkinMeshResource::capture(surface, influences, 1, invalid, output), "SKIN-MESH-DESCRIPTOR");
    invalid = {1,
        3,
        4,
        sizeof(SkinMeshResource),
        core::makeShared<core::CpuMemoryQuota>(sizeof(SkinMeshResource)),
        desc.rig};
    expect(
        SkinMeshResource::capture(surface, influences, 1, invalid, output), "SKIN-MESH-CPU-BUDGET");
    assert(output == accepted);
}

void validationAndOwnership()
{
    auto desc = budget();
    std::array matrices{core::Mat4::identity()};
    core::SharedPtr<const SkinPoseResource> output;
    assert(!SkinPoseResource::capture(matrices, desc, output));
    const auto retained = output;
    matrices[0].m[3] = std::numeric_limits<float>::infinity();
    expect(SkinPoseResource::capture(matrices, desc, output), "SKIN-POSE-NONFINITE-MATRIX");
    matrices[0] = core::Mat4::identity();
    matrices[0].m[12] = 1;
    expect(SkinPoseResource::capture(matrices, desc, output), "SKIN-POSE-AFFINE-REQUIRED");
    expect(SkinPoseResource::capture({}, desc, output), "SKIN-POSE-JOINT-CAPACITY");
    expect(SkinPoseResource::capture({nullptr, 1}, desc, output), "SKIN-POSE-JOINT-CAPACITY");
    auto invalid = desc;
    invalid.contractVersion = 2;
    expect(SkinPoseResource::capture(matrices, invalid, output), "SKIN-POSE-DESCRIPTOR");
    invalid = {1,
        1,
        sizeof(SkinPoseResource),
        core::makeShared<core::CpuMemoryQuota>(sizeof(SkinPoseResource)),
        desc.rig};
    expect(SkinPoseResource::capture(matrices, invalid, output), "SKIN-POSE-CPU-BUDGET");
    assert(output == retained);

    auto asset = fixture::makeRuntimeAsset();
    const auto controller = fixture::makeController();
    animation::AnimatorPlayback playback(&asset, &controller);
    assert(playback.evaluate({}, {}, 0) == animation::AnimatorPlaybackStatus::Success);
    renderer::AnimationPoseCapture capture(desc);
    std::thread wrong([&] {
        expect(capture.capture(playback, output), "SKIN-POSE-WRONG-THREAD");
    });
    wrong.join();
    assert(output == retained);
    // Repeated immutable versions release their quotas when the owning result
    // is replaced. Old retained versions keep their own independent reference.
    for (unsigned display = 0; display < 30; ++display)
        assert(!capture.capture(playback, output));
    assert(desc.quota->liveBytes() <= desc.maxCpuBytes);
}

void animatedObjectTransaction()
{
    using namespace renderer;
    core::SharedPtr<const animation::AnimatorPlaybackAsset> inputs;
    {
        auto asset = fixture::makeRuntimeAsset();
        asset.clips[0].channels[0].keyframes.back().transform.translation.x = 4;
        auto controller = fixture::makeController();
        assert(!animation::AnimatorPlaybackAsset::capture(asset,
            controller,
            {1, 3, 3, 4, 4, 4, 64, 4096, 65536, core::makeShared<core::CpuMemoryQuota>(65536)},
            inputs));
    }
    const AnimatedRenderObjectDesc desc{
        1, 0, budget(), 65536, core::makeShared<core::CpuMemoryQuota>(65536)};
    core::UniquePtr<AnimatedRenderObject> object;
    assert(!AnimatedRenderObject::create(inputs, desc, object));
    inputs.reset(); // The plain object retains its own captured inputs.
    auto invalid = desc;
    invalid.maxPlaybackCpuBytes = sizeof(AnimatedRenderObject);
    invalid.playbackQuota = core::makeShared<core::CpuMemoryQuota>(invalid.maxPlaybackCpuBytes);
    auto source = fixture::makeRuntimeAsset();
    const auto controller = fixture::makeController();
    core::SharedPtr<const animation::AnimatorPlaybackAsset> replacement;
    assert(!animation::AnimatorPlaybackAsset::capture(source,
        controller,
        {1, 3, 3, 4, 4, 4, 64, 4096, 65536, core::makeShared<core::CpuMemoryQuota>(65536)},
        replacement));
    const auto* original = object.get();
    expect(
        AnimatedRenderObject::create(replacement, invalid, object), "ANIMATED-OBJECT-CPU-BUDGET");
    assert(object.get() == original && invalid.playbackQuota->liveBytes() == 0);
    replacement.reset();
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
    core::SharedPtr<const SkinMeshResource> geometry;
    assert(!SkinMeshResource::capture(surface,
        influences,
        1,
        {1, 3, 4, 65536, core::makeShared<core::CpuMemoryQuota>(65536), desc.pose.rig},
        geometry));
    RenderResourceRegistry resources({3, 8, 131072});
    const auto mesh = resources.publish({0, 1, 1}, geometry);
    const auto material = resources.publish(
        {1, 1, 1}, core::makeShared<AdmissionResource>(RenderResourceKind::Material));
    assert(mesh.status == RenderResourceStatus::Success
        && material.status == RenderResourceStatus::Success);
    assert(!object->prepare({}, {}, .25));
    assert(!object->pose() && object->simulationTime() == 0 && object->hasPrepared());
    RenderResourcePublication publication{{2, 1, 1}, object->candidatePose()};
    core::pmr::Vector<RenderResourceLease> leases{&core::defaultCpuMemoryResource()};
    leases.reserve(1);
    assert(resources.prepareBatch({&publication, 1}, leases) == RenderResourceStatus::Success);
    ProxyRenderRuntime runtime({1, 2, 4}, &resources);
    RenderState state;
    state.stamp.simulationTime = .25;
    RenderProxyState proxy;
    proxy.id = {0, 1};
    proxy.payload = SkinnedMeshProxy{mesh.lease, material.lease, leases[0]};
    state.objects.push_back(proxy);
    RenderEvents birth;
    birth.firstSequence = birth.lastSequence = 1;
    birth.records.push_back({RenderLifecycleKind::Created, proxy});
    assert(runtime.prepare(state, {&birth, 1}, RenderResourceValidation::PreparedOrPublished));
    assert(!runtime.commitPrepared() && object->simulationTime() == 0);
    assert(resources.commitPrepared() && runtime.commitPrepared() && object->commitPrepared());
    assert(!object->commitPrepared() && object->simulationTime() == .25);
    assert(core::transformPoint(object->pose()->matrices()[0], {}).x == 1);
    const auto accepted = leases[0];
    runtime.acknowledgeLifecycleEvents(1);
    birth.records.clear();
    RenderDrawPacket packet(1);
    for (unsigned display = 0; display < 30; ++display) {
        assert(!object->prepare({}, {}, .5));
        assert(core::transformPoint(object->candidatePose()->matrices()[0], {}).x == 2);
        publication = {{2, 1, 2}, object->candidatePose()};
        assert(resources.prepareBatch({&publication, 1}, leases) == RenderResourceStatus::Success);
        state.stamp.simulationTime = .5;
        std::get<SkinnedMeshProxy>(state.objects[0].payload).pose = leases[0];
        assert(runtime.prepare(state, {}, RenderResourceValidation::PreparedOrPublished));
        // Candidate poses and clock changes cannot leak into the old scene.
        runtime.discardPrepared();
        resources.discardPrepared();
        object->discardPrepared();
        publication.data.reset();
        state.objects[0].payload = SkinnedMeshProxy{mesh.lease, material.lease, accepted};
        leases.clear();
        resources.collect();
        RenderStamp known;
        known.simulationTime = .25;
        runtime.updateDisplay(1. / 60, known);
        assert(runtime.renderScene().buildDrawPacket({}, packet) == RenderSceneStatus::Success);
        assert(std::get<SkinnedMeshProxy>(packet.proxies[0].payload).pose.data == accepted.data);
        assert(object->simulationTime() == .25 && object->playback().clipTimeSeconds() == .25f);
        assert(core::transformPoint(object->pose()->matrices()[0], {}).x == 1);
    }
    // Pose-quota exhaustion leaves the accepted clock and pose intact.
    core::CpuMemoryQuotaLease exhausted;
    assert(
        exhausted.acquire(desc.pose.quota, desc.pose.maxCpuBytes - desc.pose.quota->liveBytes()));
    expect(object->prepare({}, {}, .5), "SKIN-POSE-CPU-BUDGET");
    assert(!object->hasPrepared() && object->simulationTime() == .25);
    exhausted.release();
    expect(object->prepare({}, {}, .2), "ANIMATED-OBJECT-CLOCK");
    expect(
        object->prepare({}, {}, std::numeric_limits<double>::infinity()), "ANIMATED-OBJECT-CLOCK");
    const core::pmr::String unknown("unknown");
    expect(object->prepare(unknown, {}, .5), "ANIMATED-OBJECT-EVALUATION");
    assert(object->lastPlaybackStatus() == animation::AnimatorPlaybackStatus::UnknownState);
    assert(!object->prepare({}, {}, .5));
    bool wrongPrepared = true;
    std::thread outsider([&] {
        wrongPrepared = object->commitPrepared();
        object->discardPrepared();
        expect(object->prepare({}, {}, .5), "ANIMATED-OBJECT-WRONG-THREAD");
    });
    outsider.join();
    assert(!wrongPrepared && object->hasPrepared());
    publication = {{2, 1, 2}, object->candidatePose()};
    assert(resources.prepareBatch({&publication, 1}, leases) == RenderResourceStatus::Success);
    std::get<SkinnedMeshProxy>(state.objects[0].payload).pose = leases[0];
    assert(runtime.prepare(state, {}, RenderResourceValidation::PreparedOrPublished));
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(resources.commitPrepared() && runtime.commitPrepared() && object->commitPrepared());
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(object->simulationTime() == .5 && object->playback().clipTimeSeconds() == .5f);
    assert(core::transformPoint(object->pose()->matrices()[0], {}).x == 2);
    assert(runtime.renderScene().buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    const auto retained = object->pose();
    object.reset(); // Render packets do not depend on the presentation player.
    assert(std::get<SkinnedMeshProxy>(packet.proxies[0].payload).pose.data == retained);
}

void exactRigValidation()
{
    SkinRigCaptureDesc desc{1, 4, 1024, 65536, core::makeShared<core::CpuMemoryQuota>(65536)};
    auto asset = fixture::makeRuntimeAsset();
    asset.skeleton.joints[0].inverseBindMatrix = animation::Mat4::translation({1, 2, 3});
    core::SharedPtr<const SkinRigResource> binding;
    assert(!renderer::AnimationRigCapture::capture(asset.skeleton, desc, binding));
    const auto& inverse = binding->joints()[0].inverseBind.m;
    assert(inverse[3] == 1 && inverse[7] == 2 && inverse[11] == 3 && inverse[12] == 0);
    const auto controller = fixture::makeController();
    animation::AnimatorPlayback playback(&asset, &controller);
    auto poseDesc = budget();
    poseDesc.rig = binding;
    renderer::AnimationPoseCapture capture(poseDesc);
    core::SharedPtr<const SkinPoseResource> pose;
    assert(playback.evaluate({}, {}, 0) == animation::AnimatorPlaybackStatus::Success);
    assert(!capture.capture(playback, pose));
    const auto retained = pose;
    asset.skeleton.joints[0].inverseBindMatrix = animation::Mat4::identity();
    expect(capture.capture(playback, pose), "SKIN-POSE-RIG");
    asset.skeleton.joints[0].inverseBindMatrix = animation::Mat4::translation({1, 2, 3});
    asset.skeleton.joints[0].name = "different";
    expect(capture.capture(playback, pose), "SKIN-POSE-RIG");
    assert(pose == retained && binding->joints()[0].name == "root");
    std::array<SkinRigJointView, 1> source{};
    source[0].parent = 0;
    expect(SkinRigResource::capture(source, desc, binding), "SKIN-RIG-HIERARCHY");
    source[0].parent = -1;
    source[0].inverseBind.m[3] = std::numeric_limits<float>::infinity();
    expect(SkinRigResource::capture(source, desc, binding), "SKIN-RIG-NONFINITE-MATRIX");
    source[0].inverseBind = core::Mat4::identity();
    source[0].inverseBind.m[12] = 1;
    expect(SkinRigResource::capture(source, desc, binding), "SKIN-RIG-AFFINE-REQUIRED");
    source[0].inverseBind = core::Mat4::identity();
    auto invalid = desc;
    invalid.maxCpuBytes = sizeof(SkinRigResource);
    invalid.quota = core::makeShared<core::CpuMemoryQuota>(invalid.maxCpuBytes);
    expect(SkinRigResource::capture(source, invalid, binding), "SKIN-RIG-CPU-BUDGET");
    auto noRig = poseDesc;
    noRig.rig.reset();
    expect(SkinPoseResource::capture(retained->matrices(), noRig, pose), "SKIN-POSE-RIG");
    assert(pose == retained);
}

void nullSmoke()
{
    owningPoseAndAdmission();
    animatedObjectTransaction();
    auto device = rhi::createNullDevice();
    const auto package = rhi::test::GeneratedShaderPackageFixture::nullHiddenFrame();
    arp::test::NullHiddenFrameSmokeConfig desc{
        "SkinPose.OwnershipAndScheduling", {32, 24}, rhi::TextureFormat::Bgra8Unorm, 2};
    desc.shaderPackage = &package;
    const auto result = arp::test::NullHiddenFrameFixture(*device).run(desc);
    assert(result.success && result.submittedFrameCount == 2);
    std::cout
        << "Skin pose CPU ownership and Null scheduling passed; no native skin draw authority\n";
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && core::StringView(argv[1]) == "--null-hidden-frame")
        nullSmoke();
    else {
        owningPoseAndAdmission();
        skinGeometryValidation();
        validationAndOwnership();
        animatedObjectTransaction();
        exactRigValidation();
    }
    std::cout
        << "Immutable row-major skin pose, source destruction, 30 displays and admission passed\n";
}
