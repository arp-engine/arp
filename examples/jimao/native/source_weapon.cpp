#include "source_weapon.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr core::Vec3 magazinePosition{0, -.02f, -.0665f};

double blend(double a, double b, double t)
{
    return a + (b - a) * t;
}

double damp(double a, double b, double rate, double delta)
{
    return b + (a - b) * std::exp(-rate * delta);
}

double ease(double t)
{
    t = std::clamp(t, 0., 1.);
    return t * t * t * (t * (6 * t - 15) + 10);
}

core::Quat xyz(double x, double y, double z)
{
    return core::Quat::fromAxisAngle({1, 0, 0}, float(x))
        * core::Quat::fromAxisAngle({0, 1, 0}, float(y))
        * core::Quat::fromAxisAngle({0, 0, 1}, float(z));
}

WeaponTransform anchored(core::Quat q, core::Vec3 target, core::Vec3 anchor = {0, -.015f, -.055f})
{
    return {target - core::rotate(q, anchor), q};
}

WeaponTransform offset(WeaponTransform base, core::Vec3 delta, std::optional<core::Quat> q = {})
{
    base.position = base.position + delta;
    if (q)
        base.rotation = *q;
    return base;
}
} // namespace

double SourceWeapon::Spring::update(double target, double delta)
{
    const unsigned count = delta > .012 ? unsigned(std::ceil(delta / .008)) : 1;
    const double step = delta / count;
    for (unsigned i = 0; i < count; ++i) {
        velocity += ((target - position) * stiffness_ - velocity * damping_) * step;
        position += velocity * step;
    }
    return position;
}

SourceWeapon::SourceWeapon(SourcePlayer& player, WeaponServices& services, SourceRandom random)
    : player_(player), services_(services), random_(random)
{
    const auto h = xyz(0, 0, pi / 2) * xyz(.06, 0, 0), c = xyz(0, 0, pi / 2) * xyz(.12, 0, 0);
    support_ = anchored(h, {-.015f, -.062f, -.236f});
    magazineGrip_ = anchored(c, {-.0135f, -.15f, -.0745f});
    magazineHandInverse_ = core::conjugate(core::normalize(c));
    const auto n = offset(magazineGrip_, {-.035f, -.02f, .01f}),
               q = offset(magazineGrip_, {-.06f, -.3f, .13f}, c * xyz(-.5, 0, .25)),
               k = offset(magazineGrip_, {0, -.035f, .004f}),
               ie = offset(magazineGrip_, {-.004f, -.06f, 0}),
               f = offset(magazineGrip_, {0, -.012f, 0});
    const auto handleRotation = xyz(-.6, 0, 0) * core::quatLookAt({0, -1, 0}, {-1, 0, 0});
    const auto handle = anchored(handleRotation, {-.03f, .007f, -.078f}, {0, -.024f, -.118f}),
               back = offset(handle, {0, 0, .062f});
    tactical_ = {Key{0, support_},
        Key{.1, support_},
        Key{.36, n},
        Key{.44, magazineGrip_},
        Key{.5, magazineGrip_},
        Key{.8, q},
        Key{.98, q},
        Key{1.28, k},
        Key{1.35, magazineGrip_},
        Key{1.45, ie},
        Key{1.52, f},
        Key{1.62, magazineGrip_},
        Key{1.7, n},
        Key{2.02, support_},
        Key{9, support_}};
    for (unsigned i = 0; i < 12; ++i)
        empty_[i] = tactical_[i];
    const Key tail[] = {{1.7, n},
        {1.96, handle},
        {2.02, handle},
        {2.14, back},
        {2.19, back},
        {2.26, handle},
        {2.36, handle},
        {2.66, support_},
        {9, support_}};
    for (unsigned i = 0; i < 9; ++i)
        empty_[12 + i] = tail[i];
    reset();
}

