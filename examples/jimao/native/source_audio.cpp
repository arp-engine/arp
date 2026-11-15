#include "source_audio.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
using P = SourceAudioParameter;
using A = SourceAudioAutomation;

double smooth(double a, double b, double x)
{
    const double t = std::clamp((x - a) / (b - a), 0., 1.);
    return t * t * (3 - 2 * t);
}

void require(bool value, const char* diagnostic)
{
    if (!value)
        throw core::DiagnosticError(diagnostic);
}

double sourceDistance(core::Vec3 a, core::Vec3 b)
{
    return std::hypot(std::hypot(double(a.x) - b.x, double(a.y) - b.y), double(a.z) - b.z);
}

constexpr std::string_view musicNames[] = {
    "music_drone", "music_ost", "music_perc", "music_brass", "music_motif"};
} // namespace

unsigned SourceAudio::gain(double value)
{
    const auto node = device_.node(SourceAudioNodeKind::Gain);
    parameter(node, value);
    return node;
}

void SourceAudio::parameter(unsigned node, double value, A automation, double time, double constant)
{
    device_.parameter(node, P::Gain, value, automation, time, constant);
}

SourceAudio::SourceAudio(SourceAudioBudget budget, SourceRandom random)
    : device_(budget.device), synth_(budget.synthesis), random_(random)
{
    const auto definitions = SourceAudioSynthesizer::definitions();
    require(definitions.size() == base_.size() && budget.device.voices >= 82,
        "JIMAO-AUDIO-CATALOG-CAPACITY");
    unsigned total = 0;
    for (const auto& d : definitions)
        total += d.variants;
    bank_.reserve(total);
    for (unsigned s = 0; s < definitions.size(); ++s) {
        base_[s] = unsigned(bank_.size());
        for (unsigned v = 0; v < definitions[s].variants; ++v)
            bank_.push_back({&definitions[s], v});
    }
    master_ = gain(1);
    compressor_ = device_.node(SourceAudioNodeKind::Compressor);
    const auto trim = gain(.45);
    shaper_ = device_.node(SourceAudioNodeKind::Shaper);
    output_ = gain(.9);
    device_.parameter(compressor_, P::Threshold, -10);
    device_.parameter(compressor_, P::Knee, 6);
    device_.parameter(compressor_, P::Ratio, 6);
    device_.parameter(compressor_, P::Attack, .002);
    device_.parameter(compressor_, P::Release, .14);
    std::array<float, 2049> curve{};
    for (unsigned i = 0; i < curve.size(); ++i) {
        const double x = (double(i) / 2048 * 2 - 1) * 2, a = std::abs(x);
        curve[i] = float(std::copysign(a <= .6 ? a : .6 + .4 * std::tanh((a - .6) / .4), x));
    }
    device_.curve(shaper_, curve, true);
    device_.connect(master_, compressor_);
    device_.connect(compressor_, trim);
    device_.connect(trim, shaper_);
    device_.connect(shaper_, output_);
    device_.output(output_);
    lowpass_ = device_.node(SourceAudioNodeKind::LowPass);
    device_.parameter(lowpass_, P::Frequency, 20000);
    device_.parameter(lowpass_, P::Quality, .5);
    worldFade_ = gain(1);
    device_.connect(lowpass_, worldFade_);
    device_.connect(worldFade_, master_);
    buses_ = {gain(.95), gain(1), gain(1), gain(.62), gain(.55)};
    device_.connect(buses_[0], lowpass_);
    device_.connect(buses_[1], lowpass_);
    device_.connect(buses_[2], master_);
    musicDuck_ = gain(1);
    device_.connect(buses_[3], musicDuck_);
    device_.connect(musicDuck_, master_);
    device_.connect(buses_[4], lowpass_);
    const auto reverb = gain(1);
    exterior_ = gain(1);
    interior_ = gain(0);
    exteriorConvolver_ = device_.node(SourceAudioNodeKind::Convolver);
    interiorConvolver_ = device_.node(SourceAudioNodeKind::Convolver);
    const auto exteriorOut = gain(.75), interiorOut = gain(.95), worldSend = gain(.9),
               nearSend = gain(.32), musicSend = gain(.2);
    device_.connect(buses_[1], worldSend);
    device_.connect(worldSend, reverb);
    device_.connect(buses_[0], nearSend);
    device_.connect(nearSend, reverb);
    device_.connect(reverb, exterior_);
    device_.connect(reverb, interior_);
    device_.connect(exterior_, exteriorConvolver_);
    device_.connect(interior_, interiorConvolver_);
    device_.connect(exteriorConvolver_, exteriorOut);
    device_.connect(interiorConvolver_, interiorOut);
    device_.connect(exteriorOut, lowpass_);
    device_.connect(interiorOut, lowpass_);
    device_.connect(buses_[3], musicSend);
    device_.connect(musicSend, interiorConvolver_);
    for (unsigned i = 0; i < voices_.size(); ++i) {
        auto& v = voices_[i];
        v.gain = gain(0);
        v.spatial = i < 22;
        const unsigned bus = i < 22 ? 1 : i < 34 ? 0 : i < 42 ? 2 : 3;
        if (v.spatial) {
            v.pan = device_.node(SourceAudioNodeKind::Panner);
            device_.panner(v.pan, {}, 3, .6, false);
            device_.connect(v.gain, v.pan);
            device_.connect(v.pan, buses_[bus]);
        } else
            device_.connect(v.gain, buses_[bus]);
    }
    for (auto& l : loops_) {
        l.gainNode = gain(0);
        l.pan = device_.node(SourceAudioNodeKind::Panner);
        device_.panner(l.pan, {}, 3, .6, false);
    }
    for (auto& m : music_)
        m.node = gain(0);
    ambienceTime_ = {14 + random_.next() * 14,
        5 + random_.next() * 8,
        4 + random_.next() * 6,
        20 + random_.next() * 25};
}

