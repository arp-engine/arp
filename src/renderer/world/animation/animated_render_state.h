#pragma once

#include "renderer/world/animation/animation_intent.h"
#include "renderer/world/render_state.h"

namespace arp::renderer {

struct AnimatedRenderProxyState {
    // Animated contributions carry a real, published reference pose for their
    // exact rig version. It is retained in birth context and replaced by the
    // display-owned sampled pose in the live RenderScene, never a dummy draw.
    RenderProxyState proxy;
    std::optional<RenderAnimationState> animation;

    struct Attachment {
        // Display identity only. Parent must exist in the same complete state.
        RenderWorldObjectId parent;
        // Absent attaches to the parent root. Present requires its animated rig.
        std::optional<std::uint32_t> joint;
        core::Mat4 localTransform = core::Mat4::identity();
        core::Vec3 localBoundsMin{}, localBoundsMax{};
    };

    std::optional<Attachment> attachment;
};

struct AnimatedRenderState {
    RenderStamp stamp;
    renderer::RenderEnvironment environment;
    core::pmr::Vector<AnimatedRenderProxyState> objects{&core::defaultCpuMemoryResource()};
    AnimatedRenderState() = default;

    AnimatedRenderState(const AnimatedRenderState& other) : AnimatedRenderState() { *this = other; }

    AnimatedRenderState& operator=(const AnimatedRenderState&) = default;
    AnimatedRenderState(AnimatedRenderState&&) noexcept = default;
    AnimatedRenderState& operator=(AnimatedRenderState&&) noexcept = default;
};

struct AnimatedRenderLifecycleEvent {
    RenderLifecycleKind kind = RenderLifecycleKind::Created;
    AnimatedRenderProxyState object;
    // Present only on Updated. Full intent is applied before this action.
    std::optional<RenderAnimationAction> action;
};

struct AnimatedRenderEvents {
    std::uint64_t epoch = 0, firstSequence = 0, lastSequence = 0, tick = 0;
    double simulationTime = 0;
    core::pmr::Vector<AnimatedRenderLifecycleEvent> records{&core::defaultCpuMemoryResource()};
    AnimatedRenderEvents() = default;

    AnimatedRenderEvents(const AnimatedRenderEvents& other) : AnimatedRenderEvents()
    {
        *this = other;
    }

    AnimatedRenderEvents& operator=(const AnimatedRenderEvents&) = default;
    AnimatedRenderEvents(AnimatedRenderEvents&&) noexcept = default;
    AnimatedRenderEvents& operator=(AnimatedRenderEvents&&) noexcept = default;
};

using AnimatedRenderExchange = RenderExchange<AnimatedRenderState, AnimatedRenderEvents>;
} // namespace arp::renderer
