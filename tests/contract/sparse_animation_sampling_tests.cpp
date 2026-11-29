#include "animation/animation.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace arp;

void check(bool value, const char* message)
{
    if (!value)
        throw std::runtime_error(message);
}

// Animation-only fixture: no renderer or GPU object is needed to prove the
// compact CPU sampler. Bind data deliberately differs from default TRS.
struct Fixture {
    animation::AnimationClip clip;
    core::pmr::Vector<animation::LocalTransform> bind{&core::defaultCpuMemoryResource()};

    Fixture()
    {
        clip.durationSeconds = 2;
        for (unsigned joint = 0; joint < 70; ++joint) {
            bind.push_back({{.1f * joint, -.2f, .3f}, {.1f, -.2f, .3f, 1}, {2, 3, 4}});
            for (unsigned path = 0; path < 3; ++path) {
                animation::AnimationChannel channel;
                channel.jointIndex = joint;
                channel.targetPath = path == 0 ? "translation" : path == 1 ? "rotation" : "scale";
                for (unsigned key = 0; key < 4; ++key) {
                    animation::JointKeyframe frame;
                    frame.timeSeconds = key == 2 ? .5f : key == 3 ? 2.f : .5f * key;
                    frame.transform = {{.1f * joint + key, -.2f * key, .3f},
                        {.1f * key, -.2f, .3f, key == 2 ? -1.f : 1.f},
                        {1.f + key, 2.f, 3.f}};
                    channel.keyframes.push_back(frame);
                }
                if (joint % 7 == 0)
                    channel.keyframes[1].timeSeconds = 1.5f;
                if (joint == 5)
                    channel.keyframes.clear();
                if (joint != 6)
                    clip.channels.push_back(channel);
            }
        }
        auto duplicate = clip.channels.front();
        duplicate.keyframes.front().transform.translation.x = 37;
        clip.channels.push_back(duplicate);
        // Unknown legacy paths must be ignored, including invalid joint IDs.
        duplicate.targetPath = "unrecognized-legacy-track";
        duplicate.jointIndex = UINT32_MAX;
        clip.channels.push_back(duplicate);
        duplicate.targetPath = "";
        duplicate.jointIndex = 4;
        clip.channels.push_back(duplicate);
    }
};

void same(const animation::JointTransform& a, const animation::JointTransform& b)
{
    const float x[]{a.translation.x,
        a.translation.y,
        a.translation.z,
        a.rotation.x,
        a.rotation.y,
        a.rotation.z,
        a.rotation.w,
        a.scale.x,
        a.scale.y,
        a.scale.z};
    const float y[]{b.translation.x,
        b.translation.y,
        b.translation.z,
        b.rotation.x,
        b.rotation.y,
        b.rotation.z,
        b.rotation.w,
        b.scale.x,
        b.scale.y,
        b.scale.z};
    for (unsigned i = 0; i < 10; ++i)
        check(x[i] == y[i], "Sparse sample differs from full existing sampler");
}

void compare(
    const animation::AnimationClip& input, const core::pmr::Vector<animation::LocalTransform>& bind)
{
    const auto owner = core::makeShared<const animation::AnimationClip>(input);
    animation::PreparedClipSampler sampler(owner);
    const std::array<std::uint32_t, 9> selected{69, 0, 5, 6, 19, 4, 69, 20, UINT32_MAX};
    core::pmr::Vector<animation::JointTransform> full{&core::defaultCpuMemoryResource()},
        preparedFull{&core::defaultCpuMemoryResource()}, compact{&core::defaultCpuMemoryResource()};
    for (const auto time : {-1.f, 0.f, .25f, .5f, .50001f, 1.f, 1.5f, 2.f, 3.f}) {
        full.clear();
        compact.clear();
        for (const auto& local : bind)
            full.push_back({local.translation, local.rotation, local.scale});
        for (const auto index : selected)
            compact.push_back(index == UINT32_MAX ? animation::JointTransform{} : full[index]);
        preparedFull = full;
        check(animation::sampleClip(input, time, full), "Full oracle rejected valid input");
        check(sampler.sample(time, preparedFull), "Prepared full sample rejected valid input");
        for (std::size_t i = 0; i < full.size(); ++i) {
            same(preparedFull[i], full[i]);
            animation::JointTransform joint{bind[i].translation, bind[i].rotation, bind[i].scale};
            check(sampler.sampleJoint(time, static_cast<std::uint32_t>(i), joint),
                "Single joint rejected");
            same(joint, full[i]);
        }
        check(sampler.sampleJoints(time, core::ArrayView<std::uint32_t>(selected), compact),
            "Sparse sample rejected valid input");
        for (std::size_t i = 0; i < selected.size(); ++i)
            same(compact[i],
                selected[i] == UINT32_MAX ? animation::JointTransform{} : full[selected[i]]);
    }
    auto before = compact;
    const auto allocationBefore = core::defaultCpuAllocator().stats();
    for (unsigned i = 0; i < 10000; ++i) {
        check(sampler.sampleJoints(.5f, core::ArrayView<std::uint32_t>(selected), compact),
            "Warm sparse sample failed");
        check(sampler.sample(.5f, preparedFull), "Warm full sample failed");
    }
    const auto allocationAfter = core::defaultCpuAllocator().stats();
    check(allocationBefore.allocationCount == allocationAfter.allocationCount,
        "Warm sparse/full sample allocated");
    const std::array<std::uint32_t, 1> wrong{0};
    before = compact;
    check(!sampler.sampleJoints(.5f, core::ArrayView<std::uint32_t>(wrong), compact),
        "Sparse shape mismatch accepted");
    for (std::size_t i = 0; i < before.size(); ++i)
        same(before[i], compact[i]);
    core::pmr::Vector<animation::JointTransform> empty{&core::defaultCpuMemoryResource()};
    check(sampler.sampleJoints(.5f, {}, empty), "Empty selected set rejected");
    check(!sampler.sample(.5f, compact), "Prepared full sample accepted undersized output");
    for (std::size_t i = 0; i < before.size(); ++i)
        same(before[i], compact[i]);
}
} // namespace

