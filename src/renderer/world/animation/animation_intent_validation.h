#pragma once

#include "core/math/affine_bounds.h"
#include "renderer/scene/skin_mesh_resource.h"
#include "renderer/world/animation/animated_render_state.h"
#include "renderer/world/animation/animation_rig_capture.h"

namespace arp::renderer {

// Shared producer/display admission. This checks owning immutable facts, never
// component state, and does not confer publication or native drawing authority.
class AnimationIntentValidation final : public AnimationIntentContract {
public:
    static bool valid(const AnimatedRenderProxyState& object, double simulationTime)
    {
        if (object.attachment) {
            const auto& link = *object.attachment;
            core::Vec3 low{}, high{};
            if (!link.parent.valid() || link.parent == object.proxy.id
                || !core::tryTransformAffineBounds(
                    link.localTransform, link.localBoundsMin, link.localBoundsMax, low, high))
                return false;
        }
        if (!object.animation)
            return true;
        const auto& intent = *object.animation;
        const auto* proxy = std::get_if<renderer::SkinnedMeshProxy>(&object.proxy.payload);
        if (!proxy || !validIntent(intent, simulationTime)
            || !renderer::validSkinResources(proxy->mesh, proxy->pose))
            return false;
        const auto& mesh = static_cast<const renderer::SkinMeshResource&>(*proxy->mesh.data);
        return AnimationRigCapture::matches(intent.asset->mesh().skeleton, *mesh.rig());
    }

    static bool validAction(
        const AnimatedRenderProxyState& object, const RenderAnimationAction& action)
    {
        if (!object.animation || !object.animation->asset)
            return false;
        const auto& controller = object.animation->asset->controller();
        switch (action.kind) {
        case AnimationActionKind::Trigger:
            return action.index < controller.parameters.size()
                && controller.parameters[action.index].type
                == animation::AnimatorParameterType::Trigger;
        case AnimationActionKind::PlayState:
            return action.index < controller.states.size();
        }
        return false;
    }
};
} // namespace arp::renderer
