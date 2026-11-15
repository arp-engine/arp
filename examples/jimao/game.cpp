#include "game.h"

#include "core/diagnostics/diagnostic_error.h"
#include "core/encoding/yaml_contract.h"
#include "core/io/file_io.h"
#include "core/math/ray_geometry.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao {
namespace {
using Y = core::YamlContract;

core::Vec3 vector(const Y::Node& n)
{
    if (!n.is_sequence() || n.size() != 3)
        throw core::DiagnosticError("JIMAO-LEVEL-VECTOR");
    return {float(Y::number(n[0])), float(Y::number(n[1])), float(Y::number(n[2]))};
}

float horizontal(core::Vec3 a, core::Vec3 b)
{
    return std::hypot(a.x - b.x, a.z - b.z);
}
} // namespace

void Level::load(const char* path)
{
    auto file = core::readTextFile(path, 65536);
    if (!file.success)
        throw core::DiagnosticError(file.diagnostics);
    try {
        auto root = Y::parseSingleDocument(file.text);
        Y::onlyKeys(
            root, {"type", "contractVersion", "status", "start", "extraction", "relays", "boxes"});
        if (Y::text(root, "type") != "JimaoLevel" || Y::uint32(root, "contractVersion") != 2
            || Y::text(root, "status") != "Prototype")
            throw core::DiagnosticError("JIMAO-LEVEL-CONTRACT");
        start = vector(Y::required(root, "start"));
        extraction = vector(Y::required(root, "extraction"));
        const auto& relayNodes = Y::sequence(root, "relays");
        if (relayNodes.size() != 3)
            throw core::DiagnosticError("JIMAO-RELAY-COUNT");
        for (std::size_t i = 0; i < 3; ++i)
            relayPositions[i] = vector(relayNodes[i]);
        const auto& nodes = Y::sequence(root, "boxes");
        if (nodes.size() > maxBoxes)
            throw core::DiagnosticError("JIMAO-LEVEL-BUDGET");
        boxes.clear();
        boxes.reserve(maxBoxes);
        for (const auto& n : nodes) {
            Y::onlyKeys(n, {"center", "size", "color", "solid", "kind", "yaw"});
            auto c = vector(Y::required(n, "color"));
            Box box{vector(Y::required(n, "center")),
                vector(Y::required(n, "size")),
                {c.x, c.y, c.z, 1},
                Y::boolean(n, "solid")};
            if (box.size.x <= 0 || box.size.y <= 0 || box.size.z <= 0)
                throw core::DiagnosticError("JIMAO-LEVEL-EXTENT");
            const auto kind = Y::text(n, "kind");
            if (kind == "Structure")
                box.kind = PropKind::Structure;
            else if (kind == "Container")
                box.kind = PropKind::Container;
            else if (kind == "Crate")
                box.kind = PropKind::Crate;
            else if (kind == "Barrel")
                box.kind = PropKind::Barrel;
            else if (kind == "Barrier")
                box.kind = PropKind::Barrier;
            else
                throw core::DiagnosticError("JIMAO-PROP-KIND");
            box.yaw = float(Y::number(Y::required(n, "yaw")));
            boxes.push_back(box);
        }
        if (blocked(start, .32f, 1.8f) || blocked(extraction, .32f, 1.8f))
            throw core::DiagnosticError("JIMAO-LEVEL-SPAWN-BLOCKED");
        for (auto p : relayPositions)
            if (blocked(p, .32f, 1.8f))
                throw core::DiagnosticError("JIMAO-RELAY-BLOCKED");
    } catch (const core::YamlContractError&) {
        throw core::DiagnosticError("JIMAO-LEVEL-YAML");
    }
}