unsigned SourceAudio::sound(std::string_view name) const
{
    const auto all = SourceAudioSynthesizer::definitions();
    for (unsigned i = 0; i < all.size(); ++i)
        if (all[i].name == name)
            return i;
    throw core::DiagnosticError("JIMAO-AUDIO-UNKNOWN-SOUND");
}

SourceAudio::Bank& SourceAudio::bank(unsigned s, unsigned v)
{
    const auto all = SourceAudioSynthesizer::definitions();
    require(s < all.size() && v < all[s].variants, "JIMAO-AUDIO-BANK-HANDLE");
    auto& b = bank_[base_[s] + v];
    require(b.ready, "JIMAO-AUDIO-BANK-NOT-READY");
    return b;
}

bool SourceAudio::preloadNext()
{
    if (ready())
        return true;
    auto& b = bank_[prepared_];
    auto pcm = synth_.synthesize(
        b.definition->name, b.variant, b.definition->impulseResponse ? device_.sampleRate() : 0);
    b.duration = double(pcm.frames()) / pcm.sampleRate;
    b.buffer = device_.upload(pcm);
    b.ready = true;
    ++prepared_;
    if (b.definition->name == "ir_outdoor")
        device_.impulse(exteriorConvolver_, b.buffer);
    if (b.definition->name == "ir_shed")
        device_.impulse(interiorConvolver_, b.buffer);
    return ready();
}

double SourceAudio::loadingProgress() const
{
    return double(prepared_) / bank_.size();
}

void SourceAudio::setVolume(double value)
{
    require(std::isfinite(value) && value >= 0 && value <= 1, "JIMAO-AUDIO-VOLUME");
    volume_ = value;
    parameter(output_, value);
}

void SourceAudio::setIntensity(double value)
{
    require(std::isfinite(value) && value >= 0 && value <= 1, "JIMAO-AUDIO-INTENSITY");
    intensityTarget_ = value;
}

