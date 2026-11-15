#include "source_game.h"

#include "core/io/file_io.h"
#include "source_road_marks.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
// JimaoNativeAdmission/1 is an explicit game-local Prototype profile. These
// ceilings reject oversized content; none changes a recipe's output quality.
constexpr GeometryBudget geometryBudget{2000000, 12000000};
constexpr CanvasBudget canvasBudget{4096ull * 4096, 2000000, 2000000};
constexpr SourceLabelBudget labelBudget{4096, 16384};
constexpr std::size_t catalogBytes = 8 * 1024 * 1024;

core::pmr::String read(const char* path)
{
    auto result = core::readTextFile(path, catalogBytes);
    if (!result.success)
        throw core::DiagnosticError(result.diagnostics);
    return std::move(result.text);
}

SceneBuildBudget sceneBudget()
{
    return {4096,
        8192,
        32768,
        16000000,
        512ull * 1024 * 1024,
        canvasBudget,
        labelBudget,
        4000000,
        true};
}

physics::PhysicsWorldConfig physicsConfig()
{
    physics::PhysicsWorldConfig c;
    c.maxBodies = 4096;
    c.maxBodyPairs = 65536;
    c.maxContactConstraints = 16384;
    c.collisionSteps = c.integrationSubSteps = 1;
    c.gravity = {0, -21, 0};
    return c;
}

core::Vec3 linear(std::uint32_t rgb)
{
    const auto c = SourceMaterialFactory::linearColor(rgb);
    return {float(c[0]), float(c[1]), float(c[2])};
}

void require(bool value, const char* id)
{
    if (!value)
        throw core::DiagnosticError(id);
}
} // namespace

