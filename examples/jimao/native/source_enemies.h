#pragma once

#include "source_level.h"
#include "source_navigation.h"
#include "source_rig.h"

namespace arp::jimao::native {
enum class EnemyMode { Patrol, Investigate, Search, Engage };
enum class EnemyEventKind {
    Spawn,
    Hit,
    Killed,
    Alert,
    Telegraph,
    Fire,
    Melee,
    Step,
    Sparks,
    Debris,
    Smoke,
    Dust,
    Explosion,
    Tracer,
    Flash,
    Loop
};

struct EnemyEvent {
    EnemyEventKind kind;
    EnemyActor* actor = nullptr;
    core::Vec3 position, direction;
    double amount = 0, life = 0, size = 0, rise = 0, gain = 0, pitch = 0;
    std::uint32_t color = 0;
    unsigned count = 0;
    bool melee = false, crash = false, noise = false, loopOn = false;
};

class EnemyServices {
public:
    virtual ~EnemyServices() = default;
    virtual void event(const EnemyEvent&) = 0;
    virtual bool enemyShot(core::Vec3, core::Vec3, double damage, double range) = 0;
    virtual void explode(core::Vec3, double radius, double damage) = 0;
    virtual void impact(const WorldHit&, core::Vec3 direction) = 0;
    virtual void searchLight(core::Vec3 position, double intensity) = 0;
};

struct EnemySpawnOptions {
    EnemySpawnState state = EnemySpawnState::Patrol;
    std::optional<core::Vec3> target;
    std::optional<double> yaw, hover, patrolRadius;
    std::span<const core::Vec3> patrolLine;
    bool passive = false;
};
class SourceEnemies;

class SourceEnemy : public EnemyActor {
public:
    bool alive() const override { return alive_; }

    core::Vec3 position() const override { return pos_; }

    EnemyKind kind() const override { return kind_; }

    bool active() const { return active_; }

    EnemyMode mode() const { return mode_; }

    virtual void activate(core::Vec3, const EnemySpawnOptions&) = 0;
    virtual void update(double) = 0;
    virtual void raycast(core::Vec3, core::Vec3, double, EnemyRayHit&) = 0;
    void deactivate();

    unsigned id() const { return id_; }

protected:
    friend class SourceEnemies;
    friend class SourceHound;
    friend class SourceGull;
    SourceEnemy(SourceEnemies&,
        const SourceRigDefinition&,
        SourceSceneBuilder&,
        EnemyKind,
        unsigned poolIndex);
    void emit(EnemyEventKind, core::Vec3, core::Vec3 = {}, double amount = 0);
    void smoke(core::Vec3, double size, double life, double rise, std::uint32_t color = 0);
    void loop(bool on, double gain = 0, double pitch = 1);

    unsigned bone(std::string_view name) const { return definition_.bone(name); }

    void rotate(std::string_view, double x, double y = 0, double z = 0);
    void scale(std::string_view, float);
    void lens(core::Vec3);
    SourceEnemies& owner_;
    const SourceRigDefinition& definition_;
    SourceRigInstance rig_;
    EnemyKind kind_;
    unsigned poolIndex_, id_ = 0;
    bool active_ = false, alive_ = false, passive_ = false, hasToken_ = false, los_ = false;
    double hp_ = 0, yaw_ = 0, see_ = 0, noSee_ = 0, sense_ = 0, exposure_ = 0, modeTime_ = 0,
           phase_ = 0, flare_ = 0, smokeTime_ = 0;
    EnemyMode mode_ = EnemyMode::Patrol;
    core::Vec3 pos_, home_, lastKnown_, sensor_, forward_{0, 0, 1}, muzzle_, lensColor_{8, 4, .7f};
};

class SourceGull final : public SourceEnemy {
public:
    SourceGull(SourceEnemies&, const SourceRigDefinition&, SourceSceneBuilder&, unsigned);
    void activate(core::Vec3, const EnemySpawnOptions&) override;
    bool damage(double, core::Vec3, core::Vec3, std::string_view) override;
    void update(double) override;
    void raycast(core::Vec3, core::Vec3, double, EnemyRayHit&) override;

private:
    friend class SourceEnemies;
    enum class Attack { Idle, Telegraph, Burst };
    void flying(double);
    void falling(double);
    void kill(core::Vec3);
    core::Vec3 velocity_, avoid_;
    double pitch_ = 0, roll_ = 0, orbitAngle_ = 0, orbitDirection_ = 1, orbitRadius_ = 16,
           altitude_ = 6, patrolRadius_ = 4;
    double ceiling_ = 1e9, ceilingTime_ = 0, flipTime_ = 0, attackTime_ = 0, cooldown_ = 1,
           lead_ = 0, dieTime_ = 0, spin_ = 0;
    double gimbalYaw_ = 0, gimbalPitch_ = 0, sweep_ = 0, thrust_ = 1;
    std::array<double, 4> rotorAngles_{};
    unsigned feeler_ = 0, shots_ = 0;
    int lostRotor_ = -1;
    bool hoverFixed_ = false;
    Attack attack_ = Attack::Idle;
};

class SourceHound final : public SourceEnemy {
public:
    SourceHound(SourceEnemies&, const SourceRigDefinition&, SourceSceneBuilder&, unsigned);
    void activate(core::Vec3, const EnemySpawnOptions&) override;
    bool damage(double, core::Vec3, core::Vec3, std::string_view) override;
    void update(double) override;
    void raycast(core::Vec3, core::Vec3, double, EnemyRayHit&) override;

private:
    friend class SourceEnemies;
    enum class Attack { Move, Aim, Cool, Telegraph, Burst, Wind, Lunge, Recover };

