#include "source_player.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;

double damp(double a, double b, double rate, double delta)
{
    return b + (a - b) * std::exp(-rate * delta);
}

double smooth(double a, double b, double value)
{
    const double t = std::clamp((value - a) / (b - a), 0., 1.);
    return t * t * (3 - 2 * t);
}

void finite(double x, const char* diagnostic)
{
    if (!std::isfinite(x))
        throw core::DiagnosticError(diagnostic);
}
} // namespace

SourcePlayer::SourcePlayer(EnginePhysics& physics,
    const PlayerSurfaceResolver& surfaces,
    PlayerEventSink& events,
    PlayerCorpsePolicy corpse)
    : locomotion_(physics), surfaces_(surfaces), events_(events), corpsePolicy_(corpse)
{
    if (corpse != PlayerCorpsePolicy::RejectUnsupportedSourceCylinder
        && corpse != PlayerCorpsePolicy::EngineRoundedCorpseV1)
        throw core::DiagnosticError("JIMAO-PLAYER-CORPSE-POLICY");
}

void SourcePlayer::reset(core::Vec3 feet, float yaw)
{
    locomotion_.reset(feet, yaw);
    health_ = 100;
    alive_ = true;
    invulnerable_ = false;
    eyeHeight_ = PlayerTuning::standingEye;
    stride_ = bobWeight_ = bobX_ = bobY_ = strafeRoll_ = 0;
    landPosition_ = landVelocity_ = recoilPitch_ = recoilYaw_ = appliedPitch_ = appliedYaw_ =
        recoilHold_ = 0;
    shake_ = deathTime_ = inputAds_ = damagePulse_ = lowHealth_ = 0;
    sinceDamage_ = 99;
    camera_.damage = camera_.lowHealth = camera_.ads = 0;
    updateCamera(0);
}

void SourcePlayer::emit(PlayerEventKind kind, double amount, std::optional<core::Vec3> from)
{
    const auto& state = motion();
    std::string_view surface;
    if (kind == PlayerEventKind::Land || kind == PlayerEventKind::Step) {
        surface = surfaces_.surfaceAt(state.capsule.feet, state.capsule.support);
        if (surface.empty())
            throw core::DiagnosticError("JIMAO-PLAYER-SURFACE-BINDING");
    }
    events_.onPlayerEvent({kind, state.capsule.feet, from, surface, amount, state.sprinting});
}

void SourcePlayer::damage(double amount, std::optional<core::Vec3> from)
{
    finite(amount, "JIMAO-PLAYER-DAMAGE-NONFINITE");
    if (from)
        for (float x : {from->x, from->y, from->z})
            finite(x, "JIMAO-PLAYER-DAMAGE-POSITION");
    if (!alive_ || invulnerable_ || amount <= 0)
        return;
    health_ = std::max(0., health_ - amount);
    sinceDamage_ = 0;
    damagePulse_ = std::min(1., damagePulse_ + .35 + amount / 40);
    addShake(.22 + amount / 70);
    emit(PlayerEventKind::Hit, amount, from);
    if (health_ <= 0) {
        alive_ = false;
        deathTime_ = 0;
        emit(PlayerEventKind::Dead);
    }
}

void SourcePlayer::heal(double amount)
{
    finite(amount, "JIMAO-PLAYER-HEAL-NONFINITE");
    if (alive_)
        health_ = std::min(100., health_ + amount);
}

void SourcePlayer::addRecoil(double pitch, double yaw)
{
    finite(pitch, "JIMAO-PLAYER-RECOIL");
    finite(yaw, "JIMAO-PLAYER-RECOIL");
    locomotion_.applyViewKick(float(pitch * .35), float(yaw * .35));
    recoilPitch_ = std::clamp(recoilPitch_ + pitch * .65, -.3, .3);
    recoilYaw_ = std::clamp(recoilYaw_ + yaw * .65, -.2, .2);
    recoilHold_ = .09;
}

void SourcePlayer::addShake(double amount)
{
    finite(amount, "JIMAO-PLAYER-SHAKE");
    shake_ = std::min(1., shake_ + amount);
}

