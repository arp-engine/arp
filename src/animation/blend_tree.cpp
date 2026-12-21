#include "animation/blend_tree.h"

#include "animation/pose_blend.h"
#include "core/memory/cpu_allocator.h"

#include <algorithm>
#include <cmath>

namespace animation {

// Forward-declared from animation.cpp (file-local helper shared across the
// animation TU). Returns the joint count a clip targets (max jointIndex+1).
std::size_t jointCountOf(const AnimationClip& clip);

bool BlendTree1D::valid() const
{
    if (nodes.size() < 2) {
        return false;
    }
    for (const auto& node : nodes) {
        if (!node.clip || !std::isfinite(node.threshold)
            || !std::isfinite(node.clip->durationSeconds) || node.clip->durationSeconds <= 0) {
            return false;
        }
    }
    for (std::size_t i = 1; i < nodes.size(); ++i) {
        if (nodes[i].threshold <= nodes[i - 1].threshold) {
            return false;
        }
    }
    return true;
}

bool BlendTree1D::select(
    float value, const AnimationClip*& lower, const AnimationClip*& upper, float& weight) const
{
    if (!std::isfinite(value) || !valid())
        return false;

    auto right = std::lower_bound(
        nodes.begin(), nodes.end(), value, [](const BlendTree1DNode& node, float v) {
            return node.threshold < v;
        });
    if (right == nodes.end() || right == nodes.begin() || right->threshold == value) {
        lower = upper = (right == nodes.end() ? nodes.back() : *right).clip;
        weight = 0;
        return true;
    }
    const auto& left = *(right - 1);
    lower = left.clip;
    upper = right->clip;
    weight = static_cast<float>(
        (double(value) - left.threshold) / (double(right->threshold) - left.threshold));
    return true;
}

bool evaluateBlendTree1D(const BlendTree1D& tree,
    const float parameterValue,
    const float normalizedTime,
    std::pmr::vector<LocalTransform>& outPose)
{
    const AnimationClip *lower, *upper;
    float weight;
    if (!std::isfinite(normalizedTime) || !tree.select(parameterValue, lower, upper, weight))
        return false;
    const auto count = jointCountOf(*lower);
    if (!count || count != jointCountOf(*upper))
        return false;
    const auto phase = std::clamp(normalizedTime, 0.f, 1.f);
    auto* memory = &arp::core::defaultCpuMemoryResource();
    arp::core::pmr::Vector<JointTransform> sampled(count, memory);
    const auto sample = [&](const AnimationClip& clip,
                            arp::core::pmr::Vector<LocalTransform>& pose) {
        std::fill(sampled.begin(), sampled.end(), JointTransform{});
        if (!sampleClip(clip, phase * clip.durationSeconds, sampled))
            return false;
        pose.resize(count);
        for (std::size_t i = 0; i < count; ++i)
            pose[i] = {sampled[i].translation, sampled[i].rotation, sampled[i].scale};
        return true;
    };
    if (lower == upper)
        return sample(*lower, outPose);
    arp::core::pmr::Vector<LocalTransform> a(memory), b(memory);
    return sample(*lower, a) && sample(*upper, b) && blendPoses(a, b, weight, outPose);
}

} // namespace animation
