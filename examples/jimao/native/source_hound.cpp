#include "core/diagnostics/diagnostic_error.h"
#include "source_enemies.h"
#include "source_enemy_hit.h"

#include <algorithm>
#include <limits>

namespace arp::jimao::native {
using namespace enemy_detail;

namespace {
constexpr double stand = .72, hipX = .165, hipY = -.01, hipZ = .4, footX = .275, footRadius = .046;
constexpr double side[] = {1, -1, 1, -1}, fore[] = {1, 1, -1, -1}, footZ[] = {.37, .37, -.42, -.42};
constexpr unsigned pairs[][2] = {{0, 3}, {1, 2}};
constexpr std::string_view abduction[] = {"abdFL", "abdFR", "abdRL", "abdRR"},
                           thigh[] = {"thighFL", "thighFR", "thighRL", "thighRR"},
                           shin[] = {"shinFL", "shinFR", "shinRL", "shinRR"};

NavigationPoint navigation(core::Vec3 p)
{
    return {p.x, p.y, p.z};
}

core::Vec3 vector(NavigationPoint p)
{
    return enemy_detail::vector(p.x, p.y, p.z);
}
} // namespace

double SourceHound::Spring::update(double goal, double k, double damping, double dt)
{
    v += ((goal - x) * k - v * damping) * dt;
    x += v * dt;
    return x;
}

SourceHound::SourceHound(SourceEnemies& owner,
    const SourceRigDefinition& definition,
    SourceSceneBuilder& scene,
    unsigned index)
    : SourceEnemy(owner, definition, scene, EnemyKind::Hound, index)
{
    path_.reserve(SourceNavigationContract::navigationCells);
    patrolLine_.reserve(SourceNavigationContract::navigationCells);
}

core::Vec3 SourceHound::footTarget(unsigned index, double x, double z, double yaw) const
{
    const double localX = side[index] * footX, localZ = footZ[index], cosine = std::cos(yaw),
                 sine = std::sin(yaw);
    return vector(x + localX * cosine + localZ * sine, 0, z - localX * sine + localZ * cosine);
}

void SourceHound::activate(core::Vec3 p, const EnemySpawnOptions& options)
{
    auto& random = owner_.random_;
    active_ = alive_ = true;
    wreck_ = false;
    hp_ = 140;
    passive_ = options.passive;
    sink_ = 0;
    pos_ = p;
    pos_.y = float(owner_.ground(p.x, p.z, p.y + 1));
    home_ = pos_;
    yaw_ = options.yaw ? *options.yaw : random.next() * 6.283;
    speed_ = yawRate_ = 0;
    push_ = {};
    mode_ = options.state == EnemySpawnState::Alert ? EnemyMode::Investigate : EnemyMode::Patrol;
    modeTime_ = 10;
    previousMode_ = mode_;
    lastKnown_ = options.target.value_or(owner_.player_.motion().capsule.feet);
    los_ = false;
    see_ = noSee_ = exposure_ = 0;
    sense_ = random.next() * .2;
    hasToken_ = false;
    patrolRadius_ = options.patrolRadius.value_or(7);
    if (options.patrolLine.size() > patrolLine_.capacity())
        throw core::DiagnosticError("JIMAO-HOUND-PATROL-BUDGET");
    patrolLine_.assign(options.patrolLine.begin(), options.patrolLine.end());
    patrolIndex_ = 0;
    attack_ = Attack::Move;
    cooldown_ = .6 + random.next();
    lungeCooldown_ = .3;
    path_.clear();
    hasGoal_ = false;
    waitTime_ = random.next() * 1.5;
    planTime_ = 0;
    swing_ = -1;
    idleTime_ = crouch_ = feelerTime_ = 0;
    blocked_ = false;
    flare_ = 0;
    phase_ = random.next() * 6.283;
    dieTime_ = turretYaw_ = headYaw_ = turretPitch_ = headPitch_ = 0;
    y_ = pitch_ = roll_ = lateral_ = antennaPitch_ = antennaRoll_ = {};
    for (unsigned i = 0; i < 4; ++i)
        feet_[i].p = footTarget(i, pos_.x, pos_.z, yaw_);
    rotate("neck", 0);
    rotate("gun", 0);
    rig_.visible(true);
    pose(.016);
    loop(true, 0);
}

bool SourceHound::damage(
    double damage, core::Vec3 point, core::Vec3 direction, std::string_view part)
{
    if (!alive_)
        return false;
    hp_ -= damage;
    emit(EnemyEventKind::Hit, point);
    if (core::dot(direction, direction) > 0) {
        const double cosine = std::cos(yaw_), sine = std::sin(yaw_),
                     weight = std::min(1.6, damage / 28),
                     forward = direction.x * sine + direction.z * cosine,
                     lateral = direction.x * cosine - direction.z * sine;
        lateral_.v += lateral * 1.4 * weight;
        roll_.v -= lateral * 3.2 * weight;
        pitch_.v += forward * 2.4 * weight * (part == "weak" ? 1.6 : 1);
        y_.v -= .5 * weight;
    }
    owner_.provoke(*this);
    if (hp_ <= 0) {
        kill(direction);
        return true;
    }
    return false;
}

void SourceHound::raycast(core::Vec3 p, core::Vec3 d, double range, EnemyRayHit& hit)
{
    if (sphere(p, d, headPosition_, .155, range, hit)) {
        hit.actor = this;
        hit.part = "weak";
    }
    const double sine = std::sin(yaw_), cosine = std::cos(yaw_),
                 bodyY = pos_.y + stand + y_.x - crouch_;
    auto a = vector(pos_.x - sine * .45, bodyY + .03, pos_.z - cosine * .45),
         b = vector(pos_.x + sine * .47, bodyY + .03, pos_.z + cosine * .47);
    if (capsuleProxy(p, d, a, b, .27, range, hit)) {
        hit.actor = this;
        hit.part = "body";
    }
    a.y = b.y = float(pos_.y + (bodyY - pos_.y) * .45);
    if (capsuleProxy(p, d, a, b, .25, range, hit)) {
        hit.actor = this;
        hit.part = "body";
    }
}

void SourceHound::goal(core::Vec3 target, bool force)
{
    if (!force && hasGoal_ && sourceDistance(goal_, target) < .5)
        return;
    goal_ = target;
    hasGoal_ = true;
    planTime_ = stuckTime_ = 0;
}

void SourceHound::replan()
{
    planTime_ = .6 + owner_.random_.next() * .15;
    owner_.navigation_.findPath(navigation(pos_), navigation(goal_), path_);
    waypoint_ = 0;
    if (path_.size() > 1 && sourceDistance(vector(path_[0]), pos_) < .6)
        waypoint_ = 1;
}

bool SourceHound::follow(double dt, double speed)
{
    if (!hasGoal_) {
        maxSpeed_ = 0;
        return true;
    }
    planTime_ -= dt;
    if (planTime_ <= 0)
        replan();
    auto target = goal_;
    if (!path_.empty()) {
        while (waypoint_ < path_.size() - 1 && horizontal(vector(path_[waypoint_]), pos_) < .55)
            ++waypoint_;
        target = vector(path_[std::min(std::size_t(waypoint_), path_.size() - 1)]);
    }
    const double length = horizontal(goal_, pos_);
    if (length < .45) {
        hasGoal_ = false;
        maxSpeed_ = 0;
        return true;
    }
    wantYaw_ = std::atan2(target.x - pos_.x, target.z - pos_.z);
    const double difference = std::abs(angle(wantYaw_, yaw_));
    maxSpeed_ = difference > 1.1 ? 0 : std::min(speed * (1 - difference * .5), .4 + length * 2.6);
    return false;
}

void SourceHound::chooseFirePosition()
{
    auto& random = owner_.random_;
    const auto feet = owner_.player_.motion().capsule.feet;
    double best = std::numeric_limits<double>::infinity();
    const auto candidate = [&](core::Vec3 p, double penalty) {
        const double radius = horizontal(p, feet);
        if (radius < 8 || radius > 18 || !owner_.navigation_.isWalkable(p.x, p.z))
            return;
        double score = horizontal(p, pos_) * .9 + penalty + random.next() * 3;
        const double x = p.x - feet.x, z = p.z - feet.z;
        for (auto* a : owner_.list_)
            if (a != this && a->alive_ && a->kind_ == EnemyKind::Hound
                && a->mode_ == EnemyMode::Engage) {
                const auto* h = static_cast<SourceHound*>(a);
                const auto q = h->attack_ == Attack::Move ? h->firePosition_ : h->pos_;
                const double X = q.x - feet.x, Z = q.z - feet.z,
                             alignment =
                                 (x * X + z * Z) / (std::hypot(x, z) * std::hypot(X, Z) + 1e-4);
                if (alignment > .86)
                    score += 14 * (alignment - .86) / .14;
                if (horizontal(p, q) < 3)
                    score += 16;
            }
        if (score >= best)
            return;
        if (!owner_.physics_.lineOfSight(p + core::Vec3{0, .95f, 0}, owner_.player_.camera().eye))
            score += 22;
        if (score < best) {
            best = score;
            firePosition_ = p;
        }
    };
    for (auto p : owner_.level_.coverPoints())
        candidate(p, -2);
    for (unsigned i = 0; i < 7; ++i)
        candidate(vector(owner_.navigation_.randomPoint(navigation(feet), 18, random)), 0);
    const double heading = std::atan2(pos_.z - feet.z, pos_.x - feet.x);
    for (unsigned i = 0; i < 5; ++i) {
        const double angle = heading + (random.next() - .5) * 2.6, radius = 9 + random.next() * 8;
        auto p =
            vector(feet.x + std::cos(angle) * radius, feet.y, feet.z + std::sin(angle) * radius);
        p.y = float(owner_.ground(p.x, p.z, feet.y + 1));
        candidate(p, 1);
    }
    if (!std::isfinite(best))
        firePosition_ = pos_;
    firePlayer_ = feet;
    goal(firePosition_, true);
    attack_ = Attack::Move;
    attackTime_ = moveTime_ = 0;
    bursts_ = 0;
}

void SourceHound::update(double dt)
{
    if (alive_)
        living(dt);
    else
        wreck(dt);
}

void SourceHound::living(double dt)
{
    auto& random = owner_.random_;
    auto& player = owner_.player_;
    const auto feet = player.motion().capsule.feet;
    const double time = owner_.time_;
    forward_ = vector(std::sin(yaw_), 0, std::cos(yaw_));
    sensor_ = headPosition_;
    owner_.think(*this, dt, .55);
    if (mode_ != previousMode_) {
        previousMode_ = mode_;
        hasGoal_ = false;
        path_.clear();
        waitTime_ = 0;
        if (mode_ == EnemyMode::Engage)
            chooseFirePosition();
        else if (attack_ == Attack::Telegraph || attack_ == Attack::Burst) {
            owner_.releaseToken(*this);
            attack_ = Attack::Move;
        }
    }
    wantYaw_ = yaw_;
    maxSpeed_ = 0;
    cooldown_ -= dt;
    lungeCooldown_ -= dt;
    std::optional<core::Vec3> gunTarget, headTarget;
    double targetCrouch = 0;
    bool lunging = false;
    const double range = horizontal(feet, pos_);
    if (mode_ == EnemyMode::Patrol) {
        if (hasGoal_) {
            if (follow(dt, 1.5))
                waitTime_ = 1.5 + random.next() * 3;
        } else {
            waitTime_ -= dt;
            if (waitTime_ <= 0) {
                if (!patrolLine_.empty()) {
                    patrolIndex_ = (patrolIndex_ + 1) % patrolLine_.size();
                    goal(patrolLine_[patrolIndex_], true);
                } else
                    goal(vector(owner_.navigation_.randomPoint(
                             navigation(home_), patrolRadius_, random)),
                        true);
            }
        }
    } else if (mode_ == EnemyMode::Investigate || mode_ == EnemyMode::Search) {
        headTarget = lastKnown_;
        const double length = horizontal(lastKnown_, pos_);
        if (length > 2.2) {
            goal(lastKnown_);
            follow(dt, length < 8 ? 2 : 4.5);
        } else {
            hasGoal_ = false;
            scan_ += dt;
            wantYaw_ = yaw_ + std::sin(scan_ * .8) * .9;
            headTarget.reset();
        }
    } else {
        gunTarget = headTarget = feet;
        const double heading = std::atan2(feet.x - pos_.x, feet.z - pos_.z);
        if ((attack_ == Attack::Move || attack_ == Attack::Aim || attack_ == Attack::Cool)
            && range < 3 && lungeCooldown_ <= 0 && player.alive()) {
            attack_ = Attack::Wind;
            attackTime_ = .28;
            owner_.releaseToken(*this);
            EnemyEvent e{EnemyEventKind::Telegraph, this, pos_};
            e.amount = .28;
            e.melee = true;
            owner_.services_.event(e);
        }
        switch (attack_) {
        case Attack::Move: {
            moveTime_ += dt;
            const bool arrived = follow(dt, 4.5), inRange = range > 7 && range < 20;
            if (arrived || (moveTime_ > 1.4 && los_ && inRange && random.next() < dt * .7)
                || moveTime_ > 7) {
                attack_ = Attack::Aim;
                attackTime_ = 0;
                hasGoal_ = false;
            } else if (sourceDistance(feet, firePlayer_) > 7)
                chooseFirePosition();
            break;
        }
        case Attack::Aim:
        case Attack::Cool: {
            wantYaw_ = heading;
            attackTime_ += dt;
            if (los_) {
                if (range < 5 && attackTime_ > .8)
                    chooseFirePosition();
                else if (cooldown_ <= 0 && player.alive()
                    && std::abs(angle(heading - yaw_, turretYaw_)) < .14
                    && owner_.requestToken(*this)) {
                    attack_ = Attack::Telegraph;
                    attackTime_ = .5;
                    emit(EnemyEventKind::Telegraph, pos_, {}, .5);
                }
            } else if (noSee_ > 1.1 || attackTime_ > 3)
                chooseFirePosition();
            break;
        }
        case Attack::Telegraph:
            wantYaw_ = heading;
            attackTime_ -= dt;
            flare_ = std::min(1., flare_ + dt * 5);
            targetCrouch = .05;
            if (attackTime_ <= 0) {
                attack_ = Attack::Burst;
                shots_ = 4;
                attackTime_ = 0;
            }
            break;
        case Attack::Burst:
            wantYaw_ = heading;
            attackTime_ -= dt;
            flare_ = 1;
            targetCrouch = .05;
            if (attackTime_ <= 0) {
                attackTime_ = .11;
                --shots_;
                shoot();
                if (shots_ == 0) {
                    owner_.releaseToken(*this);
                    cooldown_ = 1.8 + random.next() * 1.2;
                    ++bursts_;
                    if (bursts_ >= 1 + (random.next() < .4 ? 1u : 0u))
                        chooseFirePosition();
                    else {
                        attack_ = Attack::Cool;
                        attackTime_ = 0;
                    }
                }
            }
            break;
        case Attack::Wind:
            wantYaw_ = heading;
            attackTime_ -= dt;
            targetCrouch = .16;
            pitch_.v += 3 * dt;
            if (attackTime_ <= 0) {
                attack_ = Attack::Lunge;
                attackTime_ = .36;
                speed_ = 9.5;
                yaw_ = heading;
            }
            break;
        case Attack::Lunge:
            lunging = true;
            attackTime_ -= dt;
            wantYaw_ = heading;
            maxSpeed_ = speed_ = 9.5;
            if (range < 1.35 && player.alive()) {
                player.damage(15, pos_);
                emit(EnemyEventKind::Melee, pos_);
                attackTime_ = 0;
                pitch_.v -= 4;
            }
            if (attackTime_ <= 0) {
                attack_ = Attack::Recover;
                attackTime_ = .55;
                lungeCooldown_ = 3.5;
                speed_ *= .3;
            }
            break;
        case Attack::Recover:
            attackTime_ -= dt;
            wantYaw_ = heading;
            if (attackTime_ <= 0)
                chooseFirePosition();
            break;
        }
    }
    const double difference = angle(wantYaw_, yaw_),
                 turn = std::clamp(difference * 6, -2.5, 2.5) * (lunging ? 2 : 1);
    yawRate_ += (turn - yawRate_) * (1 - std::exp(-10 * dt));
    yaw_ += yawRate_ * dt;
    const double acceleration = maxSpeed_ > speed_ ? 7 : -7 * 1.4;
    previousSpeed_ = speed_;
    if (!lunging)
        speed_ = std::clamp(speed_ + acceleration * dt, 0., std::max(maxSpeed_, 0.));
    if (!lunging && acceleration < 0 && speed_ < maxSpeed_)
        speed_ = maxSpeed_;
    const double sine = std::sin(yaw_), cosine = std::cos(yaw_);
    for (auto* a : owner_.list_)
        if (a != this && a->kind_ == EnemyKind::Hound && a->active_) {
            const double dx = pos_.x - a->pos_.x, dz = pos_.z - a->pos_.z,
                         length = std::hypot(dx, dz);
            if (length < 1.7 && length > .001) {
                const double weight = (1.7 - length) * 2.2 / length;
                push_.x += float(dx * weight * dt * 6);
                push_.z += float(dz * weight * dt * 6);
            }
        }
    if (!lunging && range < 1.25 && range > .001) {
        const double weight = (1.25 - range) * 3 / range;
        push_.x += float((pos_.x - feet.x) * weight * dt * 6);
        push_.z += float((pos_.z - feet.z) * weight * dt * 6);
    }
    push_ = scaled(push_, std::exp(-5 * dt));
    double nextX = pos_.x + (sine * speed_ + push_.x) * dt,
           nextZ = pos_.z + (cosine * speed_ + push_.z) * dt;
    feelerTime_ -= dt;
    if (feelerTime_ <= 0 && speed_ > .3) {
        feelerTime_ = .12;
        blocked_ = owner_.physics_
                       .raycast(pos_ + core::Vec3{0, .55f, 0},
                           vector(sine, 0, cosine),
                           float(.75 + speed_ * .12))
                       .has_value();
    } else if (speed_ <= .3)
        blocked_ = false;
    auto& nav = owner_.navigation_;
    if (!nav.isWalkable(nextX, nextZ) || (blocked_ && !lunging)
        || (blocked_ && lunging && attackTime_ < .3)) {
        if (blocked_) {
            nextX = pos_.x + push_.x * dt;
            nextZ = pos_.z + push_.z * dt;
            yawRate_ += (phase_ > 3.14 ? 1 : -1) * 4 * dt;
        } else if (nav.isWalkable(nextX, pos_.z))
            nextZ = pos_.z;
        else if (nav.isWalkable(pos_.x, nextZ))
            nextX = pos_.x;
        else {
            nextX = pos_.x;
            nextZ = pos_.z;
        }
        speed_ *= .6;
        stuckTime_ += dt;
        if (stuckTime_ > .5) {
            stuckTime_ = planTime_ = 0;
            if (mode_ == EnemyMode::Engage && attack_ == Attack::Move)
                chooseFirePosition();
            else if (mode_ == EnemyMode::Patrol)
                hasGoal_ = false;
        }
    }
    pos_.x = float(nextX);
    pos_.z = float(nextZ);
    pos_.y += float((owner_.ground(nextX, nextZ, pos_.y + .6) - pos_.y) * (1 - std::exp(-12 * dt)));
    gait(dt);
    crouch_ += (targetCrouch - crouch_) * (1 - std::exp(-12 * dt));
    const double c = std::cos(yaw_), s = std::sin(yaw_), bodyY = pos_.y + stand + y_.x - crouch_;
    double targetYaw = 0, targetPitch = 0, headYaw = 0, headPitch = .05;
    if (gunTarget) {
        const auto d = *gunTarget - pos_;
        const double y = gunTarget->y + 1 - (bodyY + .25);
        targetYaw = std::atan2(d.x * c - d.z * s, d.x * s + d.z * c);
        targetPitch = std::clamp(std::atan2(-y, std::hypot(d.x, d.z)), -.9, .35);
    } else {
        scan_ += dt * .5;
        targetYaw = std::sin(scan_ * .9 + phase_) * 1.1;
    }
    if (headTarget) {
        const auto d = *headTarget - pos_;
        const double y = headTarget->y + 1.2 - (bodyY + .2);
        headYaw = std::clamp(std::atan2(d.x * c - d.z * s, d.x * s + d.z * c), -1.2, 1.2);
        headPitch = std::clamp(std::atan2(-y, std::hypot(d.x, d.z)), -.6, .5);
    } else
        headYaw = std::sin(time * .7 + phase_) * .5 + std::clamp(yawRate_ * .25, -.6, .6);
    const double limit = std::clamp(4.5 * dt, 0., 1.);
    turretYaw_ += std::clamp(angle(targetYaw, turretYaw_), -limit, limit);
    turretPitch_ += (targetPitch - turretPitch_) * (1 - std::exp(-10 * dt));
    headYaw_ += (headYaw - headYaw_) * (1 - std::exp(-7 * dt));
    headPitch_ += (headPitch - headPitch_) * (1 - std::exp(-7 * dt));
    pose(dt);
    const double strobe = std::fmod(time * (mode_ == EnemyMode::Patrol ? .8 : 2.2) + phase_, 1);
    scale("beacon", strobe < .12 || (strobe > .22 && strobe < .3) ? 1.f : 1e-4f);
    const auto targetColor =
        mode_ == EnemyMode::Engage ? core::Vec3{14, 1, .35f} : core::Vec3{8, 4, .7f};
    lensColor_ = added(lensColor_, targetColor - lensColor_, 1 - std::exp(-8 * dt));
    lens(scaled(lensColor_, 1 + flare_ * 3.5));
    flare_ = std::max(0., flare_ - dt * 2);
    if (hp_ < 140 * .4) {
        smokeTime_ -= dt;
        if (smokeTime_ <= 0) {
            smokeTime_ = .2;
            const auto p = vector(pos_.x - sine * .3, bodyY + .2, pos_.z - cosine * .3);
            smoke(p, .35, 1.3, .9, 2303272);
            if (random.next() < .2)
                emit(EnemyEventKind::Sparks, p, {0, 1, 0}, 3);
        }
    }
    rig_.apply();
    loop(true, std::clamp(.12 + speed_ * .12 + std::abs(yawRate_) * .1, 0., .8), .8 + speed_ * .08);
}

void SourceHound::shoot()
{
    const auto feet = owner_.player_.motion().capsule.feet;
    auto origin = rig_.bonePosition(bone("gun"));
    if (core::dot(origin, origin) < 1e-6 || std::abs(origin.x - pos_.x) > 2)
        origin = vector(pos_.x, pos_.y + stand + .25, pos_.z);
    const auto target = feet + core::Vec3{0, 1, 0};
    auto direction = core::normalize(target - origin);
    muzzle_ = added(origin, direction, .43);
    const double spread = (.12 + (.045 - .12) * exposure_) * (1 + owner_.playerSpeed_ * .3);
    auto& random = owner_.random_;
    const double x = (random.next() - .5) * 2 * spread, y = (random.next() - .5) * 2 * spread,
                 z = (random.next() - .5) * 2 * spread;
    direction = core::normalize(direction + vector(x, y, z));
    const auto world = owner_.physics_.raycast(muzzle_, direction, 200);
    const bool hit = owner_.services_.enemyShot(muzzle_, direction, 5, 200);
    const double length = hit ? sourceDistance(muzzle_, target) : world ? world->distance : 90;
    EnemyEvent tracer{EnemyEventKind::Tracer, this, muzzle_, added(muzzle_, direction, length)};
    tracer.color = 16760944;
    tracer.amount = 260;
    tracer.size = .035;
    owner_.services_.event(tracer);
    emit(EnemyEventKind::Flash, muzzle_, direction, .9);
    emit(EnemyEventKind::Fire, muzzle_, direction);
    pitch_.v += 1.1;
    y_.v -= .25;
}

void SourceHound::gait(double dt)
{
    const double vx = std::sin(yaw_) * speed_ + push_.x, vz = std::cos(yaw_) * speed_ + push_.z;
    const bool moving = speed_ > .15 || std::abs(yawRate_) > .25;
    if (swing_ < 0) {
        idleTime_ = moving ? 0 : idleTime_ + dt;
        const double velocity = speed_ + std::abs(yawRate_) * .5,
                     duration = std::clamp(.27 - velocity * .026, .14, .27);
        int pair = -1;
        double maximum = 0;
        for (unsigned i = 0; i < 2; ++i) {
            double error = 0;
            for (auto j : pairs[i])
                error = std::max(error,
                    horizontal(footTarget(j,
                                   pos_.x + vx * duration,
                                   pos_.z + vz * duration,
                                   yaw_ + yawRate_ * duration),
                        feet_[j].p));
            if (i != lastPair_)
                error *= 1.25;
            if (error > maximum) {
                maximum = error;
                pair = int(i);
            }
        }
        const double threshold = moving ? .09 : idleTime_ > .25 ? .035 : 1e9;
        if (pair >= 0 && maximum > threshold) {
            swing_ = pair;
            swingTime_ = 0;
            swingDuration_ = duration;
            lift_ = .065 + std::min(.09, velocity * .02);
            for (auto j : pairs[pair]) {
                auto& foot = feet_[j];
                foot.from = foot.p;
                foot.to = footTarget(j,
                    pos_.x + vx * duration * 1.5,
                    pos_.z + vz * duration * 1.5,
                    yaw_ + yawRate_ * duration * 1.5);
                foot.to.y = float(owner_.ground(foot.to.x, foot.to.z, pos_.y + .6));
            }
        }
    } else {
        swingTime_ += dt / swingDuration_;
        const double t = std::min(1., swingTime_), smooth = t * t * (3 - 2 * t);
        for (auto j : pairs[swing_]) {
            auto& f = feet_[j];
            f.p = added(f.from, f.to - f.from, smooth);
            f.p.y += float(std::sin(pi * t) * lift_);
        }
        if (swingTime_ >= 1) {
            emit(EnemyEventKind::Step, feet_[pairs[swing_][0]].p, {}, speed_);
            y_.v -= .12 + speed_ * .03;
            lastPair_ = unsigned(swing_);
            swing_ = -1;
        }
    }
}

void SourceHound::pose(double dt)
{
    const double c = std::cos(yaw_), s = std::sin(yaw_), front = (feet_[0].p.y + feet_[1].p.y) * .5,
                 rear = (feet_[2].p.y + feet_[3].p.y) * .5,
                 left = (feet_[0].p.y + feet_[2].p.y) * .5,
                 right = (feet_[1].p.y + feet_[3].p.y) * .5, height = (front + rear) * .5 - pos_.y,
                 acceleration = dt > 0 ? (speed_ - previousSpeed_) / dt : 0;
    const double targetPitch = alive_
        ? std::atan2(rear - front, .8) * .6 + std::clamp(acceleration * .006, -.07, .07)
        : diePitch_,
                 targetRoll = alive_
        ? std::atan2(left - right, .55) * .6 + std::clamp(yawRate_ * speed_ * .02, -.12, .12)
        : dieRoll_,
                 targetY = alive_ ? height * .45 - std::min(.05, speed_ * .011) : 0;
    if (alive_) {
        y_.update(targetY, 160, 17, dt);
        pitch_.update(targetPitch, 130, 15, dt);
        roll_.update(targetRoll, 130, 15, dt);
        lateral_.update(0, 110, 13, dt);
    }
    const double breath = alive_ ? std::sin(owner_.time_ * 1.7 + phase_) * .004 : 0,
                 shift = lateral_.x, bodyY = stand + y_.x - crouch_ + breath, pitch = pitch_.x,
                 roll = roll_.x;
    rig_.place(pos_, xyz(0, yaw_, 0));
    rig_.translation(bone("body"), vector(shift, bodyY - stand, 0));
    rotate("body", pitch, 0, roll);
    rotate("turret", 0, turretYaw_);
    rotate("gun", turretPitch_ - pitch * .5);
    rotate("head", headPitch_, headYaw_);
    antennaPitch_.update(std::clamp(-acceleration * .03 - pitch, -.6, .6), 60, 5, dt);
    antennaRoll_.update(std::clamp(yawRate_ * .12 - roll, -.6, .6), 60, 5, dt);
    rotate("antenna", antennaPitch_.x, 0, antennaRoll_.x);
    const double cp = std::cos(pitch), sp = std::sin(pitch), cr = std::cos(roll),
                 sr = std::sin(roll);
    for (unsigned i = 0; i < 4; ++i) {
        const auto p = feet_[i].p - pos_;
        const double x = p.x * c - p.z * s - shift, y = p.y + footRadius * .6 - bodyY,
                     z = p.x * s + p.z * c, py = y * cp + z * sp, pz = -y * sp + z * cp,
                     px = x * cr + py * sr, ry = -x * sr + py * cr, targetX = px - side[i] * hipX,
                     targetY = ry - hipY, targetZ = pz - fore[i] * hipZ,
                     lateral = std::sqrt(
                         std::max(targetX * targetX + targetY * targetY - .075 * .075, 1e-6));
        double abd = std::atan2(targetY, targetX) - std::atan2(-lateral, side[i] * .075);
        if (abd > pi)
            abd -= 2 * pi;
        else if (abd < -pi)
            abd += 2 * pi;
        constexpr double upper = .4, lower = .42 - footRadius * .6;
        const double reach = std::clamp(std::hypot(lateral, targetZ),
                         std::abs(upper - lower) + .03,
                         (upper + lower) * .995),
                     plane = std::atan2(targetZ, lateral),
                     hip = std::acos(std::clamp((upper * upper + reach * reach - lower * lower)
                                   / (2 * upper * reach),
                               -1.,
                               1.))
            - plane,
                     knee = -(pi
                         - std::acos(std::clamp(
                             (upper * upper + lower * lower - reach * reach) / (2 * upper * lower),
                             -1.,
                             1.)));
        rotate(abduction[i], 0, 0, abd);
        rotate(thigh[i], hip);
        rotate(shin[i], knee);
    }
    rig_.apply();
    headPosition_ = rig_.bonePosition(bone("head"));
}

void SourceHound::kill(core::Vec3)
{
    auto& random = owner_.random_;
    alive_ = false;
    owner_.releaseToken(*this);
    dieTime_ = verticalSpeed_ = 0;
    attack_ = Attack::Move;
    scale("beacon", 1e-4f);
    dieRoll_ = (random.next() < .5 ? -1 : 1) * (.25 + random.next() * .3);
    diePitch_ = (random.next() - .5) * .25;
    roll_.v += dieRoll_ * 3;
    pitch_.v += (random.next() - .5) * 2;
    for (unsigned i = 0; i < 4; ++i) {
        auto& f = feet_[i];
        if (swing_ >= 0)
            f.p.y = pos_.y;
        const double x = side[i] * (.16 + random.next() * .2),
                     z = fore[i] * (.05 + random.next() * .22) + (random.next() - .5) * .1;
        f.slide = yaw(vector(x, 0, z), yaw_);
    }
    swing_ = -1;
    speed_ *= .3;
    emit(EnemyEventKind::Sparks, headPosition_, {0, 1, 0}, 16);
    emit(EnemyEventKind::Debris, headPosition_, {}, 4);
    emit(EnemyEventKind::Killed, pos_);
    owner_.addWreck(*this);
}

void SourceHound::wreck(double dt)
{
    if (sink_ > 0) {
        sink_ += dt;
        pos_.y -= float(.22 * dt);
        rig_.place(pos_, xyz(0, yaw_, 0));
        if (sink_ > 3.2)
            owner_.retire(*this);
        return;
    }
    auto& random = owner_.random_;
    dieTime_ += dt;
    if (dieTime_ < 2.2) {
        constexpr double bottom = .215 - stand;
        verticalSpeed_ -= 9.8 * dt * (dieTime_ < .12 ? .3 : 1);
        y_.x += verticalSpeed_ * dt;
        if (y_.x < bottom) {
            y_.x = bottom;
            if (verticalSpeed_ < -1.2) {
                EnemyEvent e{EnemyEventKind::Step, this, pos_};
                e.amount = 5;
                e.crash = true;
                owner_.services_.event(e);
                emit(EnemyEventKind::Dust, pos_, {0, 1, 0});
            }
            verticalSpeed_ = -verticalSpeed_ * .22;
        }
        pitch_.update(diePitch_, 60, 9, dt);
        roll_.update(dieRoll_, 60, 9, dt);
        lateral_.update(0, 40, 8, dt);
        const double damp = std::exp(-3.2 * dt);
        for (auto& f : feet_) {
            f.p = added(f.p, f.slide, 1 - damp);
            f.slide = scaled(f.slide, damp);
        }
        pos_.x += float(std::sin(yaw_) * speed_ * dt);
        pos_.z += float(std::cos(yaw_) * speed_ * dt);
        speed_ *= std::exp(-5 * dt);
        headPitch_ += (.55 - headPitch_) * (1 - std::exp(-5 * dt));
        headYaw_ += (dieRoll_ - headYaw_) * (1 - std::exp(-3 * dt));
        turretPitch_ += (.3 - turretPitch_) * (1 - std::exp(-4 * dt));
        const double flicker =
            dieTime_ < 1.2 ? (std::sin(dieTime_ * 60) > .2 ? 1 - dieTime_ / 1.2 : .05) : .02;
        lens(vector(6 * flicker + .05, .6 * flicker + .01, .2 * flicker));
        pose(dt);
    }
    if (dieTime_ < 6.5) {
        smokeTime_ -= dt;
        if (smokeTime_ <= 0) {
            smokeTime_ = dieTime_ < 2 ? .09 : .2;
            const double x = (random.next() - .5) * .4, z = (random.next() - .5) * .4;
            const auto p = pos_ + vector(x, .42, z);
            smoke(p, .5 + random.next() * .3, 1.8, 1.1, 1513499);
            if (dieTime_ < 4 && random.next() < .55) {
                const double x = random.next() - .5, z = random.next() - .5;
                emit(EnemyEventKind::Sparks,
                    p,
                    core::normalize(vector(x, 1, z)),
                    dieTime_ < 1 ? 8 : 3);
            }
            if (dieTime_ < 3.5 && random.next() < .4)
                smoke(p, .22, .45, 1.6, 16742946);
        }
    } else if (!wreck_) {
        wreck_ = true;
        loop(false);
    }
    if (!wreck_)
        loop(true, std::max(0., .4 - dieTime_ * .3));
}
} // namespace arp::jimao::native
