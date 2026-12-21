#include "animation/animation.h"
#include "animation/animator_controller.h"
#include "animation/blend_tree.h"
#include "animation/skinned_mesh_player.h"
#include "assets/avatar_retargeter.h"
#include "core/diagnostics/diagnostic_error.h"
#include "core/io/file_io.h"
#include "core/math/math.h"
#include "tests/fixtures/prefab_runtime_package_fixture.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>

namespace {
using namespace arp;
using namespace arp::tests::prefab_runtime_package_fixture;
using Mode = animation::ChannelInterpolation;

void near(float actual, float expected)
{
    assert(std::isfinite(actual) && std::abs(actual - expected) < .00001f);
}

animation::AnimationClip rotation(Mode mode = Mode::GltfLinear)
{
    auto asset = makeRuntimeAsset(Mode::GltfLinear);
    auto clip = std::move(asset.clips.front());
    clip.channels.front().interpolation = mode;
    return clip;
}

void skinnedBlendContracts()
{
    auto asset = makeRuntimeAsset(Mode::GltfLinear);
    asset.bindPose[0].translation = {0, 2, 0};
    animation::Joint child;
    child.name = "Child";
    child.parentIndex = 0;
    asset.skeleton.joints.push_back(child);
    asset.bindPose.push_back({{0, 3, 0}});
    asset.clips.resize(2);
    for (unsigned i = 0; i < 2; ++i) {
        auto& clip = asset.clips[i];
        clip.name = i ? "Lift" : "Rise";
        clip.durationSeconds = i ? 2.f : 1.f;
        clip.channels.resize(1);
        auto& channel = clip.channels.front();
        channel.jointIndex = i;
        channel.targetPath = "translation";
        channel.interpolation = Mode::GltfLinear;
        channel.keyframes = {{0.f, {{0, 0, 0}}}, {clip.durationSeconds, {{0, i ? 10.f : 8.f, 0}}}};
    }
    animation::AnimatorControllerAsset controller;
    controller.defaultStateName = "Motion";
    controller.states.push_back({"Motion", "Rise", 1});
    controller.parameters.push_back({"Amount", animation::AnimatorParameterType::Float});
    controller.parameters.push_back({"Flag", animation::AnimatorParameterType::Bool});
    animation::AnimatorControllerRuntime runtime(controller);
    animation::BlendTree1D tree;
    tree.parameter = "Amount";
    tree.nodes = {{&asset.clips[0], 0}, {&asset.clips[1], 1}};
    animation::SkinnedMeshPlayer player(asset);
    assert(runtime.setFloat("Amount", .5f));
    runtime.advance(.5f);
    const auto before = core::defaultCpuAllocator().stats().allocationCount;
    assert(!player.updateBlendTree(tree, runtime));
    // Root averages 4 and bind 2. Child averages bind 3 and 5, then inherits root.
    near(animation::transformPoint(player.modelPose()[0], {}).y, 3);
    near(animation::transformPoint(player.modelPose()[1], {}).y, 7);
    assert(core::defaultCpuAllocator().stats().allocationCount == before);
    assert(runtime.setFloat("Amount", 1));
    assert(!player.updateBlendTree(tree, runtime));
    near(animation::transformPoint(player.modelPose()[0], {}).y, 2);
    near(animation::transformPoint(player.modelPose()[1], {}).y, 7);
    tree.parameter = "Flag";
    assert(std::string_view(player.updateBlendTree(tree, runtime)) == "ANIMATION-BLEND-PARAMETER");
    tree.parameter = "Amount";
    auto foreign = asset.clips[0];
    tree.nodes[0].clip = &foreign;
    assert(std::string_view(player.updateBlendTree(tree, runtime)) == "ANIMATION-BLEND-RIG");
    tree.nodes[0].clip = &asset.clips[0];
    tree.nodes[1].threshold = NAN;
    assert(!tree.valid() && player.updateBlendTree(tree, runtime));
    near(animation::transformPoint(player.modelPose()[0], {}).y, 2);
}

void mathContracts()
{
    const auto max = std::numeric_limits<float>::max();
    const auto tiny = std::numeric_limits<float>::denorm_min();
    core::Quat out{1, 2, 3, 4};
    for (const auto q :
        {core::Quat{0, 0, 0, 0}, core::Quat{NAN, 0, 0, 1}, core::Quat{0, INFINITY, 0, 1}}) {
        assert(!core::tryNormalize(q, out));
        assert(out.x == 1 && out.y == 2 && out.z == 3 && out.w == 4);
    }
    for (const auto size : {tiny, max}) {
        assert(core::tryNormalize({0, size, 0, size}, out));
        near(out.y, .70710678f);
        near(out.w, .70710678f);
    }
    near(core::lerpStable(-max, max, .5f), 0);
    assert(core::lerpStable(max, max, .75f) == max);
    assert(core::lerpStable(-max, max, 0) == -max);
    assert(core::lerpStable(-max, max, 1) == max);
}

void transformCompositionContracts()
{
    const auto reference = [](const animation::LocalTransform& local) {
        return animation::multiply(
            animation::multiply(animation::Mat4::translation(local.translation),
                animation::Mat4::rotation(local.rotation)),
            animation::Mat4::scale(local.scale));
    };
    const auto compare = [&](const animation::LocalTransform& local) {
        const auto expected = reference(local), actual = animation::toMatrix(local);
        for (unsigned i = 0; i < 16; ++i) {
            if (std::isnan(expected.m[i]))
                assert(std::isnan(actual.m[i]));
            else if (std::isinf(expected.m[i]))
                assert(expected.m[i] == actual.m[i]);
            else
                assert(std::abs(expected.m[i] - actual.m[i])
                    <= .000001f * std::max(1.f, std::abs(expected.m[i])));
        }
    };
    for (int sample = -400; sample <= 400; ++sample) {
        const auto t = sample / 37.f;
        // Non-unit quaternions, nonuniform, reflected and zero scale. These
        // also exercise the existing column-major animation boundary.
        animation::LocalTransform local{
            {t, -2 * t, 3 * t}, {std::sin(t), .3f, std::cos(t), .7f}, {t, -t / 3, 2 + t}};
        compare(local);
        local.rotation = {0, 0, 0, 0};
        compare(local);
    }
    for (float value : {NAN,
             INFINITY,
             -INFINITY,
             std::numeric_limits<float>::max(),
             std::numeric_limits<float>::denorm_min()}) {
        animation::LocalTransform local;
        local.translation.x = value;
        compare(local);
        local = {};
        local.scale.y = value;
        compare(local);
        local = {};
        local.rotation.z = value;
        compare(local);
    }
}

void samplingContracts()
{
    auto gltf = rotation();
    auto legacy = rotation(Mode::LegacyLinear);
    core::pmr::Vector<animation::JointTransform> pose(1);
    assert(animation::sampleClip(legacy, .25f, pose));
    near(pose[0].rotation.y, .31622777f);
    const auto before = core::defaultCpuAllocator().stats();
    for (int step = 0; step <= 100; ++step) {
        const auto t = step / 100.f;
        assert(animation::sampleClip(gltf, t, pose));
        near(pose[0].rotation.y, std::sin(t * std::acos(-1.f) / 2));
        near(pose[0].rotation.w, std::cos(t * std::acos(-1.f) / 2));
    }
    assert(before.allocationCount == core::defaultCpuAllocator().stats().allocationCount);
    assert(animation::sampleClip(gltf, -10, pose));
    near(pose[0].rotation.w, 1);
    assert(animation::sampleClip(gltf, 10, pose));
    near(pose[0].rotation.y, 1);

    auto& keys = gltf.channels[0].keyframes;
    // Equivalent signs and non-unit magnitudes take the same shortest arc.
    keys[0].transform.rotation = {0, 0, 0, 2};
    keys[1].transform.rotation = {0, -2, 0, -2};
    assert(animation::sampleClip(gltf, .5f, pose));
    near(pose[0].rotation.y, .38268343f);
    keys[1].transform.rotation = {0, 0, 0, -2};
    assert(animation::sampleClip(gltf, .5f, pose));
    near(std::abs(pose[0].rotation.w), 1);
    for (const auto magnitude :
        {std::numeric_limits<float>::denorm_min(), std::numeric_limits<float>::max()}) {
        keys[0].transform.rotation = {0, magnitude, 0, magnitude};
        keys[1].transform.rotation = keys[0].transform.rotation;
        assert(animation::sampleClip(gltf, 0, pose));
        near(pose[0].rotation.y, .70710678f);
        assert(animation::sampleClip(gltf, .5f, pose));
        near(pose[0].rotation.y, .70710678f);
    }
    gltf = rotation();
    auto translation = gltf.channels[0];
    translation.targetPath = "translation";
    translation.keyframes[0].transform.translation = {-8, 2, 4};
    translation.keyframes[1].transform.translation = {8, 6, 12};
    gltf.channels.push_back(translation);
    auto scale = translation;
    scale.targetPath = "scale";
    scale.keyframes[0].transform.scale = {1, 2, 3};
    scale.keyframes[1].transform.scale = {3, 6, 9};
    gltf.channels.push_back(scale);
    assert(animation::sampleClip(gltf, .25f, pose));
    near(pose[0].translation.x, -4);
    near(pose[0].translation.y, 3);
    near(pose[0].translation.z, 6);
    near(pose[0].scale.x, 1.5f);
    near(pose[0].scale.y, 3);
    near(pose[0].scale.z, 4.5f);
    near(pose[0].rotation.y, .38268343f);

    animation::AnimationStateMachine machine;
    assert(machine.play(gltf));
    machine.advance(.25f);
    near(machine.blendedPose()[0].rotation.y, .38268343f);
    auto invalid = gltf;
    invalid.channels.back().interpolation = static_cast<Mode>(255);
    assert(!machine.play(invalid) && !machine.transitionTo(invalid, 1));
    near(machine.currentTimeSeconds(), .25f);
    assert(machine.currentStateName() == gltf.name);
}

void failureContracts()
{
    auto base = rotation();
    core::pmr::Vector<animation::JointTransform> pose(1);
    pose[0].translation = {7, 8, 9};
    pose[0].rotation = {1, 2, 3, 4};
    auto fails = [&](const animation::AnimationClip& clip, const char* diagnostic) {
        assert(core::StringView(animation::validateClipSampling(clip)) == diagnostic);
        assert(!animation::sampleClip(clip, .5f, pose));
        assert(pose[0].translation.x == 7 && pose[0].rotation.w == 4);
    };
    auto invalid = base;
    invalid.channels[0].interpolation = static_cast<Mode>(255);
    fails(invalid, "ANIMATION-INTERPOLATION-UNKNOWN");
    for (const auto duration : {-1.f, float(INFINITY), float(NAN)}) {
        invalid = base;
        invalid.durationSeconds = duration;
        fails(invalid, "ANIMATION-GLTF-LINEAR-DURATION");
    }
    invalid = base;
    invalid.channels[0].targetPath = "weights";
    fails(invalid, "ANIMATION-GLTF-LINEAR-TARGET");
    invalid = base;
    invalid.channels[0].keyframes.clear();
    fails(invalid, "ANIMATION-GLTF-LINEAR-KEYFRAMES");
    for (const auto time : {-1.f, 0.f, 2.f, float(INFINITY), float(NAN)}) {
        invalid = base;
        invalid.channels[0].keyframes[1].timeSeconds = time;
        fails(invalid, "ANIMATION-GLTF-LINEAR-TIME");
    }
    for (const auto q : {animation::Quat{0, 0, 0, 0},
             animation::Quat{NAN, 0, 0, 1},
             animation::Quat{0, INFINITY, 0, 1}}) {
        invalid = base;
        invalid.channels[0].keyframes[1].transform.rotation = q;
        fails(invalid, "ANIMATION-GLTF-LINEAR-VALUE");
    }
    invalid = base;
    invalid.channels[0].targetPath = "translation";
    invalid.channels[0].keyframes[1].transform.translation.x = NAN;
    fails(invalid, "ANIMATION-GLTF-LINEAR-VALUE");
    for (const auto time : {float(NAN), float(INFINITY)})
        assert(!animation::sampleClip(base, time, pose) && pose[0].rotation.w == 4);
    // A late legacy out-of-range channel must not leave earlier glTF writes.
    invalid = base;
    invalid.channels.push_back(rotation(Mode::LegacyLinear).channels[0]);
    invalid.channels.back().jointIndex = 2;
    assert(!animation::sampleClip(invalid, .25f, pose) && pose[0].rotation.w == 4);
    invalid.channels[0].jointIndex = 2;
    assert(!animation::sampleClip(invalid, .25f, pose) && pose[0].rotation.w == 4);
}

void preparedSamplingContracts()
{
    const auto identical = [](const auto& a, const auto& b) {
        assert(a.size() == b.size());
        for (std::size_t i = 0; i < a.size(); ++i) {
            assert(a[i].translation.x == b[i].translation.x
                && a[i].translation.y == b[i].translation.y
                && a[i].translation.z == b[i].translation.z && a[i].rotation.x == b[i].rotation.x
                && a[i].rotation.y == b[i].rotation.y && a[i].rotation.z == b[i].rotation.z
                && a[i].rotation.w == b[i].rotation.w && a[i].scale.x == b[i].scale.x
                && a[i].scale.y == b[i].scale.y && a[i].scale.z == b[i].scale.z);
        }
    };
    for (auto mode : {Mode::LegacyLinear, Mode::GltfLinear}) {
        auto source = rotation(mode);
        auto& channel = source.channels[0];
        channel.keyframes.clear();
        source.durationSeconds = 4;
        for (unsigned key = 0; key <= 256; ++key) {
            const auto time = key / 64.f;
            animation::JointKeyframe frame;
            frame.timeSeconds = time;
            frame.transform.rotation = {0, std::sin(time), 0, std::cos(time)};
            channel.keyframes.push_back(frame);
        }
        auto translation = channel;
        translation.targetPath = "translation";
        for (auto& key : translation.keyframes)
            key.transform.translation = {key.timeSeconds, -key.timeSeconds, 8};
        source.channels.push_back(translation);
        auto scale = translation;
        scale.targetPath = "scale";
        source.channels.push_back(scale);
        for (unsigned variant = 0; variant < (mode == Mode::LegacyLinear ? 5u : 1u); ++variant) {
            auto version = source;
            auto& keys = version.channels[0].keyframes;
            if (variant == 1)
                keys[128].timeSeconds = keys[127].timeSeconds;
            else if (variant == 2)
                std::swap(keys[100], keys[130]);
            else if (variant == 3)
                keys[100].timeSeconds = NAN;
            else if (variant == 4)
                keys.clear();
            auto owner = core::makeShared<const animation::AnimationClip>(version);
            std::weak_ptr<const animation::AnimationClip> retained = owner;
            animation::PreparedClipSampler sampler(owner);
            owner.reset();
            assert(!retained.expired());
            core::pmr::Vector<animation::JointTransform> reference(1), prepared(1);
            const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
            // Both seek directions, exact keys, endpoints and clamping.
            for (int step = 1100; step >= -100; --step) {
                const auto t = step / 256.f;
                assert(animation::sampleClip(version, t, reference));
                assert(sampler.sample(t, prepared));
                identical(reference, prepared);
            }
            assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
            core::pmr::Vector<animation::JointTransform> empty;
            assert(!sampler.sample(.5f, empty) && empty.empty());
            if (mode == Mode::GltfLinear) {
                const auto previous = prepared;
                assert(!sampler.sample(NAN, prepared) && !sampler.sample(INFINITY, prepared));
                identical(previous, prepared);
            }
        }
    }
    auto rejected = [](core::SharedPtr<const animation::AnimationClip> clip, const char* id) {
        try {
            animation::PreparedClipSampler invalid(std::move(clip));
            assert(false);
        } catch (const core::DiagnosticError& error) {
            assert(core::StringView(error.what()) == id);
        }
    };
    rejected({}, "ANIMATION-SAMPLER-CLIP-REQUIRED");
    auto corrupt = rotation();
    corrupt.channels[0].keyframes[1].timeSeconds = 0;
    rejected(
        core::makeShared<const animation::AnimationClip>(corrupt), "ANIMATION-GLTF-LINEAR-TIME");
    corrupt = rotation();
    corrupt.channels[0].interpolation = static_cast<Mode>(255);
    rejected(core::makeShared<const animation::AnimationClip>(corrupt),
        "ANIMATION-INTERPOLATION-UNKNOWN");
    auto legacy = rotation(Mode::LegacyLinear);
    legacy.channels[0].jointIndex = UINT32_MAX;
    animation::PreparedClipSampler overflow(
        core::makeShared<const animation::AnimationClip>(legacy));
    core::pmr::Vector<animation::JointTransform> pose(1);
    assert(!overflow.sample(.5f, pose));
    legacy.channels[0].targetPath = "ignored";
    animation::PreparedClipSampler ignored(
        core::makeShared<const animation::AnimationClip>(legacy));
    assert(ignored.sample(.5f, pose));
}

void preparedPlayerContracts()
{
    const auto identical = [](const animation::SkinnedMeshPlayer& a,
                               const animation::SkinnedMeshPlayer& b) {
        assert(a.localPose().size() == b.localPose().size());
        for (std::size_t i = 0; i < a.localPose().size(); ++i) {
            const auto& x = a.localPose()[i];
            const auto& y = b.localPose()[i];
            assert(x.translation.x == y.translation.x && x.translation.y == y.translation.y
                && x.translation.z == y.translation.z && x.rotation.x == y.rotation.x
                && x.rotation.y == y.rotation.y && x.rotation.z == y.rotation.z
                && x.rotation.w == y.rotation.w && x.scale.x == y.scale.x && x.scale.y == y.scale.y
                && x.scale.z == y.scale.z);
            assert(a.modelPose()[i].m == b.modelPose()[i].m);
            assert(a.skinMatrices()[i].m == b.skinMatrices()[i].m);
        }
    };
    for (const auto mode : {Mode::LegacyLinear, Mode::GltfLinear}) {
        auto source = makeRuntimeAsset(mode);
        source.bindPose[0].translation = {0, 2, 0};
        for (unsigned i = 1; i < 4; ++i) {
            animation::Joint joint;
            joint.name = text(i == 1 ? "knee" : i == 2 ? "ankle" : "foot");
            joint.parentIndex = i - 1;
            source.skeleton.joints.push_back(joint);
            animation::LocalTransform local;
            local.translation = {0, i == 3 ? 0.f : -1.f, .1f};
            source.bindPose.push_back(local);
        }
        for (auto& clip : source.clips) {
            auto& channel = clip.channels.front();
            channel.targetPath = "rotation";
            channel.keyframes.clear();
            for (unsigned i = 0; i <= 128; ++i) {
                animation::JointKeyframe key;
                key.timeSeconds = i / 128.f;
                key.transform.rotation = {
                    0, std::sin(key.timeSeconds), 0, std::cos(key.timeSeconds)};
                channel.keyframes.push_back(key);
            }
        }
        for (unsigned variant = 0; variant < (mode == Mode::LegacyLinear ? 3u : 1u); ++variant) {
            auto value = source;
            if (variant == 1)
                value.clips[0].channels[0].keyframes[50].timeSeconds = 49 / 128.f;
            if (variant == 2)
                std::swap(value.clips[0].channels[0].keyframes[50],
                    value.clips[0].channels[0].keyframes[60]);
            auto owner = core::makeShared<const assets::AnimatedMeshAsset>(std::move(value));
            animation::PreparedClipSampler sampler(
                core::SharedPtr<const animation::AnimationClip>(owner, &owner->clips[0]));
            animation::SkinnedMeshPlayer reference(*owner), prepared(*owner);
            assert(reference.valid() && prepared.valid());
            for (unsigned corrections = 0; corrections < 3; ++corrections) {
                if (corrections == 1)
                    for (auto* player : {&reference, &prepared})
                        player->setJointRotationAdditive(1, 1, 0, 0, .2f);
                unsigned groundSamples = 0;
                if (corrections == 2) {
                    animation::FootIKGroundQuery ground;
                    ground.ctx = &groundSamples;
                    ground.sampleHeight = [](void* context, float, float) {
                        ++*static_cast<unsigned*>(context);
                        return .2f;
                    };
                    for (auto* player : {&reference, &prepared}) {
                        player->setFootIK({0, 1, 2, 3}, {}, ground);
                        player->setFootContactWeights(1, 0);
                        player->setRootWorldPos({.1f, 0, .3f});
                    }
                }
                const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
                for (int step = -32; step <= 288; ++step) {
                    const auto t = step / 128.f;
                    assert(reference.update(owner->clips[0].name, t));
                    assert(prepared.update(sampler, t));
                    identical(reference, prepared);
                    assert(reference.updateLooping(owner->clips[0].name, t));
                    assert(prepared.updateLooping(sampler, t));
                    identical(reference, prepared);
                }
                assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
                if (corrections == 2)
                    assert(groundSamples > 0);
            }
            auto foreign = core::makeShared<const assets::AnimatedMeshAsset>(*owner);
            animation::PreparedClipSampler wrongVersion(
                core::SharedPtr<const animation::AnimationClip>(foreign, &foreign->clips[0]));
            assert(!prepared.update(wrongVersion, .25f));
            assert(!prepared.updateLooping(wrongVersion, -.25f));
            identical(reference, prepared);
            for (auto time : {float(NAN), float(INFINITY)}) {
                assert(!prepared.updateLooping(sampler, time));
                if (mode == Mode::GltfLinear)
                    assert(!prepared.update(sampler, time));
            }
        }
    }
}

void retargetContracts()
{
    const auto asset = makeRuntimeAsset();
    assets::AvatarAsset avatar;
    avatar.kind = assets::AvatarKind::Generic;
    auto retarget = [&](animation::AnimationClip clip) {
        return assets::retargetClipToSkeleton(std::move(clip),
            asset.skeleton,
            asset.bindPose,
            asset.skeleton,
            asset.bindPose,
            avatar);
    };
    for (const auto mode : {Mode::LegacyLinear, Mode::GltfLinear}) {
        auto result = retarget(rotation(mode));
        assert(!result.channels.empty());
        for (const auto& channel : result.channels)
            assert(channel.interpolation == mode);
        core::pmr::Vector<animation::JointTransform> pose(1);
        assert(animation::sampleClip(result, .25f, pose));
        near(pose[0].rotation.y, mode == Mode::GltfLinear ? .38268343f : .31622777f);
    }
    auto expectDiagnostic = [&](animation::AnimationClip clip, const char* diagnostic) {
        bool rejected = false;
        try {
            retarget(std::move(clip));
        } catch (const core::DiagnosticError& error) {
            rejected = core::StringView(error.what()) == diagnostic;
        }
        assert(rejected);
    };
    auto invalid = rotation();
    invalid.channels[0].interpolation = static_cast<Mode>(255);
    expectDiagnostic(invalid, "ANIMATION-INTERPOLATION-UNKNOWN");
    invalid = rotation();
    invalid.channels[0].jointIndex = 2;
    expectDiagnostic(invalid, "ANIMATION-RETARGET-JOINT");
    // Humanoid retargeting bakes multiple inputs into one output channel.
    avatar.kind = assets::AvatarKind::Humanoid;
    assets::HumanBoneMapping hips;
    hips.sourceBoneName = "root";
    hips.boneName = "root";
    hips.humanName = "Hips";
    avatar.humanDescription.humanBones.push_back(hips);
    assets::HumanSkeletonNode root;
    root.name = "root";
    avatar.humanDescription.skeletonNodes.push_back(root);
    for (const auto mode : {Mode::LegacyLinear, Mode::GltfLinear}) {
        const auto baked = retarget(rotation(mode));
        assert(!baked.channels.empty());
        for (const auto& channel : baked.channels)
            assert(channel.interpolation == mode);
        core::pmr::Vector<animation::JointTransform> pose(1);
        assert(animation::sampleClip(baked, .25f, pose));
        near(pose[0].rotation.y, mode == Mode::GltfLinear ? .38268343f : .31622777f);
    }
    invalid = rotation();
    invalid.channels.push_back(rotation(Mode::LegacyLinear).channels[0]);
    expectDiagnostic(invalid, "ANIMATION-RETARGET-MIXED-INTERPOLATION");
}

void packageContracts(const std::filesystem::path& root)
{
    auto asset = makeRuntimeAsset(Mode::GltfLinear);
    const auto controller = makeController();
    const auto written = resource::writePrefabRuntimePayload(describe(root, asset, controller));
    assert(written.success);
    auto bytes = core::readBinaryFile(root / "blobs/prefab-runtime.arpa.bin", 65536);
    assert(bytes.success && bytes.bytes[4] == 5);
    auto metadata = written.resource;
    const core::PoolHandle mount{&asset, 0, 1};
    const resource::ResourceFileOrigin origin{core::io::FilePathScope::MountedResource, mount};
    auto decode = [&](const core::pmr::Vector<std::uint8_t>& blob) {
        // Re-sign the envelope so malformed wire tests reach the decoder.
        std::uint32_t hash = 2166136261u;
        for (auto byte : blob) {
            hash ^= byte;
            hash *= 16777619u;
        }
        metadata.blobHash = static_cast<int>(hash);
        metadata.blobByteSize = static_cast<int>(blob.size());
        auto entry = makeEntry(kRuntimePayloadId,
            "PrefabRuntimePayloadResource",
            "runtime",
            "resources/runtime-payload.arpres.yaml",
            {},
            metadata);
        resource::ResourceSourceSet sources;
        resource::ResourceSourceBuffer source;
        source.path = "snapshot/blobs/prefab-runtime.arpa.bin";
        source.pathScope = origin.pathScope;
        source.mount = mount;
        source.bytes = blob;
        assert(sources.add(std::move(source)));
        resource::AssetPackageSourceContext context{{{}, &sources, true, 65536}, origin};
        return resource::PrefabRuntimePayloadSourceReader().readSources(entry, "snapshot", context);
    };
    const auto result = decode(bytes.bytes);
    assert(result.success && result.hasCompleteControllerData);
    assert(
        result.controllerAsset.states.size() == 2 && result.controllerAsset.parameters.size() == 1);
    assert(result.controllerAsset.transitions[0].conditions[0].parameter == "moving");
    core::pmr::Vector<animation::JointTransform> pose(1);
    assert(result.asset.clips[0].channels[0].interpolation == Mode::GltfLinear);
    assert(animation::sampleClip(result.asset.clips[0], .25f, pose));
    near(pose[0].rotation.y, .38268343f);

    for (auto& clip : asset.clips)
        for (auto& channel : clip.channels)
            channel.interpolation = Mode::LegacyLinear;
    assert(resource::writePrefabRuntimePayload(describe(root, asset, controller)).success);
    auto legacy = core::readBinaryFile(root / "blobs/prefab-runtime.arpa.bin", 65536);
    assert(legacy.success && legacy.bytes.size() == bytes.bytes.size());
    unsigned differences = 0;
    for (std::size_t i = 0; i < bytes.bytes.size(); ++i) {
        if (bytes.bytes[i] == legacy.bytes[i])
            continue;
        ++differences;
        assert(bytes.bytes[i] == 1 && legacy.bytes[i] == 0);
        auto malformed = bytes.bytes;
        malformed[i] = 255;
        const auto unknown = decode(malformed);
        assert(!unknown.success && unknown.diagnostics == "ANIMATION-INTERPOLATION-UNKNOWN");
        malformed.resize(i);
        assert(!decode(malformed).success);
    }
    assert(differences == asset.clips.size());
    for (unsigned version : {0u, 6u, 255u}) {
        auto malformed = bytes.bytes;
        malformed[4] = static_cast<std::uint8_t>(version);
        assert(!decode(malformed).success);
    }
    // Invalid write preparation leaves the existing blob untouched.
    asset.clips[0].channels[0].interpolation = static_cast<Mode>(255);
    const auto invalidWrite =
        resource::writePrefabRuntimePayload(describe(root, asset, controller));
    assert(!invalidWrite.success && invalidWrite.diagnostics == "ANIMATION-INTERPOLATION-UNKNOWN");
    assert(
        core::readBinaryFile(root / "blobs/prefab-runtime.arpa.bin", 65536).bytes == legacy.bytes);
}

void legacyFixture(const std::filesystem::path& root)
{
    const auto loaded = resource::loadPrefabRuntimePayloadFromPackage(root, text("prefab/runtime"));
    if (!loaded.success)
        std::fprintf(stderr, "%s\n", loaded.diagnostics.c_str());
    assert(loaded.success && loaded.hasCompleteControllerData);
    assert(
        loaded.controllerAsset.states.size() == 2 && loaded.controllerAsset.parameters.size() == 1);
    assert(loaded.controllerAsset.transitions[0].conditions[0].parameter == "moving");
    for (const auto& clip : loaded.asset.clips)
        for (const auto& channel : clip.channels)
            assert(channel.interpolation == Mode::LegacyLinear);
}
} // namespace

