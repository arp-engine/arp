#pragma once

#include "source_combat.h"
#include "source_relay.h"
#include "source_weapon.h"

#include <span>

namespace arp::jimao::native {
enum class MissionPhase { Title, Intro, Playing, Paused, Dead, Complete };
enum class MissionMenu { None, Title, Paused, Dead, Complete };

struct MissionObjective {
    core::pmr::String id{&core::defaultCpuMemoryResource()},
        label{&core::defaultCpuMemoryResource()}, shortName{&core::defaultCpuMemoryResource()};
    core::Vec3 position;
};

struct MissionSpawn {
    EnemyKind kind;
    core::Vec3 position;
};

struct MissionCinematicNode {
    core::Vec3 position, look;
};

struct MissionLevel {
    core::Vec3 playerStart, extraction;
    float playerYaw = 0, extractionRadius = 2.5f;
    core::pmr::Vector<MissionObjective> objectives{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<MissionSpawn> spawns{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<MissionCinematicNode> cinematic{&core::defaultCpuMemoryResource()};
};

struct MissionMarker {
    std::string_view id, shortName, label;
    core::Vec3 position;
    bool extraction = false;
};

struct MissionDebrief {
    double time = 0;
    std::optional<double> accuracy;
    unsigned kills = 0, retries = 0;
    std::string_view rating;
};

struct MissionPost {
    double fade = 0, saturation = 1, flash = 0, intensity = .15;
};

struct MissionCinematicCamera {
    core::Vec3 eye, focus;
    double roll = 0, fieldOfView = 50;
};

struct MissionInput {
    bool interact = false, pausePressed = false;
};

class MissionNavigation {
public:
    virtual ~MissionNavigation() = default;
    virtual bool walkable(double x, double z) const = 0;
};

class MissionPresentation {
public:
    virtual ~MissionPresentation() = default;
    virtual void reset() = 0;
    virtual void phaseChanged(MissionPhase current, MissionPhase previous) = 0;
    virtual void menu(MissionMenu) = 0;
    virtual bool closeSettingsPanel() = 0;
    virtual void gameplayInput(bool) = 0;
    virtual void pointerLock(bool) = 0;
    virtual void audioPaused(bool) = 0;
    virtual void audioIntensity(double) = 0;
    virtual void hud(bool visible) = 0;
    virtual void locationCard(bool) = 0;
    virtual void objective(std::string_view) = 0;
    virtual void relays(unsigned cut, unsigned total) = 0;
    virtual void prompt(std::optional<std::string_view> shortName, double progress = 0) = 0;
    virtual void markers(std::span<const MissionMarker>) = 0;
    virtual void radio(std::string_view, double seconds) = 0;
    virtual void clearRadio() = 0;
    virtual void message(std::string_view, double seconds) = 0;
    virtual void warning(std::string_view direction, double seconds) = 0;
    virtual void relayState(std::size_t, RelayState) = 0;
    virtual void objectiveProgress(std::string_view id, double) = 0;
    virtual void objectiveDone(std::string_view id, unsigned cut, unsigned total) = 0;
    virtual void allObjectivesDone() = 0;
    virtual void extractionReached() = 0;
    virtual void dead(double time, unsigned cut, unsigned total) = 0;
    virtual void debrief(const MissionDebrief&) = 0;
};

// Source mM mission flow. Level metadata is borrowed and immutable. Containers
// reserve their content-derived upper bounds once; update performs no growth.
class SourceMission final {
public:
    SourceMission(const MissionLevel&,
        SourcePlayer&,
        SourceWeapon&,
        SourceCombat&,
        EnemyRoster&,
        EnginePhysics&,
        const MissionNavigation&,
        MissionPresentation&,
        SourceRandom,
        double baseSaturation = 1);
    void start(bool skipIntro = false, bool quick = false, bool keepRetries = false);
    void retry();
    void pause();
    void resume();
    bool update(const MissionInput&, float delta);
    void notifyEnemyAlert();
    void notifyPlayerHit();
    void notifyPlayerRescued();
    void notifyPlayerDead();
    void notifyPointerLock(bool locked);
    void debugCut();

    MissionPhase phase() const { return phase_; }

    double time() const { return runTime_; }

    unsigned cutCount() const { return cut_; }

    unsigned retries() const { return retries_; }

    bool allCut() const { return allCut_; }

    const MissionPost& post() const { return post_; }

    const MissionCinematicCamera& cinematicCamera() const { return cinematicCamera_; }

private:
    struct Relay {
        double progress = 0;
        bool cut = false, cutting = false;
    };

    struct Queued {
        EnemyKind kind;
        core::Vec3 position;
        double at;
        unsigned tries = 0;
    };

    void setPhase(MissionPhase);
    void resetRun();
    void beginPlaying();
    void refreshObjective();
    void refreshMarkers();
    core::Vec3 chooseSpawn(EnemyKind, double minDistance = 18, std::optional<core::Vec3> from = {});
    void wave(unsigned);
    void updateQueue(double delta);
    bool nearThreat(double radius) const;
    std::optional<std::size_t> nearestRelay() const;
    void interaction(bool held, double delta);
    void cut(std::size_t);
    void complete();
    void updateTitle(double delta);

    const MissionLevel& level_;
    SourcePlayer& player_;
    SourceWeapon& weapon_;
    SourceCombat& combat_;
    EnemyRoster& enemies_;
    EnginePhysics& physics_;
    const MissionNavigation& navigation_;
    MissionPresentation& presentation_;
    SourceRandom random_;
    core::pmr::Vector<Relay> relays_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Queued> queue_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<MissionMarker> markers_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::optional<double>> used_{&core::defaultCpuMemoryResource()};
    MissionPhase phase_ = MissionPhase::Title;
    MissionMenu menu_ = MissionMenu::Title;
    MissionPost post_;
    MissionCinematicCamera cinematicCamera_;
    double baseSaturation_ = 1, phaseTime_ = 0, runTime_ = 0, globalTime_ = 0, titleTime_ = 0,
           titleLength_ = 0;
    double introLength_ = 3.5, pauseDebounce_ = 0, waveHot_ = 0, alertTime_ = 0, pursuitTime_ = 0,
           extractHint_ = 0;
    unsigned cut_ = 0, retries_ = 0, pursuitLeft_ = 0;
    bool allCut_ = false, contactSaid_ = false, lowSaid_ = false, locationShown_ = false,
         introSaid_ = false, lockObserved_ = false, hudShown_ = false;
    static constexpr std::size_t maximumQueued = 3 + 1 + 3 + 2 + 4 + 3 + 5;
};
} // namespace arp::jimao::native
