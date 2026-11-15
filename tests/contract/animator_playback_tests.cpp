#include "animation/animator_playback.h"
#include "animation/animator_playback_asset.h"
#include "tests/fixtures/prefab_runtime_package_fixture.h"

#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

namespace {
using namespace arp;
using namespace animation;
namespace fixture = tests::prefab_runtime_package_fixture;

void near(float value, float expected)
{
    assert(std::isfinite(value) && std::abs(value - expected) < .00001f);
}

void independentEvaluation()
{
    auto asset = fixture::makeRuntimeAsset();
    asset.clips[0].channels[0].keyframes.back().transform.translation.x = 4;
    asset.clips[1].channels[0].keyframes.back().transform.translation.x = 8;
    auto controller = fixture::makeController();
    AnimatorPlayback playback(&asset, &controller);
    const core::pmr::String empty, idle("idle"), run("run"), unknown("unknown");
    assert(playback.evaluate(empty, empty, .25f) == AnimatorPlaybackStatus::Success);
    assert(playback.stateName() == "idle" && playback.clipName() == "idle");
    near(playback.clipTimeSeconds(), .25f);
    const auto original = playback.player()->skinMatrices()[0];
    near(transformPoint(original, {}).x, 1);
    // The owner deliberately supplies no simulation progress while display
    // work continues. Playback has no wall clock and cannot advance itself.
    for (unsigned frame = 0; frame < 30; ++frame) {
        assert(playback.evaluate(empty, empty, 0) == AnimatorPlaybackStatus::Success);
        assert(playback.player()->skinMatrices()[0].m == original.m);
        near(playback.clipTimeSeconds(), .25f);
    }
    assert(playback.evaluate(empty, empty, .25f) == AnimatorPlaybackStatus::Success);
    near(transformPoint(playback.player()->skinMatrices()[0], {}).x, 2);
    assert(playback.evaluate(run, idle, .1f) == AnimatorPlaybackStatus::Success);
    assert(playback.stateName() == "run" && playback.clipName() == "run");
    near(playback.clipTimeSeconds(), .15f);
    near(transformPoint(playback.player()->skinMatrices()[0], {}).x, 1.2f);
    const auto accepted = playback.player()->skinMatrices()[0];
    assert(playback.evaluate(unknown, idle, 1) == AnimatorPlaybackStatus::UnknownState);
    near(playback.clipTimeSeconds(), .15f);
    assert(playback.player()->skinMatrices()[0].m == accepted.m);
    for (float delta : {std::numeric_limits<float>::quiet_NaN(),
             std::numeric_limits<float>::infinity(),
             -std::numeric_limits<float>::infinity()}) {
        assert(playback.evaluate(idle, empty, delta) == AnimatorPlaybackStatus::InvalidClock);
        assert(
            playback.stateName() == "run" && playback.player()->skinMatrices()[0].m == accepted.m);
        near(playback.clipTimeSeconds(), .15f);
    }
    assert(playback.evaluate(empty, run, -1) == AnimatorPlaybackStatus::Success);
    near(playback.clipTimeSeconds(), .15f);
    assert(playback.evaluate(empty, idle, 0) == AnimatorPlaybackStatus::Success);
    assert(playback.stateName() == "idle");
    near(playback.clipTimeSeconds(), 0);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned frame = 0; frame < 60; ++frame) {
        assert(playback.evaluate(frame % 2 ? run : idle, empty, .05f)
            == AnimatorPlaybackStatus::Success);
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
}

void candidatePlaybackState()
{
    auto asset = fixture::makeRuntimeAsset();
    asset.clips[0].channels[0].keyframes.back().transform.translation.x = 4;
    asset.clips[1].channels[0].keyframes.back().transform.translation.x = 8;
    auto controller = fixture::makeController();
    auto controllerCopy = controller;
    AnimatorPlayback accepted(&asset, &controller), candidate(&asset, &controller);
    AnimatorPlayback wrongAsset(nullptr, &controller), wrongController(&asset, &controllerCopy);
    assert(accepted.evaluate({}, {}, .25f) == AnimatorPlaybackStatus::Success);
    assert(!wrongAsset.copyStateFrom(accepted) && !wrongController.copyStateFrom(accepted));
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned attempt = 0; attempt < 30; ++attempt) {
        assert(candidate.copyStateFrom(accepted));
        assert(candidate.hasPose() && candidate.stateName() == accepted.stateName());
        assert(candidate.evaluate({}, {}, .25f) == AnimatorPlaybackStatus::Success);
        near(candidate.clipTimeSeconds(), .5f);
        near(transformPoint(candidate.player()->skinMatrices()[0], {}).x, 2);
        near(accepted.clipTimeSeconds(), .25f);
        near(transformPoint(accepted.player()->skinMatrices()[0], {}).x, 1);
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(accepted.copyStateFrom(candidate));
    near(accepted.clipTimeSeconds(), .5f);
    assert(accepted.evaluate({}, {}, .1f) == AnimatorPlaybackStatus::Success);
    near(accepted.clipTimeSeconds(), .6f);

    AnimatorControllerRuntime live(controller), staging(controller), wrong(controllerCopy);
    const core::pmr::String moving("moving");
    assert(!wrong.copyStateFrom(live));
    assert(live.setBool(moving, true));
    live.advance(.05f); // Active transition and parameter values must survive.
    const auto stateAllocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(staging.copyStateFrom(live));
    assert(staging.findBool(moving) && staging.currentStateName() == live.currentStateName());
    assert(staging.nextStateName() == live.nextStateName());
    near(staging.transitionProgress(), live.transitionProgress());
    staging.advance(.05f);
    assert(staging.transitionProgress() > live.transitionProgress());
    assert(live.copyStateFrom(staging));
    near(live.clipTimeSeconds(), staging.clipTimeSeconds());
    assert(core::defaultCpuAllocator().stats().allocationCount == stateAllocations);
}

void immutablePlaybackInputs()
{
    const AnimatorPlaybackAssetDesc desc{
        1, 3, 3, 4, 4, 4, 64, 4096, 65536, core::makeShared<core::CpuMemoryQuota>(65536)};
    core::SharedPtr<const AnimatorPlaybackAsset> inputs;
    {
        auto mesh = fixture::makeRuntimeAsset();
        auto controller = fixture::makeController();
        const core::pmr::String longName(80, 'x');
        mesh.skeleton.joints[0].name = longName;
        mesh.clips[0].channels[0].jointName = longName;
        mesh.clips[0].channels[0].keyframes.back().transform.translation.x = 4;
        mesh.clips[0].events.push_back({longName, .5f});
        controller.name = longName;
        controller.parameters[0].name = longName;
        controller.transitions[0].conditions[0].parameter = longName;
        // Captured nested storage may not inherit an external PMR default.
        auto* previous = std::pmr::set_default_resource(std::pmr::null_memory_resource());
        const auto* issue = AnimatorPlaybackAsset::capture(mesh, controller, desc, inputs);
        std::pmr::set_default_resource(previous);
        assert(!issue && inputs && desc.quota->liveBytes() > 0);
        const auto& captured = inputs->mesh();
        assert(captured.clips[0].channels[0].keyframes.data()
            != mesh.clips[0].channels[0].keyframes.data());
        assert(captured.skeleton.joints[0].name.get_allocator().resource()
            == &core::defaultCpuMemoryResource());
        assert(captured.clips[0].events[0].name == longName);
        assert(inputs->controller().transitions[0].conditions[0].parameter == longName);
        for (const void* allocation : {static_cast<const void*>(captured.clips.data()),
                 static_cast<const void*>(captured.clips[0].channels.data()),
                 static_cast<const void*>(captured.clips[0].channels[0].keyframes.data()),
                 static_cast<const void*>(captured.skeleton.joints[0].name.data()),
                 static_cast<const void*>(inputs->controller().transitions[0].conditions.data())}) {
            const auto charge = core::inspectCpuAllocationCharge(allocation);
            assert(charge.found && charge.quota == desc.quota.get());
        }
        const auto accepted = inputs;
        auto invalid = desc;
        invalid.maxNestedEntries = 1;
        assert(core::StringView(AnimatorPlaybackAsset::capture(mesh, controller, invalid, inputs))
            == "ANIMATOR-ASSET-NESTED-BUDGET");
        invalid = desc;
        invalid.maxTextBytes = 1;
        assert(core::StringView(AnimatorPlaybackAsset::capture(mesh, controller, invalid, inputs))
            == "ANIMATOR-ASSET-NESTED-BUDGET");
        invalid = desc;
        invalid.maxCpuBytes = sizeof(AnimatorPlaybackAsset);
        invalid.quota = core::makeShared<core::CpuMemoryQuota>(invalid.maxCpuBytes);
        assert(core::StringView(AnimatorPlaybackAsset::capture(mesh, controller, invalid, inputs))
            == "ANIMATOR-ASSET-CPU-BUDGET");
        assert(invalid.quota->liveBytes() == 0 && inputs == accepted);
        invalid = desc;
        invalid.maxVertices = 2;
        assert(core::StringView(AnimatorPlaybackAsset::capture(mesh, controller, invalid, inputs))
            == "ANIMATOR-ASSET-CAPACITY");
        mesh.clips[0].channels[0].keyframes.back().transform.translation.x = 99;
        controller.states[0].speed = 99;
    }
    AnimatorPlayback playback(&inputs->mesh(), &inputs->controller());
    assert(playback.evaluate({}, {}, .25f) == AnimatorPlaybackStatus::Success);
    near(transformPoint(playback.player()->skinMatrices()[0], {}).x, 1);
}

void invalidInputs()
{
    auto asset = fixture::makeRuntimeAsset();
    auto controller = fixture::makeController();
    const core::pmr::String empty, idle("idle");
    AnimatorPlayback noAsset(nullptr, &controller), noController(&asset, nullptr);
    assert(noAsset.evaluate(empty, empty, 0) == AnimatorPlaybackStatus::MissingAsset);
    assert(noController.evaluate(empty, empty, 0) == AnimatorPlaybackStatus::MissingController);
    assert(!noAsset.player() && !noAsset.hasPose() && noAsset.stateName().empty());
    assert(noController.clipName().empty());
    auto invalid = asset;
    invalid.skinnedVertices.clear();
    AnimatorPlayback noSkin(&invalid, &controller);
    assert(noSkin.evaluate(empty, empty, 0) == AnimatorPlaybackStatus::InvalidSkinnedMesh);
    controller.defaultStateName.clear();
    AnimatorPlayback noDefault(&asset, &controller);
    assert(noDefault.evaluate(empty, empty, 0) == AnimatorPlaybackStatus::MissingState);
    assert(noDefault.evaluate(empty, idle, 0) == AnimatorPlaybackStatus::Success);
    controller.states[0].clipName.clear();
    AnimatorPlayback noClip(&asset, &controller);
    assert(noClip.evaluate(idle, empty, 0) == AnimatorPlaybackStatus::MissingClip);
}

void preparedSkeletonBuffers()
{
    auto source = fixture::makeRuntimeAsset();
    auto& skeleton = source.skeleton;
    Joint child;
    child.parentIndex = 0;
    child.inverseBindMatrix = Mat4::translation({-1, 2, 0});
    skeleton.joints.push_back(child);
    core::pmr::Vector<LocalTransform> local(2);
    local[0].translation = {1, 2, 3};
    local[0].rotation = {0, 0, std::sin(.25f), std::cos(.25f)};
    local[0].scale = {-2, .5f, 1};
    local[1].translation = {-2, 4, 1};
    core::pmr::Vector<Mat4> model(2), skin(2);
    const auto expectedModel = buildModelPose(skeleton, local);
    const auto expectedSkin = buildSkinMatrices(skeleton, expectedModel);
    const auto childOrigin = transformPoint(expectedModel[1], {});
    const auto skinnedOrigin = transformPoint(expectedSkin[1], {});
    near(childOrigin.x, 1 + 4 * std::cos(.5f) - 2 * std::sin(.5f));
    near(childOrigin.y, 2 + 4 * std::sin(.5f) + 2 * std::cos(.5f));
    near(childOrigin.z, 4);
    near(skinnedOrigin.x, 1 + 6 * std::cos(.5f) - 3 * std::sin(.5f));
    near(skinnedOrigin.y, 2 + 6 * std::sin(.5f) + 3 * std::cos(.5f));
    near(skinnedOrigin.z, 4);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned frame = 0; frame < 30; ++frame) {
        assert(buildModelPose(skeleton, local, model));
        assert(buildSkinMatrices(skeleton, model, skin));
        for (unsigned joint = 0; joint < 2; ++joint) {
            assert(model[joint].m == expectedModel[joint].m);
            assert(skin[joint].m == expectedSkin[joint].m);
        }
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    local.pop_back();
    assert(!buildModelPose(skeleton, local, model));
    assert(model[1].m == expectedModel[1].m);
    skeleton.joints[1].parentIndex = 1;
    assert(!buildSkinMatrices(skeleton, model, skin));
    assert(skin[1].m == expectedSkin[1].m);
}
} // namespace

int main(int argc, char** argv)
{
    const bool smoke = argc == 2 && core::StringView(argv[1]) == "--smoke";
    independentEvaluation();
    invalidInputs();
    preparedSkeletonBuffers();
    candidatePlaybackState();
    immutablePlaybackInputs();
    const auto baseline = core::defaultCpuAllocator().stats().liveBytes;
    for (unsigned cycle = 0; cycle < (smoke ? 30u : 1u); ++cycle) {
        independentEvaluation();
        invalidInputs();
        assert(core::defaultCpuAllocator().stats().liveBytes == baseline);
    }
    std::cout << "AnimatorPlayback: independent poses, state selection, frozen clock, resume, "
                 "diagnostics and allocation stability passed\n";
}
