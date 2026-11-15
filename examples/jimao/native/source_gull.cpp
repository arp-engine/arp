#include "source_enemies.h"
#include "source_enemy_hit.h"

#include <algorithm>

namespace arp::jimao::native {
using namespace enemy_detail;

namespace {
constexpr std::string_view rotors[] = {"rotor0", "rotor1", "rotor2", "rotor3"};
constexpr core::Vec3 rotorOffsets[] = {
    {.33f, .05f, .3f}, {-.33f, .05f, .3f}, {.33f, .05f, -.3f}, {-.33f, .05f, -.3f}};
} // namespace

SourceGull::SourceGull(SourceEnemies& owner,
    const SourceRigDefinition& definition,
    SourceSceneBuilder& scene,
    unsigned index)
    : SourceEnemy(owner, definition, scene, EnemyKind::Gull, index)
{}

void SourceGull::activate(core::Vec3 p, const EnemySpawnOptions& options)
{
    auto& random = owner_.random_;
    active_ = alive_ = true;
    hp_ = 45;
    passive_ = options.passive;
    pos_ = home_ = p;
    velocity_ = {};
    yaw_ = options.yaw ? *options.yaw : random.next() * 6.283;
    pitch_ = roll_ = 0;
    mode_ = options.state == EnemySpawnState::Alert ? EnemyMode::Investigate : EnemyMode::Patrol;
    modeTime_ = 8;
    lastKnown_ = options.target.value_or(owner_.player_.motion().capsule.feet);
    los_ = false;
    see_ = noSee_ = exposure_ = 0;
    sense_ = random.next() * .2;
    hasToken_ = false;
    orbitDirection_ = random.next() < .5 ? 1 : -1;
    orbitRadius_ = 14 + random.next() * 8;
    altitude_ = options.hover ? *options.hover : 4.8 + random.next() * 2.4;
    hoverFixed_ = options.hover.has_value();
    patrolRadius_ = options.patrolRadius ? *options.patrolRadius : 4 + random.next() * 5;
    phase_ = random.next() * 6.283;
    orbitAngle_ = random.next() * 6.283;
    ceiling_ = 1e9;
    flipTime_ = 3 + random.next() * 4;
    attack_ = Attack::Idle;
    cooldown_ = 1 + random.next() * 1.5;
    dieTime_ = spin_ = flare_ = 0;
    lostRotor_ = -1;
    thrust_ = 1;
    rig_.visible(true);
    for (auto name : rotors)
        scale(name, 1);
    scale("lamp", 1);
    rotate("body", 0);
    rig_.place(pos_, yxz(0, yaw_, 0));
    rig_.apply();
    loop(true, .5);
}

bool SourceGull::damage(double damage, core::Vec3 point, core::Vec3 direction, std::string_view)
{
    if (!alive_)
        return false;
    hp_ -= damage;
    emit(EnemyEventKind::Hit, point);
    if (core::dot(direction, direction) > 0) {
        velocity_ = added(velocity_, direction, std::min(3., damage * .09));
        roll_ += (owner_.random_.next() - .5) * .5;
        pitch_ += (owner_.random_.next() - .5) * .4;
    }
    owner_.provoke(*this);
    if (hp_ <= 0) {
        kill(direction);
        return true;
    }
    return false;
}

void SourceGull::kill(core::Vec3 direction)
{
    alive_ = false;
    owner_.releaseToken(*this);
    dieTime_ = 0;
    lostRotor_ = int(std::floor(owner_.random_.next() * 4));
    scale(rotors[lostRotor_], 1e-4f);
    const auto p = pos_ + yaw(rotorOffsets[lostRotor_], yaw_);
    emit(EnemyEventKind::Sparks, p, {0, 1, 0}, 14);
    emit(EnemyEventKind::Debris, p, {}, 3);
    smoke(p, .5, 1, 0);
    spin_ = (owner_.random_.next() < .5 ? -1 : 1) * (5 + owner_.random_.next() * 3);
    velocity_.y += 1.5f;
    velocity_ = added(velocity_, direction, 2.5);
    scale("lamp", 1e-4f);
    scale("strobeG", 1e-4f);
    scale("strobeR", 1e-4f);
    scale("strobeW", 1e-4f);
    lens({.3f, .05f, .02f});
    emit(EnemyEventKind::Killed, pos_);
}

void SourceGull::raycast(core::Vec3 origin, core::Vec3 direction, double range, EnemyRayHit& hit)
{
    const double x = double(origin.x) - pos_.x, y = (double(origin.y) - pos_.y + .03) * 2.3,
                 z = double(origin.z) - pos_.z, dx = direction.x, dy = direction.y * 2.3,
                 dz = direction.z, a = dx * dx + dy * dy + dz * dz, b = x * dx + y * dy + z * dz,
                 c = x * x + y * y + z * z - .25, disc = b * b - a * c;
    if (disc < 0)
        return;
    const double t = (-b - std::sqrt(disc)) / a;
    if (t < 0 || t > range || t >= hit.distance)
        return;
    hit.actor = this;
    hit.part = "body";
    hit.distance = t;
    hit.point = added(origin, direction, t);
    auto normal = hit.point - pos_;
    normal.y *= 2.3f;
    hit.normal = core::normalize(normal);
}

void SourceGull::update(double dt)
{
    if (alive_)
        flying(dt);
    else
        falling(dt);
}

void SourceGull::falling(double dt)
{
    dieTime_ += dt;
    velocity_.y -= float(9.5 * dt);
    velocity_.x *= float(1 - .4 * dt);
    velocity_.z *= float(1 - .4 * dt);
    spin_ += (spin_ < 0 ? -1 : 1) * 7 * dt;
    yaw_ += spin_ * dt;
    roll_ += spin_ * .35 * dt;
    pitch_ += .9 * dt;
    const double speed = core::length(velocity_);
    bool crash = dieTime_ > 5 || pos_.y < -3;
    if (!crash && speed > .01) {
        const auto direction = scaled(velocity_, 1 / speed);
        const auto hit = owner_.physics_.raycast(pos_, direction, float(speed * dt + .3));
        if (hit) {
            pos_ = added(hit->position, hit->normal, .2);
            crash = true;
        }
    }
    if (!crash)
        pos_ = added(pos_, velocity_, dt);
    rig_.place(pos_, yxz(pitch_, yaw_, roll_));
    for (unsigned i = 0; i < 4; ++i)
        if (int(i) != lostRotor_) {
            rotorAngles_[i] += (i % 3 == 0 ? 1 : -1) * 30 * std::max(.2, 1 - dieTime_ * .5) * dt;
            rotate(rotors[i], 0, rotorAngles_[i]);
        }
    smokeTime_ -= dt;
    if (smokeTime_ <= 0) {
        smokeTime_ = .045;
        smoke(pos_, .45, 1.3, .6, 1381914);
        if (owner_.random_.next() < .5) {
            const double x = owner_.random_.next() - .5, y = owner_.random_.next(),
                         z = owner_.random_.next() - .5;
            emit(EnemyEventKind::Sparks, pos_, core::normalize(vector(x, y, z)), 3);
        }
    }
    rig_.apply();
    loop(true, .5, std::max(.4, 1.25 - dieTime_ * .4));
    if (crash) {
        emit(EnemyEventKind::Explosion, pos_, {}, 1.2);
        owner_.services_.explode(pos_, 3, 30);
        owner_.retire(*this);
    }
}

void SourceGull::flying(double dt)
{
    auto& random = owner_.random_;
    const auto& player = owner_.player_;
    const auto feet = player.motion().capsule.feet;
    const double time = owner_.time_;
    forward_ = vector(std::sin(yaw_), 0, std::cos(yaw_));
    sensor_ = pos_ + yaw({0, -.17f, .27f}, yaw_);
    owner_.think(*this, dt, .4);
    const bool engage = mode_ == EnemyMode::Engage, damaged = hp_ < 22.5;
    double maxSpeed = 3, x, z, y;
    if (engage) {
        maxSpeed = 8;
        const bool attacking = attack_ != Attack::Idle;
        flipTime_ -= dt;
        if (flipTime_ <= 0) {
            flipTime_ = 3 + random.next() * 5;
            if (random.next() < .6)
                orbitDirection_ = -orbitDirection_;
            orbitRadius_ = std::clamp(orbitRadius_ + (random.next() - .5) * 6, 13., 23.);
        }
        if (noSee_ > 1.5) {
            x = lastKnown_.x;
            z = lastKnown_.z;
            y = lastKnown_.y + altitude_ + 1;
            orbitAngle_ = std::atan2(pos_.z - lastKnown_.z, pos_.x - lastKnown_.x);
        } else {
            orbitAngle_ += orbitDirection_ * (attacking ? .9 : 3.6) / orbitRadius_ * dt;
            x = feet.x + std::cos(orbitAngle_) * orbitRadius_;
            z = feet.z + std::sin(orbitAngle_) * orbitRadius_;
            y = feet.y + altitude_;
        }
    } else if (mode_ == EnemyMode::Investigate || mode_ == EnemyMode::Search) {
        maxSpeed = 5.5;
        orbitAngle_ += .5 * dt;
        x = lastKnown_.x + std::cos(orbitAngle_) * 4.5;
        z = lastKnown_.z + std::sin(orbitAngle_) * 4.5;
        y = lastKnown_.y + std::min(altitude_, 5.5);
    } else {
        orbitAngle_ += .28 * dt * orbitDirection_;
        x = home_.x + std::cos(orbitAngle_) * patrolRadius_;
        z = home_.z + std::sin(orbitAngle_) * patrolRadius_;
        y = hoverFixed_ ? altitude_ : home_.y;
    }
    y = std::min(y, ceiling_);
    if (!hoverFixed_)
        y = std::max(y, 2.2);
    auto acceleration = vector((x - pos_.x) * 2.2 - velocity_.x * 2.4,
        (y - pos_.y) * 5 - velocity_.y * 3.6,
        (z - pos_.z) * 2.2 - velocity_.z * 2.4);
    feeler_ = (feeler_ + 1) % 3;
    const double horizontalSpeed = std::hypot(velocity_.x, velocity_.z);
    if (feeler_ == 0 && horizontalSpeed > .6) {
        const auto d = vector(velocity_.x / horizontalSpeed, 0, velocity_.z / horizontalSpeed);
        const double length = 2.2 + horizontalSpeed * .5;
        const auto hit = owner_.physics_.raycast(pos_, d, float(length));
        if (hit) {
            const double weight = 1 - hit->distance / length;
            avoid_ = scaled(hit->normal, 26 * weight);
            avoid_.y += float(9 * weight);
            if (weight > .5) {
                orbitDirection_ = -orbitDirection_;
                flipTime_ = 2.5;
            }
        }
    } else if (feeler_ == 1) {
        const auto hit = owner_.physics_.raycast(pos_, {0, -1, 0}, 2.4f);
        if (hit && !hoverFixed_)
            avoid_.y += float((2.4 - hit->distance) * 10);
    } else if (feeler_ == 2) {
        ceilingTime_ -= dt * 3;
        if (ceilingTime_ <= 0) {
            ceilingTime_ = .35;
            const auto hit = owner_.physics_.raycast(pos_, {0, 1, 0}, 4);
            ceiling_ = hit ? pos_.y + hit->distance - 1.3 : 1e9;
        }
    }
    acceleration = acceleration + avoid_;
    avoid_ = scaled(avoid_, std::exp(-6 * dt));
    if (damaged) {
        acceleration.x += float(std::sin(time * 7.3 + phase_) * 5);
        acceleration.z += float(std::cos(time * 6.1 + phase_) * 5);
        acceleration.y += float(std::sin(time * 9.7) * 3);
    }
    const double magnitude = core::length(acceleration);
    if (magnitude > 11)
        acceleration = scaled(acceleration, 11 / magnitude);
    velocity_ = added(velocity_, acceleration, dt);
    const double speed = core::length(velocity_);
    if (speed > maxSpeed)
        velocity_ = scaled(velocity_, maxSpeed / speed);
    for (unsigned axis = 0; axis < 3; ++axis) {
        const double v = axis == 0 ? velocity_.x : axis == 1 ? velocity_.y : velocity_.z;
        if (std::abs(v) < .02)
            continue;
        const double sign = v > 0 ? 1 : -1, radius = axis == 1 ? .35 : .62;
        const auto d = vector(axis == 0 ? sign : 0, axis == 1 ? sign : 0, axis == 2 ? sign : 0);
        const auto hit = owner_.physics_.raycast(pos_, d, float(std::abs(v) * dt + radius));
        if (hit) {
            if (axis == 0) {
                velocity_.x = float(-v * .25);
                avoid_.x -= float(sign * 8);
                if (hit->distance < radius)
                    pos_.x -= float(sign * (radius - hit->distance));
            } else if (axis == 1) {
                velocity_.y = float(-v * .25);
                avoid_.y -= float(sign * 8);
                if (hit->distance < radius)
                    pos_.y -= float(sign * (radius - hit->distance));
            } else {
                velocity_.z = float(-v * .25);
                avoid_.z -= float(sign * 8);
                if (hit->distance < radius)
                    pos_.z -= float(sign * (radius - hit->distance));
            }
        }
    }
    pos_ = added(pos_, velocity_, dt);
    if (!hoverFixed_) {
        const double floor = owner_.ground(pos_.x, pos_.z, pos_.y + .5) + 1.1;
        if (pos_.y < floor) {
            pos_.y = float(floor);
            if (velocity_.y < 0)
                velocity_.y = 0;
        }
    }
    double targetYaw = yaw_;
    if (engage || mode_ == EnemyMode::Search || mode_ == EnemyMode::Investigate) {
        const auto target = engage && noSee_ < 1.5 ? feet : lastKnown_;
        targetYaw = std::atan2(target.x - pos_.x, target.z - pos_.z);
    } else if (horizontalSpeed > .4)
        targetYaw = std::atan2(velocity_.x, velocity_.z);
    const double yawDifference = angle(targetYaw, yaw_);
    yaw_ += std::clamp(yawDifference, -3.2 * dt, 3.2 * dt);
    const double cosine = std::cos(yaw_), sine = std::sin(yaw_),
                 forwardAcceleration = acceleration.x * sine + acceleration.z * cosine,
                 sideAcceleration = acceleration.x * cosine - acceleration.z * sine;
    double targetPitch = std::clamp(forwardAcceleration * .04, -.42, .42),
           targetRoll = std::clamp(-sideAcceleration * .04, -.42, .42);
    if (damaged) {
        targetPitch += std::sin(time * 11 + phase_) * .1;
        targetRoll += std::cos(time * 8.7 + phase_ * 2) * .13;
    }
    const double smoothing = 1 - std::exp(-7 * dt);
    pitch_ += (targetPitch - pitch_) * smoothing;
    roll_ += (targetRoll - roll_) * smoothing;
    rig_.place(pos_, yxz(pitch_, yaw_, roll_));
    rig_.translation(bone("body"),
        vector(0,
            std::sin(time * 2.1 + phase_) * .045 + std::sin(time * 3.7 + phase_ * 1.7) * .018,
            0));
    thrust_ += (1 + std::clamp(acceleration.y * .03, -.25, .4) + horizontalSpeed * .02 - thrust_)
        * smoothing;
    const double turn = 41 * thrust_ * dt;
    constexpr double ratios[] = {1, -1.03, -.98, 1.01};
    for (unsigned i = 0; i < 4; ++i) {
        rotorAngles_[i] += turn * ratios[i];
        rotate(rotors[i], 0, rotorAngles_[i]);
    }
    const double strobe = std::fmod(time * .9 + phase_ * .1, 1);
    const float intensity = strobe < .05 || (strobe > .13 && strobe < .18) ? 1.f : 1e-4f;
    scale("strobeR", intensity);
    scale("strobeG", intensity);
    scale("strobeW", strobe > .5 && strobe < .56 ? 1.f : 1e-4f);
    core::Vec3 target;
    if (engage)
        target = feet + core::Vec3{0, 1.1f, 0};
    else if (mode_ != EnemyMode::Patrol) {
        sweep_ += dt;
        target = lastKnown_ + vector(std::sin(sweep_ * .9) * 3, 0, std::cos(sweep_ * .7) * 3);
    } else {
        sweep_ += dt;
        const double heading = yaw_ + std::sin(sweep_ * .5 + phase_) * .9;
        target =
            pos_ + vector(std::sin(heading) * 5, -(hoverFixed_ ? 1.6 : 5), std::cos(heading) * 5);
    }
    const auto delta = target - sensor_;
    const double localX = delta.x * cosine - delta.z * sine,
                 localZ = delta.x * sine + delta.z * cosine,
                 targetGimbalYaw = std::atan2(localX, localZ),
                 targetGimbalPitch =
                     std::clamp(std::atan2(-delta.y, std::hypot(localX, localZ)), -.5, 1.5),
                 gimbalSmooth = 1 - std::exp(-9 * dt);
    gimbalYaw_ += angle(targetGimbalYaw, gimbalYaw_) * gimbalSmooth;
    gimbalPitch_ += (targetGimbalPitch - gimbalPitch_) * gimbalSmooth;
    rotate("gimbalYaw", 0, gimbalYaw_);
    rotate("ball", gimbalPitch_ - pitch_);
    rotate("gun", std::clamp(gimbalPitch_, -.2, 1.3) - pitch_);
    const auto targetColor = engage ? core::Vec3{14, 1, .35f} : core::Vec3{8, 4, .7f};
    const double brightness = 1 + flare_ * 3.2 + (engage ? 0 : std::sin(time * 3 + phase_) * .15);
    lensColor_ = added(lensColor_, targetColor - lensColor_, 1 - std::exp(-8 * dt));
    lens(scaled(lensColor_, brightness));
    flare_ = std::max(0., flare_ - dt * 1.5);
    muzzle_ = pos_ + yaw({0, -.12f, .17f}, yaw_);
    cooldown_ -= dt;
    if (attack_ == Attack::Idle) {
        if (engage && los_ && cooldown_ <= 0 && player.alive() && std::abs(yawDifference) < .35
            && sourceDistance(pos_, feet) < 42 && owner_.requestToken(*this)) {
            attack_ = Attack::Telegraph;
            attackTime_ = .55;
            emit(EnemyEventKind::Telegraph, pos_, {}, .55);
        }
    } else if (attack_ == Attack::Telegraph) {
        attackTime_ -= dt;
        flare_ = std::min(1., flare_ + dt * 4.5);
        if (engage) {
            if (attackTime_ <= 0) {
                attack_ = Attack::Burst;
                shots_ = 3;
                attackTime_ = 0;
                lead_ = .2 + random.next() * .65;
            }
        } else {
            attack_ = Attack::Idle;
            owner_.releaseToken(*this);
        }
    } else {
        attackTime_ -= dt;
        flare_ = 1;
        if (attackTime_ <= 0) {
            attackTime_ = .12;
            --shots_;
            const double travel = sourceDistance(muzzle_, feet) / 70;
            const auto velocity = player.motion().capsule.velocity;
            auto d = core::normalize(vector(feet.x + velocity.x * travel * lead_ - muzzle_.x,
                feet.y + 1.05 - muzzle_.y,
                feet.z + velocity.z * travel * lead_ - muzzle_.z));
            const double spread = (.065 + (.018 - .065) * exposure_)
                * (1 + owner_.playerSpeed_ * .45) * (damaged ? 1.5 : 1);
            const double dx = (random.next() - .5) * 2 * spread,
                         dy = (random.next() - .5) * 2 * spread,
                         dz = (random.next() - .5) * 2 * spread;
            d = core::normalize(d + vector(dx, dy, dz));
            owner_.fireBolt(muzzle_, d);
            emit(EnemyEventKind::Flash, muzzle_, d, .55);
            emit(EnemyEventKind::Fire, muzzle_, d);
            velocity_ = added(velocity_, d, -.35);
            if (shots_ == 0) {
                attack_ = Attack::Idle;
                cooldown_ = 1.9 + random.next() * 1.4;
                owner_.releaseToken(*this);
            }
        }
    }
    if (damaged) {
        smokeTime_ -= dt;
        if (smokeTime_ <= 0) {
            smokeTime_ = .16;
            smoke(pos_, .3, 1.1, .8, 2500652);
            if (random.next() < .15)
                emit(EnemyEventKind::Sparks, pos_, {0, -1, 0}, 2);
        }
    }
    rig_.apply();
    loop(true, .5, .85 + thrust_ * .2 + (damaged ? std::sin(time * 13) * .05 : 0));
}
} // namespace arp::jimao::native
