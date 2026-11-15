#include "source_weather.h"

#include "core/diagnostics/diagnostic_error.h"
#include "source_frame.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
unsigned count(double quality, unsigned multiplier, unsigned drips, unsigned budget)
{
    if (!std::isfinite(quality) || quality <= 0)
        throw core::DiagnosticError("JIMAO-WEATHER-QUALITY");
    const double n = std::floor(multiplier * std::max(.15, quality) + .5) + drips;
    if (n > budget || n > std::numeric_limits<unsigned>::max())
        throw core::DiagnosticError("JIMAO-WEATHER-QUAD-BUDGET");
    return unsigned(n);
}

void slot(PropEffect& e, unsigned index, float x, float y, float z, float w = 0)
{
    const auto offset = 16 + index * 4;
    e.uniforms[offset] = x;
    e.uniforms[offset + 1] = y;
    e.uniforms[offset + 2] = z;
    e.uniforms[offset + 3] = w;
}
} // namespace

core::pmr::Vector<SourceEffectAttributes> SourceWeather::seeds(
    unsigned normal, unsigned drips, SourceRandom& rng)
{
    core::pmr::Vector<SourceEffectAttributes> values{&core::defaultCpuMemoryResource()};
    values.resize(normal + drips);
    for (auto& a : values)
        for (auto& x : a.a)
            x = float(rng.next());
    for (unsigned i = normal; i < normal + drips; ++i)
        values[i].a[3] = -1;
    return values;
}

PropEffect SourceWeather::profile(SourceEffectProfile kind, unsigned texture)
{
    PropEffect e;
    e.profile = kind;
    const auto sun = SourceFrameBuilder::sunDirection();
    slot(e, 6, sun.x, sun.y, sun.z);
    slot(e, 1, 1.9f, .72f * 1.9f, .42f * 1.9f);
    slot(e, 2, .42f * .15f, .47f * .15f, .52f * .15f);
    slot(e, 3, .6f, .002f, 0);
    if (kind == SourceEffectProfile::Rain) {
        slot(e, 4, -2.6f, -9.4f, 1.1f);
        slot(e, 5, 26, 15, 26);
        for (unsigned i = 0; i < 8; ++i)
            slot(e, 16 + i, 0, 0, -1, -1);
    } else {
        e.texture = texture;
        slot(e, 4, -44, -40, 1.f / 80);
    }
    return e;
}

SourceWeather::SourceWeather(SourceSceneBuilder& scene,
    SourceRandom& rng,
    double quality,
    unsigned mask,
    SourceWeatherBudget budget,
    SourceThunderSink& sink)
    : random_(rng.fork()), rainEffect_(profile(SourceEffectProfile::Rain, mask)),
      splashEffect_(profile(SourceEffectProfile::Splash, mask)),
      rainStream_(scene,
          rainEffect_,
          count(quality, 9000, 260, budget.rainQuads),
          900,
          SourceEffectQuadShape::RainStrip,
          seeds(count(quality, 9000, 0, budget.rainQuads), 260, random_)),
      splashStream_(scene,
          splashEffect_,
          count(quality, 900, 0, budget.splashQuads),
          890,
          SourceEffectQuadShape::RainStrip,
          seeds(count(quality, 900, 0, budget.splashQuads), 0, random_)),
      sink_(sink), thunder_(22 + random_.next() * 25)
{}

void SourceWeather::setRain(double value)
{
    if (!std::isfinite(value))
        throw core::DiagnosticError("JIMAO-WEATHER-RAIN");
    target_ = std::clamp(value, 0., 1.);
}

void SourceWeather::update(double dt,
    double fov,
    unsigned height,
    std::span<const GroundInterior> interiors,
    std::span<const SourceLevelSkyLight> sky)
{
    if (!std::isfinite(dt) || dt < 0 || !std::isfinite(fov) || fov <= 0 || fov >= 180 || !height
        || interiors.size() > 4 || sky.size() > 8)
        throw core::DiagnosticError("JIMAO-WEATHER-FRAME-CONTRACT");
    rain_ += (target_ - rain_) * std::min(1., dt * .8);
    slot(rainEffect_,
        3,
        float(rain_),
        float(2 * std::tan(fov * 3.14159265358979323846 / 360) / height),
        interiors.empty() ? 0 : 1);
    slot(splashEffect_, 3, float(rain_), 0, 0);
    for (unsigned i = 0; i < 4; ++i) {
        core::Vec3 lo{}, hi{};
        if (i < interiors.size()) {
            lo = interiors[i].minimum + core::Vec3{-.15f, -1, -.15f};
            hi = interiors[i].maximum + core::Vec3{.15f, .3f, .15f};
        }
        for (auto* e : {&rainEffect_, &splashEffect_}) {
            slot(*e, 8 + i, lo.x, lo.y, lo.z);
            slot(*e, 12 + i, hi.x, hi.y, hi.z);
        }
    }
    for (unsigned i = 0; i < 8; ++i) {
        if (i < sky.size()) {
            const auto& s = sky[i];
            if (!std::isfinite(s.width) || s.width <= 0 || !std::isfinite(s.depth) || s.depth <= 0)
                throw core::DiagnosticError("JIMAO-WEATHER-SKYLIGHT");
            slot(rainEffect_,
                16 + i,
                float(s.x),
                float(s.z),
                float(s.width * .5),
                float(s.depth * .5));
        } else
            slot(rainEffect_, 16 + i, 0, 0, -1, -1);
    }
    rainStream_.uniforms(rainEffect_);
    splashStream_.uniforms(splashEffect_);
    rainStream_.visible(rain_ > .01);
    splashStream_.visible(rain_ > .01);
    thunder_ -= dt;
    if (thunder_ <= 0) {
        thunder_ = 30 + random_.next() * 30;
        sink_.thunder(.3 + .7 * random_.next());
    }
}
} // namespace arp::jimao::native
