#pragma once

#include "source_player.h"
#include "source_random.h"

namespace arp::jimao::native {
enum class WeaponPhase { Idle, Firing, Reloading, Sprinting, Inspect };
enum class ReloadPhase { Start, MagazineOut, MagazineIn, Bolt, Done };

struct WeaponTransform {
    core::Vec3 position;
    core::Quat rotation;
};

struct WeaponFire {
    core::Vec3 origin, direction, muzzle;
    double ads;
};

// Game services preserve source ordering, including every random shell draw.
// Trace failures propagate; missing combat/effects are not silently ignored.
class WeaponServices {
public:
    virtual ~WeaponServices() = default;
    virtual std::optional<core::Vec3> playerShot(
        core::Vec3, core::Vec3, double damage, double range) = 0;
    virtual void tracer(core::Vec3 from, core::Vec3 to) = 0;
    virtual void shell(core::Vec3 origin, core::Vec3 velocity) = 0;
    virtual void flashLight(
        core::Vec3, std::uint32_t color, double intensity, double range, double life) = 0;
    virtual void fired(const WeaponFire&) = 0;
    virtual void reload(ReloadPhase, bool empty) = 0;
    virtual void dry() = 0;
    virtual void smoke(
        core::Vec3, double size, double life, double rise, unsigned count, double alpha) = 0;
};

struct WeaponInput {
    bool fire = false, ads = false, reloadPressed = false;
    double lookX = 0, lookY = 0, strafe = 0, forward = 0;
};

struct WeaponDebug {
    bool freeze = false, empty = false, flash = false, noFire = false;
    std::optional<double> reloadTime;
};

struct WeaponAnimation {
    WeaponTransform root, leftHand, magazine;
    double bolt = 0, finger = 0, flashIntensity = 0, flashHeat = 0, flashSeed = 0, flashJet = 0,
           flashRoll = 0;
    core::Vec3 flashScale{1, 1, 1};
    bool flashVisible = false, roundVisible = true, magazineVisible = true;
};

// PAC9 dm/1: source trigger, reload keyframes, spread, springs and animation.
// Geometry and the renderer consume this typed state; neither owns weapon rules.
class SourceWeapon final {
public:
    static constexpr int magazineSize = 30, initialReserve = 150;
    static constexpr double rpm = 720, damage = 26, range = 300;
    SourceWeapon(SourcePlayer&, WeaponServices&, SourceRandom);
    void reset();
    void update(const WeaponInput&, float delta, double viewFieldOfView = 54);
    bool reloadNow();
    void addAmmo(int amount);

    void setVisible(bool value) { visible_ = value; }

    void setWetness(double);
    void snap(bool ads);
    core::Vec3 muzzleWorld(double viewFieldOfView = 54) const;

    int ammo() const { return ammo_; }

    int reserve() const { return reserve_; }

    double ads() const { return adsE_; }

    double spread() const { return spread_; }

    double heat() const { return heat_; }

    double wetness() const { return wetness_; }

    bool reloading() const { return reload_.has_value(); }

    WeaponPhase phase() const { return phase_; }

    const WeaponAnimation& animation() const { return animation_; }

    WeaponDebug& debug() { return debug_; }

private:
    class Spring final {
    public:
        double position = 0, velocity = 0;

        Spring(double stiffness, double damping) : stiffness_(stiffness), damping_(damping) {}

        double update(double target, double delta);

        void reset() { position = velocity = 0; }

    private:
        double stiffness_, damping_;
    };

    struct Reload {
        double time, duration;
        bool empty;
        unsigned flags = 0;
    };

    struct Key {
        double time;
        WeaponTransform transform;
    };

    void fire(double viewFieldOfView);
    double updateReload(double delta);
    void updatePose(const WeaponInput&, double delta, bool trigger);
    void interpolateHand(double time, bool empty);
    core::Vec3 worldPoint(core::Vec3, double viewFieldOfView) const;
    void resetSprings();

    SourcePlayer& player_;
    WeaponServices& services_;
    SourceRandom random_;
    WeaponAnimation animation_;
    WeaponDebug debug_;
    std::array<Key, 15> tactical_;
    std::array<Key, 21> empty_;
    WeaponTransform support_, magazineGrip_;
    core::Quat magazineHandInverse_;
    std::optional<Reload> reload_;
    WeaponPhase phase_ = WeaponPhase::Idle;
    int ammo_ = magazineSize, reserve_ = initialReserve;
    bool visible_ = true, previousFire_ = false, dryDone_ = false, boltLocked_ = false,
         wasGround_ = true;
    unsigned burst_ = 0;
    double time_ = 0, cooldown_ = 0, autoReload_ = -1, lastShot_ = -9, bloom_ = 0, heat_ = 0,
           smoke_ = 0, smokeTick_ = 0;
    double adsLinear_ = 0, adsE_ = 0, sprint_ = 0, reloadWeight_ = 0, rackWeight_ = 0,
           bobPhase_ = 0, bobAmount_ = 0;
    double finger_ = 0, boltTime_ = 9, flashTime_ = 0, flashDuration_ = .05, recoilPhase_ = 0,
           lastVertical_ = 0;
    double spread_ = .0125, idleTime_ = 0, inspect_ = -1, wetness_ = 0;
    Spring kickZ_{520, 30}, kickPitch_{380, 26}, kickYaw_{300, 22}, kickRoll_{300, 20};
    Spring swayYaw_{110, 15}, swayPitch_{110, 15}, jumpY_{140, 13}, jumpPitch_{140, 13},
        bump_{600, 30};
};
} // namespace arp::jimao::native