bool Level::blocked(core::Vec3 p, float radius, float height) const
{
    if (p.x - radius < -40 || p.x + radius > 29.65f || p.z - radius < -30 || p.z + radius > 30)
        return true;
    for (const auto& b : boxes) {
        if (!b.solid)
            continue;
        auto q = p - b.center;
        const float c = std::cos(b.yaw), s = std::sin(b.yaw);
        q = {c * q.x - s * q.z, q.y, s * q.x + c * q.z};
        const auto half = core::scale(b.size, .5f), lo = core::scale(half, -1), hi = half;
        if (q.y + height <= lo.y + .001f || q.y >= hi.y - .001f)
            continue;
        const float x = std::clamp(q.x, lo.x, hi.x), z = std::clamp(q.z, lo.z, hi.z);
        if ((q.x - x) * (q.x - x) + (q.z - z) * (q.z - z) < radius * radius)
            return true;
    }
    return false;
}

bool Level::occluded(core::Vec3 origin, core::Vec3 direction, float distance) const
{
    for (const auto& b : boxes)
        if (b.solid) {
            auto half = core::scale(b.size, .5f);
            const float c = std::cos(b.yaw), s = std::sin(b.yaw);
            const auto p = origin - b.center;
            if (core::intersectRayBox({c * p.x - s * p.z, p.y, s * p.x + c * p.z},
                    {c * direction.x - s * direction.z,
                        direction.y,
                        s * direction.x + c * direction.z},
                    core::scale(half, -1),
                    half,
                    distance))
                return true;
        }
    return false;
}

float Level::rayDistance(core::Vec3 origin, core::Vec3 direction, float distance) const
{
    if (!occluded(origin, direction, distance))
        return distance;
    // Bounded bisection consumes the existing OBB predicate; 17 steps bound error to 2.3 mm at 300 m.
    float low = 0, high = distance;
    for (int i = 0; i < 17; ++i) {
        const float mid = (low + high) * .5f;
        if (occluded(origin, direction, mid))
            high = mid;
        else
            low = mid;
    }
    return high;
}

float Game::random()
{
    randomState_ ^= randomState_ << 13;
    randomState_ ^= randomState_ >> 17;
    randomState_ ^= randomState_ << 5;
    return float(randomState_ >> 8) / 16777216.f;
}

void Game::beginReload()
{
    if (reloadTimer > 0 || ammo == 30 || reserve <= 0)
        return;
    emptyReload = ammo == 0;
    reloadDuration = emptyReload ? 2.72f : 2.1f;
    reloadTimer = reloadDuration;
    reloadAge = 0;
    magazineTransferred_ = false;
    autoReload_ = 0;
}

void Game::reset()
{
    phase = Phase::Playing;
    position = level_.start;
    yaw = 1.5707963268f;
    pitch = 0;
    health = 100;
    elapsed = 0;
    verticalVelocity = 0;
    shotTimer = reloadTimer = hurt = hitMarker = muzzle = ads = stride = crouch = recoil =
        impactLife = 0;
    velocity = {};
    speed = sprint = landing = swayX = swayY = bloom = reloadDuration = reloadAge = 0;
    jumpBuffer_ = coyote_ = recoilHold_ = autoReload_ = 0;
    meleeAge = 1;
    fov = 74;
    grounded = true;
    emptyReload = false;
    magazineTransferred_ = false;
    randomState_ = 0x4a494d41;
    ammo = 30;
    reserve = 150;
    kills = shots = hits = 0;
    sinceDamage_ = 99;
    spawnTimer_ = 0;
    spawnSerial_ = 0;
    for (std::size_t i = 0; i < 3; ++i)
        relays[i] = {level_.relayPositions[i], 0, false};
    enemies = {};
    effects = {};
    pendingGulls_ = 2;
    pendingHounds_ = 1;
}

core::Vec3 Game::eye() const
{
    const float amplitude = std::min(speed / 3.8f, 1.f) * (1 + sprint * .9f) * (1 - ads * .78f);
    return position
        + core::Vec3{std::cos(yaw) * std::sin(stride * 3.14159265f) * .013f * amplitude,
            1.68f - crouch * .63f + std::sin(stride * 6.2831853f) * .024f * amplitude - landing,
            std::sin(yaw) * std::sin(stride * 3.14159265f) * .013f * amplitude};
}