bool SourceAudio::play(std::string_view name, const SourceSoundRequest& r)
{
    require(std::isfinite(r.gain) && r.gain >= 0 && std::isfinite(r.pitch) && r.pitch > 0
            && std::isfinite(r.jitter) && r.jitter >= 0 && std::isfinite(r.delay) && r.delay >= 0,
        "JIMAO-AUDIO-REQUEST");
    const unsigned s = sound(name);
    const auto& d = SourceAudioSynthesizer::definitions()[s];
    require(!d.loop && !d.impulseResponse, "JIMAO-AUDIO-ONESHOT-KIND");
    if (!device_.running())
        return false;
    unsigned variant;
    if (r.variant)
        variant = *r.variant % d.variants;
    else {
        const bool skip = d.variants > 2 && random_.next() < .3;
        variant = variants_[s] = (variants_[s] + 1 + unsigned(skip)) % d.variants;
    }
    const bool spatial = r.position && d.bus == SourceSoundBus::World;
    const unsigned start = spatial                                        ? 0
        : d.bus == SourceSoundBus::World || d.bus == SourceSoundBus::Near ? 22
        : d.bus == SourceSoundBus::Dry                                    ? 34
                                                                          : 42,
                   end = spatial ? 22
        : start == 22            ? 34
        : start == 34            ? 42
                                 : 45;
    const double now = device_.time();
    Voice *free = nullptr, *same = nullptr, *least = nullptr;
    unsigned matches = 0;
    for (unsigned i = start; i < end; ++i) {
        auto& v = voices_[i];
        if (v.end <= now) {
            if (!free)
                free = &v;
            continue;
        }
        if (v.sound == int(s)) {
            ++matches;
            if (!same || v.start < same->start)
                same = &v;
        }
        if (!least || v.priority < least->priority
            || (v.priority == least->priority && v.start < least->start))
            least = &v;
    }
    auto* chosen = matches >= d.maxVoices        ? same
        : free                                   ? free
        : least && least->priority <= d.priority ? least
                                                 : nullptr;
    if (!chosen)
        return false;
    const auto slot = unsigned(chosen - voices_.data());
    double at = now + r.delay;
    parameter(chosen->gain, 0, A::Cancel, now);
    if (chosen->end > now) {
        parameter(chosen->gain, 0, A::Target, now, .004);
        device_.stop(slot, now + .025);
        at = std::max(at, now + .025);
    }
    const double pitch = std::clamp(r.pitch * (1 + (random_.next() * 2 - 1) * r.jitter), .25, 4.),
                 gain = r.gain * (1 - random_.next() * .08);
    parameter(chosen->gain, gain, A::Value, at);
    if (spatial)
        device_.panner(chosen->pan,
            *r.position,
            r.referenceDistance.value_or(d.referenceDistance),
            r.rolloff.value_or(d.rolloff),
            false);
    auto& b = bank(s, variant);
    device_.play(slot, b.buffer, chosen->gain, at, pitch, false, 0);
    chosen->sound = int(s);
    chosen->priority = d.priority;
    chosen->start = at;
    chosen->end = at + b.duration / pitch + .03;
    return true;
}

SourceAudioLoop SourceAudio::loop(std::string_view name,
    core::Vec3 position,
    double target,
    double pitch,
    bool spatial,
    bool hrtf,
    double fade,
    std::optional<SourceSoundBus> bus)
{
    const unsigned s = sound(name);
    const auto& d = SourceAudioSynthesizer::definitions()[s];
    require(d.loop && std::isfinite(target) && target >= 0 && std::isfinite(pitch) && pitch >= .25
            && pitch <= 4 && std::isfinite(fade) && fade > 0,
        "JIMAO-AUDIO-LOOP-CONTRACT");
    const double now = device_.time();
    for (unsigned i = 0; i < loops_.size(); ++i) {
        auto& l = loops_[i];
        if (l.active || l.retireAt > now)
            continue;
        require(l.generation < UINT32_MAX, "JIMAO-AUDIO-LOOP-GENERATION");
        ++l.generation;
        l.active = true;
        l.sound = int(s);
        l.position = position;
        l.spatial = spatial;
        l.hrtf = hrtf;
        l.target = target;
        l.current = 0;
        l.pitchCurrent = l.pitchTarget = pitch;
        l.virtualTarget = l.virtualCurrent = 1;
        l.fade = fade;
        l.retireAt = 0;
        parameter(l.gainNode, 0, A::Cancel, now);
        parameter(l.gainNode, 0);
        // A retired slot has fixed graph connections disconnected before reuse.
        device_.disconnect(l.gainNode);
        device_.disconnect(l.pan);
        const auto destination = buses_[unsigned(bus.value_or(spatial ? SourceSoundBus::World
                : d.music                                             ? SourceSoundBus::Music
                                                                      : SourceSoundBus::Ambient))];
        if (spatial) {
            device_.connect(l.gainNode, l.pan);
            device_.connect(l.pan, destination);
        } else
            device_.connect(l.gainNode, destination);
        if (spatial)
            device_.panner(l.pan, position, d.referenceDistance, d.rolloff, hrtf);
        auto& b = bank(s, 0);
        device_.play(45 + i, b.buffer, l.gainNode, 0, pitch, true, random_.next() * b.duration);
        return {i, l.generation};
    }
    throw core::DiagnosticError("JIMAO-AUDIO-LOOP-BUDGET");
}

SourceAudio::Loop& SourceAudio::resolve(SourceAudioLoop h)
{
    require(h.index < loops_.size() && loops_[h.index].active
            && loops_[h.index].generation == h.generation,
        "JIMAO-AUDIO-LOOP-HANDLE");
    return loops_[h.index];
}