SourceGame::SourceGame(unsigned width, unsigned height)
    : scene_(1024, sceneBudget()), physics_(physicsConfig(), PlayerLocomotion::capsuleProfile()),
      level_(
          read("/assets/level-recipes.yaml"), {catalogBytes, 16384, 4096, 32768, geometryBudget}),
      frame_({-41, -.2f, -33}, {37, 32, 31}, {-41, -3, -64}, {72, 36, 34}),
      mask_{GroundImageSemantic::Mask, 0, false}
{
    require(width && height, "JIMAO-GAME-EXTENT");
    frameInput_.width = width;
    frameInput_.height = height;
    SourceBrowserUI::boot("正在布置集装箱", .34);
    level_.assemble(scene_, physics_, random_.fork());
    scene_.compactStatic();
    SourceBrowserUI::boot("正在架设起重机", .5);
    backdrop_ = core::makeUnique<SourceBackdrop>(read("/assets/backdrop-recipes.yaml"),
        SourceBackdropBudget{
            catalogBytes, 16384, 32768, 4096, 256, geometryBudget, canvasBudget, labelBudget},
        scene_,
        physics_);
    scene_.compactStatic();
    SourceBrowserUI::boot("正在生成港区地面", .58);
    SourceGroundFactory groundFactory({1024 * 1024, 16 * 1024 * 1024});
    SourceGeometryFactory geometry(geometryBudget);
    mask_ = groundFactory.mask(1024);
    ground_ = core::makeUnique<SourceGroundSampler>(
        mask_, level_.interiors().data(), level_.interiors().size());
    BrowserSourceCanvas canvas(1024, canvasBudget);
    SourceRoadMarks::paint(canvas);
    GroundImage marks{GroundImageSemantic::RoadMarks, 1024, false, canvas.pixels()};
    const auto maskTexture =
        scene_.addApron(geometry, mask_, std::move(marks), groundFactory.detail(1024));
    scene_.addSea(geometry, groundFactory.detail(1024));
    scene_.addQuaySkirt(geometry);
    navigation_ = core::makeUnique<SourceNavigation>(physics_);
    navigation_->build();
    level_.prepareNavigation(*navigation_);
    SourceBrowserUI::boot("正在加载弹道与烟雾", .66);
    effects_ = core::makeUnique<SourceEffects>(scene_,
        physics_,
        *ground_,
        static_cast<SourceEffectServices&>(*this),
        static_cast<SourceShellSink&>(*this),
        random_.fork(),
        SourceEffectsBudget{
            1400, 3200, 48, 256, 60, 160, 24, 512 * 512, geometryBudget, canvasBudget});
    weather_ = core::makeUnique<SourceWeather>(scene_,
        random_,
        1.,
        maskTexture,
        SourceWeatherBudget{9260, 900},
        static_cast<SourceThunderSink&>(*this));
    audio_ = core::makeUnique<SourceAudio>(
        SourceAudioBudget{{1048576, 8388608, 2097152}, {256, 512, 82, 256, 32ull * 1024 * 1024}},
        random_.fork());
    player_ = core::makeUnique<SourcePlayer>(physics_,
        static_cast<PlayerSurfaceResolver&>(*this),
        static_cast<PlayerEventSink&>(*this),
        PlayerCorpsePolicy::EngineRoundedCorpseV1);
    player_->reset(level_.mission().playerStart, level_.mission().playerYaw);
    weapon_ = core::makeUnique<SourceWeapon>(
        *player_, static_cast<WeaponServices&>(*this), random_.fork());
    SourceBrowserUI::boot("正在检查几猫制式步枪", .74);
    const SourceWeaponGeometry weaponGeometry(
        read("/assets/weapon-recipes.yaml"), {catalogBytes, 32768, 2000000, geometryBudget});
    viewModel_ =
        core::makeUnique<SourceViewModel>(scene_, weaponGeometry, geometryBudget, canvasBudget);
    SourceBrowserUI::boot("正在启动港区主控", .82);
    const auto rigYaml = read("/assets/rig-recipes.yaml");
    const SourceRigBudget rigBudget{catalogBytes, 256, 32768, 2000000, geometryBudget};
    gullRig_ = core::makeUnique<SourceRigDefinition>(rigYaml, "gull", rigBudget);
    houndRig_ = core::makeUnique<SourceRigDefinition>(rigYaml, "hound", rigBudget);
    enemies_ = core::makeUnique<SourceEnemies>(physics_,
        *navigation_,
        level_,
        *player_,
        static_cast<EnemyServices&>(*this),
        *gullRig_,
        *houndRig_,
        scene_,
        geometryBudget,
        SourceRandom(9001));
    combat_ = core::makeUnique<SourceCombat>(
        physics_, *player_, *enemies_, static_cast<CombatEventSink&>(*this));
    ui_ = core::makeUnique<SourceBrowserUI>(read("/assets/native-ui.arpui"),
        SourceUIBudget{catalogBytes, 4096, 16},
        input_,
        static_cast<SourceMenuServices&>(*this));
    browserInput_ =
        core::makeUnique<SourceBrowserInput>(input_, static_cast<SourceInputGestureSink&>(*this));
    mission_ = core::makeUnique<SourceMission>(level_.mission(),
        *player_,
        *weapon_,
        *combat_,
        *enemies_,
        physics_,
        *navigation_,
        static_cast<MissionPresentation&>(*this),
        random_.fork());
    environment();
    resize(width, height);
    camera();
    viewModel_->update(weapon_->animation(), player_->camera(), false);
    weather_->update(0, frameInput_.worldFov, height, level_.interiors(), level_.skylights());
    frame_.update(scene_.data(), frameInput_);
    reflection_->update(scene_.data(), frameInput_);
    lighting();
    scene_.data().updateShadowEveryFrame = true;
    scene_.freeze();
}
#ifdef ARP_JIMAO_TEST_HOOKS
void SourceGame::smoke(unsigned action, double x, double y, double z)
{
    require(running_, "JIMAO-SMOKE-NOT-READY");
    switch (action) {
    case 0:
        start(true);
        break;
    case 1:
        player_->reset({float(x), float(y), float(z)}, 0);
        player_->setInvulnerable(true);
        break;
    case 2:
        player_->setInvulnerable(false);
        player_->damage(200);
        break;
    case 3:
        mission_->debugCut();
        break;
    default:
        throw core::DiagnosticError("JIMAO-SMOKE-ACTION");
    }
}
#endif
void SourceGame::environment()
{
    const EnvironmentBudget budget{11 * sizeof(EnvironmentLod), 20};
    const SourceEnvironmentPlan exterior(256, budget),
        interior(128, budget, core::Vec3{-2, 2.4f, 3});
    const auto copy = [](SceneEnvironment& to, const SourceEnvironmentPlan& from) {
        to.geometry.assign(from.geometries().begin(), from.geometries().end());
        to.passes.assign(from.passes().begin(), from.passes().end());
        to.cameras.assign(from.cameras().begin(), from.cameras().end());
    };
    copy(scene_.data().exterior, exterior);
    copy(scene_.data().interior, interior);
    require(!level_.interiors().empty(), "JIMAO-GAME-INTERIOR-METADATA");
    frameInput_.interiorMin = level_.interiors()[0].minimum;
    frameInput_.interiorMax = level_.interiors()[0].maximum;
}