void SourcePlayer::explosion(core::Vec3 position, double size)
{
    finite(size, "JIMAO-PLAYER-EXPLOSION");
    for (float x : {position.x, position.y, position.z})
        finite(x, "JIMAO-PLAYER-EXPLOSION");
    if (size <= 0)
        throw core::DiagnosticError("JIMAO-PLAYER-EXPLOSION-SIZE");
    const auto d = camera_.eye - position;
    const double distance = std::hypot(double(d.x), double(d.y), double(d.z));
    const double shake = std::clamp(1 - distance / (14 + size * 10), 0., 1.) * (.35 + .35 * size);
    if (shake > .01)
        addShake(shake);
}

void SourcePlayer::setFieldOfView(double fov)
{
    finite(fov, "JIMAO-PLAYER-FOV");
    baseFov_ = std::clamp(fov == 0 ? 74 : fov, 55., 100.);
    locomotion_.setBaseFieldOfView(float(baseFov_));
}

void SourcePlayer::update(const PlayerUpdateInput& input, float delta)
{
    if (!std::isfinite(delta) || delta <= 0
        || delta > physics::PhysicsWorld::maximumStepDeltaSeconds)
        throw core::DiagnosticError("JIMAO-PLAYER-DELTA");
    if (input.adsSource == PlayerAdsSource::Weapon) {
        if (!std::isfinite(input.weaponAds) || input.weaponAds < 0 || input.weaponAds > 1)
            throw core::DiagnosticError("JIMAO-PLAYER-WEAPON-ADS");
        camera_.ads = input.weaponAds;
    } else if (input.adsSource == PlayerAdsSource::InputSmoothing) {
        inputAds_ = damp(inputAds_, enabled_ && input.motion.ads > 0 ? 1 : 0, 14, delta);
        camera_.ads = inputAds_;
    } else
        throw core::DiagnosticError("JIMAO-PLAYER-ADS-SOURCE");
    if (!alive_) {
        if (corpsePolicy_ != PlayerCorpsePolicy::EngineRoundedCorpseV1)
            throw core::DiagnosticError("JIMAO-PLAYER-SOURCE-CORPSE-CYLINDER-UNSUPPORTED");
        deathTime_ += delta;
        locomotion_.updateRoundedCorpse(delta);
        bobWeight_ = damp(bobWeight_, 0, 10, delta);
        bobX_ *= .9;
        bobY_ *= .9;
        updateCamera(delta);
        updatePost(delta);
        return;
    }
    auto control = input.motion;
    control.enabled = enabled_ && control.enabled;
    control.ads = float(camera_.ads);
    const auto event = locomotion_.update(control, delta);
    if (event.jumped)
        emit(PlayerEventKind::Jump);
    if (event.landed) {
        landVelocity_ -= std::min(event.landingSpeed * .36, 3.2);
        if (event.landingSpeed > 7.5)
            addShake(std::min(.5, (event.landingSpeed - 7.5) * .06));
        emit(PlayerEventKind::Land, event.landingSpeed);
        if (event.landingSpeed > 13)
            damage((event.landingSpeed - 13) * 7);
        stride_ = .35;
    }
    if (event.rescued) {
        shake_ = .6;
        damage(12);
        emit(PlayerEventKind::Rescued);
    }
    const auto& state = motion();
    const double stride = state.crouching ? 1.05 : state.sprinting ? 2.1 : 1.55;
    if (state.capsule.grounded && state.speed > .5) {
        const double previous = stride_;
        stride_ += state.speed * delta / stride;
        if (std::floor(stride_) > std::floor(previous))
            emit(PlayerEventKind::Step);
    } else if (state.capsule.grounded)
        stride_ = damp(stride_, std::floor(stride_ + .5), 8, delta);
    const double target = state.capsule.grounded
        ? std::clamp(double(state.speed) / 3.8, 0., 1.) * (state.sprinting ? 1.9 : 1)
            * (1 + (.22 - 1) * camera_.ads) * (state.crouching ? .7 : 1)
        : 0;
    bobWeight_ = damp(bobWeight_, target, 9, delta);
    bobY_ = -std::cos(stride_ * pi * 2) * .024 * bobWeight_;
    bobX_ = std::sin(stride_ * pi) * .013 * bobWeight_;
    const double lateral = state.capsule.velocity.x * std::cos(state.yaw)
        - state.capsule.velocity.z * std::sin(state.yaw);
    strafeRoll_ = damp(strafeRoll_, -lateral / 6.4 * .02 * (1 + (.4 - 1) * camera_.ads), 8, delta);
    sinceDamage_ += delta;
    if (sinceDamage_ > 4 && health_ < 100)
        health_ = std::min(100., health_ + 25 * delta);
    updateCamera(delta);
    updatePost(delta);
}