void SourceAudio::loop(SourceAudioLoop h, core::Vec3 p, double gain, double pitch)
{
    auto& l = resolve(h);
    require(std::isfinite(gain) && gain >= 0 && std::isfinite(pitch) && pitch > 0,
        "JIMAO-AUDIO-LOOP-PARAMETER");
    l.position = p;
    l.target = gain;
    l.pitchTarget = std::clamp(pitch, .25, 4.);
    if (l.spatial) {
        const auto& d = SourceAudioSynthesizer::definitions()[unsigned(l.sound)];
        device_.panner(l.pan, p, d.referenceDistance, d.rolloff, l.hrtf);
    }
}

void SourceAudio::stop(SourceAudioLoop h, double fade)
{
    auto& l = resolve(h);
    require(std::isfinite(fade) && fade >= 0, "JIMAO-AUDIO-LOOP-FADE");
    const double now = device_.time();
    l.active = false;
    l.retireAt = now + fade + .3;
    parameter(l.gainNode, l.current, A::Value, now);
    parameter(l.gainNode, 0, A::Linear, now + fade);
    device_.stop(45 + h.index, now + fade + .03);
}

void SourceAudio::startBackground()
{
    if (background_ || !ready() || !device_.running())
        return;
    background_ = true;
    ambient_[0] = loop("rain", {}, 0, 1, false, false, 2);
    ambient_[1] = loop("rain_interior", {}, 0, 1, false, false, 2);
    ambient_[2] = loop("wind", {}, 0, 1, false, false, 2);
    ambient_[3] = loop("sea", {33, -1, 0}, 0, 1, true, false, 2, SourceSoundBus::Ambient);
}

void SourceAudio::startMusic()
{
    if (musicStarted_ || !ready() || !device_.running())
        return;
    const double at = device_.time() + .08;
    for (unsigned i = 0; i < music_.size(); ++i) {
        auto& m = music_[i];
        device_.connect(m.node, buses_[3]);
        const auto& b = bank(sound(musicNames[i]), 0);
        device_.play(77 + i, b.buffer, m.node, at, 1, true, 0);
    }
    musicStarted_ = true;
}

void SourceAudio::phase(MissionPhase next)
{
    const auto old = phase_;
    phase_ = next;
    if (next == MissionPhase::Playing && old != MissionPhase::Paused) {
        activity_ = muffle_ = 0;
    }
    if (next == MissionPhase::Complete)
        extraction();
    if (next == MissionPhase::Paused)
        paused_ = true;
    else if (old == MissionPhase::Paused)
        paused_ = false;
}

void SourceAudio::resetRelays(std::span<const MissionObjective> objectives)
{
    require(objectives.size() == relays_.size(), "JIMAO-AUDIO-RELAY-COUNT");
    for (unsigned i = 0; i < relays_.size(); ++i) {
        if (relays_[i])
            stop(*relays_[i], .2);
        relays_[i] = loop("relay_hum", objectives[i].position + core::Vec3{0, 1.2f, 0}, .9);
    }
}

void SourceAudio::objectiveDone(unsigned index)
{
    require(index < relays_.size(), "JIMAO-AUDIO-RELAY-INDEX");
    if (relays_[index]) {
        auto& l = resolve(*relays_[index]);
        const auto p = l.position;
        stop(*relays_[index], .08);
        relays_[index].reset();
        SourceSoundRequest r;
        r.position = p;
        play("relay_cut", r);
    } else {
        SourceSoundRequest r;
        r.gain = .8;
        play("relay_cut", r);
    }
    SourceSoundRequest r;
    r.delay = .35;
    r.jitter = 0;
    play("objective", r);
}

void SourceAudio::allObjectivesDone()
{
    SourceSoundRequest r;
    r.delay = 2.2;
    r.jitter = 0;
    play("objective_all", r);
}

void SourceAudio::extraction()
{
    const double now = device_.time();
    if (now - lastComplete_ > 6) {
        lastComplete_ = now;
        SourceSoundRequest r;
        r.jitter = 0;
        play("complete", r);
    }
}

void SourceAudio::tail(double gain)
{
    if (interiorMix_ < .95) {
        SourceSoundRequest r;
        r.gain = gain * (1 - interiorMix_);
        r.jitter = .03;
        play("rifle_tail_out", r);
    }
    if (interiorMix_ > .05) {
        SourceSoundRequest r;
        r.gain = gain * interiorMix_;
        r.jitter = .03;
        play("rifle_tail_in", r);
    }
    lastTail_ = device_.time();
}