bool SourceGame::preloadAudio()
{
    const bool done = audio_->preloadNext();
    SourceBrowserUI::boot("正在合成港区声音", .84 + audio_->loadingProgress() * .08);
    return done;
}

void SourceGame::ready()
{
    require(!running_ && audio_->ready(), "JIMAO-GAME-BOOT-ORDER");
    audio_->resetRelays(level_.mission().objectives);
    running_ = true;
    SourceBrowserUI::boot("准备就绪", 1, true);
}

void SourceGame::start(bool skip)
{
    require(running_, "JIMAO-GAME-NOT-READY");
    inputGesture();
    pointerLock(true);
    mission_->start(skip);
}

void SourceGame::delta(double value)
{
    require(std::isfinite(value) && value > 0, "JIMAO-GAME-DELTA");
    delta_ = std::min(value, .05);
}

void SourceGame::resize(unsigned width, unsigned height)
{
    require(width && height && std::uint64_t(width) * height <= 4096ull * 4096,
        "JIMAO-GAME-RESIZE-BUDGET");
    frameInput_.width = width;
    frameInput_.height = height;
    reflection_ = core::makeUnique<SourceReflectionPlan>(
        width, height, reflectionQuality_, ReflectionBudget{4096ull * 4096});
    scene_.data().reflectionExtent = reflection_->extent();
    ++renderRevision_;
}

void SourceGame::camera()
{
    const auto phase = mission_->phase();
    const auto& player = player_->camera();
    if (phase == MissionPhase::Title) {
        const auto& c = mission_->cinematicCamera();
        frameInput_.eye = c.eye;
        frameInput_.focus = c.focus;
        frameInput_.worldFov = float(c.fieldOfView);
        const auto forward = core::normalize(c.focus - c.eye);
        frameInput_.up = core::rotate(core::Quat::fromAxisAngle(forward, float(c.roll)), {0, 1, 0});
    } else {
        frameInput_.eye = player.eye;
        frameInput_.focus = player.eye + player.forward;
        frameInput_.up = core::rotate(player.rotation, {0, 1, 0});
        frameInput_.worldFov = float(player.fieldOfView);
    }
    frameInput_.time = float(time_);
    frameInput_.dt = float(delta_);
    frameInput_.fade = float(mission_->post().fade);
    frameInput_.damage = float(player.damage);
    frameInput_.lowHealth = float(player.lowHealth);
    frameInput_.ads = float(player.ads);
    const double t = thunderTime_;
    frameInput_.flash =
        float(t < .9 ? std::max(0.,
                           thunderPower_ * std::exp(-t * 5)
                               * (.55 + .45 * std::sin(t * 47) * std::sin(t * 13 + 1)) * .35)
                     : 0);
}

