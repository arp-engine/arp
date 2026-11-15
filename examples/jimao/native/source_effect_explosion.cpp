#include "core/diagnostics/diagnostic_error.h"
#include "source_effects.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
void SourceEffects::explosion(core::Vec3 point, double authoredScale)
{
    if (!std::isfinite(authoredScale))
        throw core::DiagnosticError("JIMAO-EFFECT-EXPLOSION-SCALE");
    const double scale = std::clamp(authoredScale, .4, 4.), root = std::sqrt(scale);
    const V p{point.x, point.y, point.z};
    const double ground = floor(p);
    const bool grounded = p.y - ground < 1.4 * scale;
    const double light = shade(p, V{0, 1, 0});
    services_.flash((p + V{0, .4, 0}).f32(), 16769712, 320 * scale, 10 + 9 * scale, .08);
    services_.flash((p + V{0, .4, 0}).f32(), 16747056, 55 * scale, 8 + 6 * scale, .45);
    const V center = p + V{0, .35 * scale, 0};
    glow(center, .055, 1.5 * scale, 2.3 * scale, {16, 13.5, 9.5}, 0);
    const auto frame = 2 + unsigned(random() * 2);
    glow(center, .05, 2.6 * scale, 4.2 * scale, {7, 5, 2.4}, frame);
    glow(center, .3, 3.5 * scale, 5.5 * scale, {.35, .2, .08}, 0);
    const auto flames = unsigned(std::floor(13 + 5 * scale + .5));
    for (unsigned i = 0; i < flames; ++i) {
        auto d = direction({0, 1, 0}, 1.6);
        if (grounded && d.y < -.1)
            d.y = -d.y * .5;
        const double speed = range(2.2, 7.5) * root, gain = range(.7, 1.15),
                     life = range(.55, 1.05), size = range(1.8, 2.7) * scale;
        if (auto* q = lit_.emit((center + d * (.3 * scale)).f32(),
                (d * speed + V{0, 1.4, 0}).f32(),
                life,
                .85 * scale,
                size,
                random_)) {
            q->frame = std::uint8_t(i % 4 == 0 ? 7 : unsigned(random() * 6));
            q->ramp = 2;
            q->r = float(5.8 * gain);
            q->g = float(2.4 * gain);
            q->b = float(.5 * gain);
            q->a = .96f;
            q->shade = float(2 + light);
            q->drag = 4;
            q->grav = -2.6f;
            q->wind = .6f;
            q->turb = 1.5f;
            q->rot = float(random() * 6.283);
            q->rotv = float((random() - .5) * 2.5);
            q->sk = 3;
            q->fin = 0;
            q->fout = .6f;
        }
    }
    for (unsigned i = 0; i < 5; ++i) {
        const auto d = direction({0, 1, 0}, 1.4);
        const double speed = range(2, 5) * root, life = range(.3, .55),
                     size = range(1.2, 1.8) * scale;
        if (auto* q = add_.emit((center + d * (.3 * scale)).f32(),
                {float(d.x * speed), float(std::abs(d.y) * speed + 1.2), float(d.z * speed)},
                life,
                .6 * scale,
                size,
                random_)) {
            q->frame = 5;
            q->ramp = 2;
            q->r = 2.4f;
            q->g = 1.1f;
            q->b = .3f;
            q->drag = 4;
            q->grav = -2.5f;
            q->rot = float(random() * 6.283);
            q->sk = 3;
            q->fout = .4f;
        }
    }
    const auto smokeCount = unsigned(std::floor(11 + 5 * scale + .5));
    for (unsigned i = 0; i < smokeCount; ++i) {
        const bool fast = i % 2 == 0;
        auto d = direction({0, 1, 0}, 1.4);
        if (grounded && d.y < 0)
            d.y = -d.y * .4;
        const double speed = (fast ? range(4.5, 9) : range(1.5, 5)) * root, color = range(.04, .1),
                     offset = fast ? .75 : .3, life = range(2.8, 4.8),
                     size = range(2.6, 4.2) * scale, rise = range(.8, 1.7);
        if (auto* q = lit(center + d * (offset * scale),
                d * speed + V{0, .8, 0},
                life,
                (fast ? .8 : 1.2) * scale,
                size,
                {color, color * .95, color * .9},
                fast ? .7 : .8,
                light,
                3.4,
                rise,
                1,
                i % 3 == 0 ? 7 : -1)) {
            q->fin = fast ? .025f : .16f;
            q->fout = .35f;
            q->turb = 1.2f;
        }
    }
    emitter(p + V{0, .3 * scale, 0}, SourceEmitterKind::Smolder, 1.3 + .3 * scale, scale, light);
    const auto sparks = std::min(90u, unsigned(std::floor(34 * scale + .5)));
    for (unsigned i = 0; i < sparks; ++i) {
        auto d = direction({0, 1, 0}, 1.5);
        if (grounded && d.y < 0)
            d.y = -d.y;
        const double speed = range(6, 26) * root, life = range(.5, 1.5), size = range(.014, .028);
        if (auto* q = spark(p + V{0, .05, 0}, d * speed, life, size, {40, 23, 8}, ParticleBounce)) {
            q->drag = 1.4f;
            q->stretch = .035f;
        }
    }
    for (unsigned i = 0; double(i) < 10 * scale; ++i) {
        const auto d = direction({0, 1, 0}, 1.2);
        const double speed = range(1, 5), life = range(1.4, 3);
        if (auto* q = add_.emit((p + V{0, .3, 0}).f32(),
                {float(d.x * speed), float(std::abs(d.y) * speed + 1), float(d.z * speed)},
                life,
                .035,
                .02,
                random_)) {
            q->frame = 0;
            q->ramp = 3;
            q->r = 9;
            q->g = 4;
            q->b = 1;
            q->drag = 1.2f;
            q->grav = .6f;
            q->turb = 3;
            q->wind = 1;
            q->fout = .5f;
        }
    }
    if (grounded) {
        const double y = ground + .015;
        ring({p.x, y, p.z}, .32, .6 * scale, 9 * scale, {1.6, 1.2, .75});
        const unsigned count = unsigned(std::floor(12 + 3 * scale + .5));
        for (unsigned i = 0; i < count; ++i) {
            const double angle = (i + random()) / count * 6.283, speed = range(5, 10) * root,
                         color = range(.42, .55), cs = std::cos(angle), sn = std::sin(angle),
                         vy = range(.2, .9), life = range(1.2, 2.2), size = range(1.2, 1.9) * scale;
            if (auto* q = lit({p.x + cs * .4 * scale, y + .2, p.z + sn * .4 * scale},
                    {cs * speed, vy, sn * speed},
                    life,
                    .4 * scale,
                    size,
                    {color, color * .96, color * .9},
                    .26,
                    light,
                    3,
                    .15,
                    .7,
                    -1))
                q->fin = .1f;
        }
        decals_.add({point.x, float(ground), point.z},
            {0, 1, 0},
            SourceImpactDecal::Scorch,
            random_,
            2.3 * scale,
            1,
            .92);
    }
    debrisBurst({p.x, std::max(p.y, ground + .1), p.z},
        {0, 1, 0},
        unsigned(std::floor(13 + 6 * scale + .5)),
        4,
        13 * root,
        {.04, .025, .04},
        {.13, .08, .13},
        {.07, .066, .062},
        1.1,
        ground);
    services_.explosion(point, authoredScale);
}
} // namespace arp::jimao::native