void SourceAudio::weaponFire()
{
    shotVariant_ = (shotVariant_ + 1) & 3;
    SourceSoundRequest r;
    r.variant = shotVariant_;
    r.jitter = .012;
    play("rifle_shot", r);
    lastShot_ = device_.time();
    if (lastShot_ - lastTail_ > .28)
        tail(1);
    duck_ = std::min(duck_, .55);
    if (activity_ > .3)
        activity_ = std::min(1., activity_ + .015);
}

void SourceAudio::weaponReload(ReloadPhase p)
{
    if (p == ReloadPhase::MagazineOut)
        play("reload_magout");
    else if (p == ReloadPhase::MagazineIn)
        play("reload_magin");
    else if (p == ReloadPhase::Bolt)
        play("reload_bolt");
    else if (p == ReloadPhase::Start) {
        SourceSoundRequest r;
        r.gain = .5;
        r.pitch = 1.3;
        play("jump", r);
    }
}

void SourceAudio::shell(core::Vec3 p, std::string_view surface)
{
    const double now = device_.time();
    if (now - lastShell_ < .04)
        return;
    lastShell_ = now;
    SourceSoundRequest r;
    r.position = p;
    if (surface == "water") {
        r.gain = .25;
        r.pitch = 1.7;
        play("impact_water", r);
    } else {
        r.gain = surface == "metal" ? 1 : .8;
        r.pitch = surface == "metal" ? 1.12 : 1;
        play("shell_bounce", r);
    }
}

void SourceAudio::thunder(double intensity)
{
    const double v = std::clamp(intensity, .1, 1.);
    SourceSoundRequest r;
    r.variant = v > .6 ? 1 : 0;
    r.delay = .5 + (1 - v) * 2 + random_.next() * .6;
    r.gain = .35 + .65 * v;
    r.jitter = .1;
    play("thunder", r);
}

void SourceAudio::explosion(core::Vec3 p, double size)
{
    size = std::clamp(size, .3, 3.);
    SourceSoundRequest r;
    r.position = p;
    r.gain = std::clamp(.6 + .25 * size, .5, 1.1);
    r.pitch = std::clamp(1.12 - .1 * size, .8, 1.15);
    r.jitter = .04;
    play("explosion", r);
    muffle_ = std::max(muffle_, std::clamp(1 - (sourceDistance(p, eye_) - 5) / 10, 0., .8));
    activity_ = std::max(activity_, .6);
    duck_ = std::min(duck_, .4);
}

void SourceAudio::impact(const CombatImpact& hit)
{
    const double now = device_.time();
    if (now - lastImpact_ < .022)
        return;
    lastImpact_ = now;
    SourceSoundRequest r;
    r.position = hit.point;
    if (hit.enemy) {
        r.gain = hit.part == "weak" ? 1 : .85;
        r.pitch = hit.part == "weak" ? 1.25 : 1;
        play("impact_enemy", r);
        return;
    }
    if (hit.origin == CombatOrigin::Enemy && now - lastWhiz_ > .09) {
        const double length = core::dot(hit.direction, hit.direction),
                     t = core::dot(eye_ - hit.point, hit.direction) / (length ? length : 1);
        if (t < -1.5) {
            const auto p = hit.point + core::scale(hit.direction, float(t));
            const double d = sourceDistance(p, eye_);
            if (d < 3.2) {
                lastWhiz_ = now;
                SourceSoundRequest whiz;
                whiz.position = p;
                whiz.gain = std::clamp(1.15 - d / 3.5, .3, 1.);
                whiz.jitter = .1;
                play("whiz", whiz);
            }
        }
    }
    const auto surface = hit.surface;
    std::string_view name = "impact_concrete";
    if (surface == "metal")
        name = "impact_metal";
    else if (surface == "wood" || surface == "rubber")
        name = "impact_wood";
    else if (surface == "water")
        name = "impact_water";
    else if (surface == "glass")
        name = "impact_glass";
    r.gain = hit.origin == CombatOrigin::Enemy ? .8 : .9;
    r.pitch = surface == "dirt" ? .8 : surface == "rubber" ? .7 : 1;
    r.jitter = .07;
    play(name, r);
    if (now - lastRicochet_ > .22
        && ((surface == "metal" && random_.next() < .24)
            || (surface == "concrete" && random_.next() < .07))) {
        lastRicochet_ = now;
        r.gain = .75;
        r.delay = .012;
        r.jitter = .12;
        r.pitch = 1;
        play("ricochet", r);
    }
}

