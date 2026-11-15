#pragma once

#include "renderer/world/animation/animation_parameter_state.h"

namespace arp::renderer {

struct RenderAnimationState {
    core::SharedPtr<const animation::AnimatorPlaybackAsset> asset;
    std::uint32_t stateIndex = 0;
    // Immutable playback lifetime. Explicit commands can restart within it.
    std::uint64_t playbackEpoch = 0;
    double startSimulationTime = 0;
    core::SharedPtr<const AnimationParameterState> parameters;
};

enum class AnimationActionKind { Trigger, PlayState };

struct RenderAnimationAction {
    AnimationActionKind kind = AnimationActionKind::Trigger;
    std::uint32_t index = 0;
};

class AnimationIntentContract {
public:
    static bool validIntent(const RenderAnimationState& intent, double time)
    {
        return intent.asset && intent.playbackEpoch && std::isfinite(time)
            && std::isfinite(intent.startSimulationTime) && intent.startSimulationTime >= 0
            && intent.startSimulationTime <= time
            && intent.stateIndex < intent.asset->controller().states.size()
            && (!intent.parameters || sameOwner(intent.parameters->asset(), intent.asset));
    }

    template <class T>
    static bool sameOwner(const core::SharedPtr<const T>& a, const core::SharedPtr<const T>& b)
    {
        return a == b && !a.owner_before(b) && !b.owner_before(a);
    }

    static bool sameIntent(const RenderAnimationState& a, const RenderAnimationState& b)
    {
        return sameOwner(a.asset, b.asset) && a.playbackEpoch == b.playbackEpoch
            && a.startSimulationTime == b.startSimulationTime && a.stateIndex == b.stateIndex
            && sameOwner(a.parameters, b.parameters);
    }

    static bool validSuccessor(
        const RenderAnimationState& previous, bool animated, const RenderAnimationState& next)
    {
        return !previous.playbackEpoch || next.playbackEpoch > previous.playbackEpoch
            || (animated && next.playbackEpoch == previous.playbackEpoch
                && sameOwner(previous.asset, next.asset)
                && previous.startSimulationTime == next.startSimulationTime);
    }
};
} // namespace arp::renderer