    struct Spring {
        double x = 0, v = 0;
        double update(double goal, double k, double damping, double dt);
    };

    struct Foot {
        core::Vec3 p, from, to, slide;
    };

    core::Vec3 footTarget(unsigned, double x, double z, double yaw) const;
    void goal(core::Vec3, bool force = false);
    void replan();
    bool follow(double dt, double speed);
    void chooseFirePosition();
    void living(double);
    void gait(double);
    void pose(double);
    void shoot();
    void kill(core::Vec3);
    void wreck(double);
    double sink_ = 0, speed_ = 0, yawRate_ = 0, attackTime_ = 0, cooldown_ = 1, lungeCooldown_ = 0;
    double planTime_ = 0, waitTime_ = 0, moveTime_ = 0, stuckTime_ = 0, idleTime_ = 0,
           swingTime_ = 0, swingDuration_ = .2, lift_ = .08;
    double crouch_ = 0, turretYaw_ = 0, turretPitch_ = 0, headYaw_ = 0, headPitch_ = 0, scan_ = 0,
           dieTime_ = 0, verticalSpeed_ = 0, dieRoll_ = 0, diePitch_ = 0;
    double previousSpeed_ = 0, maxSpeed_ = 1.5, wantYaw_ = 0, patrolRadius_ = 7, feelerTime_ = 0;
    bool wreck_ = false, hasGoal_ = false, blocked_ = false;
    Attack attack_ = Attack::Move;
    EnemyMode previousMode_ = EnemyMode::Patrol;
    unsigned shots_ = 0, bursts_ = 0, waypoint_ = 0, patrolIndex_ = 0, lastPair_ = 1;
    int swing_ = -1;
    core::Vec3 goal_, firePosition_, firePlayer_, headPosition_, push_;
    std::array<Foot, 4> feet_;
    Spring y_, pitch_, roll_, lateral_, antennaPitch_, antennaRoll_;
    core::pmr::Vector<NavigationPoint> path_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::Vec3> patrolLine_{&core::defaultCpuMemoryResource()};
};

// Em pool/token/perception/bolt policy. Pools and path storage are admitted
// before freeze. The existing engine owns world collision and visibility rays.
class SourceEnemies final : public EnemyRoster {
public:
    SourceEnemies(EnginePhysics&,
        SourceNavigation&,
        const SourceLevelCatalog&,
        SourcePlayer&,
        EnemyServices&,
        const SourceRigDefinition& gull,
        const SourceRigDefinition& hound,
        SourceSceneBuilder&,
        GeometryBudget,
        SourceRandom);

    std::size_t size() const override { return list_.size(); }

    EnemyActor& actor(std::size_t) override;
    const EnemyActor& actor(std::size_t) const override;
    unsigned aliveCount() const override;
    std::optional<EnemyRayHit> raycast(core::Vec3, core::Vec3, double) override;
    bool spawn(
        EnemyKind, core::Vec3, EnemySpawnState, std::optional<core::Vec3> target = {}) override;
    bool spawn(EnemyKind, core::Vec3, const EnemySpawnOptions&);
    void alert(core::Vec3, double radius) override;
    void clear() override;
    void update(double);
    void weaponFired(core::Vec3);
    void explosion(core::Vec3);

private:
    friend class SourceEnemy;
    friend class SourceGull;
    friend class SourceHound;

    struct Bolt {
        bool on = false;
        double life = 0, length = 0;
        core::Vec3 position, direction, from;
    };

    bool requestToken(SourceEnemy&);
    void releaseToken(SourceEnemy&);
    void think(SourceEnemy&, double, double threshold);
    void rally(core::Vec3, double, core::Vec3, SourceEnemy*);
    void provoke(SourceEnemy&);
    void retire(SourceEnemy&);
    void addWreck(SourceHound&);
    void fireBolt(core::Vec3, core::Vec3);
    void updateBolts(double);
    void updateLight(double);
    double ground(double x, double z, double ceiling) const;
    EnginePhysics& physics_;
    SourceNavigation& navigation_;
    const SourceLevelCatalog& level_;
    SourcePlayer& player_;
    EnemyServices& services_;
    SourceSceneBuilder& scene_;
    SourceRandom random_;
    std::array<core::UniquePtr<SourceGull>, 10> gulls_;
    std::array<core::UniquePtr<SourceHound>, 8> hounds_;
    core::pmr::Vector<SourceEnemy*> list_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<SourceHound*> wrecks_{&core::defaultCpuMemoryResource()};
    std::array<Bolt, 32> bolts_;
    unsigned boltInstance_ = 0, nextId_ = 1, tokens_ = 0;
    double time_ = 0, playerSpeed_ = 0, tokenTime_ = -9, noiseTime_ = 0, lightTime_ = 0,
           lightGain_ = 0, lightIntensity_ = 0;
    std::array<double, 2> wantTime_{-9, -9};
    std::optional<EnemyKind> lastKind_;
    core::Vec3 lightTarget_, lightPosition_;
};
} // namespace arp::jimao::native
