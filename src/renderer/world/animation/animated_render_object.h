#pragma once

#include "animation/animator_playback_asset.h"
#include "animation/pose_blend.h"
#include "renderer/world/animation/animation_intent.h"
#include "renderer/world/animation/animation_pose_capture.h"

#include <limits>
#include <optional>

namespace arp::renderer {

struct AnimatedRenderObjectDesc {
    std::uint32_t contractVersion = 0;
    double birthSimulationTime = 0;
    renderer::SkinPoseCaptureDesc pose;
    std::size_t maxPlaybackCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> playbackQuota;
};

// Ordinary display-owned object, without components, hierarchy or a wall clock.
// The coordinator prepares this player and ProxyRenderRuntime, publishes
// reserved resource versions, then commits both on the same display thread.
// Failed work only mutates the candidate; retry starts from the accepted state.
class AnimatedRenderObject final {
public:
    static const char* create(core::SharedPtr<const animation::AnimatorPlaybackAsset> asset,
        const AnimatedRenderObjectDesc& desc,
        core::UniquePtr<AnimatedRenderObject>& output)
    try {
        if (desc.contractVersion != 1 || !std::isfinite(desc.birthSimulationTime)
            || desc.birthSimulationTime < 0 || !desc.maxPlaybackCpuBytes || !desc.playbackQuota
            || desc.playbackQuota->limitBytes() != desc.maxPlaybackCpuBytes)
            return "ANIMATED-OBJECT-DESCRIPTOR";
        if (!asset || asset->mesh().skeleton.jointCount() > desc.pose.maxJoints)
            return "ANIMATED-OBJECT-ASSET";
        if (desc.pose.contractVersion != 1 || !desc.pose.maxJoints || !desc.pose.maxCpuBytes
            || !desc.pose.quota || desc.pose.quota->limitBytes() != desc.pose.maxCpuBytes)
            return "SKIN-POSE-DESCRIPTOR";
        if (!desc.pose.rig || !AnimationRigCapture::matches(asset->mesh().skeleton, *desc.pose.rig))
            return "SKIN-POSE-RIG";
        core::CpuMemoryQuotaScope scope(desc.playbackQuota);
        auto next =
            core::makeUnique<AnimatedRenderObject>(ConstructionKey{}, std::move(asset), desc);
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "ANIMATED-OBJECT-CPU-BUDGET";
    }

    const char* prepare(const core::pmr::String& requestedState,
        const core::pmr::String& defaultState,
        double simulationTime)
    {
        if (!owned())
            return "ANIMATED-OBJECT-WRONG-THREAD";
        discardPrepared();
        if (!std::isfinite(simulationTime) || simulationTime < simulationTime_
            || simulationTime - simulationTime_ > std::numeric_limits<float>::max())
            return "ANIMATED-OBJECT-CLOCK";
        if (!candidate_->copyStateFrom(*accepted_))
            return "ANIMATED-OBJECT-PLAYER-IDENTITY";
        lastPlaybackStatus_ = candidate_->evaluate(
            requestedState, defaultState, static_cast<float>(simulationTime - simulationTime_));
        if (lastPlaybackStatus_ != animation::AnimatorPlaybackStatus::Success)
            return "ANIMATED-OBJECT-EVALUATION";
        if (const auto* issue = capture_.capture(*candidate_, candidatePose_))
            return issue;
        candidateSimulationTime_ = simulationTime;
        prepared_ = true;
        return nullptr;
    }

    bool hasPrepared() const noexcept { return owned() && prepared_; }

    const char* beginIntent(const RenderAnimationState& initial, bool reuse)
    {
        requireOwner();
        discardPrepared();
        if (!AnimationIntentContract::validIntent(initial, simulationTime_)
            || !AnimationIntentContract::sameOwner(initial.asset, asset_))
            return "ANIMATED-OBJECT-INTENT";
        if (!candidate_->copyStateFrom(*accepted_))
            return "ANIMATED-OBJECT-PLAYER-IDENTITY";
        candidateSimulationTime_ = simulationTime_;
        staged_ = true;
        stagedIntent_ = reuse ? std::optional<RenderAnimationState>(initial) : std::nullopt;
        return reuse ? nullptr : applyIntent(initial, simulationTime_);
    }