void SourceWeapon::resetSprings()
{
    for (auto* spring : {&kickZ_,
             &kickPitch_,
             &kickYaw_,
             &kickRoll_,
             &swayYaw_,
             &swayPitch_,
             &jumpY_,
             &jumpPitch_,
             &bump_})
        spring->reset();
}

void SourceWeapon::reset()
{
    ammo_ = magazineSize;
    reserve_ = initialReserve;
    phase_ = WeaponPhase::Idle;
    cooldown_ = 0;
    previousFire_ = dryDone_ = false;
    autoReload_ = -1;
    reload_.reset();
    burst_ = 0;
    lastShot_ = -9;
    bloom_ = heat_ = smoke_ = adsLinear_ = adsE_ = sprint_ = reloadWeight_ = 0;
    boltTime_ = 9;
    boltLocked_ = false;
    flashTime_ = idleTime_ = 0;
    inspect_ = -1;
    resetSprings();
    animation_.roundVisible = animation_.magazineVisible = true;
    animation_.magazine = {magazinePosition, {}};
    animation_.leftHand = support_;
}

void SourceWeapon::addAmmo(int amount)
{
    if (amount < 0 || reserve_ > std::numeric_limits<int>::max() - amount)
        throw core::DiagnosticError("JIMAO-WEAPON-AMMO");
    reserve_ += amount;
}

void SourceWeapon::setWetness(double wetness)
{
    if (!std::isfinite(wetness))
        throw core::DiagnosticError("JIMAO-WEAPON-WETNESS");
    wetness_ = std::clamp(wetness, 0., 1.);
}

void SourceWeapon::snap(bool ads)
{
    adsLinear_ = ads ? 1 : 0;
    resetSprings();
    sprint_ = player_.motion().sprinting ? 1 : 0;
}

bool SourceWeapon::reloadNow()
{
    if (reload_ || ammo_ >= magazineSize || reserve_ <= 0)
        return false;
    const bool empty = ammo_ <= 0;
    reload_ = Reload{0, empty ? 2.72 : 2.1, empty};
    autoReload_ = -1;
    services_.reload(ReloadPhase::Start, empty);
    return true;
}

core::Vec3 SourceWeapon::worldPoint(core::Vec3 point, double viewFov) const
{
    if (!std::isfinite(viewFov) || viewFov <= 0 || viewFov >= 180)
        throw core::DiagnosticError("JIMAO-WEAPON-VIEW-FOV");
    point = animation_.root.position + core::rotate(animation_.root.rotation, point);
    const auto& camera = player_.camera();
    const double scale = std::tan(camera.fieldOfView * pi / 360) / std::tan(viewFov * pi / 360);
    point.x = float(point.x * scale);
    point.y = float(point.y * scale);
    return camera.eye + core::rotate(camera.rotation, point);
}

core::Vec3 SourceWeapon::muzzleWorld(double viewFov) const
{
    return worldPoint({0, 0, -.531f}, viewFov);
}

