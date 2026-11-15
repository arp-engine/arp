#include "source_effects.h"

#include "core/diagnostics/diagnostic_error.h"
#include "source_frame.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
void require(bool v, const char* id)
{
    if (!v)
        throw core::DiagnosticError(id);
}

RecipeVector3 vec(core::Vec3 p)
{
    return {p.x, p.y, p.z};
}

unsigned admitted(unsigned value, unsigned cap)
{
    require(value <= cap, "JIMAO-EFFECTS-SOURCE-BUDGET");
    return value;
}
} // namespace

PropEffect SourceEffects::effect(
    SourceSceneBuilder& scene, SourceEffectProfile profile, SourceEffectsBudget budget)
{
    PropEffect e;
    e.profile = profile;
    e.premultiplied = true;
    e.additive = profile == SourceEffectProfile::AddParticles;
    SourceEffectAtlasFactory atlasFactory(budget.atlasPixels);
    auto atlas = e.additive ? atlasFactory.additive() : atlasFactory.lit();
    e.texture = scene.imageTexture(atlas.extent, std::move(atlas.pixels), false, true, false);
    const auto slot = [&](unsigned i, double x, double y, double z, double w = 0) {
        e.uniforms[16 + i * 4] = float(x);
        e.uniforms[17 + i * 4] = float(y);
        e.uniforms[18 + i * 4] = float(z);
        e.uniforms[19 + i * 4] = float(w);
    };
    slot(3, 4, 2, .001, 1);
    if (!e.additive) {
        const double gain = 9 / 3.14159265358979323846 * .9;
        slot(0, gain, .72 * gain, .42 * gain);
        slot(1, .16 * .3 + .42 * .14, .22 * .3 + .47 * .14, .3 * .3 + .52 * .14);
        slot(2,
            .055 * .6 + .16 * .5 + .42 * .25,
            .085 * .6 + .22 * .5 + .47 * .25,
            .13 * .6 + .3 * .5 + .52 * .25);
        const auto sun = SourceFrameBuilder::sunDirection();
        slot(6, sun.x, sun.y, sun.z);
    }
    return e;
}

SourceEffects::SourceEffects(SourceSceneBuilder& scene,
    EnginePhysics& physics,
    const SourceGroundSampler& ground,
    SourceEffectServices& services,
    SourceShellSink& sounds,
    SourceRandom rng,
    SourceEffectsBudget budget)
    : scene_(scene), physics_(physics), ground_(ground), services_(services), random_(rng),
      litEffect_(effect(scene, SourceEffectProfile::LitParticles, budget)),
      addEffect_(effect(scene, SourceEffectProfile::AddParticles, budget)),
      litStream_(
          scene, litEffect_, admitted(1400, budget.lit), 10, SourceEffectQuadShape::Centered),
      addStream_(
          scene, addEffect_, admitted(3200, budget.additive), 20, SourceEffectQuadShape::Centered),
      lit_(1400, true), add_(3200 - 160, false), tracers_(admitted(48, budget.tracers)),
      debris_(scene, budget.geometry, admitted(256, budget.debris)),
      shells_(scene, physics, sounds, budget.geometry, admitted(60, budget.shells)),
      decals_(scene, budget.canvas, admitted(160, budget.decals))
{
    admitted(24, budget.emitters);
}

SourceEffects::V SourceEffects::direction(V input, double spread)
{
    const double x = random() * 2 - 1, y = random() * 2 - 1, z = random() * 2 - 1,
                 length = std::hypot(x, y, z),
                 a = spread * std::cbrt(random()) / (length == 0 ? 1 : length);
    const auto d = input + V{x * a, y * a, z * a};
    const double l = d.length();
    return l < 1e-4 ? input : d * (1 / l);
}

double SourceEffects::shade(V point, std::optional<V> normal)
{
    if (normal)
        point = point + *normal * .08;
    point.y += .03;
    return physics_.raycast(point.f32(), SourceFrameBuilder::sunDirection(), 90) ? .2 : 1;
}

