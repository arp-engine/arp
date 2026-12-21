#include "animation/skinned_mesh_player.h"

#include "animation/animator_controller.h"
#include "animation/blend_tree.h"
#include "animation/foot_ik.h"
#include "animation/pose_blend.h"
#include "core/math/math.h"
#include "core/memory/cpu_allocator.h"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace animation {

namespace {

/// animation::Quat and arp::core::Quat share the same {x,y,z,w} layout.
/// Reinterpret-cast helpers so animation code can call arp::core quaternion
/// functions without copying memory.
inline const arp::core::Quat& asCore(const Quat& q)
{
    return reinterpret_cast<const arp::core::Quat&>(q);
}

inline arp::core::Quat& asCore(Quat& q)
{
    return reinterpret_cast<arp::core::Quat&>(q);
}

inline Quat asAnim(const arp::core::Quat& q)
{
    Quat r;
    r.x = q.x;
    r.y = q.y;
    r.z = q.z;
    r.w = q.w;
    return r;
}

} // namespace

SkinnedMeshPlayer::SkinnedMeshPlayer(
    const arp::assets::AnimatedMeshAsset& asset, arp::core::storage::Storage storage)
    : asset_(asset), storage_(arp::core::storage::cpuStorage(std::move(storage))),
      sampledPose_(storage_.get()), localPose_(storage_.get()), modelPose_(storage_.get()),
      skinMatrices_(storage_.get()), overrides_(storage_.get()), poseScratch_(storage_.get())
{
    const auto jointCount = asset_.skeleton.jointCount();
    valid_ = asset_.mesh.validForIndexedDraw()
        && asset_.skinnedVertices.size() == asset_.mesh.vertices.size() && asset_.skeleton.valid()
        && asset_.bindPose.size() == jointCount && !asset_.clips.empty();
    if (!valid_) {
        return;
    }

    sampledPose_.resize(jointCount);
    localPose_.assign(asset_.bindPose.begin(), asset_.bindPose.end());
    modelPose_.resize(jointCount);
    skinMatrices_.resize(jointCount);
    poseScratch_.resize(jointCount);
    overrides_.reserve(jointCount);
}

SkinnedMeshPlayer::SkinnedMeshPlayer(const SkinnedMeshPlayer& source)
    : SkinnedMeshPlayer(source.asset_, source.storage_)
{
    copyStateFrom(source);
}

bool SkinnedMeshPlayer::valid() const
{
    return valid_;
}

bool SkinnedMeshPlayer::copyStateFrom(const SkinnedMeshPlayer& source)
{
    if (&asset_ != &source.asset_ || valid_ != source.valid_)
        return false;
    sampledPose_ = source.sampledPose_;
    localPose_ = source.localPose_;
    modelPose_ = source.modelPose_;
    skinMatrices_ = source.skinMatrices_;
    overrides_ = source.overrides_;
    poseScratch_ = source.poseScratch_;
    footIkRequest_ = source.footIkRequest_;
    footIkEnabled_ = source.footIkEnabled_;
    rootWorldPos_ = source.rootWorldPos_;
    valid_ = source.valid_;
    return true;
}

bool SkinnedMeshPlayer::update(const std::pmr::string& clipName, const float timeSeconds)
{
    const auto* clip = findClip(clipName);
    return clip && sampleLocal(*clip, timeSeconds, localPose_) && finalizeFromLocalPose();
}

bool SkinnedMeshPlayer::update(const PreparedClipSampler& sampler, const float timeSeconds)
{
    // A matching name or equivalent bytes do not authorize a foreign version.
    const auto& clip = sampler.clip();
    if (std::none_of(asset_.clips.begin(), asset_.clips.end(), [&](const auto& owned) {
            return &owned == &clip;
        }))
        return false;
    return sampleLocal(clip, timeSeconds, localPose_, &sampler) && finalizeFromLocalPose();
}

