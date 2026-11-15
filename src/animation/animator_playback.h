#pragma once

#include "animation/animator_controller.h"
#include "animation/animator_parameter_data.h"
#include "animation/skinned_mesh_player.h"

#include <algorithm>
#include <cmath>

namespace animation {

enum class AnimatorPlaybackStatus {
    Success,
    MissingAsset,
    MissingController,
    InvalidSkinnedMesh,
    MissingState,
    UnknownState,
    MissingClip,
    InvalidClock,
    SkinningFailed
};

// Local evaluation only. The owner pins immutable inputs and copies pose views
// before they cross a publication or GPU boundary. No scene object is retained.
class AnimatorPlayback final {
public:
    AnimatorPlayback(
        const arp::assets::AnimatedMeshAsset* asset, const AnimatorControllerAsset* controller)
        : asset_(asset), controller_(controller)
    {
        if (controller) {
            animator_ = arp::core::makeUnique<AnimatorControllerRuntime>(*controller);
            std::size_t stateCapacity = 0;
            for (const auto& state : controller->states)
                stateCapacity = std::max(stateCapacity, state.name.size());
            selectedState_.reserve(stateCapacity);
        }
        if (asset)
            player_ = arp::core::makeUnique<SkinnedMeshPlayer>(*asset);
    }

    AnimatorPlayback(const AnimatorPlayback&) = delete;
    AnimatorPlayback& operator=(const AnimatorPlayback&) = delete;

    // Same-input candidate/accepted pairs reuse prepared player/controller
    // buffers. No source pointers or animation evaluation views are copied out.
    bool copyStateFrom(const AnimatorPlayback& source)
    {
        if (asset_ != source.asset_ || controller_ != source.controller_)
            return false;
        if (player_ && !player_->copyStateFrom(*source.player_))
            return false;
        if (animator_ && !animator_->copyStateFrom(*source.animator_))
            return false;
        selectedState_ = source.selectedState_;
        hasPose_ = source.hasPose_;
        return true;
    }

    AnimatorPlaybackStatus evaluate(const arp::core::pmr::String& requestedState,
        const arp::core::pmr::String& defaultState,
        float deltaSeconds)
    {
        if (!asset_)
            return AnimatorPlaybackStatus::MissingAsset;
        if (!controller_ || !animator_)
            return AnimatorPlaybackStatus::MissingController;
        if (!player_ || !player_->valid())
            return AnimatorPlaybackStatus::InvalidSkinnedMesh;
        if (!std::isfinite(deltaSeconds))
            return AnimatorPlaybackStatus::InvalidClock;
        const auto& state = !requestedState.empty() ? requestedState
            : !defaultState.empty()                 ? defaultState
                                                    : controller_->defaultStateName;
        if (state.empty())
            return AnimatorPlaybackStatus::MissingState;
        if (state != selectedState_) {
            if (!animator_->playState(state))
                return AnimatorPlaybackStatus::UnknownState;
            selectedState_ = state;
        }
        const auto status = advanceController(std::max(0.f, deltaSeconds));
        return status == AnimatorPlaybackStatus::Success ? sampleCurrentPose() : status;
    }

    // Ordered domain commands advance controller clocks without resampling all
    // joints at every event. The owner samples once after its accepted prefix.
    AnimatorPlaybackStatus advanceController(float deltaSeconds)
    {
        if (!asset_)
            return AnimatorPlaybackStatus::MissingAsset;
        if (!controller_ || !animator_)
            return AnimatorPlaybackStatus::MissingController;
        if (!std::isfinite(deltaSeconds) || deltaSeconds < 0)
            return AnimatorPlaybackStatus::InvalidClock;
        hasPose_ = false;
        animator_->advance(deltaSeconds);
        if (animator_->activeClipName().empty())
            return AnimatorPlaybackStatus::MissingClip;
        return AnimatorPlaybackStatus::Success;
    }

    AnimatorPlaybackStatus sampleCurrentPose()
    {
        hasPose_ = false;
        if (!player_ || !player_->valid())
            return AnimatorPlaybackStatus::InvalidSkinnedMesh;
        if (!animator_ || animator_->activeClipName().empty())
            return AnimatorPlaybackStatus::MissingClip;
        if (!player_->update(animator_->activeClipName(), animator_->clipTimeSeconds()))
            return AnimatorPlaybackStatus::SkinningFailed;
        hasPose_ = true;
        return AnimatorPlaybackStatus::Success;
    }

    bool playState(std::uint32_t index)
    {
        if (!controller_ || !animator_ || index >= controller_->states.size())
            return false;
        const auto& state = controller_->states[index].name;
        if (!animator_->playState(state))
            return false;
        selectedState_ = state;
        hasPose_ = false;
        return true;
    }

    bool setParameter(std::uint32_t index, const AnimatorParameterData& value)
    {
        if (!controller_ || !animator_ || index >= controller_->parameters.size())
            return false;
        const auto& definition = controller_->parameters[index];
        if (!validParameterData(definition.type, value))
            return false;
        switch (definition.type) {
        case AnimatorParameterType::Bool:
            return animator_->setBool(definition.name, std::get<bool>(value));
        case AnimatorParameterType::Int:
            return animator_->setInt(definition.name, std::get<std::int32_t>(value));
        case AnimatorParameterType::Float:
            return animator_->setFloat(definition.name, std::get<float>(value));
        case AnimatorParameterType::Trigger:
            return true; // Persistent state never arms or clears a trigger.
        }
        return false;
    }

    bool fireTrigger(std::uint32_t index)
    {
        return controller_ && animator_ && index < controller_->parameters.size()
            && controller_->parameters[index].type == AnimatorParameterType::Trigger
            && animator_->fireTrigger(controller_->parameters[index].name);
    }

    const AnimatorControllerRuntime* controllerRuntime() const noexcept { return animator_.get(); }

    const arp::core::pmr::String& stateName() const noexcept { return selectedState_; }

    const arp::core::pmr::String& clipName() const noexcept
    {
        return animator_ ? animator_->activeClipName() : empty_;
    }

    float clipTimeSeconds() const noexcept { return animator_ ? animator_->clipTimeSeconds() : 0; }

    const SkinnedMeshPlayer* player() const noexcept { return player_.get(); }

    bool hasPose() const noexcept { return hasPose_; }

private:
    const arp::assets::AnimatedMeshAsset* asset_;
    const AnimatorControllerAsset* controller_;
    arp::core::UniquePtr<AnimatorControllerRuntime> animator_;
    arp::core::UniquePtr<SkinnedMeshPlayer> player_;
    arp::core::pmr::String selectedState_{&arp::core::defaultCpuMemoryResource()};
    const arp::core::pmr::String empty_{&arp::core::defaultCpuMemoryResource()};
    bool hasPose_ = false;
};
} // namespace animation
