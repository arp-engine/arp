#pragma once

#include "engine_physics.h"

namespace arp::jimao::native {
// Pi and Mt source tuning. These are gameplay policy, not engine physics defaults.
struct PlayerTuning {
    static constexpr float walk = 3.8f, sprint = 6.4f, crouch = 1.9f, ads = 2.4f;
    static constexpr float accelerationGround = 34, decelerationGround = 26, accelerationAir = 9;
    static constexpr float gravity = 21, jumpApex = 1, coyote = .12f, jumpBuffer = .13f;
    static constexpr float radius = .32f, standingHeight = 1.8f, crouchingHeight = 1.15f;
    static constexpr float standingEye = 1.68f, crouchingEye = 1.05f, eyeRate = 11;
    static constexpr float fieldOfView = 74, adsFieldOfView = 52, sprintFieldOfView = 6;
    static constexpr float adsLook = .6f, pitchLimit = 1.5f;
};

struct PlayerMotionInput {
    float strafe = 0, forward = 0, lookX = 0, lookY = 0, ads = 0;
    bool sprint = false, crouch = false, fire = false, jumpPressed = false, enabled = true;
};

struct PlayerMotionState {
    physics::KinematicCapsuleState capsule;
    float yaw = 0, pitch = 0, ads = 0, speed = 0;
    float eyeHeight = PlayerTuning::standingEye, fieldOfView = PlayerTuning::fieldOfView;
    bool crouching = false, sprinting = false;
};

struct PlayerMotionEvents {
    bool jumped = false, landed = false, rescued = false;
    float landingSpeed = 0;
};

// Ports source x_ movement policy. Camera bob/recoil, health and weapon animation
// are separate upcoming consumers; collision is exclusively EnginePhysics.
class PlayerLocomotion final {
public:
    explicit PlayerLocomotion(EnginePhysics& physics) : physics_(physics) {}

    static physics::KinematicCapsuleConfig capsuleProfile();
    void reset(core::Vec3 feet, float yaw);
    PlayerMotionEvents update(const PlayerMotionInput&, float delta);
    // The engine capsule cannot represent the source's .60m dead cylinder
    // at radius .32m. This explicit game-owned profile preserves that radius
    // with a 2mm axial half-height; it is a documented Prototype policy.
    void updateRoundedCorpse(float delta);
    void applyViewKick(float pitch, float yaw);
    void setBaseFieldOfView(float);

    const PlayerMotionState& state() const { return state_; }

    core::Vec3 eye() const;
    core::Vec3 forward() const;

private:
    EnginePhysics& physics_;
    PlayerMotionState state_;
    core::Vec3 lastSafe_;
    float coyote_ = 0, jumpBuffer_ = 0, airborneTime_ = 0, fallingSpeed_ = 0;
    float baseFieldOfView_ = PlayerTuning::fieldOfView;
};
} // namespace arp::jimao::native