double SourceEffects::floor(V p)
{
    p.y += .1;
    const auto hit = physics_.raycast(p.f32(), {0, -1, 0}, 12);
    return hit ? hit->position.y : -50;
}

SourceParticle* SourceEffects::lit(V p,
    V v,
    double life,
    double start,
    double end,
    V color,
    double alpha,
    double visibility,
    double drag,
    double rise,
    double wind,
    int frame)
{
    auto* q = lit_.emit(p.f32(), v.f32(), life, start, end, random_);
    if (!q)
        return nullptr;
    q->r = float(color.x);
    q->g = float(color.y);
    q->b = float(color.z);
    q->a = float(alpha);
    q->shade = float(visibility);
    q->drag = float(drag);
    q->grav = float(-rise);
    q->wind = float(wind);
    q->turb = .5f;
    q->rot = float(random() * 6.283);
    q->rotv = float((random() - .5) * 1.2);
    q->frame = std::uint8_t(frame < 0 ? unsigned(random() * 6) : unsigned(frame));
    q->fin = .06f;
    q->fout = .3f;
    q->sk = 2.5f;
    return q;
}

SourceParticle* SourceEffects::spark(V p, V v, double life, double size, V color, unsigned flags)
{
    auto* q = add_.emit(p.f32(), v.f32(), life, size, size * .5, random_);
    if (!q)
        return nullptr;
    q->mode = 1;
    q->frame = 1;
    q->stretch = .03f;
    q->grav = 9.81f;
    q->drag = .9f;
    q->ramp = 1;
    q->r = float(color.x * .6);
    q->g = float(color.y * .6);
    q->b = float(color.z * .6);
    q->fout = .55f;
    q->flags = std::uint8_t(flags);
    q->sk = 1;
    return q;
}

SourceParticle* SourceEffects::glow(
    V p, double life, double start, double end, V color, unsigned frame)
{
    auto* q = add_.emit(p.f32(), {}, life, start, end, random_);
    if (!q)
        return nullptr;
    q->frame = std::uint8_t(frame);
    q->r = float(color.x);
    q->g = float(color.y);
    q->b = float(color.z);
    q->fout = .2f;
    q->rot = float(random() * 6.283);
    q->sk = 1.5f;
    return q;
}

SourceParticle* SourceEffects::ring(V p, double life, double start, double end, V color)
{
    auto* q = add_.emit(p.f32(), {}, life, start, end, random_);
    if (!q)
        return nullptr;
    q->mode = 2;
    q->frame = 4;
    q->r = float(color.x);
    q->g = float(color.y);
    q->b = float(color.z);
    q->fout = .15f;
    q->fin = .08f;
    q->sk = 2.2f;
    q->rot = float(random() * 6.283);
    return q;
}

void SourceEffects::sparkBurst(V p,
    V n,
    unsigned count,
    double lo,
    double hi,
    double spread,
    double lifeLo,
    double lifeHi,
    V color,
    unsigned flags)
{
    for (unsigned i = 0; i < count; ++i) {
        const auto d = direction(n, spread);
        const double speed = range(lo, hi) * (.35 + .65 * random());
        const double life = range(lifeLo, lifeHi), size = range(.01, .02),
                     r = color.x * range(.6, 1.2), g = color.y * range(.6, 1.2);
        spark(p, d * speed, life, size, {r, g, color.z}, flags);
    }
}

void SourceEffects::debrisBurst(V p,
    V n,
    unsigned count,
    double lo,
    double hi,
    V minSize,
    V maxSize,
    V color,
    double spread,
    double ground)
{
    for (unsigned i = 0; i < count; ++i) {
        const auto d = direction(n, spread);
        const double speed = range(lo, hi), gain = range(.8, 1.15),
                     sx = range(minSize.x, maxSize.x), sy = range(minSize.y, maxSize.y),
                     sz = range(minSize.z, maxSize.z), life = range(3.5, 6);
        const auto v = d * speed + V{0, .8, 0};
        debris_.add((p + d * .02).f32(),
            v.f32(),
            {float(sx), float(sy), float(sz)},
            (color * gain).f32(),
            life,
            ground,
            random_);
    }
}

