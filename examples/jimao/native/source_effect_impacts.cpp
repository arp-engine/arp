#include "source_effects.h"

#include <cmath>

namespace arp::jimao::native {
void SourceEffects::impact(
    core::Vec3 point, core::Vec3 normal, std::string_view surface, core::Vec3 incoming, bool enemy)
{
    V p{point.x, point.y, point.z}, n{normal.x, normal.y, normal.z},
        d{incoming.x, incoming.y, incoming.z};
    if (n.dot(n) < 1e-6)
        n = {0, 1, 0};
    n = n.normalized();
    d = d.dot(d) > 1e-6 ? d.normalized() : n * -1;
    const auto reflected = (d - n * (2 * d.dot(n))).normalized();
    if (enemy)
        surface = "enemy";
    if (surface != "enemy" && surface != "water" && n.y > .7 && ground_.isPuddle(p.x, p.z)
        && p.y < .08)
        surface = "water";
    const V eye{eye_.x, eye_.y, eye_.z};
    const bool distant = (eye - p).dot(eye - p) > 3025;
    const double density = distant ? .5 : 1;
    if (surface == "metal") {
        const auto direction = (reflected + n * .6).normalized();
        sparkBurst(p,
            direction,
            unsigned(std::floor(18 * density + .5)),
            6,
            24,
            .55,
            .1,
            .38,
            {40, 25, 10.5},
            0);
        const auto slowCount = 2 + unsigned(random() * 2);
        sparkBurst(p, direction, slowCount, 9, 18, .9, .7, 1.3, {32, 18, 7}, ParticleBounce);
        glow(p + n * .03, .05, .25, .45, {16, 11, 5.5}, 0);
        const auto frame = 2 + unsigned(random() * 2);
        glow(p + n * .04, .04, .35, .5, {9, 6, 2.6}, frame);
        if (time_ - lastImpactFlash_ > .09) {
            lastImpactFlash_ = time_;
            services_.flash((p + n * .12).f32(), 16760944, 10, 5, .05);
        }
        const double light = shade(p, n);
        for (unsigned i = 0; i < 2; ++i) {
            const V v{
                n.x * .8 + (random() - .5) * .5, n.y * .8 + .2, n.z * .8 + (random() - .5) * .5};
            const double life = range(.5, .9), size = range(.3, .5);
            lit(p + n * .04, v, life, .06, size, {.4, .4, .41}, .4, light, 2.5, .3, .8, -1);
        }
        if (!distant)
            debrisBurst(p,
                n,
                2,
                1.5,
                4,
                {.012, .003, .01},
                {.03, .005, .025},
                {.2, .21, .23},
                .8,
                floor(p));
        decals_.add(point, n.f32(), SourceImpactDecal::Metal, random_);
    } else if (surface == "wood") {
        const double light = dust(point, n.f32(), .75, {.5f, .42f, .32f});
        debrisBurst(p,
            n,
            distant ? 3 : 7,
            2,
            6,
            {.004, .03, .004},
            {.009, .1, .012},
            {.62, .5, .33},
            .7,
            floor(p));
        if (light > .5 && random() < .3)
            glow(p, .04, .1, .2, {3, 2, 1}, 0);
        decals_.add(point, n.f32(), SourceImpactDecal::Wood, random_);
    } else if (surface == "water")
        splash(point, 1);
    else if (surface == "rubber" || surface == "dirt") {
        const double light = shade(p, n);
        const V color = surface == "dirt" ? V{.3, .25, .19} : V{.14, .14, .14};
        for (unsigned i = 0; i < 5; ++i) {
            const auto d = direction(n, .6);
            const double speed = range(.6, 2.6), life = range(.5, 1), size = range(.3, .55);
            lit(p + n * .03,
                d * speed,
                life,
                .07,
                size,
                color,
                .85,
                light,
                3.5,
                .1,
                .6,
                i < 2 ? 7 : -1);
        }
        debrisBurst(p, n, 3, 1.5, 4, {.01, .008, .01}, {.03, .02, .03}, color * .8, .7, floor(p));
        decals_.add(point, n.f32(), SourceImpactDecal::Soot, random_, .2, 1, .8);
    } else if (surface == "glass") {
        for (unsigned i = 0; i < 12; ++i) {
            const auto d = direction(n, .9);
            const double speed = range(1.5, 6), life = range(.4, .9), size = range(.012, .02);
            if (auto* q = add_.emit(point, (d * speed).f32(), life, size, .008, random_)) {
                q->mode = 1;
                q->frame = 6;
                q->stretch = .01f;
                q->grav = 9.81f;
                q->r = 2.6f;
                q->g = 2.7f;
                q->b = 2.8f;
                q->flags = ParticleKillAtFloor;
                q->ramp = 3;
            }
        }
        debrisBurst(
            p, n, 4, 1.5, 5, {.01, .002, .01}, {.03, .004, .03}, {.62, .72, .74}, .8, floor(p));
        const double light = shade(p, n);
        lit(p,
            {n.x * .6, n.y * .6 + .2, n.z * .6},
            .6,
            .08,
            .4,
            {.75, .8, .82},
            .2,
            light,
            2.5,
            .2,
            .8,
            -1);
        decals_.add(point, n.f32(), SourceImpactDecal::Glass, random_);
    } else if (surface == "enemy") {
        const auto d = (reflected + n * .8).normalized();
        sparkBurst(
            p, d, unsigned(std::floor(13 * density + .5)), 5, 20, .9, .12, .45, {42, 29, 14}, 0);
        sparkBurst(p, d, 2, 6, 12, 1, .6, 1.1, {32, 18, 7}, ParticleBounce);
        glow(p, .06, .3, .55, {18, 12, 6}, 0);
        const auto frame = 2 + unsigned(random() * 2);
        glow(p, .04, .3, .45, {8, 5, 2.4}, frame);
        if (time_ - lastImpactFlash_ > .09) {
            lastImpactFlash_ = time_;
            services_.flash(point, 16756832, 8, 4.5, .05);
        }
        const double light = shade(p, n);
        for (unsigned i = 0; i < 2; ++i) {
            const V velocity{
                n.x * .5 + (random() - .5) * .4, n.y * .5 + .3, n.z * .5 + (random() - .5) * .4};
            const double life = range(.6, 1.1), size = range(.3, .5);
            lit(p, velocity, life, .06, size, {.13, .13, .14}, .65, light, 2.2, .5, .9, -1);
        }
        if (!distant) {
            const bool copper = random() < .35;
            debrisBurst(p,
                n,
                3,
                2,
                6,
                {.012, .004, .012},
                {.035, .008, .03},
                {.6, copper ? .2 : .62, copper ? .05 : .64},
                .8,
                floor(p));
        }
    } else {
        // The source's explicit default material response is concrete.
        dust(point, n.f32(), 1, {.52f, .5f, .47f});
        debrisBurst(p,
            n,
            distant ? 2 : 4,
            1.5,
            5.5,
            {.012, .008, .012},
            {.035, .02, .035},
            {.42, .41, .39},
            .7,
            floor(p));
        const auto directionBase = (reflected + n * .7).normalized();
        for (unsigned i = 0; i < 4; ++i) {
            const auto d = direction(directionBase, .5);
            const double speed = range(3, 9), life = range(.25, .45);
            if (auto* q = lit(p, d * speed, life, .03, .09, {.6, .58, .54}, .7, 1, 2, -6, .2, 7))
                q->turb = 0;
        }
        if (random() < .3)
            sparkBurst(p, directionBase, 3, 4, 10, .6, .08, .2, {26, 15, 6}, 0);
        decals_.add(point, n.f32(), SourceImpactDecal::Concrete, random_);
    }
}
} // namespace arp::jimao::native
