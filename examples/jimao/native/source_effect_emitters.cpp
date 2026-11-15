#include "core/diagnostics/diagnostic_error.h"
#include "source_effects.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
std::optional<SourceEmitterHandle> SourceEffects::emitter(
    V p, SourceEmitterKind kind, double ttl, double scale, std::optional<double> visibility)
{
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || std::isnan(ttl)
        || ttl <= 0 || !std::isfinite(scale) || scale <= 0
        || unsigned(kind) > unsigned(SourceEmitterKind::Drip))
        throw core::DiagnosticError("JIMAO-EFFECT-EMITTER-CONTRACT");
    for (unsigned i = 0; i < emitters_.size(); ++i) {
        auto& e = emitters_[i];
        if (e.active)
            continue;
        if (e.generation == UINT32_MAX)
            throw core::DiagnosticError("JIMAO-EFFECT-EMITTER-GENERATION");
        ++e.generation;
        e.active = true;
        e.kind = kind;
        e.position = p;
        e.acc = e.acc2 = e.time = 0;
        e.ttl = ttl;
        e.scale = scale;
        e.drop = -1;
        e.shade = visibility ? *visibility : shade(p);
        e.light.reset();
        if (kind == SourceEmitterKind::Fire)
            e.light = services_.acquireFireLight((p + V{0, .5, 0}).f32(), 16747066, 9);
        return SourceEmitterHandle{i, e.generation};
    }
    ++droppedEmitters_;
    return {};
}

std::optional<SourceEmitterHandle> SourceEffects::addEmitter(
    core::Vec3 p, SourceEmitterKind kind, double scale, std::optional<double> ttl)
{
    if (ttl && !std::isfinite(*ttl))
        throw core::DiagnosticError("JIMAO-EFFECT-EMITTER-TTL");
    return emitter(
        {p.x, p.y, p.z}, kind, ttl.value_or(std::numeric_limits<double>::infinity()), scale);
}

SourceEffects::Emitter& SourceEffects::resolve(SourceEmitterHandle h)
{
    if (h.index >= emitters_.size() || !emitters_[h.index].active
        || emitters_[h.index].generation != h.generation)
        throw core::DiagnosticError("JIMAO-EFFECT-EMITTER-HANDLE");
    return emitters_[h.index];
}

void SourceEffects::moveEmitter(SourceEmitterHandle h, core::Vec3 p)
{
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
        throw core::DiagnosticError("JIMAO-EFFECT-EMITTER-POSITION");
    resolve(h).position = {p.x, p.y, p.z};
}

void SourceEffects::stopEmitter(SourceEmitterHandle h)
{
    auto& e = resolve(h);
    e.active = false;
    if (e.light) {
        services_.releaseFireLight(*e.light);
        e.light.reset();
    }
}

