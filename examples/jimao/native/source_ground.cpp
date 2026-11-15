#include "source_ground.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr double maskX = -44, maskZ = -40, maskSize = 80;
constexpr std::array<std::array<double, 5>, 26> puddles{{{-30.5, 6.6, 2.6, 1.7, .24},
    {-19.5, 5.2, 7.5, 1.5, .27},
    {-11.5, 7, 5, 1.2, .24},
    {-7.6, 5.6, 2.3, 1.7, .2},
    {5.6, 4.7, 3.3, 1.35, .26},
    {13, 6.6, 2.6, 1.2, .2},
    {-13, -1.3, 4.6, 1.5, .2},
    {1, -1.6, 3.4, 1.4, .18},
    {12.5, -1.4, 2.4, 1.3, .18},
    {-3.5, -8.2, 4.4, 1.6, .2},
    {-20, -8.6, 3.6, 1.6, .18},
    {14.6, -19.5, 2, 3.6, .2},
    {23.5, 6.9, 3.2, 2, .22},
    {23.2, -7.6, 3.4, 1.8, .2},
    {20.8, 1.5, 1.4, 3.6, .16},
    {23.5, 22.5, 3, 2, .2},
    {24, -25, 2.8, 2.6, .2},
    {-1, 16.5, 7, 1.7, .2},
    {11.5, 16.9, 3.6, 1.4, .18},
    {-17, 15.8, 3.2, 1.5, .18},
    {8.6, 12.3, 1.5, 3.4, .17},
    {-7.8, 19.5, 1.7, 3.6, .17},
    {-8, 25.8, 6, 1.3, .18},
    {9, 25.9, 4, 1.2, .18},
    {-32, -4, 2.6, 3.4, .18},
    {-31, 18, 3, 4, .18}}};
constexpr std::array<std::array<double, 4>, 4> swell{
    {{-.92, .39, 9.5, .06}, {-.75, -.66, 5.7, .04}, {-.99, .12, 3.3, .026}, {-.5, .87, 2, .016}}};

void require(bool valid, const char* id)
{
    if (!valid)
        throw core::DiagnosticError(id);
}

void coordinate(double x, double z)
{
    require(std::isfinite(x) && std::isfinite(z), "JIMAO-GROUND-COORDINATE");
}

