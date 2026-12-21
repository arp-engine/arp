#include "2d/physics_script_domain.h"
#include "2d/scene_contact_batch.h"
#include "physics/2d/physics_world_2d.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string_view>

static void testSceneContactBatch(arp::physics2d::WorldConfig config)
{
    using namespace arp;
    using namespace physics2d;
    config.gravity = {};
    for (const bool sensor : {false, true}) {
        scene::Scene level("Contact");
        const auto target = level.createObject("Target").id();
        const auto mover = level.createObject("Mover").id();
        PhysicsWorld2D world(config);
        ShapeDesc shape;
        shape.radius = 0.5f;
        shape.sensor = sensor;
        BodyDesc fixed;
        fixed.objectId = target.value();
        assert(world.createCollider(world.createBody(fixed), shape));
        BodyDesc dynamic;
        dynamic.type = BodyType::Dynamic;
        dynamic.position = {0.75f, 0};
        dynamic.objectId = mover.value();
        const auto body = world.createBody(dynamic);
        shape.sensor = false;
        assert(world.createCollider(body, shape));
        SceneContactBatch batch(1), empty(0);
        const auto check = [&](std::string_view name) {
            assert(world.step() && world.events().size() == 1);
            assert(!batch.collect(world, level));
            const auto& events = batch.events();
            assert(events.size() == 2 && name == events[0].hook && name == events[1].hook);
            assert(events[0].target == target && events[0].other == mover);
            assert(events[1].target == mover && events[1].other == target);
        };
        check(sensor ? "on_trigger_enter" : "on_collision_enter");
        assert(std::string_view(empty.collect(world, level)) == "ARP-PHYSICS2D-EVENT-BUDGET");
        assert(empty.events().empty());
        assert(world.setPose(body, {4, 0}, 0));
        check(sensor ? "on_trigger_exit" : "on_collision_exit");
        assert(level.destroyObject(mover).ok());
        assert(std::string_view(batch.collect(world, level)) == "ARP-PHYSICS2D-EVENT-OBJECT");
        assert(batch.events().empty());
        assert(world.destroyBody(body));
        assert(std::string_view(batch.collect(world, level)) == "ARP-PHYSICS2D-COLLIDER-STALE");
        assert(batch.events().empty());

        PhysicsWorld2D map(config);
        fixed.objectId = 0;
        dynamic.objectId = target.value();
        assert(map.createCollider(map.createBody(fixed), shape));
        assert(map.createCollider(map.createBody(dynamic), shape));
        assert(map.step() && !map.events().empty());
        assert(!batch.collect(map, level) && batch.events().empty());
    }
}