void SourceAudio::playerEvent(const PlayerEvent& e)
{
    SourceSoundRequest r;
    if (e.kind == PlayerEventKind::Step) {
        const auto s = e.surface;
        r.gain = (e.sprint ? .8 : .55) * (s == "water" ? .9 : 1);
        r.pitch = (e.sprint ? 1.05 : 1) * (s == "wood" ? 1.18 : 1);
        r.jitter = .06;
        play(s == "metal" ? "step_metal" : s == "water" ? "step_water" : "step_concrete", r);
    } else if (e.kind == PlayerEventKind::Jump) {
        r.gain = .8;
        play("jump", r);
    } else if (e.kind == PlayerEventKind::Land) {
        r.gain = std::clamp(.35 + (std::abs(e.amount) > 0 ? std::abs(e.amount) : 4) / 10, .35, 1.);
        play("land", r);
        if (e.surface == "water" || e.surface == "metal") {
            r.gain *= .8;
            r.pitch = .9;
            play(e.surface == "water" ? "step_water" : "step_metal", r);
        }
    } else if (e.kind == PlayerEventKind::Hit) {
        r.gain = std::clamp(.5 + e.amount / 40, .5, 1.);
        r.jitter = .08;
        play("hurt", r);
        const double now = device_.time();
        if (e.amount >= 6 && now - lastRing_ > 1.8) {
            lastRing_ = now;
            r.gain = std::clamp(e.amount / 28, .3, 1.);
            r.jitter = .02;
            play("ear_ring", r);
        }
        muffle_ = std::max(muffle_, std::clamp(e.amount / 40, .2, .7));
        activity_ = std::min(1., std::max(activity_, .6) + .15);
    } else if (e.kind == PlayerEventKind::Dead) {
        const double now = device_.time();
        if (now - lastComplete_ > 1) {
            lastComplete_ = now;
            r.jitter = 0;
            play("death", r);
        }
        muffle_ = 1;
    }
}

void SourceAudio::enemyEvent(const EnemyEvent& e)
{
    const bool hound = e.actor && e.actor->kind() == EnemyKind::Hound;
    SourceSoundRequest r;
    r.position = e.position;
    if (e.kind == EnemyEventKind::Loop) {
        EnemyLoop* entry = nullptr;
        for (auto& l : enemyLoops_)
            if (l.actor == e.actor) {
                entry = &l;
                break;
            }
        if (!entry && e.loopOn) {
            for (auto& l : enemyLoops_)
                if (!l.actor) {
                    l.actor = e.actor;
                    entry = &l;
                    break;
                }
        }
        if (!entry)
            return;
        if (!e.loopOn) {
            if (entry->loop)
                stop(*entry->loop);
            *entry = {};
            return;
        }
        if (!entry->loop)
            entry->loop =
                loop(hound ? "hound_servo" : "gull_rotor", e.position, e.gain, e.pitch, true, true);
        else
            loop(*entry->loop, e.position, e.gain, e.pitch);
        return;
    }
    if (e.kind == EnemyEventKind::Alert) {
        activity_ = std::max(activity_, .6);
        const double now = device_.time();
        if (now - lastAlert_ < .12)
            return;
        lastAlert_ = now;
        r.variant = hound ? 1 : 0;
        r.gain = .9;
        play("alert", r);
    } else if (e.kind == EnemyEventKind::Fire) {
        r.jitter = .04;
        play(hound ? "hound_fire" : "gull_fire", r);
        activity_ = std::min(1., std::max(activity_, .6) + .05);
    } else if (e.kind == EnemyEventKind::Step) {
        if (e.crash) {
            r.pitch = .72;
            play("hound_step", r);
            r.gain = .8;
            r.pitch = .55;
            play("impact_metal", r);
        } else if (hound) {
            r.gain = std::clamp(.6 + (e.amount ? e.amount : 2) * .1, .6, 1.);
            r.jitter = .06;
            play("hound_step", r);
        }
    } else if (e.kind == EnemyEventKind::Telegraph) {
        r.variant = hound ? 1 : 0;
        r.pitch = .55 / std::clamp(e.amount ? e.amount : .55, .15, 1.5);
        r.gain = e.melee ? .7 : 1;
        r.jitter = 0;
        play("telegraph", r);
        activity_ = std::max(activity_, .6);
    } else if (e.kind == EnemyEventKind::Melee) {
        r.pitch = .8;
        play("hound_step", r);
        r.gain = .9;
        r.pitch = .7;
        play("impact_metal", r);
        r.position.reset();
        r.gain = .6;
        r.pitch = 1;
        play("hurt", r);
    } else if (e.kind == EnemyEventKind::Killed) {
        r.jitter = .05;
        play(hound ? "hound_die" : "gull_die", r);
    }
}