void SourceGame::step()
{
    require(running_, "JIMAO-GAME-NOT-READY");
    const auto dt = delta_;
    time_ += dt;
    thunderTime_ += dt;
    browserInput_->update(dt);
    const bool simulate =
        mission_->update(
            {input_.down(InputAction::Interact), input_.pressed(InputAction::Pause)}, float(dt))
        && mission_->phase() != MissionPhase::Title && mission_->phase() != MissionPhase::Paused;
    if (simulate) {
        player_->update(input_.playerInput(weapon_->ads()), float(dt));
        weapon_->update(input_.weaponInput(), float(dt), frameInput_.viewFov);
        enemies_->update(dt);
        physics_.step(float(dt));
    }
    const auto& eye = player_->camera().eye;
    const auto& room = level_.interiors()[0];
    const bool indoor = eye.x > room.minimum.x && eye.x < room.maximum.x && eye.z > room.minimum.z
        && eye.z < room.maximum.z && eye.y < room.maximum.y;
    wetness_ += ((indoor ? .3 : 1) - wetness_) * std::min(1., dt * (indoor ? .25 : .6));
    weapon_->setWetness(wetness_);
    camera();
    const bool paused = mission_->phase() == MissionPhase::Paused;
    if (!paused) {
        effects_->update(dt, frameInput_.eye, frameInput_.worldFov, frameInput_.height);
        weather_->update(
            dt, frameInput_.worldFov, frameInput_.height, level_.interiors(), level_.skylights());
        level_.update(scene_, dt);
        backdrop_->update(dt);
    }
    viewModel_->update(
        weapon_->animation(), player_->camera(), mission_->phase() != MissionPhase::Title);
    for (const auto& bucket : scene_.data().buckets) {
        auto& m = scene_.data().materials[bucket.material];
        if (m.effect)
            continue;
        const unsigned mode = unsigned(m.payload[20]);
        if (bucket.view) {
            if (mode >= 4 && mode <= 6)
                m.payload[25] = float(wetness_);
            else if (mode == 0)
                m.payload[24] = float(wetness_);
        } else if (mode == 2)
            m.payload[25] = float(weather_->rainLevel());
    }
    auto listener = player_->camera();
    listener.eye = frameInput_.eye;
    listener.forward = core::normalize(frameInput_.focus - frameInput_.eye);
    audio_->update(dt, listener, level_.interiors(), frameInput_.up);
    ui_->update(dt, *player_, *weapon_, frameInput_);
    updateLights(dt);
    frame_.update(scene_.data(), frameInput_);
    lighting();
    scene_.data().post[71] = float(mission_->post().saturation);
    reflection_->update(scene_.data(), frameInput_, reflectionQuality_ > 0);
    input_.endFrame();
}

void SourceGame::lighting()
{
    auto& out = scene_.data().lighting;
    for (unsigned i = 0; i < lights_.size(); ++i) {
        const auto& l = lights_[i];
        const unsigned at = 4 + i * 8;
        out[at] = l.position.x;
        out[at + 1] = l.position.y;
        out[at + 2] = l.position.z;
        out[at + 3] = float(l.range);
        out[at + 4] = float(l.color.x * l.intensity);
        out[at + 5] = float(l.color.y * l.intensity);
        out[at + 6] = float(l.color.z * l.intensity);
        out[at + 7] = 2;
    }
}

void SourceGame::updateLights(double dt)
{
    for (auto& l : lights_)
        if (l.active && !l.persistent) {
            l.ttl -= dt;
            if (l.ttl <= 0) {
                l.active = false;
                l.intensity = 0;
            } else
                l.intensity = l.peak * l.ttl / l.duration;
        }
}

void SourceGame::flash(core::Vec3 p, std::uint32_t rgb, double intensity, double range, double life)
{
    require(std::isfinite(intensity) && intensity >= 0 && std::isfinite(range) && range > 0
            && std::isfinite(life) && life > 0,
        "JIMAO-GAME-LIGHT-REQUEST");
    Light* slot = nullptr;
    for (auto& l : lights_)
        if (!l.active) {
            slot = &l;
            break;
        }
    if (!slot)
        for (auto& l : lights_)
            if (!l.persistent && (!slot || l.ttl < slot->ttl))
                slot = &l;
    if (!slot)
        return;
    *slot = {true, false, p, linear(rgb), range, intensity, life, life, intensity};
}

