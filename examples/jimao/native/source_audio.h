#pragma once

#include "source_audio_device.h"
#include "source_enemies.h"

namespace arp::jimao::native {
struct SourceSoundRequest {
    std::optional<core::Vec3> position;
    std::optional<unsigned> variant;
    double gain = 1, pitch = 1, jitter = .035, delay = 0;
    std::optional<double> referenceDistance, rolloff;
};

struct SourceAudioLoop {
    unsigned index, generation;
};

struct SourceAudioBudget {
    SourceAudioSynthesisBudget synthesis;
    SourceAudioDeviceBudget device;
};

// u_/1 playback rules and bus graph, entirely owned by native game state.
class SourceAudio final {
public:
    SourceAudio(SourceAudioBudget, SourceRandom);
    bool preloadNext();

    bool ready() const { return prepared_ == bank_.size(); }

    double loadingProgress() const;

    void resume() { device_.resume(); }

    void visibility(bool value) { device_.visibility(value); }

    void setVolume(double);

    void setPaused(bool value) { paused_ = value; }

    void setIntensity(double);
    void phase(MissionPhase);
    void update(double, const PlayerCameraState&, std::span<const GroundInterior>, core::Vec3 up);
    bool play(std::string_view, const SourceSoundRequest& request = {});
    SourceAudioLoop loop(std::string_view,
        core::Vec3,
        double gain,
        double pitch = 1,
        bool spatial = true,
        bool hrtf = false,
        double fade = 6,
        std::optional<SourceSoundBus> bus = {});
    void loop(SourceAudioLoop, core::Vec3, double gain, double pitch);
    void stop(SourceAudioLoop, double fade = .18);
    void resetRelays(std::span<const MissionObjective>);
    void objectiveDone(unsigned);
    void allObjectivesDone();
    void extraction();
    void weaponFire();
    void weaponReload(ReloadPhase);
    void impact(const CombatImpact&);
    void playerEvent(const PlayerEvent&);
    void enemyEvent(const EnemyEvent&);
    void shell(core::Vec3, std::string_view surface);
    void explosion(core::Vec3, double);
    void thunder(double);

private:
    struct Bank {
        const SourceSoundDefinition* definition;
        unsigned variant, buffer = 0;
        double duration = 0;
        bool ready = false;
    };

    struct Voice {
        unsigned gain = 0, pan = 0;
        int sound = -1;
        double start = 0, end = 0;
        unsigned priority = 0;
        bool spatial = false;
    };

    struct Loop {
        unsigned gainNode = 0, pan = 0, generation = 0;
        int sound = -1;
        bool active = false, spatial = false, hrtf = false;
        core::Vec3 position;
        double target = 0, current = 0, pitchTarget = 1, pitchCurrent = 1, virtualTarget = 1,
               virtualCurrent = 1, fade = 6, retireAt = 0;
    };

    struct EnemyLoop {
        const EnemyActor* actor = nullptr;
        std::optional<SourceAudioLoop> loop;
    };

    struct Music {
        unsigned node = 0;
        double current = 0;
    };

    unsigned sound(std::string_view) const;
    Bank& bank(unsigned sound, unsigned variant);
    unsigned gain(double);
    void parameter(unsigned,
        double,
        SourceAudioAutomation = SourceAudioAutomation::Immediate,
        double time = 0,
        double constant = 0);
    Loop& resolve(SourceAudioLoop);
    void tail(double);
    void ambience(double, double);
    void startBackground();
    void startMusic();
    void updateLoops(double);
    void updateMusic(double);
    SourceAudioDevice device_;
    SourceAudioSynthesizer synth_;
    SourceRandom random_;
    core::pmr::Vector<Bank> bank_{&core::defaultCpuMemoryResource()};
    std::array<unsigned, 57> base_{};
    std::array<unsigned, 57> variants_{};
    std::size_t prepared_ = 0;
    std::array<Voice, 45> voices_;
    std::array<Loop, 32> loops_;
    std::array<EnemyLoop, 18> enemyLoops_;
    std::array<std::optional<SourceAudioLoop>, 3> relays_;
    std::array<SourceAudioLoop, 4> ambient_{};
    std::array<Music, 5> music_;
    std::array<unsigned, 5> buses_{};
    unsigned master_, compressor_, shaper_, output_, lowpass_, worldFade_, musicDuck_, exterior_,
        interior_, exteriorConvolver_, interiorConvolver_;
    MissionPhase phase_ = MissionPhase::Title;
    core::Vec3 eye_{};
    bool paused_ = false, background_ = false, musicStarted_ = false;
    double interiorMix_ = 0, ambientLevel_ = 0, worldLevel_ = 1, volume_ = .9, intensity_ = 0,
           intensityTarget_ = 0, activity_ = 0, duck_ = 1, muffle_ = 0;
    double lastShot_ = -9, lastTail_ = -9, lastImpact_ = -9, lastRicochet_ = -9, lastWhiz_ = -9,
           lastShell_ = -9, lastRing_ = -9, lastAlert_ = -9, lastComplete_ = -9;
    unsigned shotVariant_ = 0;
    double wind_ = .4, windTarget_ = .4, windTime_ = 2, virtualTime_ = 0;
    std::array<double, 4> ambienceTime_{};
};
} // namespace arp::jimao::native