void SourceWeapon::fire(double viewFov)
{
    --ammo_;
    ++burst_;
    lastShot_ = time_;
    heat_ = std::min(1.3, heat_ + .05);
    const double angle = random_.next() * pi * 2,
                 disk = std::tan(spread_) * std::sqrt(random_.next());
    const auto& camera = player_.camera();
    const auto origin = camera.eye;
    const auto direction = core::rotate(camera.rotation,
        core::normalize(
            core::Vec3{float(std::cos(angle) * disk), float(std::sin(angle) * disk), -1}));
    const auto hit = services_.playerShot(origin, direction, damage, range);
    const auto muzzle = muzzleWorld(viewFov),
               end = hit ? *hit : origin + core::scale(direction, float(range));
    services_.tracer(muzzle, end);
    const auto shellPoint = worldPoint({.023f, .004f, -.028f}, viewFov);
    const double sx = 2 + random_.next() * 1.2, sy = 1.2 + random_.next() * .8,
                 sz = .5 - random_.next() * .6;
    const auto velocity = core::rotate(camera.rotation, {float(sx), float(sy), float(sz)})
        + player_.motion().capsule.velocity;
    services_.shell(shellPoint, velocity);
    services_.flashLight(muzzle, 16756832, 45, 9, .05);
    services_.fired({origin, direction, muzzle, adsE_});
    const double scale = blend(1, .55, adsE_) * (player_.motion().crouching ? .85 : 1),
                 taper = burst_ <= 9 ? 1 : .38;
    const double lateral =
        (burst_ < 4 ? (random_.next() - .5) * .0022
                    : std::sin(burst_ * .57 + recoilPhase_) * .0042 + (random_.next() - .5) * .002)
        * scale;
    const double vertical = .0068 * taper * scale * (.85 + random_.next() * .3);
    player_.addRecoil(vertical, lateral);
    player_.addShake(.12 * scale);
    kickZ_.velocity += 1.5 * blend(1, .6, adsE_);
    kickPitch_.velocity += 1.5 * scale;
    kickYaw_.velocity += (random_.next() - .5) * scale;
    kickRoll_.velocity += (random_.next() - .5) * 1.8 * scale;
    bloom_ = std::min(1., bloom_ + .17);
    flashTime_ = flashDuration_ = .036 + random_.next() * .02;
    animation_.flashSeed = random_.next() * 100;
    animation_.flashJet = .6 + random_.next() * .6;
    animation_.flashRoll = (random_.next() - .5) * .4;
    const double size = (.8 + random_.next() * .5) * blend(1, .62, adsE_),
                 depth = size * (.8 + random_.next() * .5);
    animation_.flashScale = {float(size), float(size), float(depth)};
    boltTime_ = 0;
    if (ammo_ <= 0) {
        boltLocked_ = true;
        animation_.roundVisible = false;
    }
}

void SourceWeapon::interpolateHand(double time, bool empty)
{
    const auto* keys = empty ? empty_.data() : tactical_.data();
    const auto count = empty ? empty_.size() : tactical_.size();
    std::size_t i = 0;
    while (i < count - 2 && time > keys[i + 1].time)
        ++i;
    const auto& a = keys[i];
    const auto& b = keys[i + 1];
    const float t = float(ease((time - a.time) / std::max(1e-4, b.time - a.time)));
    animation_.leftHand = {
        a.transform.position + core::scale(b.transform.position - a.transform.position, t),
        core::quat_slerp(a.transform.rotation, b.transform.rotation, t)};
}

double SourceWeapon::updateReload(double delta)
{
    if (debug_.reloadTime && !reload_)
        reload_ = Reload{0, debug_.empty ? 2.72 : 2.1, debug_.empty};
    if (!reload_)
        return 0;
    auto& reload = *reload_;
    reload.time = debug_.reloadTime ? *debug_.reloadTime : reload.time + delta;
    const double t = reload.time;
    double rack = 0;
    const auto mark = [&](unsigned bit, double threshold) {
        if (t < threshold || (reload.flags & bit))
            return false;
        reload.flags |= bit;
        return true;
    };
    const auto phase = [&](unsigned bit, double threshold, ReloadPhase phase) {
        if (!mark(bit, threshold))
            return false;
        services_.reload(phase, reload.empty);
        return true;
    };
    if (phase(1, .47, ReloadPhase::MagazineOut))
        bump_.velocity -= .25;
    if (t > .86 && mark(2, .86))
        animation_.roundVisible = true;
    if (phase(4, 1.345, ReloadPhase::MagazineIn)) {
        bump_.velocity += .55;
        const int transfer = std::min(magazineSize - ammo_, reserve_);
        ammo_ += transfer;
        reserve_ -= transfer;
        if (!reload.empty)
            boltLocked_ = false;
    }
    if (mark(8, 1.5))
        bump_.velocity += .4;
    if (reload.empty) {
        if (t >= 2.02)
            rack = t < 2.14 ? ease((t - 2.02) / .12)
                : t < 2.19  ? 1
                            : std::max(0., 1 - (t - 2.19) / .035);
        if (phase(16, 2.19, ReloadPhase::Bolt)) {
            boltLocked_ = false;
            bump_.velocity += .3;
            kickZ_.velocity -= .5;
        }
    }
    interpolateHand(t, reload.empty);
    if (t >= .47 && t < 1.345) {
        const auto q = animation_.leftHand.rotation * magazineHandInverse_;
        animation_.magazine = {core::rotate(q, magazinePosition - magazineGrip_.position)
                + animation_.leftHand.position,
            q};
    } else
        animation_.magazine = {magazinePosition, {}};
    const double finish = 1 - ease((t - (reload.duration - .46)) / .4);
    reloadWeight_ = std::min(ease(t / .3), finish);
    rackWeight_ = reload.empty ? ease((t - 1.62) / .3) * finish : 0;
    if (t >= reload.duration && !debug_.reloadTime) {
        reload_.reset();
        reloadWeight_ = rackWeight_ = 0;
        services_.reload(ReloadPhase::Done, false);
        animation_.leftHand = support_;
    }
    return rack;
}

