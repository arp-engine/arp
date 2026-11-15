#include "source_mission.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr std::string_view
    intro = "几猫队员，这里是指挥中心。港区主控已封锁泊位。切断堆场、仓库、码头的三处中继。",
    contact = "你已被发现！空中有机械飞鸥，地面有机械猎犬。消灭它们。",
    all = "三处中继全部断开！撤离艇在码头南端的舷梯旁，快撤！",
    low = "伤势严重！找掩体躲避，稍作恢复。", done = "几猫队员已登船，港区封锁解除。干得漂亮！";
constexpr std::string_view cutLines[] = {"第一处中继已断开。敌方已察觉，机械守卫正在赶来。",
    "第二处中继已断开。敌方正全力围攻，小心应对。"};

double damp(double a, double b, double rate, double dt)
{
    return b + (a - b) * std::exp(-rate * dt);
}

double smooth(double a, double b, double x)
{
    const double t = std::clamp((x - a) / (b - a), 0., 1.);
    return t * t * (3 - 2 * t);
}

bool finite(core::Vec3 p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

double horizontal(core::Vec3 a, core::Vec3 b)
{
    return std::hypot(double(a.x) - b.x, double(a.z) - b.z);
}
} // namespace

SourceMission::SourceMission(const MissionLevel& level,
    SourcePlayer& player,
    SourceWeapon& weapon,
    SourceCombat& combat,
    EnemyRoster& enemies,
    EnginePhysics& physics,
    const MissionNavigation& navigation,
    MissionPresentation& presentation,
    SourceRandom random,
    double saturation)
    : level_(level), player_(player), weapon_(weapon), combat_(combat), enemies_(enemies),
      physics_(physics), navigation_(navigation), presentation_(presentation), random_(random),
      baseSaturation_(saturation)
{
    if (level.objectives.size() != 3 || level.spawns.empty() || level.cinematic.size() < 2
        || !finite(level.playerStart) || !finite(level.extraction)
        || !std::isfinite(level.playerYaw) || !std::isfinite(level.extractionRadius)
        || level.extractionRadius <= 0 || !std::isfinite(saturation) || saturation < 0)
        throw core::DiagnosticError("JIMAO-MISSION-LEVEL-CONTRACT");
    for (std::size_t i = 0; i < level.objectives.size(); ++i) {
        const auto& objective = level.objectives[i];
        if (objective.id.empty() || objective.label.empty() || objective.shortName.empty()
            || !finite(objective.position))
            throw core::DiagnosticError("JIMAO-MISSION-OBJECTIVE-METADATA");
        for (std::size_t j = 0; j < i; ++j)
            if (level.objectives[j].id == objective.id)
                throw core::DiagnosticError("JIMAO-MISSION-OBJECTIVE-ID");
    }
    bool air = false, ground = false;
    for (const auto& spawn : level.spawns) {
        if (!finite(spawn.position))
            throw core::DiagnosticError("JIMAO-MISSION-SPAWN");
        if (spawn.kind == EnemyKind::Gull)
            air = true;
        else if (spawn.kind == EnemyKind::Hound)
            ground = true;
        else
            throw core::DiagnosticError("JIMAO-MISSION-SPAWN-KIND");
    }
    if (!air || !ground)
        throw core::DiagnosticError("JIMAO-MISSION-SPAWN-TYPE-METADATA");
    for (std::size_t i = 0; i < level.cinematic.size(); ++i) {
        const auto& n = level.cinematic[i];
        if (!finite(n.position) || !finite(n.look))
            throw core::DiagnosticError("JIMAO-MISSION-CINEMATIC");
        if (i)
            titleLength_ += core::length(n.position - level.cinematic[i - 1].position);
    }
    titleLength_ = std::max(titleLength_, 4.);
    relays_.resize(3);
    used_.resize(level.spawns.size());
    queue_.reserve(maximumQueued);
    markers_.reserve(4);
    post_.saturation = saturation;
    player_.setEnabled(false);
    weapon_.setVisible(false);
    presentation_.hud(false);
    presentation_.gameplayInput(false);
    presentation_.audioIntensity(.15);
    presentation_.menu(MissionMenu::Title);
    updateTitle(0);
}