std::optional<unsigned> SourceGame::acquireFireLight(core::Vec3 p, std::uint32_t rgb, double range)
{
    for (unsigned i = 0; i < lights_.size(); ++i)
        if (!lights_[i].active) {
            lights_[i] = {true, true, p, linear(rgb), range};
            return i;
        }
    return {};
}

void SourceGame::fireLight(unsigned i, double value)
{
    require(i < lights_.size() && lights_[i].active && lights_[i].persistent && std::isfinite(value)
            && value >= 0,
        "JIMAO-GAME-LIGHT-HANDLE");
    lights_[i].intensity = value;
}

void SourceGame::releaseFireLight(unsigned i)
{
    require(i < lights_.size() && lights_[i].active && lights_[i].persistent,
        "JIMAO-GAME-LIGHT-HANDLE");
    lights_[i] = {};
}

void SourceGame::flashLight(
    core::Vec3 p, std::uint32_t rgb, double intensity, double range, double life)
{
    flash(p, rgb, intensity, range, life);
}

void SourceGame::explosion(core::Vec3 p, double size)
{
    player_->explosion(p, size);
    enemies_->explosion(p);
    audio_->explosion(p, size);
}

void SourceGame::shellBounce(core::Vec3 p, std::string_view surface)
{
    audio_->shell(p, surface);
}

void SourceGame::thunder(double intensity)
{
    thunderTime_ = 0;
    thunderPower_ = intensity;
    audio_->thunder(intensity);
}

void SourceGame::onPlayerEvent(const PlayerEvent& e)
{
    audio_->playerEvent(e);
    switch (e.kind) {
    case PlayerEventKind::Hit:
        if (e.fromPosition)
            ui_->damage(*e.fromPosition);
        mission_->notifyPlayerHit();
        break;
    case PlayerEventKind::Dead:
        mission_->notifyPlayerDead();
        break;
    case PlayerEventKind::Step:
        effects_->step(e.position, e.surface, e.sprint);
        break;
    case PlayerEventKind::Land:
        effects_->land(e.position, e.surface, e.amount);
        break;
    case PlayerEventKind::Rescued:
        mission_->notifyPlayerRescued();
        break;
    case PlayerEventKind::Jump:
        break;
    }
}

std::optional<core::Vec3> SourceGame::playerShot(
    core::Vec3 p, core::Vec3 d, double damage, double range)
{
    const auto hit = combat_->playerShot(p, d, damage, range);
    return hit ? std::optional<core::Vec3>{hit->point} : std::nullopt;
}

void SourceGame::tracer(core::Vec3 a, core::Vec3 b)
{
    effects_->tracer(a, b);
}

void SourceGame::shell(core::Vec3 p, core::Vec3 velocity)
{
    effects_->shell(p, velocity);
}

void SourceGame::fired(const WeaponFire& fire)
{
    effects_->muzzleFlash(fire.muzzle, fire.direction);
    enemies_->weaponFired(fire.origin);
    audio_->weaponFire();
}

void SourceGame::reload(ReloadPhase phase, bool)
{
    audio_->weaponReload(phase);
}

void SourceGame::dry()
{
    audio_->play("rifle_dry");
}

void SourceGame::smoke(
    core::Vec3 p, double size, double life, double rise, unsigned count, double alpha)
{
    SourceSmokeOptions o;
    o.size = size;
    o.life = life;
    o.rise = rise;
    o.count = count;
    o.alpha = alpha;
    effects_->smoke(p, o);
}

bool SourceGame::enemyShot(core::Vec3 p, core::Vec3 d, double damage, double range)
{
    return combat_->enemyShot(p, d, damage, range);
}

void SourceGame::explode(core::Vec3 p, double radius, double damage)
{
    combat_->explode(p, radius, damage);
}

void SourceGame::impact(const WorldHit& hit, core::Vec3 direction)
{
    effects_->impact(hit.position, hit.normal, hit.surface, direction);
}

