#include "../native/engine_physics.h"
#include "../native/player_locomotion.h"
#include "core/diagnostics/diagnostic_error.h"

#include <cassert>
#include <cmath>
#include <cstdio>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

using namespace arp;
using namespace arp::physics;
using namespace arp::jimao::native;

namespace {
PhysicsWorldConfig worldConfig()
{
    PhysicsWorldConfig result;
    result.maxBodies = 32;
    result.maxBodyPairs = 32 * 32;
    result.maxContactConstraints = 32;
    result.collisionSteps = result.integrationSubSteps = 1;
    result.gravity = {0, -21, 0};
    return result;
}

KinematicCapsuleConfig capsuleConfig()
{
    // Jimao source radius/step/snap; explicit engine solver profile: 2mm
    // skin, 45-degree walkable slope, .11mm stationary cutoff, three slides.
    return {0.32f, 0.002f, 0.42f, 0.42f, 0.70710678f, 0.00011f, 3};
}

class OnlyBody final : public PhysicsBodyQueryFilter {
public:
    PhysicsBodyHandle allowed;

    bool accepts(PhysicsBodyHandle body) const noexcept override { return body == allowed; }
};

void queryPredicates()
{
    PhysicsWorldDiagnostic diagnostic;
    auto world = createPhysicsWorld(diagnostic);
    assert(world && world->init(worldConfig()));
    RigidBodyDesc desc;
    desc.motionType = BodyMotionType::Static;
    desc.layer = CollisionLayer::Static;
    desc.shape.halfExtents = {.5f, 1, .5f};
    const auto nearBody = world->createBody(desc, {0, 1, 0}, {0, 0, 0, 1});
    const auto farBody = world->createBody(desc, {3, 1, 0}, {0, 0, 0, 1});
    assert(nearBody.valid() && farBody.valid());
    OnlyBody only;
    only.allowed = farBody;
    RaycastQuery ray;
    ray.origin = {-3, 1, 0};
    ray.direction = {1, 0, 0};
    ray.distance = 10;
    RaycastHit rayHit;
    assert(world->raycast(ray, rayHit) && rayHit.body == nearBody);
    ray.filter.bodyFilter = &only;
    assert(world->raycast(ray, rayHit) && rayHit.body == farBody);
    ray.filter.ignoredBody = farBody;
    assert(!world->raycast(ray, rayHit));
    assert(world->lastDiagnostic().code == PhysicsWorldDiagnostic::Code::None);
    CapsuleSweepQuery sweep;
    sweep.center = {-3, 1, 0};
    sweep.radius = .32f;
    sweep.halfHeight = .58f;
    sweep.displacement = {8, 0, 0};
    sweep.filter.bodyFilter = &only;
    CapsuleSweepHit sweepHit;
    assert(world->sweepCapsule(sweep, sweepHit) && sweepHit.body == farBody);
    CapsuleOverlapQuery overlap;
    overlap.center = {0, 1, 0};
    overlap.radius = .32f;
    overlap.halfHeight = .58f;
    assert(world->overlapsCapsule(overlap));
    overlap.filter.bodyFilter = &only;
    assert(!world->overlapsCapsule(overlap));
    overlap.center.x = 3;
    assert(world->overlapsCapsule(overlap));
    only.allowed = {};
    assert(!world->overlapsCapsule(overlap));
    assert(!world->sweepCapsule(sweep, sweepHit));
    assert(world->lastDiagnostic().code == PhysicsWorldDiagnostic::Code::None);
    std::puts("PASS real engine body predicates: ray, capsule sweep, overlap, ignored body");
}

void collisionAndMetadata()
{
    EnginePhysics world(worldConfig(), capsuleConfig());
    const auto floor = world.addBox({{-20, -1, -20}, {20, 0, 20}, "concrete", "floor"});
    const auto playerOnly =
        world.addBox({{1, 0, -3}, {1.5f, 3, 3}, "metal", "player-only", false, false, true});
    const auto bulletOnly =
        world.addBox({{3, 0, -3}, {3.5f, 3, 3}, "wood", "bullet-only", false, true, false});
    const auto hit = world.raycast({0, 1, 0}, {1, 0, 0}, 10);
    assert(hit && hit->body == bulletOnly && hit->surface == "wood");
    assert(std::abs(hit->distance - 3) < .005f);
    KinematicCapsuleState state{{0, .002f, 0}, {6.4f, 0, 0}, 1.8f, true};
    assert(world.canOccupy(state));
    for (int i = 0; i < 30; ++i) {
        state.velocity = {6.4f, -.175f, 0};
        world.move(state, 1.0f / 60, true);
    }
    assert(state.feet.x < .69f && state.feet.x > .65f && state.grounded && state.support == floor);
    world.remove(playerOnly);
    state.feet = {2, .002f, 0};
    for (int i = 0; i < 30; ++i) {
        state.velocity = {6.4f, -.175f, 0};
        world.move(state, 1.0f / 60, true);
    }
    assert(state.feet.x > 5); // bullet-only body cannot block actual engine capsule.
    world.remove(bulletOnly);
    bool rejected = false;
    try {
        world.surface(bulletOnly);
    } catch (const core::DiagnosticError&) {
        rejected = true;
    }
    assert(rejected);
    rejected = false;
    try {
        world.addBox({{0, 0, 0}, {0, 1, 1}, "metal"});
    } catch (const core::DiagnosticError&) {
        rejected = true;
    }
    assert(rejected && world.colliders().size() == 1);
    std::puts(
        "PASS real engine collision, surfaces, bullet/player filters, stale and degenerate rejection");
}

void motorStepsAndClearance()
{
    EnginePhysics world(worldConfig(), capsuleConfig());
    world.addBox({{-20, -1, -20}, {20, 0, 20}, "concrete"});
    world.addBox({{1, 0, -1}, {4, .4f, 1}, "metal", "step"});
    world.addBox({{1, 0, 3}, {4, 1, 5}, "metal", "too-high"});
    world.addBox({{-4, 1.3f, 3}, {-1, 2, 5}, "metal", "ceiling"});
    KinematicCapsuleState stair{{0, .002f, 0}, {}, 1.8f, true};
    bool stepped = false;
    for (int i = 0; i < 45; ++i) {
        stair.velocity = {3.8f, -.175f, 0};
        stepped |= world.move(stair, 1.0f / 60, true).stepped;
    }
    std::printf("stair result: step=%d feet=(%.8f %.8f %.8f) grounded=%d\n",
        stepped,
        stair.feet.x,
        stair.feet.y,
        stair.feet.z,
        stair.grounded);
    assert(stair.feet.x > 2 && stair.feet.y > .395f && stair.feet.y < .41f);
    KinematicCapsuleState blocked{{0, .002f, 4}, {}, 1.8f, true};
    for (int i = 0; i < 45; ++i) {
        blocked.velocity = {3.8f, -.175f, 0};
        world.move(blocked, 1.0f / 60, true);
    }
    assert(blocked.feet.x < .69f && blocked.feet.y < .01f);
    KinematicCapsuleState crouched{{-2, .002f, 4}, {}, 1.15f, true};
    assert(world.canOccupy(crouched));
    crouched.height = 1.8f;
    assert(!world.canOccupy(crouched));
    crouched.height = 1.15f;
    crouched.velocity.y = 6;
    bool hitCeiling = false;
    for (int i = 0; i < 10; ++i) {
        hitCeiling |= world.move(crouched, 1.0f / 60, false).hitCeiling;
        crouched.velocity.y -= 21.0f / 60;
    }
    assert(hitCeiling);
    std::puts("PASS real engine stair acceptance/rejection, crouch overlap and ceiling contact");
}

void atomicFailure()
{
    PhysicsWorldDiagnostic diagnostic;
    auto world = createPhysicsWorld(diagnostic);
    assert(world);
    KinematicCapsuleController controller(*world, capsuleConfig());
    KinematicCapsuleState state{{1, 2, 3}, {1, 0, 0}, 1.8f, false};
    const auto before = state;
    const auto result = controller.move(state, 1.0f / 60, {});
    assert(!result.success && state.feet.x == before.feet.x && state.feet.y == before.feet.y);
    assert(world->init(worldConfig()));
    assert(!controller.move(state, -1, {}).success);
    assert(!controller.move(state, 1, {}).success);
    state.height = .5f;
    assert(!controller.testPlacement(state, {}).success);
    std::puts("PASS engine query failure is atomic; invalid state and delta fail closed");
}

void playerLocomotion()
{
    EnginePhysics world(worldConfig(), PlayerLocomotion::capsuleProfile());
    auto floor = world.addBox({{-40, -1, -30}, {40, 0, 30}, "concrete"});
    PlayerLocomotion player(world);
    player.reset({0, 0, 0}, 0);
    PlayerMotionInput input;
    input.forward = 1;
    for (int i = 0; i < 60; ++i)
        player.update(input, 1.0f / 60);
    assert(std::abs(player.state().speed - 3.8f) < .001f && player.state().capsule.feet.z < -3);
    input.sprint = true;
    for (int i = 0; i < 60; ++i)
        player.update(input, 1.0f / 60);
    assert(std::abs(player.state().speed - 6.4f) < .001f && player.state().sprinting);
    input.ads = 1;
    for (int i = 0; i < 60; ++i)
        player.update(input, 1.0f / 60);
    assert(std::abs(player.state().speed - 2.4f) < .001f && !player.state().sprinting);
    assert(std::abs(player.state().fieldOfView - 52) < .03f);
    input.ads = 0;
    input.crouch = true;
    for (int i = 0; i < 60; ++i)
        player.update(input, 1.0f / 60);
    assert(std::abs(player.state().speed - 1.9f) < .001f && player.state().crouching);
    assert(player.state().capsule.height == 1.15f);
    input = {};
    input.lookX = .3f;
    input.lookY = 3;
    player.update(input, 1.0f / 60);
    assert(player.state().pitch == -1.5f && std::abs(core::length(player.forward()) - 1) < 1e-6f);
    player.reset({0, 0, 0}, 0);
    input = {};
    input.jumpPressed = true;
    assert(player.update(input, 1.0f / 60).jumped);
    input.jumpPressed = false;
    float apex = 0;
    unsigned landed = 0;
    for (int i = 0; i < 120; ++i) {
        landed += player.update(input, 1.0f / 60).landed;
        apex = std::max(apex, player.state().capsule.feet.y);
    }
    assert(apex > .99f && apex < 1.01f && landed == 1 && player.state().capsule.grounded);
    // Input pressed shortly before landing survives until the next grounded update.
    player.reset({0, 2, 0}, 0);
    bool buffered = false, bufferJump = false;
    for (int i = 0; i < 100; ++i) {
        const auto& state = player.state().capsule;
        input.jumpPressed = !buffered && state.feet.y < .15f && !state.grounded;
        buffered |= input.jumpPressed;
        bufferJump |= player.update(input, 1.0f / 60).jumped;
    }
    assert(buffered && bufferJump);
    player.reset({0, 0, 0}, 0);
    input = {};
    player.update(input, 1.0f / 60);
    world.remove(floor);
    player.update(input, 1.0f / 60);
    for (int i = 0; i < 3; ++i)
        player.update(input, 1.0f / 60);
    input.jumpPressed = true;
    assert(
        player.update(input, 1.0f / 60).jumped); // Coyote time through engine's no-support result.
    floor = world.addBox({{-40, -1, -30}, {40, 0, 30}, "concrete"});
    world.addBox({{-1, 1.3f, -1}, {1, 2, 1}, "metal"});
    player.reset({-3, 0, 0}, 0);
    input = {};
    input.strafe = 1;
    input.crouch = true;
    for (int i = 0; i < 85; ++i)
        player.update(input, 1.0f / 60);
    input.crouch = false;
    input.strafe = 0;
    player.update(input, 1.0f / 60);
    assert(player.state().crouching); // Native overlap prevents standing through the ceiling.
    std::puts(
        "PASS source locomotion policy on engine physics: walk/sprint/ADS/crouch, jump, buffer, coyote, look");
}

void hiddenSmoke()
{
    EnginePhysics world(worldConfig(), capsuleConfig());
    const auto floor = world.addBox({{-50, -1, -50}, {50, 0, 50}, "concrete"});
    world.addBox({{5, 0, -10}, {5.5f, 4, 10}, "metal"});
    KinematicCapsuleState state{{0, .002f, 0}, {}, 1.8f, true};
    float maximumY = 0;
    unsigned grounded = 0;
    for (int frame = 0; frame < 1200; ++frame) {
        state.velocity.x = frame < 600 ? 3.8f : -3.8f;
        state.velocity.z = frame < 600 ? .5f : -.5f;
        if (frame == 120 || frame == 720)
            state.velocity.y = std::sqrt(42.0f);
        state.velocity.y -= 21.0f / 120;
        world.move(state, 1.0f / 60, state.grounded);
        if (!state.grounded)
            state.velocity.y -= 21.0f / 120;
        world.step(1.0f / 60);
        maximumY = std::max(maximumY, state.feet.y);
        grounded += state.grounded;
        assert(state.feet.x <= 4.69f && state.feet.y > -.01f);
    }
    assert(maximumY > .9f && maximumY < 1.1f && grounded > 900 && state.support == floor);
    std::printf("PASS engine hidden smoke: 1200 frames, jump apex %.6f, %u grounded frames\n",
        maximumY,
        grounded);
}
} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        const bool smokeOnly = argc > 1 && std::string_view(argv[1]) == "--smoke";
        const bool unitOnly = argc > 1 && std::string_view(argv[1]) == "--unit";
        if (!smokeOnly) {
            queryPredicates();
            collisionAndMetadata();
            motorStepsAndClearance();
            atomicFailure();
            playerLocomotion();
        }
        if (!unitOnly)
            hiddenSmoke();
        std::puts("JIMAO_ENGINE_PHYSICS_PASS");
#if defined(__EMSCRIPTEN__)
        // clang-format off
        EM_ASM({ if(typeof window!=='undefined')window.jimaoPhysicsResult=({success:true,frames:$0,originalJs:false}); }, unitOnly ? 0 : 1200);
        // clang-format on
#endif
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