void SourceMission::setPhase(MissionPhase next)
{
    if (next == phase_)
        return;
    const auto previous = phase_;
    phase_ = next;
    phaseTime_ = 0;
    presentation_.phaseChanged(next, previous);
}

void SourceMission::resetRun()
{
    enemies_.clear();
    combat_.reset();
    weapon_.reset();
    presentation_.reset();
    runTime_ = waveHot_ = alertTime_ = pursuitTime_ = extractHint_ = 0;
    cut_ = pursuitLeft_ = 0;
    allCut_ = contactSaid_ = lowSaid_ = false;
    queue_.clear();
    for (auto& use : used_)
        use.reset();
    for (std::size_t i = 0; i < relays_.size(); ++i) {
        relays_[i] = {};
        presentation_.relayState(i, RelayState::Live);
    }
    player_.reset(level_.playerStart, level_.playerYaw);
    post_.saturation = baseSaturation_;
    post_.flash = 0;
    refreshMarkers();
    presentation_.relays(0, 3);
    for (auto kind : {EnemyKind::Gull, EnemyKind::Hound})
        for (unsigned i = 0; i < (kind == EnemyKind::Gull ? 2u : 1u); ++i)
            if (!enemies_.spawn(
                    kind, chooseSpawn(kind, 32, level_.playerStart), EnemySpawnState::Patrol))
                throw core::DiagnosticError("JIMAO-MISSION-PATROL-SPAWN");
}

void SourceMission::start(bool skipIntro, bool quick, bool keepRetries)
{
    if (!keepRetries)
        retries_ = 0;
    menu_ = MissionMenu::None;
    presentation_.menu(menu_);
    presentation_.locationCard(false);
    presentation_.audioPaused(false);
    resetRun();
    weapon_.setVisible(true);
    lockObserved_ = false;
    if (skipIntro) {
        post_.fade = 0;
        beginPlaying();
        return;
    }
    introLength_ = quick ? 1.3 : 3.5;
    locationShown_ = introSaid_ = quick;
    player_.setEnabled(false);
    presentation_.gameplayInput(false);
    presentation_.hud(false);
    hudShown_ = false;
    post_.fade = 1;
    post_.intensity = .15;
    presentation_.audioIntensity(.15);
    setPhase(MissionPhase::Intro);
}

void SourceMission::retry()
{
    if (retries_ == std::numeric_limits<unsigned>::max())
        throw core::DiagnosticError("JIMAO-MISSION-RETRIES-OVERFLOW");
    ++retries_;
    presentation_.pointerLock(true);
    start(false, true, true);
}

void SourceMission::beginPlaying()
{
    player_.setEnabled(true);
    hudShown_ = true;
    presentation_.hud(true);
    presentation_.gameplayInput(true);
    refreshObjective();
    setPhase(MissionPhase::Playing);
}

void SourceMission::refreshObjective()
{
    const std::string_view text = allCut_ ? "前往撤离艇"
        : cut_ == 0                       ? "切断三处上行中继"
        : cut_ == 2                       ? "切断最后一处中继"
                                          : "切断剩余 2 处中继";
    presentation_.objective(text);
}

void SourceMission::refreshMarkers()
{
    markers_.clear();
    for (std::size_t i = 0; i < relays_.size(); ++i)
        if (!relays_[i].cut) {
            const auto& o = level_.objectives[i];
            markers_.push_back({o.id, o.shortName, o.label, o.position, false});
        }
    if (allCut_)
        markers_.push_back({"extract", "撤离", "撤离艇", level_.extraction, true});
    presentation_.markers(markers_);
}

void SourceMission::pause()
{
    if (phase_ != MissionPhase::Playing)
        return;
    presentation_.gameplayInput(false);
    presentation_.pointerLock(false);
    presentation_.audioPaused(true);
    presentation_.hud(false);
    hudShown_ = false;
    menu_ = MissionMenu::Paused;
    presentation_.menu(menu_);
    pauseDebounce_ = .35;
    setPhase(MissionPhase::Paused);
}

void SourceMission::resume()
{
    if (phase_ != MissionPhase::Paused)
        return;
    menu_ = MissionMenu::None;
    presentation_.menu(menu_);
    presentation_.audioPaused(false);
    presentation_.hud(true);
    hudShown_ = true;
    presentation_.gameplayInput(true);
    lockObserved_ = false;
    presentation_.pointerLock(true);
    setPhase(MissionPhase::Playing);
}