void SourceEffects::update(double dt, core::Vec3 eye, double fov, unsigned height)
{
    require(std::isfinite(dt) && dt >= 0 && std::isfinite(fov) && fov > 0 && fov < 180 && height,
        "JIMAO-EFFECTS-FRAME");
    time_ += dt;
    eye_ = eye;
    updateEmitters(dt);
    litStream_.begin();
    lit_.update(dt, litStream_, eye, {-.8f, 0, .3f}, time_);
    litStream_.end();
    addStream_.begin();
    add_.update(dt, addStream_, eye, {-.8f, 0, .3f}, time_);
    tracers_.update(dt, addStream_, random_);
    addStream_.end();
    debris_.update(dt);
    shells_.update(dt, random_);
    const auto px = float(2 * std::tan(fov * 3.14159265358979323846 / 360) / height);
    litEffect_.uniforms[30] = px;
    addEffect_.uniforms[30] = px;
    litStream_.uniforms(litEffect_);
    addStream_.uniforms(addEffect_);
}

void SourceEffects::clear()
{
    lit_.clear();
    add_.clear();
    tracers_.clear();
    debris_.clear();
    shells_.clear();
    decals_.clear();
    for (unsigned i = 0; i < emitters_.size(); ++i)
        if (emitters_[i].active)
            stopEmitter({i, emitters_[i].generation});
    litStream_.begin();
    litStream_.end();
    addStream_.begin();
    addStream_.end();
}

SourceEffectsStats SourceEffects::stats() const
{
    return {lit_.size(),
        add_.size(),
        tracers_.size(),
        debris_.live(),
        lit_.dropped(),
        add_.dropped(),
        droppedEmitters_};
}

void SourceEffects::shell(core::Vec3 p, core::Vec3 velocity)
{
    shells_.add(p, velocity, random_);
}

void SourceEffects::decal(
    core::Vec3 p, core::Vec3 n, SourceImpactDecal kind, std::optional<double> size)
{
    decals_.add(p, n, kind, random_, size);
}

void SourceEffects::sparks(core::Vec3 point, core::Vec3 normal, unsigned count)
{
    auto n = vec(normal);
    if (n.dot(n) < 1e-6)
        n = {0, 1, 0};
    n = n.normalized();
    const auto p = vec(point);
    sparkBurst(p, n, count, 5, 18, .6, .15, .5, {36, 22, 9}, ParticleBounce);
    glow(p, .05, .2, .35, {10, 6.5, 3}, 0);
}

void SourceEffects::smoke(core::Vec3 point, const SourceSmokeOptions& o)
{
    require(std::isfinite(o.size) && o.size > 0 && std::isfinite(o.life) && o.life > 0
            && std::isfinite(o.rise) && std::isfinite(o.alpha) && o.alpha >= 0 && o.alpha <= 1,
        "JIMAO-SMOKE-OPTIONS");
    const auto p = vec(point), v = vec(o.velocity), color = vec(o.color);
    const double light = shade(p);
    for (unsigned i = 0; i < o.count; ++i) {
        const V at{p.x + (random() - .5) * .2 * o.size,
            p.y + (random() - .5) * .2 * o.size,
            p.z + (random() - .5) * .2 * o.size},
            velocity{v.x + (random() - .5) * .4, v.y + random() * .3, v.z + (random() - .5) * .4};
        const double life = o.life * range(.75, 1.2), end = o.size * range(1, 1.5);
        lit(at, velocity, life, o.size * .3, end, color, o.alpha, light, 1.2, o.rise, 1, -1);
    }
}

