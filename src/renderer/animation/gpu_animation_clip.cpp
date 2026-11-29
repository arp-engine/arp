#include "renderer/animation/gpu_animation_clip.h"

#include "core/diagnostics/diagnostic_error.h"
#include "renderer/mesh/gpu_skinning_contract.h"

#include <algorithm>
#include <cmath>

namespace arp::renderer {
namespace {
void require(bool value, const char* diagnostic)
{
    if (!value)
        throw core::DiagnosticError(diagnostic);
}

template <class Values> bool finite(const Values& values)
{
    return std::all_of(values.begin(), values.end(), [](float v) {
        return std::isfinite(v);
    });
}
} // namespace

GpuAnimationLocal GpuAnimationClip::pack(const animation::LocalTransform& local)
{
    GpuAnimationLocal result{{local.translation.x, local.translation.y, local.translation.z, 0},
        {local.rotation.x, local.rotation.y, local.rotation.z, local.rotation.w},
        {local.scale.x, local.scale.y, local.scale.z, 0}};
    require(finite(result.translation) && finite(result.rotation) && finite(result.scale),
        "RENDER-ANIMATION-NONFINITE-LOCAL");
    return result;
}

GpuAnimationClip::GpuAnimationClip(const animation::Skeleton& skeleton,
    core::ArrayView<animation::LocalTransform> bind,
    const animation::AnimationClip& clip,
    GpuAnimationPoseBudget budget)
{
    require(budget.maxJoints && budget.maxKeys && budget.maxJobs && budget.maxClipBytes
            && budget.maxWorkingBytes,
        "RENDER-ANIMATION-BUDGET");
    require(skeleton.valid() && bind.size() == skeleton.jointCount(), "RENDER-ANIMATION-SKELETON");
    require(bind.size() <= budget.maxJoints, "RENDER-ANIMATION-JOINT-CAPACITY");
    require(std::isfinite(clip.durationSeconds) && clip.durationSeconds >= 0,
        "RENDER-ANIMATION-DURATION");
    if (const auto* diagnostic = animation::validateClipSampling(clip))
        throw core::DiagnosticError(diagnostic);
    duration_ = clip.durationSeconds;
    std::uint64_t count = 0;
    for (const auto& channel : clip.channels) {
        const bool active = channel.targetPath.empty() || channel.targetPath == "translation"
            || channel.targetPath == "rotation" || channel.targetPath == "scale";
        if (!active)
            continue;
        require(channel.interpolation == animation::ChannelInterpolation::LegacyLinear,
            "RENDER-ANIMATION-INTERPOLATION-UNSUPPORTED-V1");
        require(channel.jointIndex < bind.size(), "RENDER-ANIMATION-CHANNEL-JOINT");
        require(
            channel.keyframes.size() <= budget.maxKeys - count, "RENDER-ANIMATION-KEY-CAPACITY");
        count += channel.keyframes.size();
    }
    require(bind.size() * (sizeof(GpuAnimationJoint) + sizeof(GpuAnimationTracks))
                + count * sizeof(GpuAnimationKey)
            <= budget.maxClipBytes,
        "RENDER-ANIMATION-CLIP-BYTES");
    joints_.reserve(bind.size());
    tracks_.resize(bind.size());
    keys_.reserve(count);
    for (std::size_t i = 0; i < bind.size(); ++i) {
        GpuAnimationJoint joint;
        joint.bind = pack(bind[i]);
        joint.parent = skeleton.joints[i].parentIndex;
        packColumnMajorMatrixForShader(joint.inverseBind.m, skeleton.joints[i].inverseBindMatrix.m);
        require(finite(joint.inverseBind.m), "RENDER-ANIMATION-NONFINITE-INVERSE-BIND");
        joints_.push_back(joint);
        // UINT32_MAX distinguishes an absent channel from an explicit empty
        // legacy channel, whose sampled value is the default identity TRS.
        for (auto& path : tracks_[i].paths)
            path.firstKey = UINT32_MAX;
    }
    for (const auto& channel : clip.channels) {
        const auto& name = channel.targetPath;
        if (!name.empty() && name != "translation" && name != "rotation" && name != "scale")
            continue;
        const unsigned path = name == "rotation" ? 1 : name == "scale" ? 2 : 0;
        auto& track = tracks_[channel.jointIndex].paths[path];
        track = {static_cast<std::uint32_t>(keys_.size()),
            static_cast<std::uint32_t>(channel.keyframes.size()),
            static_cast<std::uint32_t>(channel.interpolation),
            1};
        float previous = -INFINITY;
        for (const auto& key : channel.keyframes) {
            require(std::isfinite(key.timeSeconds), "RENDER-ANIMATION-NONFINITE-KEY-TIME");
            const auto& t = key.transform;
            GpuAnimationKey output;
            output.value = path == 1
                ? std::array<float, 4>{t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w}
                : path == 2
                ? std::array<float, 4>{t.scale.x, t.scale.y, t.scale.z, 0}
                : std::array<float, 4>{t.translation.x, t.translation.y, t.translation.z, 0};
            require(finite(output.value), "RENDER-ANIMATION-NONFINITE-KEY-VALUE");
            output.time = key.timeSeconds;
            track.sorted &= previous <= output.time;
            previous = output.time;
            keys_.push_back(output);
        }
    }
    // Storage descriptors always have a nonzero range, including bind-only clips.
    if (keys_.empty()) {
        require(bytes() + sizeof(GpuAnimationKey) <= budget.maxClipBytes,
            "RENDER-ANIMATION-CLIP-BYTES");
        keys_.push_back({});
    }
}

std::uint64_t GpuAnimationClip::bytes() const
{
    return joints_.size() * sizeof(GpuAnimationJoint) + tracks_.size() * sizeof(GpuAnimationTracks)
        + keys_.size() * sizeof(GpuAnimationKey);
}

const char* GpuAnimationClip::validateJobs(core::ArrayView<GpuAnimationJob> jobs,
    std::size_t historyJoints,
    const GpuAnimationBatch& batch,
    const GpuAnimationPoseBudget& budget) const noexcept
{
    if (!budget.maxJobs || !budget.maxWorkingBytes || !budget.maxJoints || !budget.maxKeys
        || !budget.maxClipBytes)
        return "RENDER-ANIMATION-BUDGET";
    if (joints_.size() > budget.maxJoints || keys_.size() > budget.maxKeys
        || bytes() > budget.maxClipBytes)
        return "RENDER-ANIMATION-CLIP-CAPACITY";
    if (batch.reserved0 || batch.reserved1 || jobs.empty() || jobs.size() != batch.jobCount
        || jobs.size() > budget.maxJobs)
        return "RENDER-ANIMATION-JOB-CAPACITY";
    if (historyJoints > UINT32_MAX / 2)
        return "RENDER-ANIMATION-HISTORY-RANGE";
    std::uint64_t count = 0;
    for (const auto& job : jobs) {
        if (!std::isfinite(job.time) || job.duration != duration_
            || job.jointCount != joints_.size() || !std::isfinite(job.transitionWeight)
            || job.transitionWeight < 0 || job.transitionWeight > 1
            || !std::isfinite(job.displayAlpha) || job.displayAlpha < 0 || job.displayAlpha > 1)
            return "RENDER-ANIMATION-JOB-CLOCK-OR-SHAPE";
        if (job.flags & ~3u)
            return "RENDER-ANIMATION-JOB-FLAGS";
        if (job.outputOffset != count)
            return "RENDER-ANIMATION-OUTPUT-RANGE";
        if (job.flags
            && (job.historyOffset > historyJoints
                || std::uint64_t(job.jointCount) * 2 > historyJoints - job.historyOffset))
            return "RENDER-ANIMATION-HISTORY-RANGE";
        count += job.jointCount;
    }
    if (count != batch.totalJoints || count > UINT32_MAX / 2)
        return "RENDER-ANIMATION-OUTPUT-RANGE";
    const auto bytes = count * (2 * sizeof(GpuAnimationLocal) + sizeof(GpuAnimationPalette))
        + historyJoints * std::uint64_t(sizeof(GpuAnimationLocal))
        + jobs.size() * sizeof(GpuAnimationJob) + sizeof(GpuAnimationBatch);
    if (bytes > budget.maxWorkingBytes)
        return "RENDER-ANIMATION-WORKING-BYTES";
    return nullptr;
}
} // namespace arp::renderer
