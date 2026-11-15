#pragma once

#include "source_effect_stream.h"
#include "source_level.h"

namespace arp::jimao::native {
class SourceThunderSink {
public:
    virtual ~SourceThunderSink() = default;
    virtual void thunder(double intensity) = 0;
};

struct SourceWeatherBudget {
    unsigned rainQuads, splashQuads;
};

// Nb/Fb: seeds, quality counts, eave drips, interior/skylight occlusion and
// thunder cadence. Vertex animation executes the original Slang effect profiles.
class SourceWeather final {
public:
    SourceWeather(SourceSceneBuilder&,
        SourceRandom&,
        double quality,
        unsigned maskTexture,
        SourceWeatherBudget,
        SourceThunderSink&);
    void setRain(double);
    void update(double delta,
        double cameraFov,
        unsigned height,
        std::span<const GroundInterior>,
        std::span<const SourceLevelSkyLight>);

    double rainLevel() const { return rain_; }

private:
    static core::pmr::Vector<SourceEffectAttributes> seeds(unsigned, unsigned, SourceRandom&);
    static PropEffect profile(SourceEffectProfile, unsigned maskTexture);
    SourceRandom random_;
    PropEffect rainEffect_, splashEffect_;
    SourceEffectStream rainStream_, splashStream_;
    SourceThunderSink& sink_;
    double rain_ = .6, target_ = .6, thunder_;
};
} // namespace arp::jimao::native
