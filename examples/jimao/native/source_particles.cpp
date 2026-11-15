#include "source_particles.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
void require(bool ok, const char* id)
{
    if (!ok)
        throw core::DiagnosticError(id);
}

bool finite(core::Vec3 p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

SourceEffectAttributes quad(double x,
    double y,
    double z,
    double size,
    double ax,
    double ay,
    double az,
    double roll,
    double r,
    double g,
    double b,
    double alpha,
    unsigned frame,
    unsigned mode,
    double age,
    double shade)
{
    return {{float(x), float(y), float(z), float(size)},
        {float(ax), float(ay), float(az), float(roll)},
        {float(r), float(g), float(b), float(alpha)},
        {float(frame), float(mode), float(age), float(shade)}};
}
} // namespace

SourceParticlePool::SourceParticlePool(unsigned capacity, bool sorted) : sorted_(sorted)
{
    require(capacity && capacity <= std::numeric_limits<std::uint16_t>::max(),
        "JIMAO-PARTICLE-POOL-CAPACITY");
    particles_.resize(capacity);
    order_.reserve(capacity);
    free_.resize(capacity);
    clear();
}

void SourceParticlePool::clear()
{
    order_.clear();
    freeTop_ = unsigned(particles_.size());
    for (unsigned i = 0; i < freeTop_; ++i)
        free_[i] = std::uint16_t(freeTop_ - 1 - i);
    dropped_ = 0;
}

SourceParticle* SourceParticlePool::emit(
    core::Vec3 pos, core::Vec3 vel, double life, double start, double end, SourceRandom& rng)
{
    require(finite(pos) && finite(vel) && std::isfinite(life) && life > 0 && std::isfinite(start)
            && start >= 0 && std::isfinite(end) && end >= 0,
        "JIMAO-PARTICLE-EMIT-CONTRACT");
    if (!freeTop_) {
        ++dropped_;
        return nullptr;
    }
    const auto index = free_[--freeTop_];
    order_.push_back(index);
    auto& p = particles_[index];
    p = SourceParticle{};
    p.px = pos.x;
    p.py = pos.y;
    p.pz = pos.z;
    p.vx = vel.x;
    p.vy = vel.y;
    p.vz = vel.z;
    p.life = float(life);
    p.s0 = float(start);
    p.s1 = float(end);
    p.seed = float(rng.next() * 100);
    return &p;
}

void SourceParticlePool::update(
    double dt, SourceEffectStream& stream, core::Vec3 eye, core::Vec3 wind, double time)
{
    require(std::isfinite(dt) && dt >= 0 && finite(eye) && finite(wind) && std::isfinite(time),
        "JIMAO-PARTICLE-FRAME-CONTRACT");
    std::size_t active = 0;
    for (const auto index : order_) {
        auto& p = particles_[index];
        if (p.age < 0)
            p.age = 0;
        else {
            p.age = float(p.age + dt);
            if (p.age >= p.life) {
                free_[freeTop_++] = index;
                continue;
            }
            const double drag = 1 - std::exp(-p.drag * dt), w = p.wind;
            p.vx = float(p.vx + (double(wind.x) * w - p.vx) * drag);
            p.vy = float(p.vy + (double(wind.y) * w - p.vy) * drag);
            p.vz = float(p.vz + (double(wind.z) * w - p.vz) * drag);
            p.vy = float(p.vy - p.grav * dt);
            if (p.turb > 0) {
                const double seed = p.seed;
                p.vx = float(p.vx + std::sin(p.py * 2.3 + seed + time * 1.7) * p.turb * dt);
                p.vz = float(p.vz + std::cos(p.px * 1.9 + seed * 1.3 + time * 1.3) * p.turb * dt);
                p.vy =
                    float(p.vy + std::sin(p.pz * 2.1 + seed * .7 + time * 2.1) * p.turb * .4 * dt);
            }
            p.px = float(p.px + p.vx * dt);
            p.py = float(p.py + p.vy * dt);
            p.pz = float(p.pz + p.vz * dt);
            p.rot = float(p.rot + p.rotv * dt);
            const double floor = p.gy + .012;
            if (p.flags && p.py < floor) {
                if (p.flags & ParticleKillAtFloor) {
                    free_[freeTop_++] = index;
                    continue;
                }
                if (p.flags & ParticleBounce) {
                    p.py = float(floor);
                    if (p.vy < 0) {
                        p.vy = float(-double(p.vy) * (.25 + std::fmod(p.seed, 1.) * .3));
                        p.vx = float(p.vx * .65);
                        p.vz = float(p.vz * .65);
                    }
                } else if (p.flags & ParticleStopAtFloor) {
                    p.py = float(floor);
                    p.vx = p.vy = p.vz = 0;
                }
            }
        }
        if (sorted_) {
            const double dx = double(p.px) - eye.x, dy = double(p.py) - eye.y,
                         dz = double(p.pz) - eye.z;
            p.key = float(dx * dx + dy * dy + dz * dz);
        }
        order_[active++] = index;
    }
    order_.resize(active);
    if (sorted_)
        for (std::size_t i = 1; i < active; ++i) {
            const auto index = order_[i];
            const auto key = particles_[index].key;
            std::size_t j = i;
            while (j && particles_[order_[j - 1]].key < key) {
                order_[j] = order_[j - 1];
                --j;
            }
            order_[j] = index;
        }
    for (auto index : order_) {
        const auto& p = particles_[index];
        const double age = double(p.age) / p.life, left = 1 - age, t = 1 - std::pow(left, p.sk),
                     size = p.s0 + (double(p.s1) - p.s0) * t;
        double alpha = p.a;
        if (p.fin > 0 && age < p.fin)
            alpha *= age / p.fin;
        if (age > p.fout) {
            const double q = 1 - (age - p.fout) / (1 - p.fout);
            alpha *= q * q * (3 - 2 * q);
        }
        double r = p.r, g = p.g, b = p.b;
        if (p.ramp == 1) {
            r *= std::pow(left, .5);
            g *= std::pow(left, 1.4);
            b *= std::pow(left, 3);
        } else if (p.ramp == 2) {
            const double q = 1 - std::pow(age, 1.6), k = q * std::sqrt(q);
            r *= k;
            g *= (.22 + .78 * std::pow(q, 1.3)) * k;
            b *= (.04 + .96 * std::pow(q, 3.5)) * k;
        } else if (p.ramp == 3) {
            const double q = .55 + .45 * std::sin(time * 17 + p.seed * 9);
            r *= q;
            g *= q * (.6 + .4 * left);
            b *= q * left;
        }
        const double ax = p.mode == 1 ? double(p.vx) * p.stretch : 0,
                     ay = p.mode == 1 ? double(p.vy) * p.stretch : 1,
                     az = p.mode == 1 ? double(p.vz) * p.stretch : 0;
        if (!stream.push(quad(p.px,
                p.py,
                p.pz,
                size,
                ax,
                ay,
                az,
                p.rot,
                r,
                g,
                b,
                alpha,
                p.frame,
                p.mode,
                age,
                p.shade)))
            break;
    }
}