int main(int argc, char** argv)
{
    resource::registerPrefabAssetReflection();
    assert(argc >= 2);
    const auto legacy = std::filesystem::u8path(argv[1]);
    const auto temporary = std::filesystem::path(
        argc > 2 ? "animation-interpolation-smoke-output" : "animation-interpolation-output");
    mathContracts();
    transformCompositionContracts();
    samplingContracts();
    failureContracts();
    preparedSamplingContracts();
    preparedPlayerContracts();
    retargetContracts();
    legacyFixture(legacy);
    packageContracts(temporary);
    const auto before = core::defaultCpuAllocator().stats();
    const int cycles = argc > 2 ? 20 : 1;
    for (int i = 0; i < cycles; ++i) {
        skinnedBlendContracts();
        samplingContracts();
        failureContracts();
        retargetContracts();
        packageContracts(temporary);
        legacyFixture(legacy);
    }
    const auto after = core::defaultCpuAllocator().stats();
    assert(before.liveBytes == after.liveBytes);
    assert(before.allocationCount - before.deallocationCount
        == after.allocationCount - after.deallocationCount);
    std::filesystem::remove_all(temporary);
    std::printf("interpolation: %d ordinary cycles, core bytes %llu -> %llu, live %llu -> %llu\n",
        cycles,
        (unsigned long long)before.liveBytes,
        (unsigned long long)after.liveBytes,
        (unsigned long long)(before.allocationCount - before.deallocationCount),
        (unsigned long long)(after.allocationCount - after.deallocationCount));
}
