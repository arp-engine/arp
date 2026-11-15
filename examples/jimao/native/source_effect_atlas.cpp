#include "source_effect_atlas.h"

#include "core/diagnostics/diagnostic_error.h"
#include "source_random.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
double smooth(double a, double b, double x)
{
    const double t = std::clamp((x - a) / (b - a), 0., 1.);
    return t * t * (3 - 2 * t);
}

class EffectNoise final {
public:
    explicit EffectNoise(unsigned seed) : rng_(seed)
    {
        for (auto& value : table_)
            value = float(rng_.next());
    }

    double random() { return rng_.next(); }

    double noise(double x, double y) const
    {
        const double ix = std::floor(x), iy = std::floor(y), fx = x - ix, fy = y - iy,
                     u = fx * fx * (3 - 2 * fx), v = fy * fy * (3 - 2 * fy);
        const auto wrap = [](double value) {
            return unsigned(std::fmod(std::fmod(value, 64.) + 64., 64.));
        };
        const auto x0 = wrap(ix), x1 = wrap(ix + 1), y0 = wrap(iy) * 64, y1 = wrap(iy + 1) * 64;
        const double a = table_[y0 + x0], b = table_[y0 + x1], c = table_[y1 + x0],
                     d = table_[y1 + x1];
        return a + (b - a) * u + (c - a + (a - b - c + d) * u) * v;
    }

    double fbm(double x, double y, unsigned octaves = 4) const
    {
        double sum = 0, amplitude = .5, total = 0;
        for (unsigned i = 0; i < octaves; ++i) {
            sum += noise(x, y) * amplitude;
            total += amplitude;
            x = x * 2.03 + 17.1;
            y = y * 2.03 + 9.7;
            amplitude *= .5;
        }
        return sum / total;
    }

private:
    SourceRandom rng_;
    std::array<float, 4096> table_{};
};
} // namespace

SourceEffectAtlas SourceEffectAtlasFactory::allocate(unsigned n) const
{
    const auto count = std::uint64_t(n) * n * 8;
    if (n < 4 || n > std::numeric_limits<unsigned>::max() / 4 || count > maximumPixels_
        || count > std::numeric_limits<std::size_t>::max() / 4)
        throw core::DiagnosticError("JIMAO-EFFECT-ATLAS-BUDGET");
    SourceEffectAtlas out;
    out.extent = {n * 4, n * 2};
    out.pixels.resize(std::size_t(count) * 4);
    return out;
}

SourceEffectAtlas SourceEffectAtlasFactory::lit(unsigned n) const
{
    auto out = allocate(n);
    EffectNoise noise(9173);
    core::pmr::Vector<float> height(std::size_t(n) * n, &core::defaultCpuMemoryResource()),
        coverage(height.size(), &core::defaultCpuMemoryResource()),
        thickness(height.size(), &core::defaultCpuMemoryResource());
    for (unsigned tile = 0; tile < 8; ++tile) {
        const double ox = tile * 13.37 + 3.1, oy = tile * 7.77 + 1.3;
        for (unsigned y = 0; y < n; ++y)
            for (unsigned x = 0; x < n; ++x) {
                const double u = (x + .5) / n * 2 - 1, v = (y + .5) / n * 2 - 1,
                             edge = 1 - smooth(.78, .98, std::max(std::abs(u), std::abs(v)));
                double a, b, h;
                if (tile == 6) {
                    const double t = v * .5 + .5, width = .16 + .5 * t * t,
                                 warp = (noise.fbm(u * 2 + ox, t * 2 + oy, 3) - .5) * .25,
                                 shape = 1 - smooth(width * .3, width, std::abs(u + warp * t)),
                                 f = noise.fbm(u * 9 + ox, t * 2.2 + oy, 4),
                                 tip = 1
                        - smooth(.55, .95, t - (noise.noise(u * 6 + ox, 3.3) - .5) * .35),
                                 base = smooth(0, .12, t);
                    a = shape * tip * base * smooth(.22, .7, f + .25 * (1 - t));
                    b = shape * tip;
                    h = a * .5;
                } else {
                    const bool dust = tile == 7;
                    const double scale = dust ? .3 : .6,
                                 wx = (noise.fbm(u * 1.4 + ox, v * 1.4 + oy, 3) - .5) * scale,
                                 wy = (noise.fbm(u * 1.4 + oy + 5.2, v * 1.4 + ox + 1.7, 3) - .5)
                        * scale,
                                 px = u + wx, py = v + wy, r = std::sqrt(px * px + py * py),
                                 w = (noise.fbm(px * 2.2 + ox, py * 2.2 + oy, 3) - .5) * .6,
                                 fall = 1 - smooth(0, dust ? .84 : .8, r + w),
                                 f = noise.fbm(px * 4.2 + ox * 2, py * 4.2 + oy * 2, 5),
                                 density = fall * (dust ? .8 + .7 * f : .25 + 1.5 * f);
                    a = smooth(dust ? .02 : .06, dust ? .7 : .95, density);
                    b = fall;
                    h = fall * .55 + fall * noise.fbm(px * 3.1 + ox * 3, py * 3.1 + oy * 3, 3) * .9;
                }
                const auto index = std::size_t(y) * n + x;
                coverage[index] = float(a * edge);
                thickness[index] = float(b);
                height[index] = float(h * edge);
            }
        for (unsigned y = 0; y < n; ++y)
            for (unsigned x = 0; x < n; ++x) {
                const unsigned xl = x > 2 ? x - 2 : 0, xr = std::min(n - 1, x + 2),
                               yl = y > 2 ? y - 2 : 0, yr = std::min(n - 1, y + 2);
                // JS promotes Float32Array reads to double before subtraction.
                const double dx = (double(height[std::size_t(y) * n + xr])
                                      - height[std::size_t(y) * n + xl])
                    * n / 8,
                             dy = (double(height[std::size_t(yr) * n + x])
                                      - height[std::size_t(yl) * n + x])
                    * n / 8,
                             nx = -dx * .55, ny = -dy * .55,
                             inv = 1 / std::sqrt(nx * nx + ny * ny + 1);
                const auto dst = (std::size_t((tile / 4) * n + y) * out.extent.width
                                     + (tile % 4) * n + x)
                    * 4,
                           index = std::size_t(y) * n + x;
                out.pixels[dst] = std::uint8_t(std::floor((nx * inv * .5 + .5) * 255 + .5));
                out.pixels[dst + 1] = std::uint8_t(std::floor((ny * inv * .5 + .5) * 255 + .5));
                out.pixels[dst + 2] = std::uint8_t(std::min(255., double(thickness[index]) * 255));
                out.pixels[dst + 3] = std::uint8_t(std::min(255., double(coverage[index]) * 255));
            }
    }
    return out;
}