void SourceGame::searchLight(core::Vec3 p, double intensity)
{
    require(std::isfinite(intensity) && intensity >= 0, "JIMAO-GAME-SEARCH-LIGHT");
    searchPosition_ = p;
    searchIntensity_ = intensity;
    if (!searchLightSlot_) {
        for (unsigned i = 0; i < lights_.size(); ++i)
            if (!lights_[i].active) {
                searchLightSlot_ = i;
                lights_[i] = {true, true, p, {1, .9f, .75f}, 9};
                break;
            }
    }
    if (searchLightSlot_) {
        auto& light = lights_[*searchLightSlot_];
        light.position = p;
        light.intensity = intensity;
    }
}

void SourceGame::impact(const CombatImpact& hit)
{
    effects_->impact(hit.point, hit.normal, hit.surface, hit.direction, hit.enemy != nullptr);
    audio_->impact(hit);
}

void SourceGame::playerHitEnemy(EnemyActor&, std::string_view, bool killed, bool weak)
{
    ui_->hit(killed, weak);
}

void SourceGame::event(const EnemyEvent& e)
{
    audio_->enemyEvent(e);
    switch (e.kind) {
    case EnemyEventKind::Alert:
        mission_->notifyEnemyAlert();
        break;
    case EnemyEventKind::Killed:
        combat_->enemyKilled();
        ui_->killed(e.actor->kind());
        break;
    case EnemyEventKind::Sparks:
        effects_->sparks(e.position, e.direction, unsigned(e.amount));
        break;
    case EnemyEventKind::Debris:
        effects_->debris(e.position, {0, 1, 0}, unsigned(e.amount));
        break;
    case EnemyEventKind::Smoke: {
        SourceSmokeOptions o;
        o.size = e.size;
        o.life = e.life;
        o.rise = e.rise;
        if (e.color)
            o.color = linear(e.color);
        effects_->smoke(e.position, o);
        break;
    }
    case EnemyEventKind::Dust:
        effects_->dust(e.position, e.direction);
        break;
    case EnemyEventKind::Explosion:
        effects_->explosion(e.position, e.amount);
        break;
    case EnemyEventKind::Tracer:
        effects_->tracer(e.position, e.direction, linear(e.color), 16, e.amount, e.size);
        break;
    case EnemyEventKind::Flash:
        effects_->muzzleFlash(e.position, e.direction, e.amount);
        break;
    case EnemyEventKind::Spawn:
    case EnemyEventKind::Hit:
    case EnemyEventKind::Telegraph:
    case EnemyEventKind::Fire:
    case EnemyEventKind::Melee:
    case EnemyEventKind::Step:
    case EnemyEventKind::Loop:
        break;
    }
}

void SourceGame::reset()
{
    effects_->clear();
    level_.resetRelays(scene_);
    ui_->reset();
    audio_->resetRelays(level_.mission().objectives);
}

void SourceGame::phaseChanged(MissionPhase current, MissionPhase)
{
    audio_->phase(current);
}

void SourceGame::menu(MissionMenu value)
{
    ui_->menu(value);
}

bool SourceGame::closeSettingsPanel()
{
    return ui_->closePanel();
}

void SourceGame::gameplayInput(bool value)
{
    input_.setGameplay(value);
}

void SourceGame::pointerLock(bool value)
{
    browserInput_->pointerLock(value);
}

void SourceGame::audioPaused(bool value)
{
    audio_->setPaused(value);
}

void SourceGame::audioIntensity(double value)
{
    audio_->setIntensity(value);
}

void SourceGame::hud(bool value)
{
    ui_->show(value);
}

void SourceGame::locationCard(bool value)
{
    ui_->location(value);
}

void SourceGame::objective(std::string_view value)
{
    ui_->objective(value);
}

void SourceGame::relays(unsigned cut, unsigned total)
{
    ui_->relays(cut, total);
}

void SourceGame::prompt(std::optional<std::string_view> name, double value)
{
    ui_->prompt(name, value);
}

void SourceGame::markers(std::span<const MissionMarker> values)
{
    ui_->markers(values);
}

