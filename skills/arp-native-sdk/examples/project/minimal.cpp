#include "scene/scene.h"

#include <cstdio>
#include <cstring>

// Count simulation ticks independently of the presentation rate.
class TickCounter final : public arp::scene::Component {
public:
    TickCounter() : Component(UpdateHooks{false, true, false}) {}

    void onFixedUpdate(const arp::scene::SceneUpdateContext&) override { ++ticks; }

    unsigned ticks = 0;
};

int main(int argc, char** argv)
{
    arp::scene::Scene world("MyGame");
    const auto empty = world.structureRevision();
    auto& actor = world.createObject("Actor");
    auto& counter = actor.addComponent<TickCounter>();
    const auto populated = world.structureRevision();
    const auto render = world.renderContextIdentity()->revision();
    auto snapshot = world.extractTraversalSnapshot({16, false});
    if (!snapshot.ok())
        return 1;
    actor.transform().setLocalTranslation({1, 0, 0});
    if (empty == populated || world.structureRevision() != populated
        || world.renderContextIdentity()->revision() == render) {
        std::fputs("ARP-GAME-SCENE-REVISION\n", stderr);
        return 1;
    }
    if (!world.update({1.f / 60, 1, 16, 32}).ok() || world.findObjectByName("Actor") != &actor)
        return 1;
    const bool tight = argc == 2 && std::strcmp(argv[1], "--root-only") == 0;
    const unsigned limit = tight ? 1u : 16u;
    const auto step = world.fixedUpdate({1.f / 60, 1, limit, 32});
    if (counter.ticks != (step.ok() ? 1u : 0u)) {
        std::fputs("ARP-GAME-FIXED-TICK\n", stderr);
        return 1;
    }
    const bool refreshed = world.refreshTraversalSnapshot({limit, false}, snapshot);
    if (!step.ok() || !refreshed) {
        if (refreshed || step.ok() || !snapshot.nodes().empty()
            || snapshot.diagnostic().code
                != arp::scene::SceneDiagnosticCode::TraversalBudgetExceeded) {
            std::fputs("ARP-GAME-SNAPSHOT-INCONSISTENT\n", stderr);
            return 1;
        }
        std::fputs("ARP-GAME-SCENE-BUDGET\n", stderr);
        return 1;
    }
    const auto* node = snapshot.findNode(actor.id());
    if (!node || node->worldTransform.translation.x != actor.local_transform().translation.x) {
        std::fputs("ARP-GAME-SNAPSHOT-INCONSISTENT\n", stderr);
        return 1;
    }
    std::printf("ARP-GAME-READY minimal structure=stable ticks=%u\n", counter.ticks);
}
