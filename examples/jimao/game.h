#pragma once
#include "core/math/math.h"
#include "core/memory/cpu_allocator.h"

#include <array>

namespace arp::jimao {
enum class Phase { Title, Playing, Paused, Dead, Complete };
enum class EnemyKind { Gull, Hound };
enum class PropKind { Structure, Container, Crate, Barrel, Barrier };

struct Box {
    core::Vec3 center, size;
    core::Vec4 color;
    bool solid = true;
    PropKind kind = PropKind::Structure;
    float yaw = 0;
};

struct Relay {
    core::Vec3 position;
    float progress = 0;
    bool cut = false;
};

struct Enemy {
    core::Vec3 position;
    EnemyKind kind = EnemyKind::Hound;
    float health = 0, cooldown = 0, yaw = 0, hurt = 0;

    bool alive() const { return health > 0; }
};

struct Input {
    float forward = 0, strafe = 0, lookX = 0, lookY = 0;
    bool fire = false, ads = false, sprint = false, crouch = false, interact = false;
    bool jump = false, reload = false, melee = false, start = false, pause = false;
};

struct ShotEffect {
    core::Vec3 origin{}, direction{}, impact{};
    float age = 2;
    unsigned serial = 0;
};

class Level final {
public:
    static constexpr std::size_t maxBoxes = 128;
    void load(const char* path);
    bool blocked(core::Vec3 position, float radius, float height) const;
    bool occluded(core::Vec3 origin, core::Vec3 direction, float distance) const;
    float rayDistance(core::Vec3 origin, core::Vec3 direction, float distance) const;
    core::Vec3 start{-28, 0, 20}, extraction{27, 0, 25};
    std::array<core::Vec3, 3> relayPositions{};
    core::pmr::Vector<Box> boxes{&core::defaultCpuMemoryResource()};
};

class Game final {
public:
    static constexpr int maxEnemies = 9;

    explicit Game(const Level& level) : level_(level)
    {
        reset();
        phase = Phase::Title;
    }

    void reset();
    void update(const Input&, float dt);
    void damage(float amount);
    bool shoot();
    core::Vec3 eye() const;
    core::Vec3 forward() const;
    int aliveCount() const;
    int cutCount() const;
    int nearestRelay() const;

    const Level& level() const { return level_; }

    Phase phase = Phase::Title;
    core::Vec3 position;
    float yaw = .55f, pitch = 0, health = 100, elapsed = 0, verticalVelocity = 0;
    float shotTimer = 0, reloadTimer = 0, hurt = 0, hitMarker = 0, muzzle = 0;
    float ads = 0, stride = 0, crouch = 0, recoil = 0;
    core::Vec3 velocity{};
    float speed = 0, sprint = 0, landing = 0, swayX = 0, swayY = 0, bloom = 0;
    float reloadDuration = 0, reloadAge = 0, meleeAge = 1, fov = 74;
    bool grounded = true, emptyReload = false;
    int ammo = 30, reserve = 150, kills = 0, shots = 0, hits = 0;
    std::array<Relay, 3> relays{};
    std::array<Enemy, maxEnemies> enemies{};
    core::Vec3 lastImpact{};
    float impactLife = 0;
    std::array<ShotEffect, 32> effects{};

private:
    void beginReload();
    float random();
    void move(
        core::Vec3 delta, float radius, float height, core::Vec3& point, bool allowStep = false);
    void spawnWave(int wave);
    void updateEnemies(float dt);
    const Level& level_;
    float sinceDamage_ = 99, spawnTimer_ = 0;
    int pendingGulls_ = 0, pendingHounds_ = 0, spawnSerial_ = 0;
    float jumpBuffer_ = 0, coyote_ = 0, recoilHold_ = 0, autoReload_ = 0;
    bool magazineTransferred_ = false;
    std::uint32_t randomState_ = 0x4a494d41;
};
} // namespace arp::jimao
