#include "player_locomotion.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
float damp(float current, float target, float rate, float delta)
{
    return target + (current - target) * std::exp(-rate * delta);
}
} // namespace

physics::KinematicCapsuleConfig PlayerLocomotion::capsuleProfile()
{
    // EngineCapsuleProfile/1: 2mm contact clearance, explicit 45-degree slope
    // limit and .11mm stationary cutoff. Source step height and iteration cap.
    return {PlayerTuning::radius, .002f, .42f, .42f, .70710678f, .00011f, 3};
}

void PlayerLocomotion::reset(core::Vec3 feet, float yaw)
{
    if (!std::isfinite(yaw))
        throw core::DiagnosticError("JIMAO-PLAYER-RESET-YAW");
    PlayerMotionState next;
    next.capsule.feet = feet;
    next.capsule.feet.y += capsuleProfile().skin;
    next.capsule.height = PlayerTuning::standingHeight;
    next.capsule.grounded = true;
    next.yaw = yaw;
    if (!physics_.canOccupy(next.capsule))
        throw core::DiagnosticError("JIMAO-PLAYER-SPAWN-OVERLAPS");
    state_ = next;
    lastSafe_ = next.capsule.feet;
    coyote_ = jumpBuffer_ = airborneTime_ = fallingSpeed_ = 0;
}

PlayerMotionEvents PlayerLocomotion::update(const PlayerMotionInput& input, float delta)
{
    if (!std::isfinite(delta) || delta <= 0
        || delta > physics::PhysicsWorld::maximumStepDeltaSeconds || !std::isfinite(input.strafe)
        || !std::isfinite(input.forward) || !std::isfinite(input.lookX)
        || !std::isfinite(input.lookY) || !std::isfinite(input.ads) || input.ads < 0
        || input.ads > 1 || std::hypot(input.strafe, input.forward) > 1.0001f)
        throw core::DiagnosticError("JIMAO-PLAYER-INPUT-CONTRACT");
    auto next = state_;
    auto coyote = coyote_, jumpBuffer = jumpBuffer_;
    auto airborne = airborneTime_, falling = fallingSpeed_;
    auto lastSafe = lastSafe_;
    PlayerMotionEvents events;
    next.ads = input.ads;
    if (input.enabled) {
        const auto lookScale = 1 + (PlayerTuning::adsLook - 1) * next.ads;
        next.yaw -= input.lookX * lookScale;
        next.pitch = std::clamp(next.pitch - input.lookY * lookScale,
            -PlayerTuning::pitchLimit,
            PlayerTuning::pitchLimit);
        constexpr float pi = 3.14159265358979323846f;
        if (next.yaw > pi * 4 || next.yaw < -pi * 4)
            next.yaw = std::fmod(next.yaw, pi * 2);
    }
    const auto standingClear = [&]() {
        auto candidate = next.capsule;
        candidate.height = PlayerTuning::standingHeight;
        return physics_.canOccupy(candidate);
    };
    if (input.enabled && input.crouch)
        next.crouching = true;
    else if (next.crouching && standingClear())
        next.crouching = false;
    next.capsule.height =
        next.crouching ? PlayerTuning::crouchingHeight : PlayerTuning::standingHeight;
    const float strafe = input.enabled ? input.strafe : 0;
    const float advance = input.enabled ? input.forward : 0;
    const bool moving = strafe * strafe + advance * advance > .01f;
    const bool wantsSprint = input.enabled && input.sprint && advance > .55f
        && std::abs(strafe) < .6f && !next.crouching && next.ads < .35f && !input.fire;
    next.sprinting = (wantsSprint && next.capsule.grounded && next.speed > PlayerTuning::walk * .6f)
        || (wantsSprint && !next.capsule.grounded && next.sprinting);
    float targetSpeed = next.crouching ? PlayerTuning::crouch
        : wantsSprint                  ? PlayerTuning::sprint
                                       : PlayerTuning::walk;
    targetSpeed += (std::min(targetSpeed, PlayerTuning::ads) - targetSpeed) * next.ads;
    if (advance < 0)
        targetSpeed *= 1 + (.82f - 1) * -advance;
    const auto sine = std::sin(next.yaw), cosine = std::cos(next.yaw);
    const core::Vec3 targetVelocity{(strafe * cosine - advance * sine) * targetSpeed,
        0,
        (-strafe * sine - advance * cosine) * targetSpeed};
    const auto acceleration = next.capsule.grounded
        ? (moving ? PlayerTuning::accelerationGround : PlayerTuning::decelerationGround)
        : (moving ? PlayerTuning::accelerationAir : .6f);
    const auto dx = targetVelocity.x - next.capsule.velocity.x;
    const auto dz = targetVelocity.z - next.capsule.velocity.z;
    const auto difference = std::hypot(dx, dz), maximumChange = acceleration * delta;
    if (difference <= maximumChange || difference < 1e-6f) {
        if (next.capsule.grounded || moving) {
            next.capsule.velocity.x = targetVelocity.x;
            next.capsule.velocity.z = targetVelocity.z;
        }
    } else {
        next.capsule.velocity.x += dx / difference * maximumChange;
        next.capsule.velocity.z += dz / difference * maximumChange;
    }
    coyote = next.capsule.grounded ? PlayerTuning::coyote : std::max(0.0f, coyote - delta);
    jumpBuffer = input.enabled && input.jumpPressed ? PlayerTuning::jumpBuffer
                                                    : std::max(0.0f, jumpBuffer - delta);
    if (jumpBuffer > 0 && coyote > 0 && (!next.crouching || standingClear())) {
        next.capsule.velocity.y = std::sqrt(2 * PlayerTuning::gravity * PlayerTuning::jumpApex);
        coyote = jumpBuffer = 0;
        next.capsule.grounded = false;
        next.crouching = false;
        next.capsule.height = PlayerTuning::standingHeight;
        events.jumped = true;
    }
    next.capsule.velocity.y =
        std::max(-40.0f, next.capsule.velocity.y - PlayerTuning::gravity * delta * .5f);
    const auto previousVertical = next.capsule.velocity.y;
    physics_.move(next.capsule, delta, state_.capsule.grounded);
    if (!next.capsule.grounded)
        next.capsule.velocity.y -= PlayerTuning::gravity * delta * .5f;
    // Original oi bounds and .4m player margin, independent of rendering.
    next.capsule.feet.x = std::clamp(next.capsule.feet.x, -39.6f, 39.6f);
    next.capsule.feet.z = std::clamp(next.capsule.feet.z, -29.6f, 29.6f);
    if (next.capsule.grounded) {
        if (!state_.capsule.grounded && airborne > .12f) {
            events.landed = true;
            events.landingSpeed = std::max({0.0f, -previousVertical, falling});
        }
        airborne = falling = 0;
        if (next.capsule.feet.x <= 28.8f && next.capsule.feet.y > -.5f)
            lastSafe = next.capsule.feet;
    } else {
        airborne += delta;
        falling = std::max(falling, -next.capsule.velocity.y);
    }
    if (next.capsule.feet.y < -3.8f) {
        if (!physics_.canOccupy({lastSafe, {}, next.capsule.height, true}))
            throw core::DiagnosticError("JIMAO-PLAYER-RESCUE-OVERLAPS");
        next.capsule.feet = lastSafe;
        next.capsule.velocity = {};
        next.capsule.grounded = true;
        next.capsule.support = {};
        next.yaw += 3.14159265358979323846f;
        events.rescued = true;
    }
    next.speed = std::hypot(next.capsule.velocity.x, next.capsule.velocity.z);
    next.eyeHeight = damp(next.eyeHeight,
        next.crouching ? PlayerTuning::crouchingEye : PlayerTuning::standingEye,
        PlayerTuning::eyeRate,
        delta);
    const auto targetFov =
        baseFieldOfView_ + (next.sprinting ? PlayerTuning::sprintFieldOfView : 0);
    const auto adsFov = targetFov + (PlayerTuning::adsFieldOfView - targetFov) * next.ads;
    next.fieldOfView =
        damp(next.fieldOfView, adsFov, next.ads > .02f && next.ads < .98f ? 30 : 7, delta);
    state_ = next;
    coyote_ = coyote;
    jumpBuffer_ = jumpBuffer;
    airborneTime_ = airborne;
    fallingSpeed_ = falling;
    lastSafe_ = lastSafe;
    return events;
}

