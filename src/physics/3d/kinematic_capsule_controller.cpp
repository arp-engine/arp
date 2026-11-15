#include "physics/3d/kinematic_capsule_controller.h"

#include <algorithm>
#include <cmath>

namespace arp::physics {
namespace {
bool finite(core::Vec3 v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

float horizontalDistanceSquared(core::Vec3 a, core::Vec3 b)
{
    const auto x = a.x - b.x, z = a.z - b.z;
    return x * x + z * z;
}

void removeInward(core::Vec3& value, core::Vec3 normal)
{
    const auto inward = core::dot(value, normal);
    if (inward < 0)
        value = value - core::scale(normal, inward);
}
} // namespace

KinematicCapsuleController::KinematicCapsuleController(
    PhysicsWorld& world, KinematicCapsuleConfig config)
    : world_(world), config_(config)
{}

bool KinematicCapsuleController::valid(const KinematicCapsuleState& state) const
{
    return finite(state.feet) && finite(state.velocity) && std::isfinite(state.height)
        && std::isfinite(config_.radius) && config_.radius > 0 && state.height > config_.radius * 2
        && std::isfinite(config_.skin) && config_.skin > 0 && config_.skin < config_.radius
        && std::isfinite(config_.stepHeight) && config_.stepHeight >= 0
        && std::isfinite(config_.groundSnap) && config_.groundSnap >= 0
        && std::isfinite(config_.minimumGroundNormalY) && config_.minimumGroundNormalY > 0
        && config_.minimumGroundNormalY <= 1 && std::isfinite(config_.minimumMoveDistance)
        && config_.minimumMoveDistance >= PhysicsWorld::minimumCapsuleSweepDistance
        && config_.minimumMoveDistance < config_.skin && config_.slideIterations > 0;
}

CapsulePlacementResult KinematicCapsuleController::testPlacement(
    const KinematicCapsuleState& state, const PhysicsQueryFilter& filter) const
{
    if (!valid(state))
        return {false, false, "PHYSICS-CAPSULE-INVALID-STATE-OR-CONFIG"};
    CapsuleOverlapQuery query;
    query.center = state.feet + core::Vec3{0, state.height * 0.5f, 0};
    query.radius = config_.radius;
    query.halfHeight = state.height * 0.5f - config_.radius;
    query.filter = filter;
    const bool blocked = world_.overlapsCapsule(query);
    if (world_.lastDiagnostic().code != PhysicsWorldDiagnostic::Code::None)
        return {false, false, "PHYSICS-CAPSULE-PLACEMENT-QUERY-FAILED"};
    return {true, !blocked, nullptr};
}

bool KinematicCapsuleController::sweep(const KinematicCapsuleState& state,
    core::Vec3 displacement,
    const PhysicsQueryFilter& filter,
    CapsuleSweepHit& output,
    bool& hit) const
{
    // PhysicsWorld's sweep requires a nonzero displacement. Exact stationary
    // intent is resolved here, before entering the scene-query API.
    if (core::length(displacement) <= config_.minimumMoveDistance) {
        hit = false;
        return true;
    }
    CapsuleSweepQuery query;
    query.center = state.feet + core::Vec3{0, state.height * 0.5f, 0};
    query.radius = config_.radius;
    query.halfHeight = state.height * 0.5f - config_.radius;
    query.displacement = displacement;
    query.filter = filter;
    hit = world_.sweepCapsule(query, output);
    if (world_.lastDiagnostic().code != PhysicsWorldDiagnostic::Code::None)
        return false;
    if (hit) {
        core::Vec3 normal;
        if (!output.body.valid() || !std::isfinite(output.fraction) || output.fraction < 0
            || output.fraction > 1 || !core::tryNormalize(output.normal, normal))
            return false;
        output.normal = normal;
    }
    return true;
}

bool KinematicCapsuleController::slide(
    Motion& motion, core::Vec3 displacement, const PhysicsQueryFilter& filter) const
{
    for (std::uint32_t iteration = 0; iteration < config_.slideIterations; ++iteration) {
        const auto length = core::length(displacement);
        if (length <= config_.minimumMoveDistance)
            return true;
        CapsuleSweepHit contact;
        bool hit;
        if (!sweep(motion.state, displacement, filter, contact, hit))
            return false;
        if (!hit) {
            motion.state.feet = motion.state.feet + displacement;
            return true;
        }
        const auto fraction = std::max(0.0f, contact.fraction - config_.skin / length);
        motion.state.feet = motion.state.feet + core::scale(displacement, fraction);
        displacement = core::scale(displacement, 1 - fraction);
        removeInward(displacement, contact.normal);
        removeInward(motion.state.velocity, contact.normal);
        if (contact.normal.y >= config_.minimumGroundNormalY) {
            motion.state.grounded = true;
            motion.state.support = contact.body;
        } else if (contact.normal.y <= -config_.minimumGroundNormalY) {
            motion.result.hitCeiling = true;
        } else {
            motion.result.hitWall = true;
        }
    }
    // A bounded motor stops its unconsumed displacement at the iteration cap.
    return true;
}

bool KinematicCapsuleController::snap(
    Motion& motion, float distance, const PhysicsQueryFilter& filter) const
{
    if (distance <= config_.minimumMoveDistance)
        return true;
    CapsuleSweepHit support;
    bool hit;
    if (!sweep(motion.state, {0, -distance, 0}, filter, support, hit))
        return false;
    if (hit && support.normal.y >= config_.minimumGroundNormalY) {
        motion.state.feet.y -= std::max(0.0f, support.fraction * distance - config_.skin);
        motion.state.grounded = true;
        motion.state.support = support.body;
        if (motion.state.velocity.y < 0)
            motion.state.velocity.y = 0;
    }
    return true;
}

bool KinematicCapsuleController::step(Motion& flat,
    const KinematicCapsuleState& start,
    core::Vec3 horizontal,
    const PhysicsQueryFilter& filter) const
{
    Motion stair{start, {}};
    CapsuleSweepHit ceiling;
    bool hit;
    if (!sweep(stair.state, {0, config_.stepHeight, 0}, filter, ceiling, hit))
        return false;
    auto lift = config_.stepHeight;
    if (hit)
        lift = std::max(0.0f, ceiling.fraction * lift - config_.skin);
    if (lift <= config_.minimumMoveDistance)
        return true;
    stair.state.feet.y += lift;
    stair.state.grounded = false;
    stair.state.support = {};
    if (!slide(stair, horizontal, filter) || !snap(stair, lift + config_.groundSnap, filter))
        return false;
    bool landingValidated = stair.state.grounded;
    if (!landingValidated) {
        // A short frame's horizontal intent may leave the rounded capsule
        // over the stair's edge. Prove a walkable tread within one radius
        // without adding that probe distance to the actual movement.
        core::Vec3 direction;
        if (!core::tryNormalize(horizontal, direction))
            return true;
        Motion probe = stair;
        if (!slide(probe, core::scale(direction, config_.radius), filter)
            || !snap(probe, lift + config_.groundSnap, filter))
            return false;
        if (probe.state.grounded
            && probe.state.feet.y - start.feet.y <= config_.stepHeight + config_.skin) {
            // Lower only to the verified tread height, with a real sweep.
            // The current edge pose can remain airborne until the capsule
            // reaches the tread; it must not claim a fictitious support.
            const float drop = std::max(0.0f, stair.state.feet.y - probe.state.feet.y);
            CapsuleSweepHit edge;
            bool edgeHit;
            if (!sweep(stair.state, {0, -drop, 0}, filter, edge, edgeHit))
                return false;
            if (!edgeHit) {
                stair.state.feet.y -= drop;
                landingValidated = true;
            }
        }
    }
    const auto maximumRise = config_.stepHeight + config_.skin;
    if (landingValidated && stair.state.feet.y - start.feet.y <= maximumRise
        && horizontalDistanceSquared(stair.state.feet, start.feet)
            > horizontalDistanceSquared(flat.state.feet, start.feet)
                + config_.minimumMoveDistance * config_.minimumMoveDistance) {
        stair.result.stepped = true;
        flat = stair;
    }
    return true;
}

KinematicCapsuleResult KinematicCapsuleController::move(KinematicCapsuleState& state,
    float delta,
    const PhysicsQueryFilter& filter,
    bool allowStep) const
{
    if (!valid(state) || !std::isfinite(delta) || delta <= 0
        || delta > PhysicsWorld::maximumStepDeltaSeconds)
        return {false, false, false, false, "PHYSICS-CAPSULE-INVALID-STATE-OR-DELTA"};
    Motion motion{state, {}};
    motion.state.grounded = false;
    motion.state.support = {};
    const core::Vec3 horizontal{state.velocity.x * delta, 0, state.velocity.z * delta};
    if (!finite(horizontal) || !std::isfinite(state.velocity.y * delta))
        return {false, false, false, false, "PHYSICS-CAPSULE-NONFINITE-DISPLACEMENT"};
    if (!slide(motion, horizontal, filter))
        return {false, false, false, false, "PHYSICS-CAPSULE-SWEEP-FAILED"};
    if (allowStep && config_.stepHeight > 0 && state.grounded && state.velocity.y <= 0
        && motion.result.hitWall && !step(motion, state, horizontal, filter))
        return {false, false, false, false, "PHYSICS-CAPSULE-STEP-QUERY-FAILED"};
    if (!slide(motion, {0, motion.state.velocity.y * delta, 0}, filter))
        return {false, false, false, false, "PHYSICS-CAPSULE-VERTICAL-QUERY-FAILED"};
    if (motion.state.velocity.y <= 0
        && !snap(motion, allowStep ? config_.groundSnap : config_.skin * 2, filter))
        return {false, false, false, false, "PHYSICS-CAPSULE-SUPPORT-QUERY-FAILED"};
    if (!finite(motion.state.feet) || !finite(motion.state.velocity))
        return {false, false, false, false, "PHYSICS-CAPSULE-NONFINITE-RESULT"};
    motion.result.success = true;
    state = motion.state;
    return motion.result;
}
} // namespace arp::physics