    const char* applyIntent(const RenderAnimationState& intent,
        double time,
        const std::optional<RenderAnimationAction>& action = {})
    {
        requireOwner();
        if (!AnimationIntentContract::validIntent(intent, time)
            || !AnimationIntentContract::sameOwner(intent.asset, asset_)
            || (stagedIntent_
                && (intent.playbackEpoch != stagedIntent_->playbackEpoch
                    || intent.startSimulationTime != stagedIntent_->startSimulationTime)))
            return "ANIMATED-OBJECT-INTENT";
        if (!staged_ || !std::isfinite(time) || time < candidateSimulationTime_
            || time - candidateSimulationTime_ > std::numeric_limits<float>::max())
            return "ANIMATED-OBJECT-CLOCK";
        if (time > candidateSimulationTime_) {
            lastPlaybackStatus_ =
                candidate_->advanceController(static_cast<float>(time - candidateSimulationTime_));
            if (lastPlaybackStatus_ != animation::AnimatorPlaybackStatus::Success)
                return "ANIMATED-OBJECT-EVALUATION";
        }
        const bool changed =
            !stagedIntent_ || !AnimationIntentContract::sameIntent(intent, *stagedIntent_);
        if (!stagedIntent_ || intent.stateIndex != stagedIntent_->stateIndex)
            if (!candidate_->playState(intent.stateIndex))
                return "ANIMATED-OBJECT-STATE";
        if ((stagedIntent_
                && !AnimationIntentContract::sameOwner(
                    intent.parameters, stagedIntent_->parameters))
            || (!stagedIntent_ && intent.parameters)) {
            const auto& definitions = asset_->controller().parameters;
            for (std::size_t i = 0; i < definitions.size(); ++i)
                if (!candidate_->setParameter(static_cast<std::uint32_t>(i),
                        intent.parameters ? intent.parameters->values()[i]
                                          : animation::defaultParameterData(definitions[i])))
                    return "ANIMATED-OBJECT-PARAMETER";
        }
        if (action) {
            const bool applied = action->kind == AnimationActionKind::Trigger
                ? candidate_->fireTrigger(action->index)
                : action->kind == AnimationActionKind::PlayState
                    && candidate_->playState(action->index);
            if (!applied)
                return "ANIMATED-OBJECT-ACTION";
        }
        if (changed || action) {
            lastPlaybackStatus_ = candidate_->advanceController(0);
            if (lastPlaybackStatus_ != animation::AnimatorPlaybackStatus::Success)
                return "ANIMATED-OBJECT-EVALUATION";
        }
        stagedIntent_ = intent;
        candidateSimulationTime_ = time;
        return nullptr;
    }

    const char* finishIntent()
    {
        requireOwner();
        if (!staged_)
            return "ANIMATED-OBJECT-PREPARATION-REQUIRED";
        lastPlaybackStatus_ = candidate_->sampleCurrentPose();
        if (lastPlaybackStatus_ != animation::AnimatorPlaybackStatus::Success)
            return "ANIMATED-OBJECT-EVALUATION";
        if (const auto* issue = capture_.capture(*candidate_, candidatePose_))
            return issue;
        prepared_ = true;
        return nullptr;
    }

    bool commitPrepared() noexcept
    {
        if (!hasPrepared())
            return false;
        accepted_.swap(candidate_);
        previousLocalPose_ = candidate_->player()->localPose();
        displayDuration_ = acceptedPose_ ? candidateSimulationTime_ - simulationTime_ : 0;
        displayElapsed_ = 0;
        displayPose_ = displayDuration_ > 0 ? acceptedPose_ : candidatePose_;
        displayModelPose_ = displayDuration_ > 0 ? candidate_->player()->modelPose()
                                                 : accepted_->player()->modelPose();
        acceptedPose_ = std::move(candidatePose_);
        simulationTime_ = candidateSimulationTime_;
        prepared_ = false;
        staged_ = false;
        stagedIntent_.reset();
        return true;
    }

    void discardPrepared() noexcept
    {
        if (!owned())
            return;
        candidatePose_.reset();
        prepared_ = false;
        staged_ = false;
        stagedIntent_.reset();
    }

    const core::SharedPtr<const renderer::SkinPoseResource>& candidatePose() const
    {
        requireOwner();
        return candidatePose_;
    }

    const core::SharedPtr<const renderer::SkinPoseResource>& initialDisplayPose() const
    {
        requireOwner();
        return acceptedPose_ && candidateSimulationTime_ > simulationTime_ ? acceptedPose_
                                                                           : candidatePose_;
    }

    bool needsDisplaySample(double delta) const
    {
        requireOwner();
        return delta > 0 && displayElapsed_ < displayDuration_;
    }

    const char* prepareDisplay(double delta)
    {
        requireOwner();
        discardDisplay();
        if (!std::isfinite(delta) || delta < 0)
            return "ANIMATED-OBJECT-DISPLAY-CLOCK";
        if (!needsDisplaySample(delta))
            return nullptr;
        candidateDisplayElapsed_ =
            displayElapsed_ + std::min(delta, displayDuration_ - displayElapsed_);
        if (candidateDisplayElapsed_ >= displayDuration_)
            candidateDisplayPose_ = acceptedPose_;
        else {
            if (!animation::blendPoses(previousLocalPose_,
                    accepted_->player()->localPose(),
                    static_cast<float>(candidateDisplayElapsed_ / displayDuration_),
                    blendedLocalPose_)
                || !displayPlayer_->update(blendedLocalPose_))
                return "ANIMATED-OBJECT-DISPLAY-EVALUATION";
            if (const auto* issue = capture_.capture(*displayPlayer_, candidateDisplayPose_))
                return issue;
        }
        displayPrepared_ = true;
        return nullptr;
    }

    const core::SharedPtr<const renderer::SkinPoseResource>& candidateDisplayPose() const
    {
        requireOwner();
        return candidateDisplayPose_;
    }