void SourcePlayer::updateCamera(double delta)
{
    const auto& state = motion();
    double eye = state.crouching ? PlayerTuning::crouchingEye : PlayerTuning::standingEye,
           deathRoll = 0, deathPitch = 0;
    if (alive_)
        eyeHeight_ = delta > 0 ? damp(eyeHeight_, eye, 11, delta) : eye;
    else {
        const double t = smooth(0, .85, deathTime_), s = t * t;
        eye = PlayerTuning::standingEye + (.22 - PlayerTuning::standingEye) * s;
        eyeHeight_ = damp(eyeHeight_, eye, 18, delta);
        deathRoll = 1.15 * s;
        deathPitch = -.25 * t + .12 * std::sin(t * pi);
    }
    if (delta > 0) {
        const double acceleration = -landPosition_ * 150 - landVelocity_ * 17;
        landVelocity_ += acceleration * delta;
        landPosition_ = std::clamp(landPosition_ + landVelocity_ * delta, -.2, .05);
        recoilHold_ -= delta;
        if (recoilHold_ <= 0) {
            recoilPitch_ = damp(recoilPitch_, 0, 6.5, delta);
            recoilYaw_ = damp(recoilYaw_, 0, 6.5, delta);
        }
        appliedPitch_ = damp(appliedPitch_, recoilPitch_, 34, delta);
        appliedYaw_ = damp(appliedYaw_, recoilYaw_, 34, delta);
        shake_ = std::max(0., shake_ - 1.7 * delta);
        cameraTime_ += delta;
    }
    const double pitch = std::clamp(state.pitch + appliedPitch_, -1.55, 1.55),
                 yaw = state.yaw + appliedYaw_;
    camera_.eye = state.capsule.feet
        + core::Vec3{float(bobX_ * std::cos(state.yaw)),
            float(eyeHeight_ + bobY_ + landPosition_),
            float(-bobX_ * std::sin(state.yaw))};
    camera_.forward = {float(-std::sin(yaw) * std::cos(pitch)),
        float(std::sin(pitch)),
        float(-std::cos(yaw) * std::cos(pitch))};
    const double strength = shake_ * shake_, time = cameraTime_;
    camera_.pitch = pitch
        + strength * .03 * (std::sin(time * 43.1) + .6 * std::sin(time * 71.7 + 1.3)) + deathPitch
        + landPosition_ * .12;
    camera_.yaw = yaw + strength * .03 * (std::sin(time * 37.3 + 2.1) + .6 * std::sin(time * 83.9));
    camera_.roll = strafeRoll_
        + strength * .045 * (std::sin(time * 29.7 + .7) + .5 * std::sin(time * 61.3 + 4))
        + deathRoll + bobX_ * .35;
    camera_.rotation = core::Quat::fromAxisAngle({0, 1, 0}, float(camera_.yaw))
        * core::Quat::fromAxisAngle({1, 0, 0}, float(camera_.pitch))
        * core::Quat::fromAxisAngle({0, 0, 1}, float(camera_.roll));
    const double target = baseFov_ + (state.sprinting ? 6 : 0),
                 adsFov = target + (52 - target) * camera_.ads;
    camera_.fieldOfView = delta > 0
        ? damp(camera_.fieldOfView, adsFov, camera_.ads > .02 && camera_.ads < .98 ? 30 : 7, delta)
        : adsFov;
}

void SourcePlayer::updatePost(double delta)
{
    damagePulse_ = std::max(0., damagePulse_ - delta * 1.9);
    lowHealth_ = damp(lowHealth_, alive_ ? smooth(.55, .12, health_ / 100) : 1, 4, delta);
    camera_.damage = damagePulse_;
    camera_.lowHealth = lowHealth_;
}
} // namespace arp::jimao::native