void PlayerLocomotion::setBaseFieldOfView(float fov)
{
    if (!std::isfinite(fov) || fov < 55 || fov > 100)
        throw core::DiagnosticError("JIMAO-PLAYER-FOV");
    baseFieldOfView_ = fov;
}

void PlayerLocomotion::applyViewKick(float pitch, float yaw)
{
    if (!std::isfinite(pitch) || !std::isfinite(yaw))
        throw core::DiagnosticError("JIMAO-PLAYER-RECOIL");
    state_.pitch =
        std::clamp(state_.pitch + pitch, -PlayerTuning::pitchLimit, PlayerTuning::pitchLimit);
    state_.yaw += yaw;
}

void PlayerLocomotion::updateRoundedCorpse(float delta)
{
    if (!std::isfinite(delta) || delta <= 0
        || delta > physics::PhysicsWorld::maximumStepDeltaSeconds)
        throw core::DiagnosticError("JIMAO-PLAYER-DELTA");
    auto next = state_;
    next.capsule.height = 2 * (PlayerTuning::radius + capsuleProfile().skin);
    next.capsule.velocity.x = damp(next.capsule.velocity.x, 0, 5, delta);
    next.capsule.velocity.z = damp(next.capsule.velocity.z, 0, 5, delta);
    next.capsule.velocity.y -= PlayerTuning::gravity * delta;
    physics_.move(next.capsule, delta, state_.capsule.grounded);
    if (next.capsule.feet.y < -2.6f) {
        next.capsule.feet.y = -2.6f;
        next.capsule.velocity.y = 0;
    }
    next.speed = 0;
    next.sprinting = false;
    state_ = next;
}

core::Vec3 PlayerLocomotion::eye() const
{
    return state_.capsule.feet + core::Vec3{0, state_.eyeHeight, 0};
}

core::Vec3 PlayerLocomotion::forward() const
{
    const auto cosine = std::cos(state_.pitch);
    return {-std::sin(state_.yaw) * cosine, std::sin(state_.pitch), -std::cos(state_.yaw) * cosine};
}
} // namespace arp::jimao::native