void SourceAudio::ambience(double dt, double level)
{
    for (auto& t : ambienceTime_)
        t -= dt;
    const double damp = 1 - .7 * interiorMix_;
    SourceSoundRequest r;
    if (ambienceTime_[0] <= 0) {
        ambienceTime_[0] = 40 + random_.next() * 30;
        const double z = eye_.z + (random_.next() * 2 - 1) * 250;
        r.position = core::Vec3{eye_.x + 320, 8, float(z)};
        r.referenceDistance = 400;
        r.gain = .34 * level * damp;
        r.pitch = random_.next() < .3 ? .89 : 1;
        r.jitter = .01;
        play("foghorn", r);
    }
    if (ambienceTime_[1] <= 0) {
        ambienceTime_[1] = 9 + random_.next() * 16;
        const double a = random_.next() * 6.283, d = 35 + random_.next() * 50;
        r = {};
        r.position = core::Vec3{float(eye_.x + std::cos(a) * d),
            float(14 + random_.next() * 18),
            float(eye_.z + std::sin(a) * d)};
        r.referenceDistance = d;
        r.rolloff = 1;
        r.gain = (.16 + random_.next() * .16) * level * damp;
        r.jitter = .1;
        play("gull_cry", r);
    }
    if (ambienceTime_[2] <= 0) {
        ambienceTime_[2] = 6 + random_.next() * 11;
        r = {};
        r.position = core::Vec3{float(29 + random_.next() * 8),
            float(3 + random_.next() * 6),
            float(-8 + random_.next() * 32)};
        r.referenceDistance = 16;
        r.rolloff = .5;
        r.gain = (.3 + random_.next() * .3) * level * damp;
        r.jitter = .08;
        play("halyard", r);
    }
    if (ambienceTime_[3] <= 0) {
        ambienceTime_[3] = 28 + random_.next() * 34;
        const double a = 1.6 + random_.next() * 3.2;
        r = {};
        r.position =
            core::Vec3{float(eye_.x + std::cos(a) * 150), 4, float(eye_.z + std::sin(a) * 150)};
        r.referenceDistance = 150;
        r.gain = (.2 + random_.next() * .16) * level * damp;
        r.jitter = .12;
        play("container_bang", r);
    }
}

void SourceAudio::updateLoops(double dt)
{
    virtualTime_ -= dt;
    if (virtualTime_ <= 0 && !paused_) {
        virtualTime_ = .25;
        std::array<unsigned, 18> order{};
        unsigned count = 0;
        for (const auto& enemy : enemyLoops_)
            if (enemy.loop)
                order[count++] = enemy.loop->index;
        for (unsigned i = 1; i < count; ++i) {
            const auto value = order[i];
            unsigned j = i;
            while (j
                && sourceDistance(loops_[value].position, eye_)
                    < sourceDistance(loops_[order[j - 1]].position, eye_)) {
                order[j] = order[j - 1];
                --j;
            }
            order[j] = value;
        }
        for (unsigned i = 0; i < count; ++i)
            loops_[order[i]].virtualTarget =
                i < 6 && sourceDistance(loops_[order[i]].position, eye_) < 90 ? 1 : 0;
    }
    const auto weight = [&](double rate) {
        return 1 - std::exp(-dt * rate);
    };
    for (unsigned i = 0; i < loops_.size(); ++i) {
        auto& l = loops_[i];
        if (!l.active)
            continue;
        l.virtualCurrent += (l.virtualTarget - l.virtualCurrent) * weight(4);
        l.current += (l.target * l.virtualCurrent - l.current) * weight(l.fade);
        parameter(l.gainNode, l.current);
        if (std::abs(l.pitchTarget - l.pitchCurrent) > 1e-4) {
            l.pitchCurrent += (l.pitchTarget - l.pitchCurrent) * weight(8);
            device_.pitch(45 + i, l.pitchCurrent);
        }
    }
}