SourceTracerPool::SourceTracerPool(unsigned capacity) : capacity_(capacity)
{
    require(capacity > 0, "JIMAO-TRACER-CAPACITY");
    tracers_.reserve(capacity);
}

void SourceTracerPool::clear()
{
    tracers_.clear();
}

void SourceTracerPool::add(
    core::Vec3 from, core::Vec3 to, core::Vec3 color, double speed, double width)
{
    require(finite(from) && finite(to) && finite(color) && std::isfinite(speed) && speed > 0
            && std::isfinite(width) && width > 0,
        "JIMAO-TRACER-EMIT-CONTRACT");
    const double x = double(to.x) - from.x, y = double(to.y) - from.y, z = double(to.z) - from.z,
                 d = std::sqrt(x * x + y * y + z * z);
    if (d < .001)
        return;
    Tracer t{from.x,
        from.y,
        from.z,
        float(x / d),
        float(y / d),
        float(z / d),
        float(d),
        float(speed),
        0,
        float(std::clamp(speed * .022, 2., 7.)),
        float(width),
        color.x,
        color.y,
        color.z};
    if (tracers_.size() == capacity_)
        tracers_[0] = t;
    else
        tracers_.push_back(t);
}

void SourceTracerPool::update(
    double dt, SourceEffectStream& stream, SourceRandom& rng, unsigned streak, unsigned glow)
{
    require(std::isfinite(dt) && dt >= 0, "JIMAO-TRACER-DELTA");
    for (std::size_t i = 0; i < tracers_.size();) {
        auto& t = tracers_[i];
        if (t.frames == 0)
            t.travel = float(std::min(
                double(t.distance), t.speed * std::max(dt, .008) * (.35 + rng.next() * .4)));
        else
            t.travel = float(t.travel + t.speed * dt);
        double head = std::min(double(t.travel), double(t.distance)),
               tail = std::max(0., double(t.travel) - t.length);
        if (tail >= t.distance) {
            if (t.frames >= 2) {
                t = tracers_.back();
                tracers_.pop_back();
                continue;
            }
            tail = std::max(0., t.distance - t.length * .5);
            head = t.distance;
        }
        t.frames = std::uint8_t(std::min(250u, unsigned(t.frames) + 1));
        const double midpoint = (head + tail) * .5, length = std::max(head - tail, .05),
                     x = t.fx + t.dx * midpoint, y = t.fy + t.dy * midpoint,
                     z = t.fz + t.dz * midpoint;
        stream.push(quad(x,
            y,
            z,
            t.width,
            t.dx * length,
            t.dy * length,
            t.dz * length,
            0,
            t.r,
            t.g,
            t.b,
            1,
            streak,
            1,
            0,
            5));
        stream.push(quad(x,
            y,
            z,
            t.width * 6,
            t.dx * length * 1.05,
            t.dy * length * 1.05,
            t.dz * length * 1.05,
            0,
            t.r * .04,
            t.g * .032,
            t.b * .028,
            1,
            streak,
            1,
            0,
            28));
        stream.push(quad(t.fx + t.dx * head,
            t.fy + t.dy * head,
            t.fz + t.dz * head,
            t.width * 5,
            0,
            1,
            0,
            0,
            t.r * .2,
            t.g * .16,
            t.b * .12,
            1,
            glow,
            0,
            0,
            1));
        ++i;
    }
}
} // namespace arp::jimao::native