int main()
{
    try {
        Fixture fixture;
        compare(fixture.clip, fixture.bind);
        // glTF rotations use slerp and normalization. Build strictly increasing
        // keys rather than changing the legacy duplicate-time interpretation.
        auto gltf = fixture.clip;
        gltf.channels.erase(std::remove_if(gltf.channels.begin(),
                                gltf.channels.end(),
                                [](const auto& channel) {
                                    return channel.targetPath.empty()
                                        || channel.targetPath == "unrecognized-legacy-track";
                                }),
            gltf.channels.end());
        for (auto& channel : gltf.channels) {
            channel.interpolation = animation::ChannelInterpolation::GltfLinear;
            if (channel.keyframes.empty()) {
                animation::JointKeyframe key;
                channel.keyframes.push_back(key);
            }
            for (std::size_t i = 0; i < channel.keyframes.size(); ++i)
                channel.keyframes[i].timeSeconds = float(i) * .5f;
        }
        compare(gltf, fixture.bind);
        // The same missing joint can have different caller-owned bind values.
        // Compact indexing must not overwrite one request from another.
        animation::PreparedClipSampler legacy(
            core::makeShared<const animation::AnimationClip>(fixture.clip));
        const std::array<std::uint32_t, 2> missing{6, 6};
        core::pmr::Vector<animation::JointTransform> independent{&core::defaultCpuMemoryResource()};
        independent.push_back({{1, 2, 3}, {}, {2, 3, 4}});
        independent.push_back({{4, 5, 6}, {}, {5, 6, 7}});
        const auto independentBefore = independent;
        check(legacy.sampleJoints(.3f, core::ArrayView<std::uint32_t>(missing), independent),
            "Duplicate missing request rejected");
        same(independent[0], independentBefore[0]);
        same(independent[1], independentBefore[1]);
        const std::array<std::uint32_t, 2> aliases{0, 4};
        check(legacy.sampleJoints(0, core::ArrayView<std::uint32_t>(aliases), independent),
            "Legacy aliases rejected");
        check(independent[0].translation.x == 37 && independent[1].translation.x == 37,
            "Original final channel or empty-path translation semantics changed");
        animation::PreparedClipSampler sampler(
            core::makeShared<const animation::AnimationClip>(gltf));
        core::pmr::Vector<animation::JointTransform> output{&core::defaultCpuMemoryResource()};
        output.push_back({});
        const auto before = output;
        const std::array<std::uint32_t, 1> selected{0};
        check(!sampler.sampleJoints(std::numeric_limits<float>::quiet_NaN(),
                  core::ArrayView<std::uint32_t>(selected),
                  output),
            "Nonfinite glTF time accepted");
        same(output[0], before[0]);
        for (float time :
            {std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
            check(!sampler.sampleJoints(time, core::ArrayView<std::uint32_t>(selected), output),
                "Infinite glTF time accepted");
            same(output[0], before[0]);
        }
        animation::AnimationClip sparse;
        sparse.durationSeconds = 1;
        animation::AnimationChannel high;
        high.jointIndex = UINT32_MAX;
        high.keyframes.push_back({0, {{7, 8, 9}, {}, {1, 1, 1}}});
        sparse.channels.push_back(high);
        animation::PreparedClipSampler indexed(
            core::makeShared<const animation::AnimationClip>(sparse));
        const std::array<std::uint32_t, 1> highSelected{UINT32_MAX};
        check(indexed.sampleJoints(0, core::ArrayView<std::uint32_t>(highSelected), output)
                && output[0].translation.x == 7,
            "Sparse preparation allocated by max joint identity or truncated it");
        std::cout
            << "PASS sparse CPU legacy/glTF/original channel order/duplicates/missing/empty/huge identity; warm allocations=0\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