void SourceWeapon::update(const WeaponInput& input, float delta, double viewFov)
{
    if (!std::isfinite(delta) || delta <= 0
        || delta > physics::PhysicsWorld::maximumStepDeltaSeconds)
        throw core::DiagnosticError("JIMAO-WEAPON-DELTA");
    for (double v : {input.lookX, input.lookY, input.strafe, input.forward, viewFov})
        if (!std::isfinite(v))
            throw core::DiagnosticError("JIMAO-WEAPON-INPUT");
    if (debug_.reloadTime
        && (!std::isfinite(*debug_.reloadTime) || *debug_.reloadTime < 0 || *debug_.reloadTime > 9))
        throw core::DiagnosticError("JIMAO-WEAPON-DEBUG-RELOAD");
    if (!player_.alive()) {
        previousFire_ = false;
        animation_.flashVisible = false;
        return;
    }
    time_ += delta;
    const bool trigger = input.fire && visible_ && !debug_.noFire;
    previousFire_ = trigger;
    if (!trigger)
        dryDone_ = false;
    const bool sprint = player_.motion().sprinting && !trigger && !input.ads && !reload_;
    sprint_ = damp(sprint_, sprint ? 1 : 0, 9, delta);
    if (input.reloadPressed)
        reloadNow();
    if (autoReload_ >= 0) {
        autoReload_ -= delta;
        if (autoReload_ < 0)
            reloadNow();
    }
    const double rack = updateReload(delta);
    cooldown_ -= delta;
    const bool ready = !reload_ && sprint_ < .45;
    if (trigger && ready) {
        if (ammo_ > 0) {
            unsigned fired = 0;
            while (cooldown_ <= 0 && ammo_ > 0 && fired < 3) {
                fire(viewFov);
                cooldown_ += 60 / rpm;
                ++fired;
            }
        } else if (!dryDone_) {
            dryDone_ = true;
            services_.dry();
            bump_.velocity -= .08;
            if (reserve_ > 0)
                autoReload_ = .32;
        }
    }
    if (cooldown_ < 0)
        cooldown_ = std::max(cooldown_, -.001);
    if (time_ - lastShot_ > .24) {
        if (burst_ > 0)
            recoilPhase_ = random_.next() * 6.28;
        burst_ = 0;
    }
    bloom_ = std::max(0., bloom_ - delta * 1.5);
    if (time_ - lastShot_ > .11 && time_ - lastShot_ < .11 + delta * 1.5 && heat_ > .4)
        smoke_ = std::min(1.6, heat_ * 1.3);
    if (smoke_ > 0) {
        smoke_ -= delta;
        smokeTick_ -= delta;
        if (smokeTick_ <= 0) {
            smokeTick_ = .085;
            services_.smoke(muzzleWorld(viewFov), .1 + smoke_ * .06, 1.3, .5, 1, .22);
        }
    }
    heat_ = std::max(0., heat_ - delta * .2);
    const bool aim = input.ads && !reload_ && sprint_ < .35;
    adsLinear_ = std::clamp(adsLinear_ + (aim ? delta : -delta) / .18, 0., 1.);
    adsE_ = ease(adsLinear_);
    const auto& player = player_.motion();
    const double speed = player.speed, motion = std::clamp(speed / 6, 0., 1.);
    const double spread = blend(.0125, .0012, adsE_) + motion * blend(.013, .004, adsE_)
        + bloom_ * blend(.0065, .0022, adsE_) + (!player.capsule.grounded ? .022 : 0)
        - (player.crouching ? .002 * (1 - adsE_) : 0);
    spread_ = damp(spread_, spread, 18, delta);
    if (trigger || input.ads || reload_ || speed > .2
        || std::abs(input.lookX) + std::abs(input.lookY) > .002 || sprint_ > .1) {
        idleTime_ = 0;
        if (inspect_ >= 0)
            inspect_ = std::max(inspect_, 2.9);
    } else
        idleTime_ += delta;
    if (inspect_ < 0 && idleTime_ > 24)
        inspect_ = 0;
    // Pose updates the inspect timer before the observable state is classified.
    if (inspect_ >= 0)
        inspect_ += delta;
    phase_ = reload_              ? WeaponPhase::Reloading
        : inspect_ >= 0           ? WeaponPhase::Inspect
        : sprint_ > .5            ? WeaponPhase::Sprinting
        : time_ - lastShot_ < .14 ? WeaponPhase::Firing
                                  : WeaponPhase::Idle;
    boltTime_ += delta;
    double bolt = boltTime_ < .072 ? std::sin(pi * boltTime_ / .072) : 0;
    if (boltLocked_ && boltTime_ > .036)
        bolt = std::max(bolt, .86);
    animation_.bolt = .062 * std::max(bolt * .95, rack);
    finger_ = damp(finger_, (trigger && ready) || debug_.flash ? 1 : 0, 30, delta);
    animation_.finger = finger_;
    if (debug_.flash) {
        flashTime_ = flashDuration_ = .05;
        animation_.flashSeed = 3.7;
    }
    flashTime_ -= delta;
    animation_.flashIntensity =
        flashTime_ > 0 ? 9.5 * std::sqrt(std::max(0., flashTime_ / flashDuration_)) : 0;
    animation_.flashHeat = std::clamp((heat_ - .45) / .8, 0., 1.) * 2.2;
    animation_.flashVisible = animation_.flashIntensity > 0 || animation_.flashHeat > .02;
    if (!debug_.freeze)
        updatePose(input, delta, trigger);
}