static void testQueryBuffers(arp::physics2d::WorldConfig config)
{
    using namespace arp;
    using namespace physics2d;
    PhysicsWorld2D world(config);
    BodyDesc body;
    ShapeDesc circle;
    circle.radius = 0.25f;
    for (const int id : {2, 1}) {
        body.objectId = id;
        body.position = {float(id), 0};
        assert(world.createCollider(world.createBody(body), circle));
    }
    PhysicsQueryBuffer first, other;
    assert(world.telemetry().completedShapeCasts == 0);
    const auto snapshot = world.shape_cast_hits(circle, {-1, 0}, 0, {5, 0}, {});
    const auto cast = [&](PhysicsQueryBuffer& target) {
        world.shape_cast_into(circle, {-1, 0}, 0, {5, 0}, {}, target);
    };
    cast(first);
    assert(world.telemetry().completedShapeCasts == 2);
    assert(first.count() == 2 && snapshot.size() == 2);
    for (int index = 0; index < first.count(); ++index) {
        auto actual = first.hit(index);
        const auto& expected = snapshot[index].cast<const PhysicsQueryHit&>();
        assert(actual.objectId == std::uint64_t(index + 1) && actual.objectId == expected.objectId
            && actual.point.x == expected.point.x && actual.point.y == expected.point.y
            && actual.normal.x == expected.normal.x && actual.normal.y == expected.normal.y
            && actual.fraction == expected.fraction);
    }
    const auto retained = first.hit(1);
    world.raycast_into({3, 0}, {-4, 0}, {}, other);
    assert(first.hit(0).objectId == 1 && other.hit(0).objectId == 2);
    const auto before = core::defaultCpuAllocator().stats().allocationCount;
    for (int i = 0; i < 100; ++i) {
        cast(first);
        assert(first.count() == 2);
        world.overlap_into(circle, {8, 0}, 0, {}, first);
        assert(first.count() == 0);
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == before);
    assert(world.telemetry().completedShapeCasts == 102);
    assert(world.shapeCast(circle, {-1, 8}, 0, {5, 0}, {}) && world.queryResults().empty());
    assert(world.telemetry().completedShapeCasts == 103);
    PhysicsWorld2D separate(config);
    auto invalid = circle;
    invalid.radius = -1;
    assert(!separate.shapeCast(invalid, {}, 0, {1, 0}, {}));
    assert(separate.telemetry().completedShapeCasts == 0);
    assert(retained.objectId == 2 && snapshot[1].cast<const PhysicsQueryHit&>().objectId == 2);
    for (int index : {-1, other.count()}) {
        try {
            other.hit(index);
            assert(false);
        } catch (const std::out_of_range& error) {
            assert(std::string_view(error.what()) == "ARP-PHYSICS2D-QUERY-INDEX");
        }
    }
    try {
        world.raycast_into({}, {}, {}, other);
        assert(false);
    } catch (const std::runtime_error& error) {
        assert(std::string_view(error.what()) == "ARP-PHYSICS2D-QUERY-CONFIG");
    }
    assert(other.count() == 0);
    auto quota = core::makeShared<core::CpuMemoryQuota>(sizeof(PhysicsQueryHit));
    {
        PhysicsQueryBuffer limited;
        core::CpuMemoryQuotaScope scope(quota);
        world.overlap_into(circle, {1, 0}, 0, {}, limited);
        assert(limited.count() == 1);
        try {
            cast(limited);
            assert(false);
        } catch (const std::bad_alloc&) {
            assert(limited.count() == 0 && quota->liveBytes() == sizeof(PhysicsQueryHit));
        }
        world.overlap_into(circle, {2, 0}, 0, {}, limited);
        assert(limited.hit(0).objectId == 2);
    }
    assert(!quota->liveBytes());
}

