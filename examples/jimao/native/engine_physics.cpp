#include "engine_physics.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
bool finite(core::Vec3 value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

physics::PhysicsQueryFilter queryFilter(const physics::PhysicsBodyQueryFilter& purpose)
{
    physics::PhysicsQueryFilter result;
    result.layerMask = 1u << static_cast<unsigned>(physics::CollisionLayer::Static);
    result.includeTriggers = false;
    result.bodyFilter = &purpose;
    return result;
}
} // namespace

EnginePhysics::EnginePhysics(
    physics::PhysicsWorldConfig config, physics::KinematicCapsuleConfig capsule)
    : capsule_(capsule), maxBodies_(config.maxBodies)
{
    physics::PhysicsWorldDiagnostic diagnostic;
    world_ = physics::createPhysicsWorld(diagnostic);
    if (!world_)
        throw core::DiagnosticError(diagnostic.message);
    if (!world_->init(config))
        checkWorld();
    metadata_.reserve(maxBodies_);
}

void EnginePhysics::checkWorld() const
{
    const auto diagnostic = world_->lastDiagnostic();
    if (diagnostic.code != physics::PhysicsWorldDiagnostic::Code::None)
        throw core::DiagnosticError(diagnostic.message);
}

const ColliderMetadata* EnginePhysics::find(physics::PhysicsBodyHandle body) const noexcept
{
    const auto found =
        std::find_if(metadata_.begin(), metadata_.end(), [body](const ColliderMetadata& value) {
            return value.body == body;
        });
    return found == metadata_.end() ? nullptr : &*found;
}

bool EnginePhysics::PurposeFilter::accepts(physics::PhysicsBodyHandle body) const noexcept
{
    const auto* metadata = owner_.find(body);
    return metadata && !(bullets_ ? metadata->playerOnly : metadata->bulletOnly);
}

physics::PhysicsBodyHandle EnginePhysics::addBox(const ColliderDefinition& input)
{
    if (!finite(input.minimum) || !finite(input.maximum) || input.surface.empty())
        throw core::DiagnosticError("JIMAO-PHYSICS-COLLIDER-METADATA");
    if (metadata_.size() >= maxBodies_)
        throw core::DiagnosticError("JIMAO-PHYSICS-COLLIDER-BUDGET");
    const core::Vec3 minimum{std::min(input.minimum.x, input.maximum.x),
        std::min(input.minimum.y, input.maximum.y),
        std::min(input.minimum.z, input.maximum.z)};
    const core::Vec3 maximum{std::max(input.minimum.x, input.maximum.x),
        std::max(input.minimum.y, input.maximum.y),
        std::max(input.minimum.z, input.maximum.z)};
    const auto halfExtents = core::scale(maximum - minimum, 0.5f);
    const auto center = minimum + halfExtents;
    if (!finite(halfExtents) || !finite(center) || halfExtents.x <= 0 || halfExtents.y <= 0
        || halfExtents.z <= 0)
        throw core::DiagnosticError("JIMAO-PHYSICS-COLLIDER-BOUNDS");
    ColliderMetadata metadata{{},
        minimum,
        maximum,
        core::pmr::String(input.surface, &core::defaultCpuMemoryResource()),
        core::pmr::String(input.tag, &core::defaultCpuMemoryResource()),
        input.noNavigation,
        input.bulletOnly,
        input.playerOnly};
    physics::RigidBodyDesc body;
    body.motionType = physics::BodyMotionType::Static;
    body.layer = physics::CollisionLayer::Static;
    body.shape.kind = physics::ColliderShapeKind::Box;
    body.shape.halfExtents = halfExtents;
    body.mass = 1;
    body.friction = 0;
    body.restitution = 0;
    body.isTrigger = false;
    metadata.body = world_->createBody(body, center, {0, 0, 0, 1});
    checkWorld();
    if (!metadata.body.valid())
        throw core::DiagnosticError("JIMAO-PHYSICS-BODY-CREATION");
    const auto handle = metadata.body;
    metadata_.push_back(std::move(metadata)); // Capacity admitted before native creation.
    return handle;
}

void EnginePhysics::remove(physics::PhysicsBodyHandle body)
{
    if (!body.valid() || !find(body))
        throw core::DiagnosticError("JIMAO-PHYSICS-STALE-BODY");
    world_->destroyBody(body);
    checkWorld();
    metadata_.erase(
        std::find_if(metadata_.begin(), metadata_.end(), [body](const ColliderMetadata& metadata) {
            return metadata.body == body;
        }));
}

std::optional<WorldHit> EnginePhysics::raycast(
    core::Vec3 origin, core::Vec3 direction, float distance)
{
    if (!finite(origin) || !finite(direction) || !std::isfinite(distance) || distance <= 0)
        throw core::DiagnosticError("JIMAO-PHYSICS-RAY-INPUT");
    core::Vec3 unit;
    if (!core::tryNormalize(direction, unit))
        throw core::DiagnosticError("JIMAO-PHYSICS-RAY-DIRECTION");
    physics::RaycastQuery query;
    query.origin = origin;
    query.direction = unit;
    query.distance = distance;
    query.filter = queryFilter(bullets_);
    physics::RaycastHit hit;
    const auto found = world_->raycast(query, hit);
    checkWorld();
    if (!found)
        return std::nullopt;
    return WorldHit{hit.body, hit.position, hit.normal, hit.fraction * distance, surface(hit.body)};
}

bool EnginePhysics::lineOfSight(core::Vec3 origin, core::Vec3 target)
{
    for (float v : {origin.x, origin.y, origin.z, target.x, target.y, target.z})
        if (!std::isfinite(v))
            throw core::DiagnosticError("JIMAO-PHYSICS-LOS-NONFINITE");
    const auto delta = target - origin;
    const float length = core::length(delta);
    // Source lineOfSight excludes the final 5cm. A nonpositive remaining
    // segment has no admissible ray hit; don't issue an invalid engine query.
    if (length <= .05f)
        return true;
    return !raycast(origin, core::scale(delta, 1 / length), length - .05f);
}

physics::KinematicCapsuleResult EnginePhysics::move(
    physics::KinematicCapsuleState& state, float delta, bool step)
{
    physics::KinematicCapsuleController controller(*world_, capsule_);
    const auto result = controller.move(state, delta, queryFilter(movement_), step);
    if (!result.success)
        throw core::DiagnosticError(result.diagnostic);
    return result;
}

bool EnginePhysics::canOccupy(const physics::KinematicCapsuleState& state)
{
    physics::KinematicCapsuleController controller(*world_, capsule_);
    const auto result = controller.testPlacement(state, queryFilter(movement_));
    if (!result.success)
        throw core::DiagnosticError(result.diagnostic);
    return result.clear;
}

void EnginePhysics::step(float delta)
{
    if (!std::isfinite(delta) || delta <= 0
        || delta > physics::PhysicsWorld::maximumStepDeltaSeconds)
        throw core::DiagnosticError("JIMAO-PHYSICS-STEP-DELTA");
    if (!world_->step(delta))
        checkWorld();
}

std::string_view EnginePhysics::surface(physics::PhysicsBodyHandle body) const
{
    const auto metadata = find(body);
    if (!metadata)
        throw core::DiagnosticError("JIMAO-PHYSICS-SURFACE-BINDING");
    return metadata->surface;
}
} // namespace arp::jimao::native