bool SkinnedMeshPlayer::sampleLocal(const AnimationClip& clip,
    const float timeSeconds,
    arp::core::pmr::Vector<LocalTransform>& pose,
    const PreparedClipSampler* sampler)
{
    if (!valid_) {
        return false;
    }

    const auto jointCount = asset_.skeleton.jointCount();
    if (sampledPose_.size() != jointCount || pose.size() != jointCount) {
        return false;
    }

    for (std::size_t index = 0; index < jointCount; ++index) {
        const auto& bind = asset_.bindPose[index];
        sampledPose_[index].translation = bind.translation;
        sampledPose_[index].rotation = bind.rotation;
        sampledPose_[index].scale = bind.scale;
    }

    if (!(sampler ? sampler->sample(timeSeconds, sampledPose_)
                  : sampleClip(clip, timeSeconds, sampledPose_))) {
        return false;
    }
    for (std::size_t index = 0; index < jointCount; ++index) {
        pose[index].translation = sampledPose_[index].translation;
        pose[index].rotation = sampledPose_[index].rotation;
        pose[index].scale = sampledPose_[index].scale;
    }

    return true;
}

const char* SkinnedMeshPlayer::updateBlendTree(
    const BlendTree1D& tree, const AnimatorControllerRuntime& controller)
{
    if (!valid_ || controller.currentStateName().empty())
        return "ANIMATION-BLEND-STATE";
    const auto& parameters = controller.parameters();
    const auto driver =
        std::find_if(parameters.begin(), parameters.end(), [&](const auto& parameter) {
            return parameter.name == tree.parameter;
        });
    if (tree.parameter.empty() || driver == parameters.end()
        || driver->type != AnimatorParameterType::Float || !std::isfinite(driver->floatValue))
        return "ANIMATION-BLEND-PARAMETER";
    // Verify identity before dereferencing any node, including unselected clips.
    for (const auto& node : tree.nodes)
        if (std::none_of(asset_.clips.begin(), asset_.clips.end(), [&](const auto& owned) {
                return node.clip == &owned;
            }))
            return "ANIMATION-BLEND-RIG";
    const AnimationClip *lower, *upper;
    float weight;
    if (!tree.select(driver->floatValue, lower, upper, weight))
        return "ANIMATION-BLEND-TREE";
    const float phase = controller.normalizedTime();
    if (!std::isfinite(phase) || !sampleLocal(*lower, phase * lower->durationSeconds, localPose_))
        return "ANIMATION-BLEND-SAMPLE";
    if (lower != upper
        && (!sampleLocal(*upper, phase * upper->durationSeconds, poseScratch_)
            || !blendPoses(localPose_, poseScratch_, weight, localPose_)))
        return "ANIMATION-BLEND-SAMPLE";
    return finalizeFromLocalPose() ? nullptr : "ANIMATION-BLEND-FINALIZE";
}

bool SkinnedMeshPlayer::updateLooping(const std::pmr::string& clipName, const float timeSeconds)
{
    const auto* clip = findClip(clipName);
    if (clip == nullptr || !valid_ || clip->durationSeconds <= 0.0f
        || !std::isfinite(timeSeconds)) {
        return false;
    }

    auto wrappedTime = std::fmod(timeSeconds, clip->durationSeconds);
    if (wrappedTime < 0.0f)
        wrappedTime += clip->durationSeconds;
    return update(clipName, wrappedTime);
}

bool SkinnedMeshPlayer::updateLooping(const PreparedClipSampler& sampler, const float timeSeconds)
{
    const auto duration = sampler.clip().durationSeconds;
    if (duration <= 0.0f || !std::isfinite(timeSeconds))
        return false;
    auto wrappedTime = std::fmod(timeSeconds, duration);
    if (wrappedTime < 0.0f)
        wrappedTime += duration;
    return update(sampler, wrappedTime);
}

bool SkinnedMeshPlayer::update(const std::pmr::vector<LocalTransform>& localPose)
{
    if (!valid_) {
        return false;
    }
    const auto jointCount = asset_.skeleton.jointCount();
    if (localPose.size() != jointCount || localPose_.size() != jointCount) {
        return false;
    }
    for (std::size_t index = 0; index < jointCount; ++index) {
        localPose_[index] = localPose[index];
    }
    return finalizeFromLocalPose();
}

