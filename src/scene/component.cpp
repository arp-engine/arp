#include "scene/component.h"

#include "reflection/db.h"
#include "scene/scene.h"
#include "scene/script_behavior_component.h"

namespace arp::scene {

Component::Component() : Component(UpdateHooks{true, true, true})
{}

Component::Component(UpdateHooks updates)
    : updates_(updates), reflectionObject_(arp::reflection::object::native_reference(this))
{}

Component::~Component()
{
    reflectionObject_.invalidate_native_reference();
}

void Component::notifyRenderContextChanged()
{
    if (owner_ && owner_->scene())
        owner_->scene()->invalidateRenderContexts();
}

void Component::setEnabled(bool enabled)
{
    if (enabled_ != enabled) {
        notifyRenderContextChanged();
        if (owner_ && owner_->scene())
            owner_->scene()->lifecycleDirty_ = true;
        enabled_ = enabled;
    }
}

void Component::bindNativeReflectionObject()
{
    auto* mostDerived = dynamic_cast<void*>(this);
    // A script class name identifies the script instance, not its native receiver.
    auto* dynamicClass = dynamic_cast<ScriptBehaviorComponent*>(this)
        ? arp::reflection::class_of<ScriptBehaviorComponent>()
        : arp::reflection::db::instance().find_class(scriptTypeName());
    if (dynamicClass == nullptr) {
        dynamicClass = arp::reflection::class_of<Component>();
    }
    bindReflectionObject(arp::reflection::object::native_reference_dynamic(
        mostDerived, dynamicClass, arp::reflection::type_of<Component*>()));
}

void Component::bind(ComponentId id, GameObjectId ownerId, GameObject* owner)
{
    id_ = id;
    ownerId_ = ownerId;
    owner_ = owner;
}

} // namespace arp::scene