SourceEffectAtlas SourceEffectAtlasFactory::additive(unsigned n) const
{
    auto out = allocate(n);
    EffectNoise noise(4441);

    struct Ray {
        double angle, length, width, gain;
    };

    std::array<std::array<Ray, 10>, 2> rays{};
    std::array<unsigned, 2> sizes{};
    constexpr double pi = 3.14159265358979323846;
    for (unsigned i = 0; i < 2; ++i) {
        sizes[i] = 7 + unsigned(std::floor(noise.random() * 4));
        for (unsigned j = 0; j < sizes[i]; ++j)
            rays[i][j] = {(double(j) / sizes[i] + (noise.random() - .5) * .12) * pi * 2,
                .35 + noise.random() * .6,
                .018 + noise.random() * .05,
                .5 + noise.random() * .5};
    }
    for (unsigned tile = 0; tile < 8; ++tile)
        for (unsigned y = 0; y < n; ++y)
            for (unsigned x = 0; x < n; ++x) {
                const double u = (x + .5) / n * 2 - 1, v = (y + .5) / n * 2 - 1,
                             r = std::sqrt(u * u + v * v),
                             edge = 1 - smooth(.86, .99, std::max(std::abs(u), std::abs(v)));
                double g = 0;
                if (tile == 0) {
                    const double a = std::max(0., 1 - r);
                    g = a * a * a * .75 + std::exp(-r * r * 22) * .5;
                } else if (tile == 1)
                    g = std::exp(-v * v / (.42 * .42)) * std::pow(std::max(0., 1 - u * u), 1.5);
                else if (tile == 2 || tile == 3) {
                    const double angle = std::atan2(v, u);
                    for (unsigned j = 0; j < sizes[tile - 2]; ++j) {
                        const auto& ray = rays[tile - 2][j];
                        double a = std::fmod(std::abs(angle - ray.angle), pi * 2);
                        if (a > pi)
                            a = pi * 2 - a;
                        const double d = std::sin(std::min(a, 1.5)) * r;
                        if (a < 1.5)
                            g += ray.gain * std::exp(-d * d / (ray.width * ray.width * (.4 + r)))
                                * std::pow(std::max(0., 1 - r / ray.length), 1.4);
                    }
                    g = g * (.7 + .6 * noise.fbm(u * 5 + tile * 9, v * 5, 3))
                        + std::exp(-r * r * 70) * 1.2 + std::max(0., 1 - r * 2.2) * .06;
                } else if (tile == 4) {
                    const double a = std::atan2(v, u),
                                 ring = .78
                        + (noise.noise(std::cos(a) * 2 + 5, std::sin(a) * 2 + 5) - .5) * .04;
                    g = std::exp(-(r - ring) * (r - ring) / (.03 * .03))
                            * (.6 + .4 * noise.noise(std::cos(a) * 5 + 9, std::sin(a) * 5 + 9))
                        + .05 * smooth(.2, .78, r) * (1 - smooth(.78, .8, r));
                } else if (tile == 5) {
                    const double wx = (noise.fbm(u * 1.6 + 3.3, v * 1.6 + 8.1, 3) - .5) * .5,
                                 wy = (noise.fbm(u * 1.6 + 7.7, v * 1.6 + 2.2, 3) - .5) * .5,
                                 px = u + wx, py = v + wy, d = std::sqrt(px * px + py * py),
                                 fall = 1 - smooth(0, .84, d),
                                 f = noise.fbm(px * 4 + 1.1, py * 4 + 6.6, 5);
                    g = smooth(.04, .9, fall * (.3 + 1.4 * f)) * (.45 + .75 * fall);
                } else if (tile == 6)
                    g = 1 - smooth(.3, .62, r);
                else {
                    const double t = u * .5 + .5, w = .22 + .3 * t;
                    g = std::exp(-v * v / (w * w)) * std::pow(t, 1.8);
                    if (u > .8) {
                        const double a = (u - .8) / .16;
                        g *= std::max(0., 1 - a * a);
                    }
                    g *= 1.15;
                }
                const auto value = std::uint8_t(std::clamp(g * edge * 255, 0., 255.));
                const auto dst =
                    (std::size_t((tile / 4) * n + y) * out.extent.width + (tile % 4) * n + x) * 4;
                out.pixels[dst] = out.pixels[dst + 1] = out.pixels[dst + 2] = value;
                out.pixels[dst + 3] = 255;
            }
    return out;
}
} // namespace arp::jimao::native
