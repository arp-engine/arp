#include "source_enemies.h"

#include "core/diagnostics/diagnostic_error.h"
#include "core/math/segment_distance.h"
#include "source_enemy_hit.h"

#include <algorithm>
#include <charconv>
#include <limits>

namespace arp::jimao::native {
using namespace enemy_detail;

namespace {
core::pmr::Vector<PropLabel> actorLabels(
    const SourceRigDefinition& definition, EnemyKind kind, unsigned index)
{
    core::pmr::Vector<PropLabel> labels{&core::defaultCpuMemoryResource()};
    labels.reserve(kind == EnemyKind::Gull ? 1 : 2);
    PropLabel label;
    label.group = definition.bone("body") + 1;
    label.options.color = LabelColor::Black;
    label.options.font = LabelFont::Stencil;
    label.options.distress = kind == EnemyKind::Gull ? .35 : .3;
    label.width = kind == EnemyKind::Gull ? .105 : .2;
    label.height = kind == EnemyKind::Gull ? .045 : .085;
    label.text = kind == EnemyKind::Gull ? "G-" : "H-";
    const auto number = index + (kind == EnemyKind::Gull ? 11 : 3);
    if (kind == EnemyKind::Hound && number < 10)
        label.text += '0';
    std::array<char, 16> digits{};
    const auto result = std::to_chars(digits.data(), digits.data() + digits.size(), number);
    label.text.append(digits.data(), result.ptr);
    if (kind == EnemyKind::Gull) {
        const auto r = core::Mat4::rotation(xyz(0, pi, 0) * xyz(-pi / 2, 0, 0));
        label.transform = core::multiply(core::Mat4::translation({0, .0985f, -.085f}), r);
        label.normalTransform = r;
        labels.push_back(std::move(label));
    } else
        for (float side : {1.f, -1.f}) {
            auto l = label;
            const auto r = core::Mat4::rotation(xyz(0, side * pi / 2, 0));
            l.transform = core::multiply(core::Mat4::translation({side * .1675f, .03f, -.085f}), r);
            l.normalTransform = r;
            labels.push_back(std::move(l));
        }
    return labels;
}
} // namespace

SourceEnemy::SourceEnemy(SourceEnemies& owner,
    const SourceRigDefinition& definition,
    SourceSceneBuilder& scene,
    EnemyKind kind,
    unsigned poolIndex)
    : owner_(owner), definition_(definition),
      rig_(definition, scene, actorLabels(definition, kind, poolIndex)), kind_(kind),
      poolIndex_(poolIndex)
{
    rig_.visible(false);
}

void SourceEnemy::deactivate()
{
    active_ = alive_ = false;
    rig_.visible(false);
    owner_.releaseToken(*this);
    loop(false);
}

void SourceEnemy::emit(EnemyEventKind kind, core::Vec3 p, core::Vec3 d, double amount)
{
    owner_.services_.event({kind, this, p, d, amount});
}

void SourceEnemy::smoke(core::Vec3 p, double size, double life, double rise, std::uint32_t color)
{
    EnemyEvent e{EnemyEventKind::Smoke, this, p};
    e.size = size;
    e.life = life;
    e.rise = rise;
    e.color = color;
    owner_.services_.event(e);
}

void SourceEnemy::loop(bool on, double gain, double pitch)
{
    EnemyEvent e{EnemyEventKind::Loop, this, pos_};
    e.loopOn = on;
    e.gain = gain;
    e.pitch = pitch;
    owner_.services_.event(e);
}

void SourceEnemy::rotate(std::string_view name, double x, double y, double z)
{
    rig_.rotation(bone(name), xyz(x, y, z));
}

void SourceEnemy::scale(std::string_view name, float value)
{
    rig_.scale(bone(name), value);
}

void SourceEnemy::lens(core::Vec3 color)
{
    rig_.color(bone(kind_ == EnemyKind::Gull ? "ball" : "head"), color);
}

SourceEnemies::SourceEnemies(EnginePhysics& physics,
    SourceNavigation& navigation,
    const SourceLevelCatalog& level,
    SourcePlayer& player,
    EnemyServices& services,
    const SourceRigDefinition& gull,
    const SourceRigDefinition& hound,
    SourceSceneBuilder& scene,
    GeometryBudget budget,
    SourceRandom random)
    : physics_(physics), navigation_(navigation), level_(level), player_(player),
      services_(services), scene_(scene), random_(random)
{
    list_.reserve(gulls_.size() + hounds_.size());
    wrecks_.reserve(6);
    for (unsigned i = 0; i < gulls_.size(); ++i)
        gulls_[i] = core::makeUnique<SourceGull>(*this, gull, scene, i);
    for (unsigned i = 0; i < hounds_.size(); ++i)
        hounds_[i] = core::makeUnique<SourceHound>(*this, hound, scene, i);
    SourceProp prop;
    prop.name = "gull-bolts";
    auto mesh = SourceGeometryFactory(budget).cylinder(.016, .03, 1, 6);
    const auto r = core::Mat4::rotation(xyz(pi / 2, 0, 0)),
               m = core::multiply(core::Mat4::translation({0, 0, -.5f}), r);
    SourceGeometryRecipe::transform(mesh, m, r);
    for (unsigned i = 0; i < bolts_.size(); ++i) {
        PropPart p;
        p.mesh = mesh;
        p.colors.resize(mesh.vertices.size(), {1, 1, 1});
        p.material.emission = PropEmission{16738858, 14};
        p.group = i + 1;
        p.castShadow = p.receiveShadow = false;
        prop.parts.push_back(std::move(p));
        prop.articulations.push_back({i + 1, {}, {}});
    }
    boltInstance_ = scene.add(prop);
    scene.visible(boltInstance_, false);
}

EnemyActor& SourceEnemies::actor(std::size_t index)
{
    if (index >= list_.size())
        throw core::DiagnosticError("JIMAO-ENEMY-ACTOR-INDEX");
    return *list_[index];
}

const EnemyActor& SourceEnemies::actor(std::size_t index) const
{
    if (index >= list_.size())
        throw core::DiagnosticError("JIMAO-ENEMY-ACTOR-INDEX");
    return *list_[index];
}

unsigned SourceEnemies::aliveCount() const
{
    unsigned count = 0;
    for (auto* actor : list_)
        if (actor->alive_)
            ++count;
    return count;
}

bool SourceEnemies::spawn(
    EnemyKind kind, core::Vec3 p, EnemySpawnState state, std::optional<core::Vec3> target)
{
    EnemySpawnOptions options;
    options.state = state;
    options.target = target;
    return spawn(kind, p, options);
}

bool SourceEnemies::spawn(EnemyKind kind, core::Vec3 p, const EnemySpawnOptions& options)
{
    for (float v : {p.x, p.y, p.z})
        if (!std::isfinite(v))
            throw core::DiagnosticError("JIMAO-ENEMY-SPAWN-POSITION");
    SourceEnemy* found = nullptr;
    if (kind == EnemyKind::Gull) {
        for (auto& a : gulls_)
            if (!a->active_) {
                found = a.get();
                break;
            }
    } else if (kind == EnemyKind::Hound) {
        for (auto& a : hounds_)
            if (!a->active_) {
                found = a.get();
                break;
            }
        if (!found && !wrecks_.empty()) {
            found = wrecks_.front();
            retire(*found);
        }
    } else
        throw core::DiagnosticError("JIMAO-ENEMY-KIND");
    if (!found)
        return false;
    if (nextId_ == std::numeric_limits<unsigned>::max())
        throw core::DiagnosticError("JIMAO-ENEMY-ID-EXHAUSTED");
    found->id_ = nextId_++;
    list_.push_back(found);
    found->activate(p, options);
    found->emit(EnemyEventKind::Spawn, p);
    return true;
}

std::optional<EnemyRayHit> SourceEnemies::raycast(core::Vec3 p, core::Vec3 d, double range)
{
    EnemyRayHit hit;
    hit.distance = std::numeric_limits<double>::infinity();
    for (auto* a : list_)
        if (a->alive_) {
            const auto delta =
                a->pos_ + core::Vec3{0, a->kind_ == EnemyKind::Hound ? .6f : 0, 0} - p;
            const double projection = core::dot(delta, d);
            if (projection < -1.5 || projection > range + 1.5
                || double(core::dot(delta, delta)) - projection * projection > 1.7)
                continue;
            a->raycast(p, d, range, hit);
        }
    return hit.actor ? std::optional<EnemyRayHit>(hit) : std::nullopt;
}

void SourceEnemies::clear()
{
    for (auto& a : gulls_)
        if (a->active_)
            a->deactivate();
    for (auto& a : hounds_)
        if (a->active_)
            a->deactivate();
    list_.clear();
    wrecks_.clear();
    tokens_ = 0;
    for (auto& b : bolts_)
        b.on = false;
    scene_.visible(boltInstance_, false);
    lightIntensity_ = 0;
    services_.searchLight(lightPosition_, 0);
}

void SourceEnemies::retire(SourceEnemy& actor)
{
    actor.deactivate();
    list_.erase(std::remove(list_.begin(), list_.end(), &actor), list_.end());
    wrecks_.erase(std::remove_if(wrecks_.begin(),
                      wrecks_.end(),
                      [&](auto* h) {
                          return static_cast<SourceEnemy*>(h) == &actor;
                      }),
        wrecks_.end());
}

void SourceEnemies::addWreck(SourceHound& actor)
{
    wrecks_.push_back(&actor);
    while (wrecks_.size() > 5) {
        auto* a = wrecks_.front();
        wrecks_.erase(wrecks_.begin());
        if (a->active_)
            a->sink_ = .001;
    }
}

bool SourceEnemies::requestToken(SourceEnemy& a)
{
    if (a.hasToken_)
        return true;
    const auto cap = aliveCount() > 5 ? 3u : 2u;
    const double gap = time_ - tokenTime_;
    const unsigned type = unsigned(a.kind_), other = 1 - type;
    const bool alternate =
        lastKind_ == a.kind_ && time_ - wantTime_[other] < .5 && gap < 1.25 * 2.2;
    if (tokens_ >= cap || gap < 1.25 || alternate) {
        wantTime_[type] = time_;
        return false;
    }
    ++tokens_;
    tokenTime_ = time_;
    lastKind_ = a.kind_;
    a.hasToken_ = true;
    return true;
}

void SourceEnemies::releaseToken(SourceEnemy& a)
{
    if (a.hasToken_) {
        a.hasToken_ = false;
        if (tokens_ == 0)
            throw core::DiagnosticError("JIMAO-ENEMY-TOKEN-UNDERFLOW");
        --tokens_;
    }
}

void SourceEnemies::think(SourceEnemy& a, double dt, double threshold)
{
    if (a.passive_) {
        a.los_ = false;
        return;
    }
    const auto feet = player_.motion().capsule.feet;
    a.sense_ -= dt;
    if (a.sense_ <= 0) {
        a.sense_ = .11 + random_.next() * .08;
        bool visible = false;
        if (player_.alive()) {
            const auto delta = player_.camera().eye - a.sensor_;
            const double length = std::hypot(delta.x, delta.y, delta.z);
            if (length < 45) {
                const double horizontal = std::hypot(delta.x, delta.z),
                             facing = (delta.x * a.forward_.x + delta.z * a.forward_.z)
                    / (horizontal == 0 ? 1e-4 : horizontal);
                if (a.mode_ == EnemyMode::Engage || facing > std::cos(100 * pi / 180)
                    || length < 3.5)
                    visible = physics_.lineOfSight(a.sensor_, player_.camera().eye);
            }
        }
        a.los_ = visible;
    }
    if (a.los_) {
        a.see_ += dt;
        a.noSee_ = 0;
        a.lastKnown_ = feet;
        a.exposure_ = std::min(1., a.exposure_ + dt * .1);
    } else {
        a.noSee_ += dt;
        a.see_ = std::max(0., a.see_ - dt * .6);
        a.exposure_ = std::max(0., a.exposure_ - dt * .45);
    }
    if (a.mode_ == EnemyMode::Engage) {
        if (a.noSee_ > 4 || !player_.alive()) {
            a.mode_ = EnemyMode::Search;
            a.modeTime_ = 8 + random_.next() * 3;
            releaseToken(a);
        }
    } else if (a.los_ && a.see_ > (a.mode_ == EnemyMode::Patrol ? threshold : threshold * .45)) {
        a.mode_ = EnemyMode::Engage;
        a.noSee_ = 0;
        a.emit(EnemyEventKind::Alert, a.pos_);
        rally(a.pos_, 18, feet, &a);
    } else if (a.mode_ != EnemyMode::Patrol) {
        a.modeTime_ -= dt;
        if (a.modeTime_ <= 0) {
            a.mode_ = EnemyMode::Patrol;
            a.home_.x = a.pos_.x;
            a.home_.z = a.pos_.z;
        }
    }
}

void SourceEnemies::rally(core::Vec3 p, double radius, core::Vec3 target, SourceEnemy* except)
{
    for (auto* a : list_)
        if (a != except && a->alive_ && !a->passive_ && a->mode_ != EnemyMode::Engage
            && sourceDistance(a->pos_, p) <= radius) {
            a->lastKnown_ = target;
            a->mode_ = EnemyMode::Investigate;
            a->modeTime_ = 9 + random_.next() * 4;
        }
}

void SourceEnemies::provoke(SourceEnemy& a)
{
    if (a.passive_ || !a.alive_)
        return;
    if (a.mode_ != EnemyMode::Engage) {
        a.lastKnown_ = player_.motion().capsule.feet;
        a.mode_ = EnemyMode::Investigate;
        a.modeTime_ = 10;
        a.see_ = 1;
        a.sense_ = 0;
    }
    rally(a.pos_, 20, player_.motion().capsule.feet, &a);
}

void SourceEnemies::alert(core::Vec3 p, double radius)
{
    for (auto* a : list_)
        if (a->alive_ && !a->passive_ && a->mode_ != EnemyMode::Engage
            && sourceDistance(a->pos_, p) <= radius) {
            a->lastKnown_ = p;
            a->lastKnown_.y = float(std::max(0., double(p.y) - 1.6));
            if (a->mode_ == EnemyMode::Patrol) {
                EnemyEvent e{EnemyEventKind::Alert, a, a->pos_};
                e.noise = true;
                services_.event(e);
            }
            a->mode_ = EnemyMode::Investigate;
            a->modeTime_ = 9 + random_.next() * 4;
        }
}

void SourceEnemies::weaponFired(core::Vec3 p)
{
    if (noiseTime_ > 0)
        return;
    noiseTime_ = .3;
    alert(p, 45);
}

void SourceEnemies::explosion(core::Vec3 p)
{
    alert(p, 30);
}

void SourceEnemies::fireBolt(core::Vec3 p, core::Vec3 d)
{
    for (auto& b : bolts_)
        if (!b.on) {
            b = {true, 1.3, 0, p, d, p};
            break;
        }
}

void SourceEnemies::updateBolts(double dt)
{
    scene_.visible(boltInstance_, true);
    const auto feet = player_.motion().capsule.feet;
    for (unsigned i = 0; i < bolts_.size(); ++i) {
        auto& b = bolts_[i];
        if (b.on) {
            const double step = 70 * dt;
            b.life -= dt;
            const auto world = physics_.raycast(b.position, b.direction, float(step));
            const double travel = world ? world->distance : step;
            const auto end = added(b.position, b.direction, travel),
                       a = feet + core::Vec3{0, .35f, 0},
                       c = feet + core::Vec3{0, player_.motion().crouching ? 1.f : 1.5f, 0};
            if (player_.alive()
                && core::segmentDistanceSquared(b.position, end, a, c, 1e-9) < .36 * .36) {
                player_.damage(7, b.from);
                b.on = false;
            } else if (world) {
                services_.impact(*world, b.direction);
                b.on = false;
            } else if (b.life <= 0)
                b.on = false;
            else {
                b.position = added(b.position, b.direction, step);
                b.length = std::min(1.5, b.length + step);
                scene_.pose(boltInstance_,
                    i + 1,
                    core::quatFromToRotation({0, 0, 1}, b.direction),
                    b.position,
                    {1, 1, float(std::max(.2, b.length))});
            }
        }
        scene_.visible(boltInstance_, i + 1, b.on);
    }
}

void SourceEnemies::updateLight(double dt)
{
    SourceGull* nearest = nullptr;
    double best = 3600;
    for (auto* a : list_)
        if (a->kind_ == EnemyKind::Gull && a->alive_) {
            const auto delta = a->pos_ - player_.camera().eye;
            const double d = core::dot(delta, delta);
            if (d < best) {
                best = d;
                nearest = static_cast<SourceGull*>(a);
            }
        }
    double target = 0;
    if (nearest) {
        lightTime_ -= dt;
        if (lightTime_ <= 0) {
            lightTime_ = .1;
            const double yaw = nearest->yaw_ + nearest->gimbalYaw_, pitch = nearest->gimbalPitch_;
            const auto d = core::normalize(vector(std::sin(yaw) * std::cos(pitch),
                -std::sin(pitch),
                std::cos(yaw) * std::cos(pitch)));
            const auto hit = physics_.raycast(nearest->sensor_, d, 14);
            lightTarget_ = added(nearest->sensor_, d, (hit ? hit->distance : 8) - .6);
            lightGain_ = hit ? 1 : .3;
        }
        target = 26 * lightGain_;
        lightPosition_ =
            added(lightPosition_, lightTarget_ - lightPosition_, 1 - std::exp(-12 * dt));
    }
    lightIntensity_ += (target - lightIntensity_) * (1 - std::exp(-8 * dt));
    services_.searchLight(lightPosition_, lightIntensity_);
}

double SourceEnemies::ground(double x, double z, double ceiling) const
{
    // C1's authored height-selection policy, used by gait/navigation. Solid
    // contacts remain engine queries. The apron profile is explicitly Prototype.
    double height = x <= 30 ? 0 : -1.6;
    for (const auto& c : physics_.colliders())
        if (!c.bulletOnly && x >= c.minimum.x && x <= c.maximum.x && z >= c.minimum.z
            && z <= c.maximum.z && c.maximum.y <= ceiling && c.maximum.y > height)
            height = c.maximum.y;
    return height;
}

void SourceEnemies::update(double dt)
{
    if (!std::isfinite(dt))
        throw core::DiagnosticError("JIMAO-ENEMY-DELTA");
    if (dt <= 0)
        return;
    dt = std::min(.05, dt);
    time_ += dt;
    noiseTime_ -= dt;
    const auto velocity = player_.motion().capsule.velocity;
    playerSpeed_ += (std::hypot(velocity.x, velocity.z) - playerSpeed_) * (1 - std::exp(-6 * dt));
    for (std::size_t i = list_.size(); i > 0; --i)
        if (i - 1 < list_.size())
            list_[i - 1]->update(dt);
    updateBolts(dt);
    updateLight(dt);
}
} // namespace arp::jimao::native
