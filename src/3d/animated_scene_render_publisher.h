#pragma once

#include "renderer/world/animation/animated_render_graph.h"
#include "renderer/world/animation/animated_render_state.h"
#include "renderer/world/animation/animation_intent_validation.h"
#include "scene/scene_render_publisher.h"

namespace arp::scene3d {

// A producer-local binding. GameObjectId is used only by the scene mapping;
// publication copies the optional intent and owning resource versions by value.
struct AnimatedSceneRenderBinding : scene::SceneRenderBinding {
    std::optional<renderer::RenderAnimationState> animation;
    core::ArrayView<const renderer::RenderAnimationAction> actions;
    std::optional<renderer::AnimatedRenderProxyState::Attachment> attachment;

    struct AttachmentParent {
        scene::GameObjectId object;
        std::uint32_t channel = 0;
    };

    // Resolve a logical parent on the producer, including first publication.
    // attachment.parent must be empty when this source mapping is supplied.
    std::optional<AttachmentParent> attachmentParent;
};

struct AnimatedSceneProxyPublication {
    using Binding = AnimatedSceneRenderBinding;
    using Object = renderer::AnimatedRenderProxyState;
    using State = renderer::AnimatedRenderState;
    using Events = renderer::AnimatedRenderEvents;
    using Exchange = renderer::AnimatedRenderExchange;
    using Graph = renderer::AnimatedRenderGraph;

    struct History {
        renderer::RenderAnimationState intent;
        bool animated = false;
    };

    static void validateHistory(const Object& object, History& history)
    {
        if (object.animation) {
            if (!renderer::AnimationIntentContract::validSuccessor(
                    history.intent, history.animated, *object.animation))
                throw core::DiagnosticError("ANIMATED-SCENE-PRESENTATION-EPOCH");
            history.intent = *object.animation;
        }
        history.animated = bool(object.animation);
    }

    static renderer::RenderProxyState& proxy(Object& object) noexcept { return object.proxy; }

    static void assign(const Binding& binding, Object& object, double simulationTime)
    {
        object.animation = binding.animation;
        object.attachment = binding.attachmentParent ? std::nullopt : binding.attachment;
        if (!renderer::AnimationIntentValidation::valid(object, simulationTime))
            throw core::DiagnosticError("ANIMATED-SCENE-PRESENTATION-INTENT");
    }

    template <class Append>
    static void appendEvents(
        const Binding& binding, const Object* previous, const Object& object, const Append& append)
    {
        if (previous
            && (bool(previous->animation) != bool(object.animation)
                || (object.animation
                    && !renderer::AnimationIntentValidation::sameIntent(
                        *previous->animation, *object.animation))))
            append(renderer::AnimatedRenderLifecycleEvent{
                renderer::RenderLifecycleKind::Updated, object});
        for (const auto& action : binding.actions) {
            if (!renderer::AnimationIntentValidation::validAction(object, action))
                throw core::DiagnosticError("ANIMATED-SCENE-PRESENTATION-ACTION");
            append(renderer::AnimatedRenderLifecycleEvent{
                renderer::RenderLifecycleKind::Updated, object, action});
        }
    }

    template <class Resolver>
    static void resolve(
        const Binding& binding, Object& object, double time, const Resolver& resolve)
    {
        if (binding.attachmentParent) {
            if (!binding.attachment || binding.attachment->parent.valid())
                throw core::DiagnosticError("ANIMATED-SCENE-PRESENTATION-ATTACHMENT");
            const auto* parent =
                resolve(binding.attachmentParent->object, binding.attachmentParent->channel);
            if (!parent)
                throw core::DiagnosticError("ANIMATED-SCENE-PRESENTATION-PARENT");
            object.attachment = binding.attachment;
            object.attachment->parent = parent->proxy.id;
        }
        if (!renderer::AnimationIntentValidation::valid(object, time))
            throw core::DiagnosticError("ANIMATED-SCENE-PRESENTATION-INTENT");
    }
};

using AnimatedSceneRenderPublisher =
    scene::TypedSceneRenderPublisher<AnimatedSceneProxyPublication>;
} // namespace arp::scene3d