bool SkinnedMeshPlayer::finalizeFromLocalPose()
{
    const auto jointCount = asset_.skeleton.jointCount();

    // ---- Additive swing/pose overrides ----
    // Layer each override's local rotation on top of the sampled clip pose.
    // Because modelPose_ is built hierarchically from localPose_, rotating a
    // parent joint (e.g. the upper arm) also swings all of its descendants
    // (forearm, hand, hand-attached weapon) for free.
    for (const auto& entry : overrides_) {
        auto& rotation = localPose_[entry.index].rotation;
        rotation = asAnim(
            arp::core::quatNormalize(arp::core::quatMul(asCore(rotation), asCore(entry.rotation))));
    }

    // Build the initial model-space pose. This is the base for foot IK: the
    // solver reads ankle/hip/knee world positions from this pose.
    if (!buildModelPose(asset_.skeleton, localPose_, modelPose_)) {
        return false;
    }

    // ---- Foot IK pass (optional) ----
    // applyFootIK reads modelPose_ (ankle positions) and writes a corrected
    // local-space pose into poseScratch_. We then copy it back and rebuild
    // modelPose_/skinMatrices_ so the skin uses the IK-corrected joints.
    // The scratch buffer is sized once in the constructor and reused per
    // frame (no per-frame allocation -- AGENTS.md hot-path invariant).
    if (footIkEnabled_ && footIkRequest_.ground.sampleHeight != nullptr) {
        if (poseScratch_.size() != jointCount) {
            poseScratch_.resize(jointCount);
        }
        if (applyFootIK(asset_.skeleton,
                localPose_,
                modelPose_,
                rootWorldPos_,
                footIkRequest_,
                poseScratch_)) {
            for (std::size_t i = 0; i < jointCount; ++i) {
                localPose_[i] = poseScratch_[i];
            }
            // Rebuild model pose with IK-corrected local pose.
            if (!buildModelPose(asset_.skeleton, localPose_, modelPose_)) {
                return false;
            }
        }
    }

    if (!buildSkinMatrices(asset_.skeleton, modelPose_, skinMatrices_)) {
        return false;
    }

    // GPU-skinning-only path: skinMatrices_ is the output the renderer packs
    // into a GPU palette. No CPU vertex baking -- the immutable bind-pose
    // vertex stream is consumed by the vertex shader alongside the palette,
    // so no per-frame mesh mutation crosses the logic/render thread boundary.
    return true;
}

const arp::assets::AnimatedMeshAsset& SkinnedMeshPlayer::asset() const
{
    return asset_;
}

const AnimationClip* SkinnedMeshPlayer::findClip(const std::pmr::string& clipName) const
{
    if (asset_.clips.empty()) {
        return nullptr;
    }
    if (clipName.empty()) {
        return &asset_.clips.front();
    }
    const auto found =
        std::find_if(asset_.clips.begin(), asset_.clips.end(), [&](const AnimationClip& clip) {
            return clip.name == clipName;
        });
    return found == asset_.clips.end() ? nullptr : &*found;
}

void SkinnedMeshPlayer::setJointRotationAdditive(
    int jointIndex, float axisX, float axisY, float axisZ, float angleRadians)
{
    if (!valid_ || jointIndex < 0 || std::size_t(jointIndex) >= jointCount())
        return;
    const Quat extra = asAnim(arp::core::quatFromAxisAngle(axisX, axisY, axisZ, angleRadians));
    for (auto& entry : overrides_) {
        if (entry.index == jointIndex) {
            entry.rotation = extra;
            return;
        }
    }
    overrides_.push_back({jointIndex, extra});
}

void SkinnedMeshPlayer::clearJointRotationAdditives()
{
    overrides_.clear();
}

void SkinnedMeshPlayer::setFootIK(const FootIKLegInput& left,
    const FootIKLegInput& right,
    const FootIKGroundQuery& ground,
    float maxFootOffsetUp,
    float maxFootOffsetDown,
    arp::core::Vec3 worldUp)
{
    footIkRequest_.left = left;
    footIkRequest_.right = right;
    footIkRequest_.ground = ground;
    footIkRequest_.maxFootOffsetUp = maxFootOffsetUp;
    footIkRequest_.maxFootOffsetDown = maxFootOffsetDown;
    footIkRequest_.worldUp = worldUp;
    // Contact weights are per-frame; preserve any previously set value so the
    // caller can set weights before or after enabling IK.
    footIkEnabled_ = (ground.sampleHeight != nullptr);
}

void SkinnedMeshPlayer::setFootContactWeights(float leftWeight, float rightWeight)
{
    footIkRequest_.leftContactWeight = leftWeight;
    footIkRequest_.rightContactWeight = rightWeight;
}

void SkinnedMeshPlayer::setRootWorldPos(arp::core::Vec3 pos)
{
    rootWorldPos_ = pos;
}

void SkinnedMeshPlayer::clearFootIK()
{
    footIkEnabled_ = false;
    footIkRequest_.ground.sampleHeight = nullptr;
    footIkRequest_.ground.ctx = nullptr;
}

} // namespace animation