void SourceMission::notifyPointerLock(bool locked)
{
    if (locked) {
        lockObserved_ = true;
        return;
    }
    if (phase_ == MissionPhase::Playing && lockObserved_)
        pause();
    lockObserved_ = false;
}

core::Vec3 SourceMission::chooseSpawn(
    EnemyKind kind, double minimum, std::optional<core::Vec3> from)
{
    const auto playerPosition = player_.motion().capsule.feet,
               origin = from ? *from : playerPosition;
    std::optional<std::size_t> best;
    double bestScore = -1e9;
    for (std::size_t i = 0; i < level_.spawns.size(); ++i) {
        const auto& spawn = level_.spawns[i];
        if (spawn.kind != kind)
            continue;
        const double distance = horizontal(spawn.position, origin);
        double score = random_.next() * 1.5;
        score += distance >= minimum ? 2 + std::min(1., (distance - minimum) / 30) * .5
                                     : -(minimum - distance) / 4;
        if (!physics_.lineOfSight(
                spawn.position + core::Vec3{0, kind == EnemyKind::Gull ? 0.f : 1.f, 0},
                player_.camera().eye))
            score += 2.5;
        if (used_[i] && runTime_ - *used_[i] < 6)
            score -= 3;
        if (score > bestScore) {
            bestScore = score;
            best = i;
        }
    }
    if (!best)
        throw core::DiagnosticError("JIMAO-MISSION-NO-SPAWN-CANDIDATE");
    used_[*best] = runTime_;
    auto position = level_.spawns[*best].position;
    const double x = (random_.next() - .5) * 2.4, z = (random_.next() - .5) * 2.4;
    if (kind == EnemyKind::Gull || navigation_.walkable(position.x + x, position.z + z)) {
        position.x = float(position.x + x);
        position.z = float(position.z + z);
    }
    if (kind == EnemyKind::Gull && position.y < 2.5)
        position.y = float(6 + random_.next() * 3);
    return position;
}

void SourceMission::wave(unsigned waveIndex)
{
    constexpr std::array<std::array<unsigned, 2>, 3> waves = {{{3, 1}, {3, 2}, {4, 3}}};
    const auto counts = waves[std::min(waveIndex, 2u)];
    std::array<EnemyKind, 7> order;
    unsigned count = counts[0];
    for (unsigned i = 0; i < count; ++i)
        order[i] = EnemyKind::Gull;
    for (unsigned i = 0; i < counts[1]; ++i) {
        const unsigned at = std::min(count, 1 + i * 2);
        for (unsigned j = count; j > at; --j)
            order[j] = order[j - 1];
        order[at] = EnemyKind::Hound;
        ++count;
    }
    if (queue_.size() + count > maximumQueued)
        throw core::DiagnosticError("JIMAO-MISSION-QUEUE-BUDGET");
    double x = 0, z = 0;
    const auto player = player_.motion().capsule.feet;
    for (unsigned i = 0; i < count; ++i) {
        const auto position = chooseSpawn(order[i]);
        x += position.x - player.x;
        z += position.z - player.z;
        queue_.push_back({order[i], position, runTime_ + 1.6 + i * .85});
    }
    waveHot_ = 30;
    const double bearing = std::fmod(std::atan2(x, -z) * 180 / pi + 360, 360);
    constexpr std::string_view direction[] = {
        "北方", "东北方", "东方", "东南方", "南方", "西南方", "西方", "西北方"};
    presentation_.warning(direction[unsigned(std::floor(bearing / 45 + .5)) % 8], 3.4);
}