double SourceEffects::dust(core::Vec3 point, core::Vec3 normal, double scale, core::Vec3 color)
{
    auto n = vec(normal);
    if (n.dot(n) < 1e-6)
        n = {0, 1, 0};
    n = n.normalized();
    const auto p = vec(point), rgb = vec(color);
    const double light = shade(p, n);
    for (unsigned i = 0; i < 8; ++i) {
        const auto d = direction(n, .5);
        const double speed = range(1, 4.5) * scale, gain = range(.85, 1.1), life = range(.5, 1.1),
                     end = range(.35, .7) * scale;
        lit(p + n * .03,
            d * speed,
            life,
            .08 * scale,
            end,
            rgb * gain,
            .9,
            light,
            3.5,
            .15,
            .6,
            i < 3 ? 7 : -1);
    }
    for (unsigned i = 0; i < 2; ++i) {
        const V velocity{
            n.x * .5 + (random() - .5) * .3, n.y * .5 + .1, n.z * .5 + (random() - .5) * .3};
        const double life = range(2.2, 3.6), end = range(.9, 1.5) * scale;
        lit(p + n * .15, velocity, life, .25 * scale, end, rgb, .28, light, 1.5, .1, 1, -1);
    }
    return light;
}

void SourceEffects::debris(core::Vec3 p,
    core::Vec3 normal,
    unsigned count,
    double size,
    double speed,
    core::Vec3 color,
    double spread)
{
    const auto n = vec(normal).normalized();
    debrisBurst(vec(p),
        n,
        std::min(count, 40u),
        speed * .4,
        speed * 1.3,
        {size * .4, size * .3, size * .4},
        {size * 1.2, size * .9, size * 1.2},
        vec(color),
        spread,
        floor(vec(p)));
}