void SourceAudio::updateMusic(double dt)
{
    if (!musicStarted_)
        return;
    std::array<double, 5> target;
    if (phase_ == MissionPhase::Title)
        target = {.85, 0, 0, 0, .9};
    else if (phase_ == MissionPhase::Intro)
        target = {.8, 0, 0, 0, .6};
    else if (phase_ == MissionPhase::Dead)
        target = {.75, 0, 0, 0, 0};
    else if (phase_ == MissionPhase::Complete)
        target = {.6, 0, 0, 0, .7};
    else
        target = {.6 + .3 * intensity_,
            smooth(.05, .5, intensity_) * .85,
            smooth(.4, .8, intensity_) * .95,
            smooth(.62, 1, intensity_) * .8,
            0};
    const double weight = 1 - std::exp(-dt / .5);
    for (unsigned i = 0; i < music_.size(); ++i) {
        music_[i].current += (target[i] - music_[i].current) * weight;
        parameter(music_[i].node, music_[i].current);
    }
}

void SourceAudio::update(double dt,
    const PlayerCameraState& camera,
    std::span<const GroundInterior> interiors,
    core::Vec3 up)
{
    require(std::isfinite(dt) && dt >= 0, "JIMAO-AUDIO-DELTA");
    dt = std::min(dt, .25);
    eye_ = camera.eye;
    device_.listener(camera.eye, camera.forward, up);
    const auto weight = [&](double rate) {
        return 1 - std::exp(-dt * rate);
    };
    double inside = 0;
    for (const auto& b : interiors)
        if (eye_.x > b.minimum.x && eye_.x < b.maximum.x && eye_.y > b.minimum.y - .5
            && eye_.y < b.maximum.y && eye_.z > b.minimum.z && eye_.z < b.maximum.z) {
            inside = 1;
            break;
        }
    interiorMix_ += (inside - interiorMix_) * weight(3);
    parameter(exterior_, 1 - .9 * interiorMix_);
    parameter(interior_, interiorMix_);
    if (!device_.running())
        return;
    startBackground();
    startMusic();
    const double now = device_.time();
    if (lastShot_ > lastTail_ + .02 && now - lastShot_ > .1)
        tail(.9);
    const bool playing = phase_ == MissionPhase::Playing || phase_ == MissionPhase::Intro;
    ambientLevel_ += ((paused_                                ? 0
                              : phase_ == MissionPhase::Title ? .6
                              : phase_ == MissionPhase::Dead  ? .7
                                                              : 1)
                         - ambientLevel_)
        * weight(1.2);
    worldLevel_ += ((paused_ ? 0 : 1) - worldLevel_) * weight(12);
    parameter(worldFade_, worldLevel_);
    muffle_ += ((phase_ == MissionPhase::Dead ? .85 : 0) - muffle_)
        * weight(phase_ == MissionPhase::Dead ? 3 : .9);
    device_.parameter(lowpass_, P::Frequency, 20000 * std::pow(.03, std::clamp(muffle_, 0., 1.)));
    parameter(output_, volume_);
    windTime_ -= dt;
    if (windTime_ <= 0) {
        windTime_ = 3 + random_.next() * 6;
        windTarget_ = .12 + random_.next() * .88;
    }
    wind_ += (windTarget_ - wind_) * weight(.5);
    if (background_) {
        loop(ambient_[0], {}, ambientLevel_ * (1 - .93 * interiorMix_) * .95, 1);
        loop(ambient_[1], {}, ambientLevel_ * interiorMix_ * .95, 1);
        loop(ambient_[2],
            {},
            ambientLevel_ * (.3 + .7 * wind_) * (1 - .65 * interiorMix_) * .75,
            .9 + .25 * wind_);
        loop(ambient_[3],
            {33, -1, std::clamp(eye_.z, -28.f, 26.f)},
            ambientLevel_ * (1 - .5 * interiorMix_),
            1);
    }
    if (!paused_ && (playing || phase_ == MissionPhase::Title || phase_ == MissionPhase::Complete))
        ambience(dt, phase_ == MissionPhase::Title ? .7 : 1);
    unsigned tracked = 0;
    for (const auto& e : enemyLoops_)
        if (e.actor)
            ++tracked;
    activity_ = std::max(0., activity_ - dt * (tracked ? .045 : .14));
    const double desired =
        playing || paused_ ? std::max(intensityTarget_, std::max(.15, activity_)) : 0;
    intensity_ += (desired - intensity_) * weight(2);
    duck_ += (1 - duck_) * weight(3.5);
    parameter(musicDuck_, duck_ * (paused_ ? .45 : 1));
    updateMusic(dt);
    updateLoops(dt);
}
} // namespace arp::jimao::native