void SourceMission::updateQueue(double delta)
{
    const unsigned alive = enemies_.aliveCount();
    for (std::size_t i = 0; i < queue_.size(); ++i) {
        auto& spawn = queue_[i];
        if (runTime_ < spawn.at)
            continue;
        if (alive >= 9) {
            spawn.at = runTime_ + 1;
            continue;
        }
        if (!enemies_.spawn(spawn.kind,
                spawn.position,
                EnemySpawnState::Alert,
                player_.motion().capsule.feet)) {
            if (++spawn.tries >= 6)
                throw core::DiagnosticError("JIMAO-MISSION-SPAWN-RETRIES");
            spawn.at = runTime_ + 1.5;
            continue;
        }
        queue_.erase(queue_.begin() + i);
        enemies_.alert(player_.motion().capsule.feet, 60);
        break;
    }
    if (allCut_) {
        pursuitTime_ -= delta;
        if (pursuitTime_ <= 0 && pursuitLeft_ > 0 && queue_.empty() && alive < 4) {
            pursuitTime_ = 7;
            --pursuitLeft_;
            const auto kind = random_.next() < .6 ? EnemyKind::Gull : EnemyKind::Hound;
            queue_.push_back({kind, chooseSpawn(kind), runTime_ + .5});
        }
        if (pursuitTime_ <= 0) {
            pursuitTime_ = 4;
            enemies_.alert(player_.motion().capsule.feet, 90);
        }
    }
}

bool SourceMission::nearThreat(double radius) const
{
    const auto player = player_.motion().capsule.feet;
    for (std::size_t i = 0; i < enemies_.size(); ++i) {
        const auto& actor = enemies_.actor(i);
        if (actor.alive() && horizontal(actor.position(), player) < radius)
            return true;
    }
    return false;
}

std::optional<std::size_t> SourceMission::nearestRelay() const
{
    std::optional<std::size_t> best;
    double maximum = 2.2;
    const auto player = player_.motion().capsule.feet, forward = player_.camera().forward;
    for (std::size_t i = 0; i < relays_.size(); ++i) {
        if (relays_[i].cut)
            continue;
        const auto position = level_.objectives[i].position;
        const double x = position.x - player.x, z = position.z - player.z,
                     distance = std::hypot(x, z);
        if (distance > maximum || std::abs(position.y - player.y) > 2.5)
            continue;
        if (distance > .9
            && (x * forward.x + z * forward.z)
                    / (distance * std::max(.2, std::hypot(double(forward.x), double(forward.z))))
                < .45)
            continue;
        best = i;
        maximum = distance;
    }
    return best;
}

void SourceMission::interaction(bool held, double delta)
{
    const auto nearest = player_.alive() ? nearestRelay() : std::optional<std::size_t>{};
    for (std::size_t i = 0; i < relays_.size(); ++i) {
        auto& relay = relays_[i];
        if (relay.cut)
            continue;
        if (nearest && *nearest == i && held) {
            if (!relay.cutting) {
                relay.cutting = true;
                presentation_.relayState(i, RelayState::Cutting);
            }
            relay.progress += delta / 2.4;
            presentation_.objectiveProgress(level_.objectives[i].id, std::min(1., relay.progress));
            if (relay.progress >= 1)
                cut(i);
        } else if (relay.progress > 0) {
            relay.progress = std::max(0., relay.progress - delta * 1.6);
            if (relay.cutting) {
                relay.cutting = false;
                presentation_.relayState(i, RelayState::Live);
                presentation_.objectiveProgress(level_.objectives[i].id, 0);
            }
        }
    }
    if (nearest && !relays_[*nearest].cut)
        presentation_.prompt(
            level_.objectives[*nearest].shortName, std::clamp(relays_[*nearest].progress, 0., 1.));
    else
        presentation_.prompt({});
    const auto player = player_.motion().capsule.feet;
    const bool inside = horizontal(level_.extraction, player) < level_.extractionRadius
        && std::abs(level_.extraction.y - player.y) < 3.5;
    if (inside && allCut_ && player_.alive())
        complete();
    else if (inside && !allCut_ && extractHint_ <= 0) {
        extractHint_ = 8;
        presentation_.message("中继尚未断开，撤离艇无法在火力下接应", 3.5);
    }
    extractHint_ = std::max(0., extractHint_ - delta);
}

void SourceMission::cut(std::size_t index)
{
    auto& relay = relays_[index];
    if (relay.cut)
        return;
    relay.cut = true;
    relay.cutting = false;
    relay.progress = 1;
    ++cut_;
    presentation_.relayState(index, RelayState::Cut);
    presentation_.objectiveDone(level_.objectives[index].id, cut_, 3);
    presentation_.relays(cut_, 3);
    presentation_.prompt({});
    player_.addShake(.18);
    wave(cut_ - 1);
    if (cut_ >= 3) {
        allCut_ = true;
        pursuitLeft_ = 5;
        pursuitTime_ = 12;
        presentation_.allObjectivesDone();
        presentation_.radio(all, 4.5);
    } else
        presentation_.radio(cutLines[std::min(cut_ - 1, 1u)], 3.6);
    refreshObjective();
    refreshMarkers();
}