void SourceGame::radio(std::string_view value, double time)
{
    ui_->radio(value, time);
}

void SourceGame::clearRadio()
{
    ui_->clearRadio();
}

void SourceGame::message(std::string_view value, double time)
{
    ui_->message(value, time);
}

void SourceGame::warning(std::string_view value, double time)
{
    ui_->warning(value, time);
}

void SourceGame::relayState(std::size_t index, RelayState value)
{
    level_.relayState(index, value);
}

void SourceGame::objectiveProgress(std::string_view id, double progress)
{
    require(
        std::isfinite(progress) && progress >= 0 && progress <= 1, "JIMAO-GAME-OBJECTIVE-PROGRESS");
    for (const auto& objective : level_.mission().objectives)
        if (objective.id == id)
            return;
    throw core::DiagnosticError("JIMAO-GAME-OBJECTIVE-ID");
}

void SourceGame::objectiveDone(std::string_view id, unsigned, unsigned)
{
    const auto& values = level_.mission().objectives;
    for (unsigned i = 0; i < values.size(); ++i)
        if (values[i].id == id) {
            audio_->objectiveDone(i);
            return;
        }
    throw core::DiagnosticError("JIMAO-GAME-OBJECTIVE-ID");
}

void SourceGame::allObjectivesDone()
{
    audio_->allObjectivesDone();
}

void SourceGame::extractionReached()
{
    audio_->extraction();
}

void SourceGame::dead(double time, unsigned cut, unsigned total)
{
    ui_->dead(time, cut, total);
}

void SourceGame::debrief(const MissionDebrief& value)
{
    ui_->debrief(value);
}

void SourceGame::menuAction(SourceMenuAction action)
{
    inputGesture();
    if (action == SourceMenuAction::Click) {
        audio_->play("ui_click");
        return;
    }
    if (action == SourceMenuAction::Hover) {
        audio_->play("ui_hover");
        return;
    }
    require(running_, "JIMAO-GAME-NOT-READY");
    switch (action) {
    case SourceMenuAction::Deploy:
        start();
        break;
    case SourceMenuAction::Resume:
        mission_->resume();
        break;
    case SourceMenuAction::Restart:
    case SourceMenuAction::Redeploy:
        pointerLock(true);
        mission_->start();
        break;
    case SourceMenuAction::Retry:
        mission_->retry();
        break;
    default:
        break;
    }
}

void SourceGame::settingsChanged(const SourceSettings& s)
{
    player_->setFieldOfView(s.fieldOfView);
    audio_->setVolume(s.volume);
    const bool low = s.quality == SourceQuality::Low, ultra = s.quality == SourceQuality::Ultra,
               high = ultra || s.quality == SourceQuality::High;
    frameInput_.ao = !low;
    frameInput_.motionBlur = high;
    frameInput_.volumeSteps = low ? 12 : ultra ? 40 : high ? 24 : 16;
    frameInput_.aoTaps = low ? 8 : ultra ? 16 : 12;
    frameInput_.shadowTaps = low ? 10 : 16;
    const unsigned shadow = high ? 4096 : 2048;
    const double reflection = low ? 0 : ultra ? 1 : .5;
    const bool changed = shadow != frameInput_.shadowSize || reflection != reflectionQuality_;
    frameInput_.shadowSize = shadow;
    reflectionQuality_ = reflection;
    if (changed)
        resize(frameInput_.width, frameInput_.height);
}

void SourceGame::inputGesture()
{
    audio_->resume();
}

void SourceGame::pointerLockChanged(bool value)
{
    if (mission_)
        mission_->notifyPointerLock(value);
}

std::string_view SourceGame::surfaceAt(core::Vec3 p, physics::PhysicsBodyHandle support) const
{
    if (p.y < .05f && ground_->isPuddle(p.x, p.z))
        return "water";
    const auto surface = physics_.surface(support);
    if (!surface.empty() && surface != "concrete")
        return surface;
    return level_.surfaceAt(p, support);
}
} // namespace arp::jimao::native
