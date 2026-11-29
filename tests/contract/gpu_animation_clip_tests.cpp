#include "tests/fixtures/gpu_animation_pose_fixture.h"

#include <cstring>
#include <iostream>
#include <limits>

int main()
{
    using namespace arp;
    try {
        tests::GpuAnimationPoseFixture fixture;
        const renderer::GpuAnimationClip packed(fixture.skeleton,
            core::ArrayView<animation::LocalTransform>(fixture.bind),
            fixture.clip,
            fixture.budget);
        const auto jobs = core::ArrayView<renderer::GpuAnimationJob>(fixture.jobs);
        tests::animationCheck(
            !packed.validateJobs(jobs, fixture.history.size(), fixture.batch, fixture.budget),
            "Valid batch refused");
        const auto expect = [&](const char* diagnostic) {
            const auto* result =
                packed.validateJobs(jobs, fixture.history.size(), fixture.batch, fixture.budget);
            tests::animationCheck(
                result && std::strcmp(result, diagnostic) == 0, "Batch diagnostic");
        };
        fixture.jobs[0].time = std::numeric_limits<float>::quiet_NaN();
        expect("RENDER-ANIMATION-JOB-CLOCK-OR-SHAPE");
        fixture.jobs[0].time = 0;
        fixture.jobs[1].outputOffset = 0;
        expect("RENDER-ANIMATION-OUTPUT-RANGE");
        fixture.jobs[1].outputOffset = fixture.jobs[1].jointCount;
        fixture.jobs[1].historyOffset = UINT32_MAX;
        expect("RENDER-ANIMATION-HISTORY-RANGE");
        fixture.jobs[1].historyOffset = fixture.jobs[1].jointCount * 2;
        fixture.jobs[0].flags = 4;
        expect("RENDER-ANIMATION-JOB-FLAGS");
        fixture.jobs[0].flags = 0;
        fixture.budget.maxWorkingBytes = 1;
        expect("RENDER-ANIMATION-WORKING-BYTES");
        fixture.budget.maxWorkingBytes = 16u << 20;
        tests::animationCheck(
            !packed.validateJobs(jobs, fixture.history.size(), fixture.batch, fixture.budget),
            "Rejected batch poisoned next admission");
        tests::animationCheck(packed.tracks()[5].paths[0].firstKey != UINT32_MAX
                && packed.tracks()[5].paths[0].keyCount == 0
                && packed.tracks()[6].paths[0].firstKey == UINT32_MAX
                && packed.tracks()[0].paths[0].sorted == 0,
            "Missing/empty/unsorted channel semantics");
        const auto firstKey = packed.keys().front().value;
        fixture.clip.channels.clear();
        fixture.skeleton.joints.clear();
        fixture.bind.clear();
        tests::animationCheck(
            packed.keys().front().value == firstKey && packed.joints().size() == 70,
            "Packed clip borrowed source data");
        tests::GpuAnimationPoseFixture fresh;
        fresh.clip.channels[0].interpolation = animation::ChannelInterpolation::GltfLinear;
        bool rejected = false;
        try {
            renderer::GpuAnimationClip invalid(fresh.skeleton,
                core::ArrayView<animation::LocalTransform>(fresh.bind),
                fresh.clip,
                fresh.budget);
        } catch (const std::exception&) {
            rejected = true;
        }
        tests::animationCheck(rejected, "Unsupported interpolation silently admitted");
        std::cout << "PASS GPU animation ownership/budgets/ranges/legacy semantics; "
                  << packed.bytes() << " immutable bytes\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