void SourceMission::debugCut()
{
    for (std::size_t i = 0; i < relays_.size(); ++i)
        if (!relays_[i].cut) {
            cut(i);
            return;
        }
}

void SourceMission::notifyEnemyAlert()
{
    alertTime_ = 10;
    if (phase_ == MissionPhase::Playing && !contactSaid_) {
        contactSaid_ = true;
        presentation_.radio(contact, 3.2);
    }
}

void SourceMission::notifyPlayerHit()
{
    alertTime_ = std::max(alertTime_, 8.);
}

void SourceMission::notifyPlayerRescued()
{
    if (phase_ == MissionPhase::Playing)
        presentation_.message("已从水中获救", 2.5);
}

void SourceMission::notifyPlayerDead()
{
    if (phase_ != MissionPhase::Playing && phase_ != MissionPhase::Paused)
        return;
    presentation_.gameplayInput(false);
    presentation_.pointerLock(false);
    presentation_.prompt({});
    presentation_.hud(false);
    hudShown_ = false;
    presentation_.clearRadio();
    presentation_.dead(runTime_, cut_, 3);
    setPhase(MissionPhase::Dead);
}

void SourceMission::complete()
{
    player_.setInvulnerable(true);
    player_.setEnabled(false);
    presentation_.gameplayInput(false);
    presentation_.pointerLock(false);
    presentation_.prompt({});
    presentation_.hud(false);
    hudShown_ = false;
    presentation_.extractionReached();
    presentation_.clearRadio();
    presentation_.radio(done, 2.2);
    const auto stats = combat_.stats();
    const std::optional<double> accuracy = stats.shots
        ? std::optional<double>{std::clamp(double(stats.hits) / stats.shots, 0., 1.)}
        : std::optional<double>{};
    const double value = accuracy ? *accuracy : 0;
    const unsigned rating = (runTime_ < 270          ? 2
                                    : runTime_ < 400 ? 1
                                                     : 0)
        + (value >= .5        ? 2
                : value >= .3 ? 1
                              : 0)
        + (retries_ == 0 ? 1 : 0);
    constexpr std::string_view labels[] = {
        "险象环生", "火力全开", "稳扎稳打", "干净利落", "精准果断", "完美突击"};
    presentation_.debrief({runTime_, accuracy, stats.kills, retries_, labels[rating]});
    setPhase(MissionPhase::Complete);
}

void SourceMission::updateTitle(double delta)
{
    const double duration = std::max(26., titleLength_ / 1.15);
    titleTime_ += delta;
    if (titleTime_ >= duration)
        titleTime_ = 0;
    const double t = titleTime_ / duration, u = t * t * (3 - 2 * t) * .25 + t * .75;
    const double segment = std::clamp(u, 0., 1.) * (level_.cinematic.size() - 1);
    const auto i = std::min(level_.cinematic.size() - 2, std::size_t(std::floor(segment)));
    const double fraction = segment - i;
    const auto sample = [&](bool look) {
        const auto node = [&](std::size_t n) {
            return look ? level_.cinematic[n].look : level_.cinematic[n].position;
        };
        const auto a = node(i ? i - 1 : 0), b = node(i), c = node(i + 1),
                   d = node(std::min(level_.cinematic.size() - 1, i + 2));
        const auto component = [&](double a, double b, double c, double d) {
            const double f = fraction, f2 = f * f, f3 = f2 * f;
            return .5
                * (2 * b + (-a + c) * f + (2 * a - 5 * b + 4 * c - d) * f2
                    + (-a + 3 * b - 3 * c + d) * f3);
        };
        return core::Vec3{float(component(a.x, b.x, c.x, d.x)),
            float(component(a.y, b.y, c.y, d.y)),
            float(component(a.z, b.z, c.z, d.z))};
    };
    cinematicCamera_.eye = sample(false)
        + core::Vec3{float(std::sin(globalTime_ * .31) * .05),
            float(std::sin(globalTime_ * .43 + 1.7) * .035),
            float(std::sin(globalTime_ * .27 + .6) * .05)};
    cinematicCamera_.focus = sample(true)
        + core::Vec3{float(std::sin(globalTime_ * .13 + 2) * .2),
            float(std::sin(globalTime_ * .19) * .12),
            0};
    cinematicCamera_.roll = std::sin(globalTime_ * .21) * .006;
    post_.fade =
        std::max(1 - smooth(0, 1.8, titleTime_), smooth(duration - 1.6, duration, titleTime_));
}