core::Vec3 Game::forward() const
{
    return {std::sin(yaw) * std::cos(pitch + recoil * .65f),
        std::sin(pitch + recoil * .65f),
        -std::cos(yaw) * std::cos(pitch + recoil * .65f)};
}

int Game::aliveCount() const
{
    int n = 0;
    for (const auto& e : enemies)
        n += e.alive();
    return n;
}

int Game::cutCount() const
{
    int n = 0;
    for (const auto& r : relays)
        n += r.cut;
    return n;
}

int Game::nearestRelay() const
{
    int found = -1;
    float best = 2.2f;
    for (int i = 0; i < 3; ++i)
        if (!relays[i].cut) {
            const float d = horizontal(position, relays[i].position);
            if (d < best && std::abs(position.y - relays[i].position.y) < 2.5f) {
                best = d;
                found = i;
            }
        }
    return found;
}

void Game::damage(float amount)
{
    if (phase != Phase::Playing || amount <= 0)
        return;
    health = std::max(0.f, health - amount);
    hurt = 1;
    sinceDamage_ = 0;
    if (health == 0)
        phase = Phase::Dead;
}

void Game::move(core::Vec3 delta, float radius, float height, core::Vec3& point, bool allowStep)
{
    // Fixed maximum per-step displacement prevents tunnelling through authored walls.
    const int steps = std::max(1, int(std::ceil(core::length(delta) / .12f)));
    const auto d = core::scale(delta, 1.f / steps);
    for (int i = 0; i < steps; ++i) {
        auto next = point;
        next.x += d.x;
        if (!level_.blocked(next, radius, height))
            point.x = next.x;
        else if (allowStep) {
            for (const auto& b : level_.boxes)
                if (b.solid) {
                    const float top = b.center.y + b.size.y * .5f;
                    if (top > point.y + .001f && top <= point.y + .30f) {
                        auto step = next;
                        step.y = top;
                        if (!level_.blocked(step, radius, height)) {
                            point = step;
                            break;
                        }
                    }
                }
        }
        next = point;
        next.z += d.z;
        if (!level_.blocked(next, radius, height))
            point.z = next.z;
        else if (allowStep) {
            for (const auto& b : level_.boxes)
                if (b.solid) {
                    const float top = b.center.y + b.size.y * .5f;
                    if (top > point.y + .001f && top <= point.y + .30f) {
                        auto step = next;
                        step.y = top;
                        if (!level_.blocked(step, radius, height)) {
                            point = step;
                            break;
                        }
                    }
                }
        }
    }
}

bool Game::shoot()
{
    if (phase != Phase::Playing || ammo <= 0 || reloadTimer > 0 || shotTimer > 0)
        return false;
    --ammo;
    ++shots;
    shotTimer += 60.f / 720.f;
    muzzle = .06f;
    recoil += .0068f * (shots % 30 < 9 ? 1.f : .38f) * (1 - ads * .45f) * (1 - crouch * .15f);
    pitch = std::min(1.5f, pitch + recoil * .35f);
    recoilHold_ = .09f;
    const float spread = (.0125f * (1 - ads) + .0012f * ads)
        + speed / 6.4f * (.013f * (1 - ads) + .004f * ads)
        + bloom * (.0065f * (1 - ads) + .0022f * ads) + (grounded ? 0 : .022f)
        - crouch * .002f * (1 - ads);
    const float angle = random() * 6.2831853f, radius = std::sqrt(random()) * std::max(0.f, spread);
    auto direction = forward();
    const auto right = core::normalize(core::cross(direction, core::Vec3{0, 1, 0}));
    direction = core::normalize(direction + core::scale(right, std::cos(angle) * radius)
        + core::scale(core::cross(right, direction), std::sin(angle) * radius));
    bloom = std::min(1.5f, bloom + .17f);
    const auto origin = eye();
    float closest = level_.rayDistance(origin, direction, 300);
    if (direction.y < 0)
        closest = std::min(closest, -origin.y / direction.y);
    Enemy* target = nullptr;
    for (auto& e : enemies)
        if (e.alive()) {
            const auto center =
                e.position + core::Vec3{0, e.kind == EnemyKind::Gull ? 0.f : .65f, 0};
            const auto to = center - origin;
            const float t = core::dot(to, direction);
            if (t <= 0 || t > closest)
                continue;
            const float radius = e.kind == EnemyKind::Gull ? .8f : .7f;
            if (core::length(to - core::scale(direction, t)) < radius
                && !level_.occluded(origin, direction, t)) {
                closest = t;
                target = &e;
            }
        }
    lastImpact = origin + core::scale(direction, closest);
    impactLife = .12f;
    effects[shots % effects.size()] = {origin, direction, lastImpact, 0, unsigned(shots)};
    if (target) {
        ++hits;
        hitMarker = .16f;
        target->health -= 26;
        target->hurt = .2f;
        if (!target->alive())
            ++kills;
    }
    return true;
}

