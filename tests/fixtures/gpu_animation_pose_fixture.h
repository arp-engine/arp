#pragma once

#include "renderer/animation/gpu_animation_clip.h"

#include <cmath>
#include <stdexcept>

namespace arp::tests {
inline void animationCheck(bool value, const char* message)
{
    if (!value)
        throw std::runtime_error(message);
}

// Independent oracle: original CPU sampler + existing local lerp and hierarchy
// solver. Deliberately crosses a workgroup boundary and uses asymmetric TRS.
struct GpuAnimationPoseFixture {
    using Local = animation::LocalTransform;
    using Joint = animation::JointTransform;
    renderer::GpuAnimationPoseBudget budget{128, 32768, 64, 4u << 20, 16u << 20};
    animation::Skeleton skeleton;
    animation::AnimationClip clip;
    core::pmr::Vector<Local> bind{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<renderer::GpuAnimationJob> jobs{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<renderer::GpuAnimationLocal> history{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Local> historyCpu{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<renderer::GpuAnimationLocal> expectedLocal{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<renderer::GpuAnimationPalette> expectedPalette{
        &core::defaultCpuMemoryResource()};
    renderer::GpuAnimationBatch batch;

    GpuAnimationPoseFixture()
    {
        clip.name = "ExactLegacy";
        clip.durationSeconds = 2;
        for (unsigned i = 0; i < 70; ++i) {
            animation::Joint joint;
            joint.name = "joint";
            joint.parentIndex = i == 0 ? -1 : int((i - 1) / 3);
            joint.inverseBindMatrix = animation::toMatrix(
                {{-.03f * i, .01f * i, -.02f}, {.1f, -.2f, .05f, 1}, {1.1f, .8f, .9f}});
            skeleton.joints.push_back(joint);
            bind.push_back(
                {{.02f * i, .1f, -.03f * i}, {.05f, .1f, -.02f, 1}, {1.01f, .99f, 1.02f}});
            for (unsigned path = 0; path < 3; ++path) {
                animation::AnimationChannel channel;
                channel.jointIndex = i;
                channel.targetPath = path == 0 ? "translation" : path == 1 ? "rotation" : "scale";
                for (unsigned key = 0; key < 4; ++key) {
                    animation::JointKeyframe frame;
                    frame.timeSeconds = key == 2 ? .5f : key == 3 ? 2.f : .5f * key;
                    frame.transform.translation = {.02f * i + .1f * key, .2f * key, -.1f};
                    frame.transform.rotation = {.1f * key, -.03f * key, .02f, 1};
                    if (key == 2)
                        frame.transform.rotation = {-.2f, .06f, -.02f, -1};
                    frame.transform.scale = {1 + .01f * key, .95f, 1.03f};
                    channel.keyframes.push_back(frame);
                }
                // Finite unordered legacy keys must keep linear first-match semantics.
                if (i % 7 == 0)
                    channel.keyframes[1].timeSeconds = 1.5f;
                // Explicit empty channels overwrite with identity components.
                if (i == 5)
                    channel.keyframes.clear();
                // Missing channel retains the nonidentity bind component.
                if (i != 6)
                    clip.channels.push_back(channel);
            }
        }
        // The final channel wins for a repeated joint/path.
        auto duplicate = clip.channels.front();
        duplicate.keyframes.front().transform.translation.x = 3.25f;
        clip.channels.push_back(duplicate);
        const float times[]{-1.f, 0.f, .25f, .5f, .50001f, 1.f, 2.f, 3.f};
        for (unsigned i = 0; i < 32; ++i) {
            renderer::GpuAnimationJob job;
            job.time = times[i % 8];
            job.duration = clip.durationSeconds;
            job.transitionWeight = float(i % 5) / 4;
            job.displayAlpha = float(i % 3) / 2;
            job.jointCount = std::uint32_t(bind.size());
            job.outputOffset = i * job.jointCount;
            job.historyOffset = i * job.jointCount * 2;
            job.flags = i % 4;
            jobs.push_back(job);
            for (unsigned endpoint = 0; endpoint < 2; ++endpoint)
                for (const auto& local : bind) {
                    auto previous = local;
                    previous.translation.x += .4f * endpoint;
                    previous.rotation = endpoint ? animation::Quat{-.2f, .1f, 0, -1}
                                                 : animation::Quat{.2f, .1f, -.05f, 1};
                    historyCpu.push_back(previous);
                    history.push_back(renderer::GpuAnimationClip::pack(previous));
                }
        }
        batch = {std::uint32_t(jobs.size()), std::uint32_t(bind.size() * jobs.size()), 0, 0};
        expectedLocal.resize(batch.totalJoints * 2);
        expectedPalette.resize(batch.totalJoints);
        for (const auto& job : jobs) {
            core::pmr::Vector<Joint> sampled{&core::defaultCpuMemoryResource()};
            for (const auto& local : bind)
                sampled.push_back({local.translation, local.rotation, local.scale});
            animationCheck(animation::sampleClip(clip, job.time, sampled), "CPU oracle sampling");
            core::pmr::Vector<Local> locals{&core::defaultCpuMemoryResource()};
            for (std::size_t i = 0; i < bind.size(); ++i) {
                Local local{sampled[i].translation, sampled[i].rotation, sampled[i].scale};
                if (job.flags & 1)
                    local = animation::lerp(historyCpu[job.historyOffset + bind.size() + i],
                        local,
                        job.transitionWeight);
                expectedLocal[job.outputOffset + i] = renderer::GpuAnimationClip::pack(local);
                if (job.flags & 2) {
                    const auto& previous = historyCpu[job.historyOffset + i];
                    local = job.displayAlpha == 0 ? previous
                        : job.displayAlpha == 1
                        ? local
                        : animation::lerp(previous, local, job.displayAlpha);
                }
                expectedLocal[batch.totalJoints + job.outputOffset + i] =
                    renderer::GpuAnimationClip::pack(local);
                locals.push_back(local);
            }
            const auto model = animation::buildModelPose(skeleton, locals);
            const auto skin = animation::buildSkinMatrices(skeleton, model);
            for (std::size_t i = 0; i < bind.size(); ++i)
                for (unsigned row = 0; row < 4; ++row)
                    for (unsigned column = 0; column < 4; ++column) {
                        auto& expected = expectedPalette[job.outputOffset + i];
                        expected.model.m[row * 4 + column] = model[i].m[column * 4 + row];
                        expected.skin.m[row * 4 + column] = skin[i].m[column * 4 + row];
                    }
        }
    }
};
} // namespace arp::tests