bool SourceMission::update(const MissionInput& input, float delta)
{
    if (!std::isfinite(delta) || delta <= 0
        || delta > physics::PhysicsWorld::maximumStepDeltaSeconds)
        throw core::DiagnosticError("JIMAO-MISSION-DELTA");
    phaseTime_ += delta;
    globalTime_ += delta;
    switch (phase_) {
    case MissionPhase::Title:
        updateTitle(delta);
        return false;
    case MissionPhase::Intro:
        post_.fade = 1 - smooth(.25, std::min(introLength_, 2.6), phaseTime_);
        if (!locationShown_ && phaseTime_ > .5) {
            locationShown_ = true;
            presentation_.locationCard(true);
        }
        if (!introSaid_ && phaseTime_ > 1.3) {
            introSaid_ = true;
            presentation_.radio(intro, 4.2);
        }
        if (phaseTime_ > introLength_ - .6 && !hudShown_) {
            hudShown_ = true;
            presentation_.hud(true);
            refreshObjective();
        }
        if (phaseTime_ >= introLength_) {
            presentation_.locationCard(false);
            post_.fade = 0;
            beginPlaying();
        }
        return true;
    case MissionPhase::Playing: {
        runTime_ += delta;
        post_.fade = damp(post_.fade, 0, 6, delta);
        if (pauseDebounce_ > 0)
            pauseDebounce_ -= delta;
        if (input.pausePressed) {
            pause();
            return false;
        }
        interaction(input.interact, delta);
        if (phase_ != MissionPhase::Playing)
            return true;
        updateQueue(delta);
        alertTime_ = std::max(0., alertTime_ - delta);
        waveHot_ = std::max(0., waveHot_ - delta);
        const auto alive = enemies_.aliveCount();
        if (waveHot_ > 0 && alive == 0 && queue_.empty() && waveHot_ < 24)
            waveHot_ = 0;
        const double intensity = allCut_ || !queue_.empty() || (waveHot_ > 0 && alive > 0) ? 1
            : alertTime_ > 0 || (alive > 0 && nearThreat(26))                              ? .6
                                                                                           : .15;
        if (intensity != post_.intensity) {
            post_.intensity = intensity;
            presentation_.audioIntensity(intensity);
        }
        if (!lowSaid_ && player_.alive() && player_.health() < 30) {
            lowSaid_ = true;
            presentation_.radio(low, 3);
        }
        return true;
    }
    case MissionPhase::Paused:
        if (pauseDebounce_ > 0)
            pauseDebounce_ -= delta;
        else if (input.pausePressed && !presentation_.closeSettingsPanel())
            resume();
        return false;
    case MissionPhase::Dead:
        post_.saturation = damp(post_.saturation, .12, 2.2, delta);
        post_.fade = damp(post_.fade, .55, 1.4, delta);
        if (phaseTime_ > 1.5 && menu_ != MissionMenu::Dead) {
            menu_ = MissionMenu::Dead;
            presentation_.menu(menu_);
            presentation_.audioIntensity(.15);
        }
        return true;
    case MissionPhase::Complete:
        post_.fade = damp(post_.fade, .72, .9, delta);
        post_.saturation = damp(post_.saturation, baseSaturation_ * .7, 1, delta);
        if (phaseTime_ > 3.3 && menu_ != MissionMenu::Complete) {
            menu_ = MissionMenu::Complete;
            presentation_.menu(menu_);
            presentation_.audioIntensity(.15);
        }
        return true;
    }
    throw core::DiagnosticError("JIMAO-MISSION-PHASE");
}
} // namespace arp::jimao::native
