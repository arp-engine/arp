#pragma once

#include "source_audio.h"
#include "source_backdrop.h"
#include "source_browser_input.h"
#include "source_browser_ui.h"
#include "source_effects.h"
#include "source_reflection.h"
#include "source_view_model.h"
#include "source_weather.h"

namespace arp::jimao::native {
// The only distributable game owner. Browser glue supplies platform events and
// DOM/WebAudio primitives; all game rules and procedural recipes live in C++.
class SourceGame final : public SourceScene,
                         private PlayerEventSink,
                         private WeaponServices,
                         private EnemyServices,
                         private CombatEventSink,
                         private MissionPresentation,
                         private SourceEffectServices,
                         private SourceShellSink,
                         private SourceThunderSink,
                         private SourceMenuServices,
                         private SourceInputGestureSink,
                         private PlayerSurfaceResolver {
public:
    SourceGame(unsigned width, unsigned height);
    bool preloadAudio();
    void ready();
    void delta(double);
    void resize(unsigned width, unsigned height);

    const SourceSceneData& data() const override { return scene_.data(); }

    void step() override;

    std::uint64_t renderRevision() const { return renderRevision_; }

    MissionPhase phase() const { return mission_->phase(); }

    const SourcePlayer& player() const { return *player_; }

    const SourceWeapon& weapon() const { return *weapon_; }

    const SourceMission& mission() const { return *mission_; }

    void start(bool skipIntro = false);
#ifdef ARP_JIMAO_TEST_HOOKS
    void smoke(unsigned action, double x, double y, double z);
#endif
private:
    struct Light {
        bool active = false, persistent = false;
        core::Vec3 position, color;
        double range = 12, intensity = 0, ttl = 0, duration = 0, peak = 0;
    };

    void camera();
    void lighting();
    void updateLights(double);
    void environment();
    void onPlayerEvent(const PlayerEvent&) override;
    std::optional<core::Vec3> playerShot(core::Vec3, core::Vec3, double, double) override;
    void tracer(core::Vec3, core::Vec3) override;
    void shell(core::Vec3, core::Vec3) override;
    void flashLight(core::Vec3, std::uint32_t, double, double, double) override;
    void fired(const WeaponFire&) override;
    void reload(ReloadPhase, bool) override;
    void dry() override;
    void smoke(core::Vec3, double, double, double, unsigned, double) override;
    void event(const EnemyEvent&) override;
    bool enemyShot(core::Vec3, core::Vec3, double, double) override;
    void explode(core::Vec3, double, double) override;
    void impact(const WorldHit&, core::Vec3) override;
    void searchLight(core::Vec3, double) override;
    void impact(const CombatImpact&) override;
    void playerHitEnemy(EnemyActor&, std::string_view, bool, bool) override;
    void reset() override;
    void phaseChanged(MissionPhase, MissionPhase) override;
    void menu(MissionMenu) override;
    bool closeSettingsPanel() override;
    void gameplayInput(bool) override;
    void pointerLock(bool) override;
    void audioPaused(bool) override;
    void audioIntensity(double) override;
    void hud(bool) override;
    void locationCard(bool) override;
    void objective(std::string_view) override;
    void relays(unsigned, unsigned) override;
    void prompt(std::optional<std::string_view>, double) override;
    void markers(std::span<const MissionMarker>) override;
    void radio(std::string_view, double) override;
    void clearRadio() override;
    void message(std::string_view, double) override;
    void warning(std::string_view, double) override;
    void relayState(std::size_t, RelayState) override;
    void objectiveProgress(std::string_view, double) override;
    void objectiveDone(std::string_view, unsigned, unsigned) override;
    void allObjectivesDone() override;
    void extractionReached() override;
    void dead(double, unsigned, unsigned) override;
    void debrief(const MissionDebrief&) override;
    void flash(core::Vec3, std::uint32_t, double, double, double) override;
    void explosion(core::Vec3, double) override;
    std::optional<unsigned> acquireFireLight(core::Vec3, std::uint32_t, double) override;
    void fireLight(unsigned, double) override;
    void releaseFireLight(unsigned) override;
    void shellBounce(core::Vec3, std::string_view) override;
    void thunder(double) override;
    void menuAction(SourceMenuAction) override;
    void settingsChanged(const SourceSettings&) override;
    void inputGesture() override;
    void pointerLockChanged(bool) override;
    std::string_view surfaceAt(core::Vec3, physics::PhysicsBodyHandle) const override;

    SourceRandom random_{4207};
    SourceSceneBuilder scene_;
    EnginePhysics physics_;
    SourceLevelCatalog level_;
    SourceFrameBuilder frame_;
    SourceFrameInput frameInput_;
    SourceInput input_;
    core::UniquePtr<SourceBackdrop> backdrop_;
    core::UniquePtr<SourceNavigation> navigation_;
    GroundImage mask_;
    core::UniquePtr<SourceGroundSampler> ground_;
    core::UniquePtr<SourceEffects> effects_;
    core::UniquePtr<SourceWeather> weather_;
    core::UniquePtr<SourceAudio> audio_;
    core::UniquePtr<SourcePlayer> player_;
    core::UniquePtr<SourceWeapon> weapon_;
    core::UniquePtr<SourceRigDefinition> gullRig_, houndRig_;
    core::UniquePtr<SourceEnemies> enemies_;
    core::UniquePtr<SourceCombat> combat_;
    core::UniquePtr<SourceViewModel> viewModel_;
    core::UniquePtr<SourceBrowserUI> ui_;
    core::UniquePtr<SourceBrowserInput> browserInput_;
    core::UniquePtr<SourceMission> mission_;
    core::UniquePtr<SourceReflectionPlan> reflection_;
    std::array<Light, 6> lights_{};
    std::optional<unsigned> searchLightSlot_;
    core::Vec3 searchPosition_{};
    double searchIntensity_ = 0, delta_ = 1. / 60, time_ = 0, wetness_ = 1, thunderTime_ = 99,
           thunderPower_ = 0;
    double reflectionQuality_ = .5;
    std::uint64_t renderRevision_ = 0;
    bool running_ = false;
};
} // namespace arp::jimao::native
