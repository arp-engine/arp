#pragma once

#include "source_effect_stream.h"
#include "source_random.h"

namespace arp::jimao::native {
enum SourceParticleFlags : unsigned {
    ParticleBounce = 1,
    ParticleKillAtFloor = 2,
    ParticleStopAtFloor = 4
};

struct SourceParticle {
    float px = 0, py = 0, pz = 0, vx = 0, vy = 0, vz = 0, age = -1, life = 0, s0 = 0, s1 = 0,
          sk = 2, rot = 0, rotv = 0;
    float r = 1, g = 1, b = 1, a = 1, drag = 0, grav = 0, wind = 0, turb = 0, seed = 0, fin = 0,
          fout = .5f, stretch = .02f, shade = 1, key = 0, gy = 0;
    std::uint8_t frame = 0, mode = 0, flags = 0, ramp = 0;
};

// Rf preserves Float32 state writes, free-list order, first-frame age and stable
// back-to-front insertion ordering. Overflow is an explicit dropped admission.
class SourceParticlePool final {
public:
    SourceParticlePool(unsigned capacity, bool sorted);
    void clear();
    SourceParticle* emit(core::Vec3 position,
        core::Vec3 velocity,
        double life,
        double startSize,
        double endSize,
        SourceRandom&);
    void update(double delta, SourceEffectStream&, core::Vec3 eye, core::Vec3 wind, double time);

    unsigned size() const { return unsigned(order_.size()); }

    unsigned dropped() const { return dropped_; }

private:
    core::pmr::Vector<SourceParticle> particles_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint16_t> order_{&core::defaultCpuMemoryResource()},
        free_{&core::defaultCpuMemoryResource()};
    unsigned freeTop_ = 0, dropped_ = 0;
    bool sorted_;
};

class SourceTracerPool final {
public:
    explicit SourceTracerPool(unsigned capacity = 48);
    void clear();
    void add(core::Vec3 from, core::Vec3 to, core::Vec3 color, double speed, double width);
    void update(double delta,
        SourceEffectStream&,
        SourceRandom&,
        unsigned streakFrame = 7,
        unsigned glowFrame = 0);

    unsigned size() const { return unsigned(tracers_.size()); }

private:
    struct Tracer {
        float fx, fy, fz, dx, dy, dz, distance, speed, travel, length, width, r, g, b;
        std::uint8_t frames = 0;
    };

    core::pmr::Vector<Tracer> tracers_{&core::defaultCpuMemoryResource()};
    unsigned capacity_;
};
} // namespace arp::jimao::native