int main()
{
    using namespace arp;
    using namespace physics2d;
    WorldConfig config{{0, -10}, 32, 64, 16, 128, 256, 128, 32, 4, 1.f / 60.f};
    testSceneContactBatch(config);
    testQueryBuffers(config);
    {
        PhysicsWorld2D reflectionWarmup(config);
        assert(reflectionWarmup.valid());
    }
    const auto before = core::defaultCpuAllocator().stats().liveBytes;
    {
        PhysicsWorld2D world(config);
        BodyDesc desc;
        desc.type = BodyType::Dynamic;
        auto first = world.createBody(desc), second = world.createBody(desc);
        Physics2DScriptDomain domain(world, 2);
        assert(domain.bind(1, first) && domain.bind(2, second));
        assert(domain.queueVelocity(1, 3, 4) && domain.queueVelocity(2, 5, 6));
        assert(world.destroyBody(second) && !domain.commitVelocities());
        BodyState state;
        assert(world.state(first, state) && state.velocity.x == 0 && state.velocity.y == 0);
        assert(!domain.snapshot());
        assert(domain.queueVelocity(1, 3, 4) && domain.commitVelocities());
        assert(world.state(first, state) && state.velocity.x == 3 && state.velocity.y == 4);
        BodyDesc properties;
        properties.type = BodyType::Kinematic;
        properties.velocity = {7, -2};
        properties.angularVelocity = .5f;
        properties.gravityScale = .25f;
        properties.linearDamping = .2f;
        properties.angularDamping = .3f;
        properties.bullet = true;
        properties.fixedRotation = true;
        assert(world.updateBodyProperties(first, properties));
        assert(world.state(first, state) && state.velocity.x == 7 && state.velocity.y == -2);
        auto rejectedProperties = properties;
        rejectedProperties.velocity = {90, 90};
        rejectedProperties.linearDamping = -1;
        assert(!world.updateBodyProperties(first, rejectedProperties));
        assert(world.state(first, state) && state.velocity.x == 7 && state.velocity.y == -2);
    }
    {
        PhysicsWorld2D ccd(config);
        auto wall = ccd.createBody({BodyType::Static, {0, 0}});
        ShapeDesc thin;
        thin.type = ShapeType::Box;
        thin.halfSize = {.05f, 10};
        assert(ccd.createCollider(wall, thin));
        BodyDesc bullet;
        bullet.type = BodyType::Dynamic;
        bullet.position = {-4, 0};
        bullet.velocity = {120, 0};
        bullet.gravityScale = 0;
        bullet.bullet = true;
        auto fast = ccd.createBody(bullet);
        ShapeDesc ball;
        ball.radius = .1f;
        assert(ccd.createCollider(fast, ball));
        for (int i = 0; i < 10; ++i) {
            assert(ccd.step());
            BodyState s;
            assert(ccd.state(fast, s) && s.position.x < 0);
        }
        assert(ccd.raycast({-3, 0}, {6, 0}, {4, 4, 0}) && ccd.queryResults().empty());
    }
    {
        PhysicsWorld2D replacement(config);
        BodyDesc bodyDesc;
        bodyDesc.type = BodyType::Dynamic;
        bodyDesc.objectId = 731;
        const auto body = replacement.createBody(bodyDesc);
        ShapeDesc circle;
        circle.radius = 0.5f;
        const auto original = replacement.createCollider(body, circle);
        assert(body && original);

        auto invalid = circle;
        invalid.radius = 0.0f;
        assert(!replacement.replaceCollider(original, invalid));
        assert(replacement.overlap(circle, {}, 0.0f, {}));
        assert(replacement.queryResults().size() == 1
            && replacement.queryResults()[0].collider == original);

        ShapeDesc box;
        box.type = ShapeType::Box;
        box.halfSize = {1.0f, 0.25f};
        const auto updated = replacement.replaceCollider(original, box);
        assert(updated && !(updated == original));
        std::uint64_t objectId = 0;
        assert(replacement.objectId(updated, objectId) && objectId == bodyDesc.objectId);
        assert(!replacement.destroyCollider(original));
        assert(replacement.overlap(box, {}, 0.0f, {}));
        assert(replacement.queryResults().size() == 1
            && replacement.queryResults()[0].collider == updated);
    }
    {
        PhysicsWorld2D stack(config);
        auto floor = stack.createBody({BodyType::Static, {0, -.5f}});
        ShapeDesc box;
        box.type = ShapeType::Box;
        box.halfSize = {10, .5f};
        box.friction = 1;
        assert(stack.createCollider(floor, box));
        box.halfSize = {.5f, .5f};
        BodyHandle top;
        for (int i = 0; i < 5; ++i) {
            BodyDesc b;
            b.type = BodyType::Dynamic;
            b.position = {0, .6f + i * 1.05f};
            top = stack.createBody(b);
            assert(stack.createCollider(top, box));
        }
        BodyDesc sliding;
        sliding.type = BodyType::Dynamic;
        sliding.position = {4, .55f};
        sliding.velocity = {4, 0};
        auto slide = stack.createBody(sliding);
        assert(stack.createCollider(slide, box));
        for (int i = 0; i < 240; ++i)
            assert(stack.step());
        BodyState s;
        assert(stack.state(top, s) && s.position.y > 4.2f && s.position.y < 4.8f);
        assert(stack.state(slide, s) && std::abs(s.velocity.x) < .05f);
    }
    {
        PhysicsWorld2D world(config);
        assert(world.valid());
        auto floor = world.createBody({BodyType::Static, {0, -1}});
        assert(floor);
        ShapeDesc ground;
        ground.type = ShapeType::Box;
        ground.halfSize = {20, .5f};
        ground.friction = 1;
        auto floorShape = world.createCollider(floor, ground);
        assert(floorShape);
        BodyDesc dynamic;
        dynamic.type = BodyType::Dynamic;
        dynamic.position = {0, 5};
        dynamic.angularVelocity = 1;
        auto body = world.createBody(dynamic);
        assert(body);
        ShapeDesc ball;
        ball.radius = .5f;
        ball.restitution = .8f;
        ball.friction = .5f;
        auto ballShape = world.createCollider(body, ball);
        assert(ballShape);
        bool bounced = false, contact = false;
        for (int i = 0; i < 120; ++i) {
            assert(world.step());
            BodyState state;
            assert(world.state(body, state));
            bounced |= state.velocity.y > 1;
            contact |= !world.events().empty();
            assert(state.position.y > -.51f);
        }
        assert(bounced && contact);
        BodyState state;
        assert(world.state(body, state) && std::abs(state.angle) > .1f);
        assert(world.raycast({0, 10}, {0, -15}, {}) && world.queryResults().size() >= 2);
        assert(world.overlap(ball, state.position, 0, {}) && !world.queryResults().empty());
        assert(world.shapeCast(ball, {0, 10}, 0, {0, -15}, {}) && !world.queryResults().empty());
        ShapeDesc sensor = ball;
        sensor.radius = 2;
        sensor.sensor = true;
        auto sensorBody = world.createBody({BodyType::Static, state.position});
        auto sensorShape = world.createCollider(sensorBody, sensor);
        assert(sensorShape);
        assert(world.step());
        bool sensorBegin = false;
        for (const auto& event : world.events())
            sensorBegin |= event.type == EventType::SensorBegin;
        assert(sensorBegin);
        assert(world.destroyBody(body) && !world.state(body, state));
        assert(world.step());
        bool sensorEnd = false;
        for (const auto& event : world.events())
            sensorEnd |= event.type == EventType::SensorEnd;
        assert(sensorEnd);
        dynamic.position = {4, 3};
        auto moving = world.createBody(dynamic);
        ShapeDesc box;
        box.type = ShapeType::Box;
        box.halfSize = {.4f, .7f};
        assert(world.createCollider(moving, box));
        auto anchor = world.createBody({BodyType::Static, {4, 5}});
        JointDesc distance;
        distance.bodyA = anchor;
        distance.bodyB = moving;
        distance.length = 2;
        auto joint = world.createJoint(distance);
        assert(joint);
        for (int i = 0; i < 120; ++i)
            assert(world.step());
        assert(world.state(moving, state));
        assert(std::abs(core::length(state.position - core::Vec2{4, 5}) - 2) < .05f);
        assert(world.destroyJoint(joint));
        JointDesc revolute;
        revolute.type = JointType::Revolute;
        revolute.bodyA = anchor;
        revolute.bodyB = moving;
        revolute.localAnchorB = {0, 2};
        auto hinge = world.createJoint(revolute);
        assert(hinge);
        assert(world.step() && world.destroyJoint(hinge));
        assert(world.setPose(moving, {4, 5}, 0));
        JointDesc slider;
        slider.type = JointType::Prismatic;
        slider.bodyA = anchor;
        slider.bodyB = moving;
        slider.enableLimit = true;
        slider.lowerLimit = -1;
        slider.upperLimit = 1;
        auto rail = world.createJoint(slider);
        assert(rail);
        assert(world.setVelocity(moving, {20, -20}));
        for (int i = 0; i < 120; ++i)
            assert(world.step());
        assert(world.state(moving, state) && std::abs(state.position.y - 5) < .05f
            && std::abs(state.position.x - 4) < 1.1f);
        assert(world.destroyBody(moving) && !world.destroyJoint(rail));
        auto kin = world.createBody({BodyType::Kinematic, {-4, 0}, {1, 0}});
        ShapeDesc capsule;
        capsule.type = ShapeType::Capsule;
        capsule.pointA = {0, -.5f};
        capsule.pointB = {0, .5f};
        capsule.radius = .2f;
        assert(world.createCollider(kin, capsule));
        for (int i = 0; i < 60; ++i)
            assert(world.step());
        assert(world.state(kin, state) && std::abs(state.position.x + 3) < .01f);
        ShapeDesc convex;
        convex.type = ShapeType::Convex;
        convex.points = {{0, 0}, {1, 0}, {.5f, 1}};
        assert(world.createCollider(kin, convex));
        std::swap(convex.points[0], convex.points[1]);
        assert(!world.createCollider(kin, convex));
        ShapeDesc chain;
        chain.type = ShapeType::StaticChain;
        chain.points = {{-3, 0}, {-1, 0}, {1, 0}, {3, 0}};
        const auto chainHandle = world.createCollider(floor, chain);
        assert(chainHandle);
        assert(!world.createCollider(kin, chain));
        ShapeDesc broad;
        broad.radius = 10;
        assert(world.overlap(broad, {0, 0}, 0, {}));
        std::uint32_t chainHits = 0;
        for (const auto& hit : world.queryResults())
            if (hit.collider == chainHandle)
                ++chainHits;
        assert(chainHits == 1);
        assert(world.telemetry().thirdPartyBytes > 0);
        std::printf(
            "PASS: Box2D 3.1.1 shapes, queries, bounce, rotation, sensors, three joints; bytes=%llu peak=%llu\n",
            (unsigned long long)world.telemetry().thirdPartyBytes,
            (unsigned long long)world.telemetry().thirdPartyPeakBytes);
    }
    assert(core::defaultCpuAllocator().stats().liveBytes == before);
}
