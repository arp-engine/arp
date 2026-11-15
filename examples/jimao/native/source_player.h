#pragma once

#include "player_locomotion.h"

namespace arp::jimao::native {
enum class PlayerEventKind { Hit, Dead, Jump, Land, Step, Rescued };

struct PlayerEvent {
    PlayerEventKind kind;
    core::Vec3 position;
    std::optional<core::Vec3> fromPosition;
    std::string_view surface;
    double amount = 0;
    bool sprint = false;
};

class PlayerEventSink {
public:
    virtual ~PlayerEventSink() = default;
    virtual void onPlayerEvent(const PlayerEvent&) = 0;
};

// The level owns the ground/puddle/material binding. No renderer or backend
// identity participates in footstep surface selection.
class PlayerSurfaceResolver {
public:
    virtual ~PlayerSurfaceResolver() = default;
    virtual std::string_view surfaceAt(
        core::Vec3 feet, physics::PhysicsBodyHandle support) const = 0;
};

enum class PlayerAdsSource { Weapon, InputSmoothing };
enum class PlayerCorpsePolicy { RejectUnsupportedSourceCylinder, EngineRoundedCorpseV1 };

struct PlayerUpdateInput {
    PlayerMotionInput motion;
    PlayerAdsSource adsSource = PlayerAdsSource::Weapon;
    float weaponAds = 0;
};

struct PlayerCameraState {
    core::Vec3 eye, forward{0, 0, -1};
    core::Quat rotation;
    double pitch = 0, yaw = 0, roll = 0, fieldOfView = PlayerTuning::fieldOfView;
    double damage = 0, lowHealth = 0, ads = 0;
};

// Source x_ health, camera and event policy. The engine owns capsule collision;
// this class owns only gameplay integration and consumes resolved contacts.
class SourcePlayer final {
public:
    SourcePlayer(
        EnginePhysics&, const PlayerSurfaceResolver&, PlayerEventSink&, PlayerCorpsePolicy);
    void reset(core::Vec3 feet, float yaw);
    void update(const PlayerUpdateInput&, float delta);
    void damage(double amount, std::optional<core::Vec3> from = {});
    void heal(double amount);
    void addRecoil(double pitch = 0, double yaw = 0);
    void addShake(double amount = .3);
    void explosion(core::Vec3 position, double size = 1);
    void setFieldOfView(double);

    void setInvulnerable(bool value) { invulnerable_ = value; }

    void setEnabled(bool value) { enabled_ = value; }

    bool alive() const { return alive_; }

    bool enabled() const { return enabled_; }

    double health() const { return health_; }

    double maxHealth() const { return 100; }

    double stride() const { return stride_; }

    double lookScale() const { return 1 + (PlayerTuning::adsLook - 1) * camera_.ads; }

    const PlayerMotionState& motion() const { return locomotion_.state(); }

    const PlayerCameraState& camera() const { return camera_; }

private:
    void emit(PlayerEventKind, double amount = 0, std::optional<core::Vec3> from = {});
    void updateCamera(double delta);
    void updatePost(double delta);
    PlayerLocomotion locomotion_;
    const PlayerSurfaceResolver& surfaces_;
    PlayerEventSink& events_;
    PlayerCorpsePolicy corpsePolicy_;
    PlayerCameraState camera_;
    bool alive_ = true, invulnerable_ = false, enabled_ = true;
    double health_ = 100, sinceDamage_ = 99, damagePulse_ = 0, lowHealth_ = 0;
    double stride_ = 0, bobWeight_ = 0, bobX_ = 0, bobY_ = 0, strafeRoll_ = 0;
    double landPosition_ = 0, landVelocity_ = 0, eyeHeight_ = PlayerTuning::standingEye;
    double recoilPitch_ = 0, recoilYaw_ = 0, appliedPitch_ = 0, appliedYaw_ = 0, recoilHold_ = 0;
    double shake_ = 0, cameraTime_ = 0, deathTime_ = 0, inputAds_ = 0;
    double baseFov_ = PlayerTuning::fieldOfView;
};
} // namespace arp::jimao::native