    core::Mat4 jointModelMatrix(std::uint32_t joint, bool initialCandidate) const
    {
        requireOwner();
        if (initialCandidate && !prepared_)
            throw core::DiagnosticError("ANIMATED-OBJECT-PREPARATION-REQUIRED");
        const animation::SkinnedMeshPlayer* source = nullptr;
        if (initialCandidate)
            source = acceptedPose_ && candidateSimulationTime_ > simulationTime_
                ? accepted_->player()
                : candidate_->player();
        else if (displayPrepared_ && candidateDisplayElapsed_ < displayDuration_)
            source = displayPlayer_.get();
        else if (displayPrepared_)
            source = accepted_->player();
        if (!initialCandidate && !displayPrepared_) {
            if (joint >= displayModelPose_.size())
                throw core::DiagnosticError("ANIMATED-OBJECT-ATTACHMENT-JOINT");
            core::Mat4 result;
            renderer::packColumnMajorMatrixForShader(result.m, displayModelPose_[joint].m);
            return result;
        }
        if (!source || joint >= source->modelPose().size())
            throw core::DiagnosticError("ANIMATED-OBJECT-ATTACHMENT-JOINT");
        core::Mat4 result;
        renderer::packColumnMajorMatrixForShader(result.m, source->modelPose()[joint].m);
        return result;
    }

    void commitDisplay() noexcept
    {
        if (!owned() || !displayPrepared_)
            return;
        displayElapsed_ = candidateDisplayElapsed_;
        displayPose_ = std::move(candidateDisplayPose_);
        displayModelPose_ = displayElapsed_ >= displayDuration_ ? accepted_->player()->modelPose()
                                                                : displayPlayer_->modelPose();
        displayPrepared_ = false;
    }

    void discardDisplay() noexcept
    {
        if (!owned())
            return;
        candidateDisplayPose_.reset();
        displayPrepared_ = false;
    }

    const core::SharedPtr<const renderer::SkinPoseResource>& pose() const
    {
        requireOwner();
        return acceptedPose_;
    }

    const animation::AnimatorPlayback& playback() const
    {
        requireOwner();
        return *accepted_;
    }

    double simulationTime() const
    {
        requireOwner();
        return simulationTime_;
    }

    animation::AnimatorPlaybackStatus lastPlaybackStatus() const
    {
        requireOwner();
        return lastPlaybackStatus_;
    }

    class ConstructionKey {
        friend class AnimatedRenderObject;
        ConstructionKey() = default;
    };

    AnimatedRenderObject(ConstructionKey,
        core::SharedPtr<const animation::AnimatorPlaybackAsset> asset,
        const AnimatedRenderObjectDesc& desc)
        : asset_(std::move(asset)), accepted_(core::makeUnique<animation::AnimatorPlayback>(
                                        &asset_->mesh(), &asset_->controller())),
          candidate_(core::makeUnique<animation::AnimatorPlayback>(
              &asset_->mesh(), &asset_->controller())),
          displayPlayer_(core::makeUnique<animation::SkinnedMeshPlayer>(asset_->mesh())),
          capture_(desc.pose), simulationTime_(desc.birthSimulationTime)
    {
        previousLocalPose_.resize(asset_->mesh().skeleton.jointCount());
        blendedLocalPose_.resize(asset_->mesh().skeleton.jointCount());
        displayModelPose_.resize(asset_->mesh().skeleton.jointCount());
    }

private:
    bool owned() const noexcept { return owner_ == std::this_thread::get_id(); }

    void requireOwner() const
    {
        if (!owned())
            throw core::DiagnosticError("ANIMATED-OBJECT-WRONG-THREAD");
    }

    core::SharedPtr<const animation::AnimatorPlaybackAsset> asset_;
    core::UniquePtr<animation::AnimatorPlayback> accepted_, candidate_;
    core::UniquePtr<animation::SkinnedMeshPlayer> displayPlayer_;
    core::pmr::Vector<animation::LocalTransform> previousLocalPose_{
        &core::defaultCpuMemoryResource()};
    core::pmr::Vector<animation::LocalTransform> blendedLocalPose_{
        &core::defaultCpuMemoryResource()};
    core::pmr::Vector<animation::Mat4> displayModelPose_{&core::defaultCpuMemoryResource()};
    AnimationPoseCapture capture_;
    core::SharedPtr<const renderer::SkinPoseResource> acceptedPose_, candidatePose_;
    core::SharedPtr<const renderer::SkinPoseResource> displayPose_, candidateDisplayPose_;
    double displayDuration_ = 0, displayElapsed_ = 0, candidateDisplayElapsed_ = 0;
    bool displayPrepared_ = false;
    double simulationTime_ = 0, candidateSimulationTime_ = 0;
    bool prepared_ = false;
    bool staged_ = false;
    std::optional<RenderAnimationState> stagedIntent_;
    animation::AnimatorPlaybackStatus lastPlaybackStatus_ =
        animation::AnimatorPlaybackStatus::Success;
    std::thread::id owner_ = std::this_thread::get_id();
};
} // namespace arp::renderer