void Game::spawnWave(int wave)
{
    constexpr int gulls[]{3, 3, 4}, hounds[]{1, 2, 3};
    pendingGulls_ += gulls[wave];
    pendingHounds_ += hounds[wave];
    spawnTimer_ = 1.6f;
}

void Game::updateEnemies(float dt)
{
    spawnTimer_ -= dt;
    if ((pendingGulls_ || pendingHounds_) && spawnTimer_ <= 0 && aliveCount() < maxEnemies) {
        for (auto& e : enemies)
            if (!e.alive()) {
                const bool gull = pendingGulls_ > 0;
                if (gull)
                    --pendingGulls_;
                else
                    --pendingHounds_;
                constexpr std::array<core::Vec3, 6> spawns{{{-32, 0, -22},
                    {4, 0, -25},
                    {24, 0, -24},
                    {24, 0, 8},
                    {-34, 0, 8},
                    {12, 0, 24}}};
                e = {};
                e.kind = gull ? EnemyKind::Gull : EnemyKind::Hound;
                e.position = spawns[(spawnSerial_++) % spawns.size()];
                e.position.y = gull ? 5.f : 0.f;
                e.health = gull ? 56.f : 84.f;
                e.cooldown = 2;
                spawnTimer_ = .85f;
                break;
            }
    }
    for (auto& e : enemies)
        if (e.alive()) {
            e.hurt = std::max(0.f, e.hurt - dt);
            e.cooldown -= dt;
            auto delta = position - e.position;
            delta.y = 0;
            const float distance = core::length(delta);
            if (distance < .01f)
                continue;
            const auto direction = core::scale(delta, 1.f / distance);
            e.yaw = std::atan2(direction.x, direction.z);
            if (e.kind == EnemyKind::Gull) {
                if (distance > 9)
                    e.position = e.position + core::scale(direction, dt * 3.2f);
                e.position.y = 4.5f + std::sin(elapsed * 1.4f + e.position.x) * .65f;
            } else if (distance > 1.5f) {
                const auto old = e.position;
                move(core::scale(direction, dt * 3.4f), .42f, 1.1f, e.position);
                if (horizontal(old, e.position) < .01f) {
                    // Deterministic perimeter steering is explicit Prototype AI, not a navmesh claim.
                    const auto tangent = core::Vec3{-direction.z, 0, direction.x};
                    move(core::scale(tangent, dt * 3.4f), .42f, 1.1f, e.position);
                }
            }
            auto muzzlePosition =
                e.position + core::Vec3{0, e.kind == EnemyKind::Gull ? 0.f : .8f, 0};
            const auto toPlayer = eye() - muzzlePosition;
            const float rayLength = core::length(toPlayer);
            if (e.cooldown <= 0 && distance < (e.kind == EnemyKind::Gull ? 32.f : 2.4f)
                && !level_.occluded(
                    muzzlePosition, core::scale(toPlayer, 1.f / rayLength), rayLength)) {
                damage(e.kind == EnemyKind::Gull ? 6.f : 12.f);
                e.cooldown = e.kind == EnemyKind::Gull ? 2.5f : 1.1f;
            }
        }
}