void SourceEffects::updateEmitters(double dt)
{
    for (unsigned i = 0; i < emitters_.size(); ++i) {
        auto& e = emitters_[i];
        if (!e.active)
            continue;
        e.time += dt;
        if (e.time > e.ttl) {
            stopEmitter({i, e.generation});
            continue;
        }
        const auto p = e.position;
        const double scale = e.scale;
        if (e.kind == SourceEmitterKind::Steam) {
            e.acc += dt * 13;
            while (e.acc > 1) {
                e.acc -= 1;
                const V at{p.x + (random() - .5) * .08, p.y, p.z + (random() - .5) * .08},
                    v{(random() - .5) * .4, range(1.4, 2.4), (random() - .5) * .4};
                const double life = range(1.8, 3), size = range(.8, 1.3) * scale;
                if (auto* q = lit(at,
                        v,
                        life,
                        .12 * scale,
                        size,
                        {.8, .82, .85},
                        .2,
                        e.shade,
                        1.3,
                        .5,
                        1,
                        -1)) {
                    q->fin = .12f;
                    q->turb = .9f;
                }
            }
        } else if (e.kind == SourceEmitterKind::Smolder) {
            e.acc += dt * 9 * (1 - e.time / e.ttl);
            while (e.acc > 1) {
                e.acc -= 1;
                const double color = range(.05, .11);
                const V at{
                    p.x + (random() - .5) * .5 * scale, p.y, p.z + (random() - .5) * .5 * scale},
                    v{(random() - .5) * .6, range(1.2, 2.4), (random() - .5) * .6};
                const double life = range(2.4, 3.8), size = range(1.6, 2.6) * scale;
                if (auto* q = lit(at,
                        v,
                        life,
                        .5 * scale,
                        size,
                        {color, color, color},
                        .6,
                        e.shade,
                        1,
                        .9,
                        1,
                        -1)) {
                    q->fin = .12f;
                    q->turb = 1;
                }
            }
        } else if (e.kind == SourceEmitterKind::Embers) {
            e.acc += dt * 8;
            while (e.acc > 1) {
                e.acc -= 1;
                const V at{
                    p.x + (random() - .5) * .4 * scale, p.y, p.z + (random() - .5) * .4 * scale},
                    v{(random() - .5) * .6, range(.6, 1.8), (random() - .5) * .6};
                const double life = range(1.5, 3.2), size = range(.02, .04);
                if (auto* q = add_.emit(at.f32(), v.f32(), life, size, .012, random_)) {
                    q->frame = 0;
                    q->ramp = 3;
                    q->r = 10;
                    q->g = 4.2f;
                    q->b = 1;
                    q->drag = .8f;
                    q->grav = -.5f;
                    q->turb = 3.5f;
                    q->wind = 1;
                    q->fout = .5f;
                }
            }
        } else if (e.kind == SourceEmitterKind::Fire) {
            e.acc += dt * 24;
            while (e.acc > 1) {
                e.acc -= 1;
                const V at{p.x + (random() - .5) * .3 * scale,
                    p.y + .1 * scale,
                    p.z + (random() - .5) * .3 * scale},
                    v{(random() - .5) * .5, range(1.2, 2.6) * scale, (random() - .5) * .5};
                const double life = range(.35, .65), size = range(.2, .35) * scale;
                if (auto* q = add_.emit(at.f32(), v.f32(), life, .45 * scale, size, random_)) {
                    q->frame = 5;
                    q->ramp = 2;
                    q->r = 9;
                    q->g = 5.5f;
                    q->b = 2.2f;
                    q->drag = 1;
                    q->rot = float(random() * 6.283);
                    q->rotv = float((random() - .5) * 4);
                    q->fin = .12f;
                    q->fout = .4f;
                    q->wind = 1;
                    q->turb = 2;
                }
            }
            e.acc2 += dt * 4;
            while (e.acc2 > 1) {
                e.acc2 -= 1;
                const double color = range(.05, .1);
                const V velocity{(random() - .5) * .4, range(1.2, 2), (random() - .5) * .4};
                const double life = range(2.2, 3.4), size = range(1.1, 1.8) * scale;
                if (auto* q = lit(p + V{0, .8 * scale, 0},
                        velocity,
                        life,
                        .3 * scale,
                        size,
                        {color, color, color},
                        .5,
                        e.shade,
                        .9,
                        .8,
                        1,
                        -1)) {
                    q->fin = .2f;
                    q->turb = 1;
                }
                const V at{p.x + (random() - .5) * .3, p.y + .3, p.z + (random() - .5) * .3},
                    v{random() - .5, range(1.5, 3), random() - .5};
                const double emberLife = range(1, 2.2);
                if (auto* q = add_.emit(at.f32(), v.f32(), emberLife, .03, .012, random_)) {
                    q->frame = 0;
                    q->ramp = 3;
                    q->r = 10;
                    q->g = 4.2f;
                    q->b = 1;
                    q->drag = .8f;
                    q->grav = -.6f;
                    q->turb = 4;
                    q->wind = 1;
                }
            }
            if (e.light)
                services_.fireLight(*e.light,
                    (14 + 6 * std::sin(e.time * 23) + 4 * std::sin(e.time * 37.7)) * scale);
        } else if (e.kind == SourceEmitterKind::Drip) {
            e.acc += dt * 1.6;
            if (e.drop >= 0) {
                e.drop -= dt;
                if (e.drop < 0) {
                    const double light = e.shade;
                    ring({p.x, .014, p.z},
                        .8,
                        .05,
                        .55,
                        {.4 * light + .14, .36 * light + .16, .3 * light + .18});
                    for (unsigned j = 0; j < 3; ++j) {
                        const auto d = direction({0, 1, 0}, .7);
                        if (auto* q = add_.emit({float(p.x), .03f, float(p.z)},
                                {float(d.x * 1.2), float(std::abs(d.y) * 1.6), float(d.z * 1.2)},
                                .35,
                                .012,
                                .008,
                                random_)) {
                            q->mode = 1;
                            q->frame = 6;
                            q->stretch = .012f;
                            q->grav = 9.81f;
                            q->r = float(1.6 * light + .3);
                            q->g = float(1.3 * light + .4);
                            q->b = float(.9 * light + .5);
                            q->flags = ParticleKillAtFloor;
                        }
                    }
                }
            }
            while (e.acc > 1) {
                e.acc -= 1 + random() * .6;
                const double fall = std::sqrt(2 * std::max(p.y, .05) / 9.81);
                if (auto* q = add_.emit(p.f32(), {0, -.2f, 0}, fall + .05, .014, .014, random_)) {
                    q->mode = 1;
                    q->frame = 6;
                    q->stretch = .02f;
                    q->grav = 9.81f;
                    q->r = float(1.4 * e.shade + .4);
                    q->g = float(1.2 * e.shade + .5);
                    q->b = float(.9 * e.shade + .6);
                    q->flags = ParticleKillAtFloor;
                    q->fout = .98f;
                }
                e.drop = fall;
            }
        }
    }
}
} // namespace arp::jimao::native