void SourceEffects::splash(core::Vec3 point, double scale)
{
    require(std::isfinite(scale) && scale > 0, "JIMAO-SPLASH-SCALE");
    const auto p = vec(point);
    const double light = shade(p, V{0, 1, 0}), root = std::sqrt(scale);
    for (unsigned i = 0; i < 5; ++i) {
        const double size = range(.35, .6) * scale;
        const V at{p.x + (random() - .5) * .08 * scale,
            p.y + .1 * scale,
            p.z + (random() - .5) * .08 * scale},
            velocity{(random() - .5) * .5, range(1.6, 2.8) * root, (random() - .5) * .5};
        const double life = range(.4, .65);
        if (auto* q = lit(
                at, velocity, life, size * .3, size, {.72, .78, .84}, .95, light, .5, -7, 0, 6)) {
            q->rot = float((random() - .5) * .3);
            q->rotv = 0;
            q->turb = 0;
            q->sk = 3;
            q->fout = .4f;
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        const V velocity{(random() - .5) * .6, .5, (random() - .5) * .6};
        const double life = range(.7, 1.1);
        lit(p + V{0, .15 * scale, 0},
            velocity,
            life,
            .2 * scale,
            .7 * scale,
            {.7, .75, .8},
            .14,
            light,
            2,
            0,
            .8,
            -1);
    }
    const unsigned count = unsigned(std::floor(14 * std::min(scale, 1.6) + .5));
    for (unsigned i = 0; i < count; ++i) {
        const auto d = direction({0, 1, 0}, .75);
        const double speed = range(1.5, 4.8) * root, life = range(.5, 1), size = range(.012, .024);
        if (auto* q = add_.emit((p + V{0, .03, 0}).f32(),
                {float(d.x * speed), float(std::abs(d.y) * speed), float(d.z * speed)},
                life,
                size,
                .01,
                random_)) {
            q->mode = 1;
            q->frame = 6;
            q->stretch = .012f;
            q->grav = 9.81f;
            q->drag = .4f;
            q->r = float(1.9 * light + .35);
            q->g = float(1.5 * light + .45);
            q->b = float(1.05 * light + .55);
            q->fout = .7f;
            q->flags = ParticleKillAtFloor;
            q->sk = 1;
            q->gy = float(p.y);
        }
    }
    ring(p + V{0, .012, 0},
        .9,
        .12 * scale,
        1.5 * scale,
        {.3 * light + .08, .27 * light + .09, .22 * light + .1});
    if (auto* q = ring(p + V{0, .012, 0},
            1.3,
            .05 * scale,
            scale,
            {.2 * light + .05, .18 * light + .06, .15 * light + .07}))
        q->fin = .35f;
}

void SourceEffects::tracer(core::Vec3 from,
    core::Vec3 to,
    core::Vec3 color,
    double intensity,
    double speed,
    double width,
    bool trail)
{
    tracers_.add(from, to, core::scale(color, float(intensity)), speed, width);
    if (time_ - lastTrail_ > .07 && trail) {
        lastTrail_ = time_;
        const auto start = vec(from), delta = vec(to) - start;
        const double length = delta.length();
        if (length > 2) {
            const auto n = delta * (1 / length);
            const double end = std::min(length, 7.), light = shade(start);
            for (unsigned i = 0; i < 5; ++i) {
                const double distance = .6 + (i + random()) / 5 * (end - .6), life = range(.45, .8),
                             size = range(.12, .2);
                if (auto* q = lit(start + n * distance,
                        {n.x * .6, .05, n.z * .6},
                        life,
                        .04,
                        size,
                        {.6, .6, .62},
                        .1,
                        light,
                        2,
                        .1,
                        .7,
                        -1))
                    q->fin = .25f;
            }
        }
    }
}

void SourceEffects::muzzleFlash(
    core::Vec3 point, core::Vec3 directionValue, double scale, core::Vec3 color)
{
    auto n = vec(directionValue);
    if (n.dot(n) < 1e-6)
        n = {0, 0, -1};
    n = n.normalized();
    const auto p = vec(point), rgb = vec(color);
    glow(p + n * (.1 * scale), .045, .75 * scale, 1.15 * scale, rgb * 34, 2);
    glow(p + n * (.14 * scale), .035, .5 * scale, .85 * scale, rgb * 22, 3);
    glow(p + n * (.05 * scale),
        .045,
        .13 * scale,
        .2 * scale,
        {22, 22 * (rgb.y + .25), 22 * (rgb.z + .3)},
        0);
    glow(p, .05, .8 * scale, 1.1 * scale, rgb * .4, 0);
    if (auto* q = add_.emit(
            (p + n * (.4 * scale)).f32(), (n * -1).f32(), .04, .11 * scale, .14 * scale, random_)) {
        q->mode = 1;
        q->frame = 7;
        q->stretch = float(.9 * scale);
        q->r = float(18 * rgb.x);
        q->g = float(18 * rgb.y);
        q->b = float(18 * rgb.z);
        q->fout = .3f;
    }
    for (unsigned i = 0; i < 3; ++i) {
        const auto d = direction(n, .25);
        const double speed = range(8, 22), life = range(.08, .22);
        spark(p, d * speed, life, .012, {30, 18, 7}, 0);
    }
    const double life = range(.5, .9);
    lit(p + n * .2,
        {n.x * 1.5, n.y * 1.5 + .2, n.z * 1.5},
        life,
        .08 * scale,
        .45 * scale,
        {.5, .5, .52},
        .16,
        1,
        3,
        .3,
        .8,
        -1);
    services_.flash((p + n * .25).f32(), 16756832, 16 * scale, 7 * scale, .05);
}

void SourceEffects::step(core::Vec3 p, std::string_view surface, bool sprint)
{
    if (surface == "water" || ground_.isPuddle(p.x, p.z))
        splash({p.x, std::max(0.f, p.y), p.z}, sprint ? .55 : .4);
}

void SourceEffects::land(core::Vec3 p, std::string_view surface, double speed)
{
    p.y = std::max(0.f, p.y);
    if (surface == "water" || ground_.isPuddle(p.x, p.z))
        splash(p, .9);
    else if (speed > 5) {
        const auto at = vec(p);
        const double light = shade(at, V{0, 1, 0});
        for (unsigned i = 0; i < 6; ++i) {
            const double angle = random() * 6.283, cs = std::cos(angle), sn = std::sin(angle),
                         life = range(.7, 1.2), end = range(.5, .8);
            lit(at + V{cs * .2, .08, sn * .2},
                {cs * 1.6, .3, sn * 1.6},
                life,
                .15,
                end,
                {.45, .44, .42},
                .22,
                light,
                3,
                .1,
                .8,
                -1);
        }
    }
}
} // namespace arp::jimao::native
