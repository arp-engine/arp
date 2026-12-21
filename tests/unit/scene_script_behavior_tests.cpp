#include "scene/scene.h"
#include "scene/script_behavior_component.h"

#include <array>
#include <cassert>
#include <string>
#include <string_view>
#include <vector>

namespace {

using arp::scene::SceneUpdateContext;
using arp::scene::ScriptBehaviorComponent;

void lifecycle_hooks_are_ordered_and_forward_context()
{
    std::vector<std::string> hooks;
    SceneUpdateContext received{};
    ScriptBehaviorComponent component([&](const char* hook, const SceneUpdateContext& context) {
        hooks.emplace_back(hook);
        received = context;
        return true;
    });

    const SceneUpdateContext context{0.25f, 42u};
    component.onEnable(context);
    component.onStart(context);
    component.onUpdate(context);
    component.onLateUpdate(context);
    component.onDisable(context);
    component.onDestroy(context);

    const std::vector<std::string> expected{
        "on_enable", "on_start", "on_update", "on_late_update", "on_disable", "on_destroy"};
    assert(hooks == expected);
    assert(received.deltaSeconds == 0.25f);
    assert(received.frameIndex == 42u);
    assert(!component.failed());
    assert(component.failureHook() == nullptr);
}

void failed_hook_stops_later_dispatch()
{
    std::vector<std::string> hooks;
    ScriptBehaviorComponent component([&](const char* hook, const SceneUpdateContext&) {
        hooks.emplace_back(hook);
        return std::string(hook) != "on_update";
    });

    SceneUpdateContext context{};
    component.onEnable(context);
    component.onStart(context);
    component.onUpdate(context);
    component.onLateUpdate(context);
    component.onDestroy(context);

    assert((hooks == std::vector<std::string>{"on_enable", "on_start", "on_update"}));
    assert(component.failed());
    assert(std::string(component.failureHook()) == "on_update");
}

void missing_callback_is_a_noop()
{
    ScriptBehaviorComponent component;
    SceneUpdateContext context{};
    component.onEnable(context);
    component.onStart(context);
    component.onUpdate(context);
    component.onLateUpdate(context);
    component.onDisable(context);
    component.onDestroy(context);
    assert(!component.failed());
}

void scene_update_dispatches_script_components_and_fails_closed()
{
    std::vector<std::string> hooks;
    arp::scene::Scene scene;
    auto& object = scene.createObject("scripted");
    assert(scene.reparent(object.id(), scene.rootId()).ok());
    object.addComponent<ScriptBehaviorComponent>([&](const char* hook, const SceneUpdateContext&) {
        hooks.emplace_back(hook);
        return true;
    });

    const auto first = scene.update({0.016f, 1u, 16u});
    assert(first.ok());
    assert((
        hooks == std::vector<std::string>{"on_enable", "on_start", "on_update", "on_late_update"}));

    arp::scene::Scene failedScene;
    auto& failedObject = failedScene.createObject("failed-script");
    assert(failedScene.reparent(failedObject.id(), failedScene.rootId()).ok());
    failedObject.addComponent<ScriptBehaviorComponent>(
        [](const char* hook, const SceneUpdateContext&) {
            return std::string(hook) != "on_update";
        });
    const auto failed = failedScene.update({0.016f, 1u, 16u});
    assert(!failed.ok());
    assert(failed.diagnostic().code == arp::scene::SceneDiagnosticCode::ScriptExecutionFailed);
    assert(failed.diagnostic().message.find("on_update") != arp::core::pmr::String::npos);
    assert(!failedScene.fixedUpdate({}).ok());
}

// Native teardown must release ownership even when no gameplay hook is allowed.
class LifecycleProbe final : public arp::scene::Component {
public:
    LifecycleProbe(
        std::array<int, 8>& calls, int& destructors, UpdateHooks updates = {true, true, true})
        : Component(updates), calls_(calls), destructors_(destructors)
    {}

    ~LifecycleProbe() override { ++destructors_; }

    void onEnable(const SceneUpdateContext&) override { ++calls_[0]; }

    void onStart(const SceneUpdateContext&) override { ++calls_[1]; }

    void onUpdate(const SceneUpdateContext&) override { ++calls_[2]; }

    void onFixedUpdate(const SceneUpdateContext&) override { ++calls_[3]; }

    void onLateUpdate(const SceneUpdateContext&) override { ++calls_[4]; }