void SourceWeapon::updatePose(const WeaponInput& input, double delta, bool)
{
    double inspectA = 0, inspectB = 0, inspectWeight = 0;
    if (inspect_ >= 0) {
        const double t = inspect_;
        inspectA = ease(t / .5) * (1 - ease((t - 1.4) / .5));
        inspectB = ease((t - 1.5) / .5) * (1 - ease((t - 2.8) / .5));
        inspectWeight = ease(t / .5) * (1 - ease((t - 2.9) / .5));
        if (t > 3.5) {
            inspect_ = -1;
            idleTime_ = 0;
            phase_ = reload_              ? WeaponPhase::Reloading
                : sprint_ > .5            ? WeaponPhase::Sprinting
                : time_ - lastShot_ < .14 ? WeaponPhase::Firing
                                          : WeaponPhase::Idle;
        }
    }
    const auto& player = player_.motion();
    const bool grounded = player.capsule.grounded;
    const double speed = player.speed, vy = player.capsule.velocity.y;
    bobAmount_ = damp(bobAmount_, grounded ? std::clamp(speed / 3.6, 0., 1.) : 0, 8, delta);
    bobPhase_ += delta * (speed > .3 && grounded ? 5.2 + speed * 1.55 : 0);
    const double phase = bobPhase_,
                 weight = bobAmount_ * blend(1, .12, adsE_) * (1 + sprint_ * 1.4),
                 bobX = std::sin(phase) * .006 * weight,
                 bobY = (std::sin(phase * 2) * .0042
                            - std::pow(.5 + .5 * std::cos(2 * phase + .6), 4) * .0048)
        * weight,
                 idle = blend(1, .3, adsE_), sway = blend(1, .4, adsE_);
    swayYaw_.velocity += std::clamp(input.lookX, -.2, .2) * 3.2 * sway;
    swayPitch_.velocity += std::clamp(input.lookY, -.2, .2) * 2.6 * sway;
    swayYaw_.update(0, delta);
    swayPitch_.update(0, delta);
    swayYaw_.position = std::clamp(swayYaw_.position, -.09, .09);
    swayPitch_.position = std::clamp(swayPitch_.position, -.07, .07);
    if (wasGround_ && !grounded && vy > 1) {
        jumpY_.velocity -= .22;
        jumpPitch_.velocity += .7;
    }
    if (!wasGround_ && grounded) {
        const double impulse = std::clamp(-lastVertical_ * .06, 0., .6);
        jumpY_.velocity -= impulse;
        jumpPitch_.velocity -= impulse * 3.2;
        kickRoll_.velocity += (random_.next() - .5) * impulse * 2;
    }
    wasGround_ = grounded;
    if (!grounded)
        lastVertical_ = vy;
    jumpY_.update(grounded ? 0 : std::clamp(-vy * .0045, -.02, .024), delta);
    jumpPitch_.update(grounded ? 0 : std::clamp(vy * .012, -.06, .06), delta);
    kickZ_.update(0, delta);
    kickPitch_.update(0, delta);
    kickYaw_.update(0, delta);
    kickRoll_.update(0, delta);
    bump_.update(0, delta);
    const double hip = 1 - adsE_, t = time_;
    const double x = blend(.118, 0, adsE_) - .035 * sprint_ - .03 * reloadWeight_ + bobX
        + std::sin(t * .85 + 1) * .0012 * idle - swayYaw_.position * .06 - input.strafe * .004 * hip
        - .035 * inspectWeight;
    const double y = blend(-.122, -.069, adsE_) + .004 * sprint_ + .1 * reloadWeight_ + bobY
        + std::sin(t * 1.7) * .0016 * idle + swayPitch_.position * .05 + jumpY_.position
        + bump_.position * .6 + .045 * inspectWeight;
    const double z = blend(-.275, -.135, adsE_) + .03 * sprint_ - .02 * reloadWeight_
        + kickZ_.position * .55 + input.forward * .004 * hip * (1 - sprint_);
    const double pitch = .034 * hip - .04 * sprint_ + .46 * reloadWeight_ - .16 * rackWeight_
        + std::sin(t * 1.7 + .8) * .0035 * idle + std::sin(2 * phase + .5) * .008 * weight
        + swayPitch_.position + jumpPitch_.position + kickPitch_.position + bump_.position * 1.5
        + .3 * inspectWeight;
    const double yaw = .085 * hip + .62 * sprint_ + .22 * reloadWeight_
        + std::sin(t * .6) * .002 * idle + std::sin(phase) * .01 * weight + swayYaw_.position
        + kickYaw_.position + .18 * inspectWeight + .25 * inspectB;
    const double roll = -.03 * hip + .26 * sprint_ - .8 * reloadWeight_ + .62 * rackWeight_
        + std::sin(phase) * .014 * weight + swayYaw_.position * .7 - input.strafe * .035 * hip
        + kickRoll_.position - .75 * inspectA + .55 * inspectB + std::sin(t * .5) * .004 * idle;
    animation_.root = {{float(x), float(y), float(z)},
        core::Quat::fromAxisAngle({0, 1, 0}, float(yaw))
            * core::Quat::fromAxisAngle({1, 0, 0}, float(pitch))
            * core::Quat::fromAxisAngle({0, 0, 1}, float(roll))};
}
} // namespace arp::jimao::native