double smooth(double low, double high, double x)
{
    const double t = std::clamp((x - low) / (high - low), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

std::uint32_t integer(double x)
{
    double value = std::fmod(x, 4294967296.0);
    if (value < 0)
        value += 4294967296.0;
    return static_cast<std::uint32_t>(value);
}

// F1 differs from the cargo Za seed multiplier; sharing the cargo generator
// would change every ground texel even though both use unsigned hash arithmetic.
double hash(double x, double z, unsigned seed)
{
    auto value = (integer(x) * 374761393u) ^ (integer(z) * 668265263u) ^ (seed * 1274126177u);
    value = (value ^ (value >> 13)) * 1274126177u;
    return double(value ^ (value >> 16)) / 4294967296.0;
}

double noise(double x, double z, unsigned seed, unsigned period = 0)
{
    const double ix = std::floor(x), iz = std::floor(z), fx = x - ix, fz = z - iz;
    const double u = fx * fx * (3 - 2 * fx), v = fz * fz * (3 - 2 * fz);
    const auto wrap = [period](double t) {
        return period ? std::fmod(std::fmod(t, period) + period, period) : t;
    };
    const double a = hash(wrap(ix), wrap(iz), seed), b = hash(wrap(ix + 1), wrap(iz), seed),
                 c = hash(wrap(ix), wrap(iz + 1), seed), d = hash(wrap(ix + 1), wrap(iz + 1), seed);
    return a + (b - a) * u + (c - a) * v + (a - b - c + d) * u * v;
}

double fractal(double x, double z, unsigned seed, unsigned octaves, unsigned period = 0)
{
    double result = 0, amplitude = .5, total = 0;
    for (unsigned i = 0; i < octaves; ++i) {
        result += amplitude * noise(x, z, seed + i * 17, period);
        total += amplitude;
        x *= 2;
        z *= 2;
        period *= 2;
        amplitude *= .5;
    }
    return result / total;
}

double height(double x, double z)
{
    double h = .5 + (fractal(x / 8.5, z / 8.5, 11, 4) - .47) * .3
        + (fractal(x / 2.4, z / 2.4, 23, 3) - .5) * .14;
    for (const auto& p : puddles) {
        const double u = (x - p[0]) / p[2], v = (z - p[1]) / p[3], d = u * u + v * v;
        if (d < 9)
            h -= (p[4] + .02) * std::exp(-d * d);
    }
    if (x > -37 && x < 29) {
        const double n = .5 + .5 * noise(x / 6, 3.1, 5), a = (z - 4.9) / .5, b = (z - 7.1) / .5,
                     c = (z - 15.4) / .5, d = (z - 17.2) / .5;
        const double f = fractal(x / 9, 7.7, 19, 2),
                     lane = smooth(.14, .34, f) * smooth(-27, -24, x) * (1 - smooth(14, 17, x));
        h -= .22 * (.55 + .45 * n) * lane * (std::exp(-a * a) + std::exp(-b * b))
            + .09 * n * (1 - smooth(.3, .6, f)) * (std::exp(-c * c) + std::exp(-d * d));
    }
    return h + .25 * smooth(28.6, 29.8, x);
}

std::uint8_t channel(double x)
{
    return static_cast<std::uint8_t>(std::floor(std::clamp(x, 0.0, 1.0) * 255 + .5));
}
} // namespace

SourceGroundFactory::SourceGroundFactory(GroundImageBudget budget) : budget_(budget)
{
    require(budget.maximumPixels && budget.maximumWorkingBytes, "JIMAO-GROUND-BUDGET");
}

void SourceGroundFactory::admit(unsigned n, unsigned bytesPerPixel) const
{
    require(n >= 2, "JIMAO-GROUND-RESOLUTION");
    require(n <= budget_.maximumPixels / n, "JIMAO-GROUND-BUDGET");
    require(
        std::size_t(n) * n <= budget_.maximumWorkingBytes / bytesPerPixel, "JIMAO-GROUND-BUDGET");
}

GroundImage SourceGroundFactory::mask(unsigned n) const
{
    admit(n, 4);
    GroundImage image{GroundImageSemantic::Mask, n, false};
    image.pixels.resize(std::size_t(n) * n * 4);
    const double texel = maskSize / n;
    for (unsigned row = 0; row < n; ++row) {
        const double z = maskZ + (row + .5) * texel;
        for (unsigned col = 0; col < n; ++col) {
            const double x = maskX + (col + .5) * texel, h = height(x, z);
            const auto i = (std::size_t(row) * n + col) * 4;
            image.pixels[i] = channel(.5 + (h - .385) * 2.5);
            image.pixels[i + 1] =
                channel(.5 + (fractal(x / 5.5, z / 5.5, 41, 3) - .5) * 1.5 + (.5 - h) * .9);
            image.pixels[i + 2] = channel(smooth(.6, .78, fractal(x / 1.4, z / 1.4, 77, 4))
                * smooth(.47, .62, fractal(x / 9, z / 9, 91, 2)));
            image.pixels[i + 3] =
                channel(fractal(x / 22, z / .9, 57, 3) * .6 + fractal(x / 13, z / 13, 63, 3) * .4);
        }
    }
    return image;
}

GroundDetail SourceGroundFactory::detail(unsigned n) const
{
    admit(n, 8 + 2 * sizeof(float));
    GroundDetail result{
        {GroundImageSemantic::Detail, n, true}, {GroundImageSemantic::DetailNormal, n, true}};
    result.detail.pixels.resize(std::size_t(n) * n * 4);
    result.normal.pixels.resize(std::size_t(n) * n * 4);
    core::pmr::Vector<float> fine(std::size_t(n) * n, &core::defaultCpuMemoryResource()),
        swell(std::size_t(n) * n, &core::defaultCpuMemoryResource());
    for (unsigned row = 0; row < n; ++row)
        for (unsigned col = 0; col < n; ++col) {
            const double x = double(col) / n, z = double(row) / n;
            const auto i = std::size_t(row) * n + col;
            const double a = fractal(x * 96, z * 96, 3, 2, 96) * .6
                + fractal(x * 40, z * 40, 9, 2, 40) * .4,
                         b = fractal(x * 6, z * 6, 21, 4, 6),
                         u = (fractal(x * 8, z * 8, 31, 2, 8) - .5) * .25,
                         v = (fractal(x * 8, z * 8, 37, 2, 8) - .5) * .25,
                         c = 1 - std::abs(2 * fractal((x + u) * 5, (z + v) * 5, 43, 3, 5) - 1),
                         d = fractal(x * 28, z * 28, 51, 3, 28);
            auto& bytes = result.detail.pixels;
            bytes[i * 4] = channel(a);
            bytes[i * 4 + 1] = channel(b);
            bytes[i * 4 + 2] = channel(c);
            bytes[i * 4 + 3] = channel(d);
            fine[i] = static_cast<float>(a);
            swell[i] = static_cast<float>(fractal(x * 9, z * 9, 71, 4, 9));
        }
    const auto wrap = [n](std::int64_t i) {
        return std::size_t((i + n) % n);
    };
    for (unsigned row = 0; row < n; ++row)
        for (unsigned col = 0; col < n; ++col) {
            const auto i = (std::size_t(row) * n + col) * 4;
            const double x = (double(fine[std::size_t(row) * n + wrap(col + 1)])
                                 - fine[std::size_t(row) * n + wrap(std::int64_t(col) - 1)])
                * 2.2,
                         z = (double(fine[wrap(row + 1) * n + col])
                                 - fine[wrap(std::int64_t(row) - 1) * n + col])
                * 2.2,
                         u = (double(swell[std::size_t(row) * n + wrap(col + 2)])
                                 - swell[std::size_t(row) * n + wrap(std::int64_t(col) - 2)])
                * 9,
                         v = (double(swell[wrap(row + 2) * n + col])
                                 - swell[wrap(std::int64_t(row) - 2) * n + col])
                * 9;
            auto& bytes = result.normal.pixels;
            bytes[i] = channel(.5 - x);
            bytes[i + 1] = channel(.5 - z);
            bytes[i + 2] = channel(.5 - u);
            bytes[i + 3] = channel(.5 - v);
        }
    return result;
}

double SourceGroundFactory::seaHeight(double x, double z, double time)
{
    coordinate(x, z);
    require(std::isfinite(time), "JIMAO-GROUND-TIME");
    const double amplitude = 1 - smooth(50, 220, std::hypot(x - 30, z));
    double displacement = 0;
    for (const auto& wave : swell) {
        const double length = std::hypot(wave[0], wave[1]), k = (2 * pi) / wave[2],
                     speed = std::sqrt(9.81 * k);
        displacement +=
            wave[3] * std::sin(k * (wave[0] / length * x + wave[1] / length * z) - speed * time);
    }
    return -1.6 + displacement * amplitude;
}

SourceGroundSampler::SourceGroundSampler(
    const GroundImage& mask, const GroundInterior* interiors, std::size_t count)
    : mask_(mask), interiors_(interiors), interiorCount_(count)
{
    require(mask.semantic == GroundImageSemantic::Mask && !mask.repeat && mask.resolution >= 2
            && std::uint64_t(mask.resolution) * mask.resolution <= mask.pixels.size() / 4
            && mask.pixels.size() % 4 == 0
            && std::uint64_t(mask.resolution) * mask.resolution == mask.pixels.size() / 4,
        "JIMAO-GROUND-MASK-CONTRACT");
    require(!count || interiors, "JIMAO-GROUND-INTERIOR-CONTRACT");
    for (std::size_t i = 0; i < count; ++i) {
        const auto& b = interiors[i];
        coordinate(b.minimum.x, b.minimum.z);
        coordinate(b.maximum.x, b.maximum.z);
        require(std::isfinite(b.minimum.y) && std::isfinite(b.maximum.y)
                && b.minimum.x < b.maximum.x && b.minimum.y < b.maximum.y
                && b.minimum.z < b.maximum.z,
            "JIMAO-GROUND-INTERIOR-CONTRACT");
    }
}

double SourceGroundSampler::sample(double x, double z, GroundMaskChannel channel) const
{
    coordinate(x, z);
    require(unsigned(channel) < 4, "JIMAO-GROUND-MASK-CHANNEL");
    const auto n = mask_.resolution;
    const double u = std::clamp(((x - maskX) / maskSize) * n - .5, 0.0, n - 1.001),
                 v = std::clamp(((z - maskZ) / maskSize) * n - .5, 0.0, n - 1.001);
    const auto col = std::size_t(u), row = std::size_t(v),
               i = (row * n + col) * 4 + unsigned(channel);
    const double fx = u - col, fz = v - row;
    const auto& bytes = mask_.pixels;
    return ((bytes[i] * (1 - fx) + bytes[i + 4] * fx) * (1 - fz)
               + (bytes[i + n * 4] * (1 - fx) + bytes[i + n * 4 + 4] * fx) * fz)
        / 255;
}

bool SourceGroundSampler::interior(double x, double z) const
{
    for (std::size_t i = 0; i < interiorCount_; ++i) {
        const auto& b = interiors_[i];
        if (x > b.minimum.x && x < b.maximum.x && z > b.minimum.z && z < b.maximum.z)
            return true;
    }
    return false;
}

bool SourceGroundSampler::inMask(double x, double z)
{
    return x > maskX && x < maskX + maskSize && z > maskZ && z < maskZ + maskSize;
}

double SourceGroundSampler::puddleDepth(double x, double z) const
{
    coordinate(x, z);
    return x > 30 || !inMask(x, z) || interior(x, z) ? -.2
                                                     : .5 - sample(x, z, GroundMaskChannel::Puddle);
}

bool SourceGroundSampler::isPuddle(double x, double z) const
{
    return puddleDepth(x, z) > .015;
}

double SourceGroundSampler::wetness(double x, double z) const
{
    coordinate(x, z);
    if (x > 30)
        return 1;
    if (interior(x, z))
        return .12;
    if (!inMask(x, z))
        return .6;
    const double depth = .5 - sample(x, z, GroundMaskChannel::Puddle);
    if (depth > .015)
        return 1;
    const double rim = smooth(-.11, 0, depth), band = smooth(-.65, -.02, depth),
                 dry = 1 - smooth(.2, .42, sample(x, z, GroundMaskChannel::Porosity) + band * .55);
    return std::min(.95, .25 + (1 - dry) * .4 + rim * .3);
}
} // namespace arp::jimao::native
