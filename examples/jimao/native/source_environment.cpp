#include "source_environment.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr std::array<double, 6> extraSigma{.125, .215, .35, .446, .526, .582};
} // namespace

SourceEnvironmentPlan::SourceEnvironmentPlan(
    unsigned size, EnvironmentBudget budget, std::optional<core::Vec3> position)
    : size_(size), lodMax_(size == 256 ? 8 : 7)
{
    // The current Jimao Slang CubeUV profiles explicitly bind these atlas sizes.
    if (size != 128 && size != 256)
        throw core::DiagnosticError("JIMAO-ENVIRONMENT-SIZE-PROFILE");
    const unsigned lodCount = lodMax_ - 4 + 1 + unsigned(extraSigma.size());
    if (budget.geometryBytes < lodCount * sizeof(EnvironmentLod)
        || budget.passes < 2 * (lodCount - 1))
        throw core::DiagnosticError("JIMAO-ENVIRONMENT-PLAN-BUDGET");
    if (position
        && (!std::isfinite(position->x) || !std::isfinite(position->y)
            || !std::isfinite(position->z)))
        throw core::DiagnosticError("JIMAO-ENVIRONMENT-CAPTURE-POSITION");
    geometries_.reserve(lodCount);
    sizes_.reserve(lodCount);
    passes_.reserve(2 * (lodCount - 1));
    std::array<double, 11> sigmas{};
    unsigned mip = lodMax_;
    for (unsigned lod = 0; lod < lodCount; ++lod) {
        const unsigned side = 1u << mip;
        sizes_.push_back(side);
        sigmas[lod] = lod > lodMax_ - 4 ? extraSigma[lod - lodMax_ + 4 - 1]
            : lod == 0                  ? 0
                                        : 1.0 / side;
        const double margin = 1.0 / (side - 2), low = -margin, high = 1 + margin;
        const std::array<double, 12> uv{
            low, low, high, low, high, high, low, low, high, high, low, high};
        EnvironmentLod geometry{};
        for (unsigned face = 0; face < 6; ++face) {
            const double x = (face % 3) * 2.0 / 3 - 1, y = face > 2 ? 0 : -1;
            const std::array<double, 18> p{x,
                y,
                0,
                x + 2.0 / 3,
                y,
                0,
                x + 2.0 / 3,
                y + 1,
                0,
                x,
                y,
                0,
                x + 2.0 / 3,
                y + 1,
                0,
                x,
                y + 1,
                0};
            for (unsigned v = 0; v < 6; ++v) {
                const unsigned at = (face * 6 + v) * 6;
                for (unsigned axis = 0; axis < 3; ++axis)
                    geometry.vertices[at + axis] = static_cast<float>(p[v * 3 + axis]);
                geometry.vertices[at + 3] = static_cast<float>(uv[v * 2]);
                geometry.vertices[at + 4] = static_cast<float>(uv[v * 2 + 1]);
                geometry.vertices[at + 5] = static_cast<float>(face);
            }
        }
        geometries_.push_back(geometry);
        if (mip > 4)
            --mip;
    }
    const double golden = (1 + std::sqrt(5.0)) / 2, inverse = 1 / golden;
    const std::array<std::array<double, 3>, 10> poles{{{-golden, inverse, 0},
        {golden, inverse, 0},
        {-inverse, 0, golden},
        {inverse, 0, golden},
        {0, golden, -inverse},
        {0, golden, inverse},
        {-1, 1, -1},
        {1, 1, -1},
        {-1, 1, 1},
        {1, 1, 1}}};
    for (unsigned lod = 1; lod < lodCount; ++lod) {
        const double sigma =
            std::sqrt(sigmas[lod] * sigmas[lod] - sigmas[lod - 1] * sigmas[lod - 1]);
        const auto pole = poles[(lodCount - lod - 1) % poles.size()];
        passes_.push_back(halfBlur(lod - 1, lod, sigma, true, pole));
        passes_.push_back(halfBlur(lod, lod, sigma, false, pole));
    }
    if (position) {
        cameras_.reserve(6);
        constexpr std::array<int, 6> upSigns{1, -1, 1, 1, 1, 1},
            directionSigns{1, 1, 1, -1, -1, -1};
        for (unsigned face = 0; face < 6; ++face) {
            core::Vec3 target = *position, up{};
            switch (face % 3) {
            case 0:
                up.y = float(upSigns[face]);
                target.x += float(directionSigns[face]);
                break;
            case 1:
                up.z = float(upSigns[face]);
                target.y += float(directionSigns[face]);
                break;
            default:
                up.y = float(upSigns[face]);
                target.z += float(directionSigns[face]);
                break;
            }
            const auto view = core::lookAtRightHanded(*position, target, up);
            EnvironmentCaptureCamera camera{};
            std::copy(view.m.begin(), view.m.end(), camera.constants.begin());
            camera.constants[16] = position->x;
            camera.constants[17] = position->y;
            camera.constants[18] = position->z;
            camera.constants[19] = 90;
            camera.viewport = {(face % 3) * size, face > 2 ? size : 0, size, size};
            cameras_.push_back(camera);
        }
    }
}

EnvironmentBlurPass SourceEnvironmentPlan::halfBlur(unsigned input,
    unsigned output,
    double sigma,
    bool latitudinal,
    std::array<double, 3> pole) const
{
    const double delta = pi / (2 * (sizes_[input] - 1)), countSigma = sigma / delta;
    const auto samples = 1 + unsigned(std::floor(3 * countSigma));
    std::array<double, 20> weights{};
    double total = 0;
    for (unsigned i = 0; i < weights.size(); ++i) {
        const double ratio = i / countSigma;
        weights[i] = std::exp(-ratio * ratio / 2);
        if (i == 0)
            total += weights[i];
        else if (i < samples)
            total += 2 * weights[i];
    }
    EnvironmentBlurPass pass{};
    pass.geometry = output;
    pass.target = latitudinal ? 1 : 0;
    auto& c = pass.constants;
    c[0] = float(samples);
    c[1] = latitudinal ? 1.f : 0.f;
    c[2] = float(delta);
    c[3] = 1;
    for (unsigned axis = 0; axis < 3; ++axis)
        c[4 + axis] = float(pole[axis]);
    c[7] = float(int(lodMax_) - int(input));
    for (unsigned i = 0; i < weights.size(); ++i)
        c[8 + i] = float(weights[i] / total);
    c[29] = float(lodMax_);
    c[30] = 1.f / width();
    c[31] = 1.f / height();
    const unsigned side = sizes_[output];
    pass.viewport = {3 * side * (output > lodMax_ - 4 ? output - lodMax_ + 4 : 0),
        4 * (size_ - side),
        3 * side,
        2 * side};
    return pass;
}
} // namespace arp::jimao::native