void Game::update(const Input& in, float dt)
{
    if (!std::isfinite(dt) || dt < 0 || dt > .1f)
        throw core::DiagnosticError("JIMAO-TIME-STEP");
    if (in.start && (phase == Phase::Title || phase == Phase::Dead || phase == Phase::Complete))
        reset();
    if (in.start && phase == Phase::Paused)
        phase = Phase::Playing;
    if (in.pause) {
        if (phase == Phase::Playing)
            phase = Phase::Paused;
        else if (phase == Phase::Paused)
            phase = Phase::Playing;
    }
    if (phase != Phase::Playing)
        return;
    elapsed += dt;
    sinceDamage_ += dt;
    const float lookScale = 1 - ads * .4f;
    yaw += in.lookX * lookScale;
    pitch = std::clamp(pitch - in.lookY * lookScale, -1.5f, 1.5f);
    swayX += (std::clamp(in.lookX, -.08f, .08f) - swayX) * std::min(1.f, dt * 15);
    swayY += (std::clamp(in.lookY, -.08f, .08f) - swayY) * std::min(1.f, dt * 15);
    ads = std::clamp(ads + (in.ads ? dt / .18f : -dt / .18f), 0.f, 1.f);
    const float desiredCrouch = in.crouch ? 1.f : 0.f;
    if (desiredCrouch > crouch || !level_.blocked(position, .32f, 1.8f))
        crouch += (desiredCrouch - crouch) * std::min(1.f, dt * 11);
    const bool running = in.sprint && in.forward > .55f && std::abs(in.strafe) < .6f && crouch < .1f
        && ads < .35f && !in.fire && reloadTimer <= 0;
    sprint += ((running ? 1.f : 0.f) - sprint) * std::min(1.f, dt * 9);
    fov += ((74 - 22 * ads + 6 * sprint) - fov) * std::min(1.f, dt * 10);
    const auto ahead = core::Vec3{std::sin(yaw), 0, -std::cos(yaw)},
               right = core::Vec3{std::cos(yaw), 0, std::sin(yaw)};
    auto movement = core::scale(ahead, in.forward) + core::scale(right, in.strafe);
    if (core::length(movement) > 1)
        movement = core::normalize(movement);
    float desiredSpeed = 3.8f * (1 - crouch) + 1.9f * crouch;
    desiredSpeed = desiredSpeed * (1 - ads) + 2.4f * ads;
    if (running)
        desiredSpeed = 6.4f;
    if (in.forward < 0)
        desiredSpeed *= .82f;
    const auto desired = core::scale(movement, desiredSpeed), difference = desired - velocity;
    const float acceleration = grounded ? (core::length(movement) > .01f ? 34.f : 26.f) : 9.f;
    const float change = core::length(difference);
    velocity = velocity
        + core::scale(difference, change > 0 ? std::min(1.f, acceleration * dt / change) : 0);
    const auto before = position;
    move(core::scale(velocity, dt), .32f, crouch > .5f ? 1.15f : 1.8f, position, grounded);
    speed = dt > 0 ? horizontal(before, position) / dt : 0;
    if (grounded)
        stride += speed * dt / (running ? 2.1f : crouch > .5f ? 1.05f : 1.55f);
    jumpBuffer_ = std::max(0.f, jumpBuffer_ - dt);
    coyote_ = grounded ? .12f : std::max(0.f, coyote_ - dt);
    if (in.jump)
        jumpBuffer_ = .13f;
    if (jumpBuffer_ > 0 && coyote_ > 0 && crouch < .5f) {
        verticalVelocity = std::sqrt(42.f);
        grounded = false;
        coyote_ = jumpBuffer_ = 0;
    }
    verticalVelocity -= 10.5f * dt;
    const float previousY = position.y;
    float nextY = position.y + verticalVelocity * dt;
    // Authored tops are solid support planes, including the explicit stair treads.
    float floor = 0;
    for (const auto& box : level_.boxes)
        if (box.solid) {
            const float top = box.center.y + box.size.y * .5f;
            auto q = position - box.center;
            const float c = std::cos(box.yaw), s = std::sin(box.yaw);
            const float x = q.x * c - q.z * s, z = q.x * s + q.z * c;
            if (top <= previousY + .002f && std::abs(x) < box.size.x * .5f + .25f
                && std::abs(z) < box.size.z * .5f + .25f)
                floor = std::max(floor, top);
        }
    grounded = nextY <= floor && verticalVelocity <= 0;
    if (grounded) {
        if (verticalVelocity < -2)
            landing = std::min(.2f, -verticalVelocity * .018f);
        if (verticalVelocity < -13)
            damage((-verticalVelocity - 13) * 7);
        nextY = floor;
        verticalVelocity = 0;
    }
    auto vertical = position;
    vertical.y = nextY;
    if (!level_.blocked(vertical, .32f, crouch > .5f ? 1.15f : 1.8f))
        position.y = nextY;
    else
        verticalVelocity = 0;
    if (!grounded)
        verticalVelocity -= 10.5f * dt;
    landing = std::max(0.f, landing - dt * .36f);
    shotTimer -= dt;
    if (!in.fire || reloadTimer > 0)
        shotTimer = std::max(0.f, shotTimer);
    muzzle = std::max(0.f, muzzle - dt);
    recoilHold_ -= dt;
    if (recoilHold_ <= 0)
        recoil *= std::exp(-6.5f * dt);
    bloom = std::max(0.f, bloom - dt * 1.5f);
    meleeAge += dt;
    hurt = std::max(0.f, hurt - dt * 1.8f);
    hitMarker = std::max(0.f, hitMarker - dt);
    impactLife = std::max(0.f, impactLife - dt);
    for (auto& effect : effects)
        effect.age += dt;
    if (reloadTimer > 0) {
        reloadTimer = std::max(0.f, reloadTimer - dt);
        reloadAge = reloadDuration - reloadTimer;
        if (!magazineTransferred_ && reloadAge >= 1.345f) {
            const int count = std::min(30 - ammo, reserve);
            ammo += count;
            reserve -= count;
            magazineTransferred_ = true;
        }
    } else if (in.reload)
        beginReload();
    if (in.fire) {
        if (ammo == 0 && reloadTimer == 0) {
            autoReload_ += dt;
            if (autoReload_ >= .32f)
                beginReload();
        } else {
            autoReload_ = 0;
            for (int i = 0; i < 3 && shotTimer <= 0 && ammo > 0; ++i)
                shoot();
        }
    } else
        autoReload_ = 0;
    if (in.melee && meleeAge > .55f) {
        meleeAge = 0;
        for (auto& e : enemies)
            if (e.alive() && horizontal(e.position, position) < 2) {
                e.health -= 60;
                e.hurt = .2f;
                if (!e.alive())
                    ++kills;
            }
    }
    if (sinceDamage_ > 4)
        health = std::min(100.f, health + 25.f * dt);
    const int near = nearestRelay();
    for (int i = 0; i < 3; ++i)
        if (!relays[i].cut) {
            if (i == near && in.interact)
                relays[i].progress += dt / 2.4f;
            else
                relays[i].progress = std::max(0.f, relays[i].progress - dt * 1.6f);
            if (relays[i].progress >= 1) {
                relays[i].progress = 1;
                relays[i].cut = true;
                spawnWave(cutCount() - 1);
            }
        }
    updateEnemies(dt);
    if (phase == Phase::Playing && cutCount() == 3
        && horizontal(position, level_.extraction) < 2.5f)
        phase = Phase::Complete;
}
} // namespace arp::jimao