    void onEvent(const arp::scene::SceneEvent&) override { ++calls_[5]; }

    void onDisable(const SceneUpdateContext&) override { ++calls_[6]; }

    void onDestroy(const SceneUpdateContext&) override { ++calls_[7]; }

private:
    std::array<int, 8>& calls_;
    int& destructors_;
};

void native_phase_selection_preserves_lifecycle_and_events()
{
    using namespace arp::scene;
    std::array<int, 8> fixed{}, display{}, idle{};
    int destructors = 0;
    Scene scene;
    scene.configureEventCapacity(1);
    auto& owner = scene.createObject("phases");
    owner.addComponent<LifecycleProbe>(
        fixed, destructors, Component::UpdateHooks{false, true, false});
    owner.addComponent<LifecycleProbe>(
        display, destructors, Component::UpdateHooks{true, false, true});
    owner.addComponent<LifecycleProbe>(idle, destructors, Component::UpdateHooks{});
    assert(scene.update({}).ok() && scene.fixedUpdate({}).ok());
    assert(!scene.update({0, 0, 2, 4}).ok());
    assert(owner.send_event("event", {}) && scene.dispatchEvents({}).ok());
    owner.setActive(false);
    assert(scene.fixedUpdate({}).ok() && scene.update({}).ok());
    owner.setActive(true);
    assert(scene.fixedUpdate({}).ok() && scene.update({}).ok());
    assert(scene.destroyObject(owner.id()).ok());
    assert((fixed == std::array<int, 8>{2, 1, 0, 2, 0, 1, 2, 1}));
    assert((display == std::array<int, 8>{2, 1, 2, 0, 2, 1, 2, 1}));
    assert((idle == std::array<int, 8>{2, 1, 0, 0, 0, 1, 2, 1}));
    assert(destructors == 3);
}

void scheduler_rechecks_budgets_and_observes_mutations_at_the_right_boundary()
{
    using namespace arp::scene;
    std::array<int, 8> oldCalls{}, newCalls{};
    int destructors = 0;
    Scene scene;
    auto& first = scene.createObject("first");
    auto& second = scene.createObject("second");
    auto& parent = scene.createObject("parent");
    const auto oldId = second.addComponent<LifecycleProbe>(oldCalls, destructors).id();
    bool mutate = false;
    first.addComponent<ScriptBehaviorComponent>([&](const char* hook, const SceneUpdateContext&) {
        if (mutate && std::string(hook) == "on_fixed_update") {
            mutate = false;
            assert(second.removeComponent(oldId));
            second.addComponent<LifecycleProbe>(newCalls, destructors);
            // Refreshing the new traversal must not replace this dispatch's
            // component list or advance its lifecycle.
            assert(scene.extractTraversalSnapshot({4, false}).ok());
            assert(newCalls[0] == 0 && newCalls[3] == 0);
        }
        return true;
    });
    assert(scene.update({}).ok());
    const auto initialOrder = scene.structureRevision();
    const auto rendered = scene.renderContextIdentity()->revision();
    second.transform().setLocalTranslation({1, 2, 3});
    assert(scene.renderContextIdentity()->revision() != rendered);
    assert(scene.structureRevision() == initialOrder);
    assert(!scene.update({0, 0, 3, 6}).ok());
    assert(!scene.fixedUpdate({0, 0, 4, 5}).ok());
    assert(oldCalls[2] == 1 && oldCalls[3] == 0);
    scene.configureEventCapacity(1);
    assert(second.send_event("event", {}));
    assert(scene.dispatchEvents({}).ok() && oldCalls[5] == 1);
    mutate = true;
    assert(scene.fixedUpdate({0, 0, 4, 6}).ok());
    assert(scene.structureRevision() != initialOrder);
    assert(!mutate && oldCalls[3] == 0 && oldCalls[6] == 1 && oldCalls[7] == 1);
    assert(destructors == 1 && newCalls[0] == 0 && newCalls[3] == 0);
    assert(scene.fixedUpdate({}).ok());
    assert(newCalls[0] == 1 && newCalls[1] == 1 && newCalls[3] == 1);
    assert(second.getComponent<LifecycleProbe>() != nullptr);
    assert(second.getComponent<Component>() == &second.transform());
    const auto full = scene.extractTraversalSnapshot({4});
    const auto compact = scene.extractTraversalSnapshot({4, false});
    assert(full.ok() && compact.ok() && full.nodes().size() == compact.nodes().size());
    assert(full.requireNode(second.id()).componentIds == second.componentIds());
    assert(compact.requireNode(second.id()).componentIds.empty());
    assert(compact.requireNode(second.id()).transformComponentId == second.transform().id());
    assert(!scene.extractTraversalSnapshot({3, false}).ok());
    const auto beforeReparent = scene.structureRevision();
    parent.setActive(false);
    parent.transform().setEnabled(false);
    assert(scene.structureRevision() == beforeReparent);
    assert(scene.reparent(second.id(), parent.id()).ok());
    assert(scene.structureRevision() != beforeReparent);
    assert(scene.update({}).ok() && newCalls[6] == 1 && newCalls[2] == 0);
    assert(scene.reparent(second.id(), scene.rootId()).ok());
    assert(scene.update({}).ok() && newCalls[0] == 2 && newCalls[1] == 1 && newCalls[2] == 1);
    const auto beforeDestroy = scene.structureRevision();
    assert(scene.destroyObject(second.id()).ok());
    assert(scene.structureRevision() != beforeDestroy);
    assert(scene.update({0, 0, 3, 4}).ok() && destructors == 2);
    int visited = 0;
    assert(!scene.visitRenderObjects(3, [&](const GameObject& object, const Transform&) {
        ++visited;
        assert(object.id() == scene.rootId());
        first.setActive(false);
        return true;
    }));
    assert(visited == 1);
    assert(scene.visitRenderObjects(3, [&](const GameObject& object, const Transform&) {
        ++visited;
        return object.id() == scene.rootId();
    }));
    assert(visited == 2);
}

void settled_scheduler_observes_activation_and_failures()
{
    using namespace arp::scene;
    std::array<int, 8> calls{};
    int destructors = 0;
    Scene scene;
    auto& writer = scene.createObject("writer");
    auto& parent = scene.createObject("parent");
    auto& child = scene.createObject("child");
    assert(scene.reparent(child.id(), parent.id()).ok());
    auto& probe = child.addComponent<LifecycleProbe>(calls, destructors);
    bool disable = false;
    bool hide = false;
    writer.addComponent<ScriptBehaviorComponent>([&](const char* hook, const SceneUpdateContext&) {
        if (disable && std::string_view(hook) == "on_fixed_update")
            probe.setEnabled(false);
        if (hide && std::string_view(hook) == "on_update")
            parent.setActive(false);
        return true;
    });
    assert(scene.update({}).ok());
    const auto revision = scene.structureRevision();
    disable = true;
    assert(scene.fixedUpdate({}).ok());
    assert(calls[3] == 0 && calls[6] == 0);
    assert(scene.fixedUpdate({}).ok() && calls[6] == 1);
    disable = false;
    probe.setEnabled(true);
    assert(scene.fixedUpdate({}).ok() && calls[0] == 2 && calls[3] == 1);
    hide = true;
    assert(scene.update({}).ok() && calls[2] == 1 && calls[4] == 1);
    assert(scene.update({}).ok() && calls[6] == 2);
    hide = false;
    parent.setActive(true);
    assert(scene.update({}).ok() && calls[0] == 3 && calls[1] == 1 && calls[4] == 2);
    assert(scene.structureRevision() == revision);

    int declaredCalls = 0;
    writer.addComponent<ScriptBehaviorComponent>(
        "FixedOnly",
        arp::reflection::object::undefined(),
        [&](const char* hook, const SceneUpdateContext&) {
            const std::string_view name(hook);
            assert(name != "on_update" && name != "on_late_update");
            if (name == "on_fixed_update")
                ++declaredCalls;
            return true;
        },
        ScriptBehaviorComponent::UpdateHooks{false, true, false});
    assert(scene.update({}).ok() && scene.fixedUpdate({}).ok() && scene.update({}).ok());
    assert(declaredCalls == 1);

    for (int path = 0; path < 3; ++path) {
        Scene world;
        int ticks = 0;
        world.createObject("before").addComponent<ScriptBehaviorComponent>(
            [&](const char* hook, const SceneUpdateContext&) {
                if (std::string_view(hook) == "on_fixed_update")
                    ++ticks;
                return true;
            });
        auto& later = world.createObject("later").addComponent<ScriptBehaviorComponent>(
            [](const char* hook, const SceneUpdateContext&) {
                return std::string_view(hook) != "on_update";
            });
        later.setEventInvoke([](const SceneEvent&) {
            return false;
        });
        later.setPhysicsEventInvoke([](const char*, GameObject*) {
            return false;
        });
        assert(world.fixedUpdate({}).ok() && ticks == 1);
        if (path == 0)
            later.onUpdate({});
        else if (path == 1)
            later.onEvent({later.ownerId(), "event", {}});
        else
            assert(!later.dispatchPhysicsEvent("on_collision_enter", nullptr));
        assert(later.failed());
        assert(!world.fixedUpdate({}).ok() && ticks == 1);
        assert(!world.fixedUpdate({}).ok() && ticks == 1);
    }
}

void passive_scene_rejects_dispatch_and_cleans_up_without_hooks()
{
    using namespace arp::scene;
    std::array<int, 8> calls{};
    int destructors = 0;
    {
        Scene document("authoring", SceneId::fromValue(7), SceneExecutionMode::Passive);
        assert(document.executionMode() == SceneExecutionMode::Passive);
        document.configureEventCapacity(4);
        document.addComponent<LifecycleProbe>(calls, destructors);
        auto& object = document.createObject("component removal");
        auto& probe = object.addComponent<LifecycleProbe>(calls, destructors);
        const auto reject = [](const SceneUpdateResult& result) {
            assert(!result.ok() && result.visitedObjectCount() == 0);
            assert(result.diagnostic().code == SceneDiagnosticCode::PassiveExecutionRejected);
            assert(result.diagnostic().message == "ARP-SCENE-PASSIVE-EXECUTION");
        };
        reject(document.update({0.25f, 1, 16}));
        reject(document.fixedUpdate({0.25f, 1, 16}));
        assert(!object.send_event("must not queue", {}));
        reject(document.dispatchEvents({}));
        reject(document.dispatchPhysicsEvents({}, {}));
        assert(document.extractTraversalSnapshot({}).ok());
        auto& script = object.addComponent<ScriptBehaviorComponent>(
            [&](const char*, const SceneUpdateContext&) {
                ++calls[2];
                return true;
            });
        script.setEventInvoke([&](const SceneEvent&) {
            ++calls[5];
            return true;
        });
        script.setPhysicsEventInvoke([&](const char*, GameObject*) {
            ++calls[5];
            return true;
        });
        script.onUpdate({});
        script.onEvent({object.id(), "direct", {}});
        assert(!script.dispatchPhysicsEvent("on_collision_enter", &object));
        assert(script.failed() && script.failureDiagnostic() == "ARP-SCENE-PASSIVE-EXECUTION");
        assert(object.removeComponent(probe.id()));
        assert(destructors == 1);
        auto& parent = document.createObject("parent");
        auto& child = document.createObject("child");
        child.addComponent<LifecycleProbe>(calls, destructors);
        assert(document.reparent(child.id(), parent.id()).ok());
        assert(document.destroyObject(parent.id()).ok());
        assert(destructors == 2);
        {
            Scene::RestorationTransaction rollback(document);
            document.createObject("failed candidate")
                .addComponent<LifecycleProbe>(calls, destructors);
        }
        assert(destructors == 3);
        document.createObject("close").addComponent<LifecycleProbe>(calls, destructors);
    }
    assert(destructors == 5);
    assert((calls == std::array<int, 8>{}));

    {
        Scene runtime;
        assert(runtime.executionMode() == SceneExecutionMode::Runtime);
        runtime.configureEventCapacity(1);
        auto& object = runtime.createObject("runtime");
        object.addComponent<LifecycleProbe>(calls, destructors);
        assert(runtime.update({}).ok());
        assert(runtime.fixedUpdate({}).ok());
        assert(object.send_event("runtime event", {}));
        assert(runtime.dispatchEvents({}).ok());
    }
    assert((calls == std::array<int, 8>{1, 1, 1, 1, 1, 1, 1, 1}));
    assert(destructors == 6);
}

} // namespace

int main()
{
    lifecycle_hooks_are_ordered_and_forward_context();
    failed_hook_stops_later_dispatch();
    missing_callback_is_a_noop();
    scene_update_dispatches_script_components_and_fails_closed();
    scheduler_rechecks_budgets_and_observes_mutations_at_the_right_boundary();
    native_phase_selection_preserves_lifecycle_and_events();
    settled_scheduler_observes_activation_and_failures();
    passive_scene_rejects_dispatch_and_cleans_up_without_hooks();
    return 0;
}
