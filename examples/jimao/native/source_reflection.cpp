#include "source_reflection.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
void require(bool condition, const char* id)
{
    if (!condition)
        throw core::DiagnosticError(id);
}

bool finite(core::Vec3 v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

float sign(float value)
{
    return value > 0 ? 1 : value < 0 ? -1 : 0;
}
} // namespace

SourceReflectionPlan::SourceReflectionPlan(
    unsigned width, unsigned height, double quality, ReflectionBudget budget)
    : width_(width), height_(height), quality_(quality)
{
    require(width && height && std::isfinite(quality) && quality >= 0, "JIMAO-REFLECTION-PROFILE");
    const double w = std::max(64.0, std::floor(width * quality / 16 + .5) * 16),
                 h = std::max(32.0, std::floor(height * quality / 8 + .5) * 8);
    require(w <= std::numeric_limits<unsigned>::max() && h <= std::numeric_limits<unsigned>::max()
            && w <= budget.maximumPixels / h,
        "JIMAO-REFLECTION-PIXEL-BUDGET");
    extent_ = {unsigned(w), unsigned(h)};
}

void SourceReflectionPlan::update(
    SourceSceneData& scene, const SourceFrameInput& f, bool enabled) const
{
    require(f.width == width_ && f.height == height_, "JIMAO-REFLECTION-RESIZE-REQUIRES-PREPARE");
    require(finite(f.eye) && finite(f.focus) && finite(f.up) && std::isfinite(f.time)
            && core::length(f.focus - f.eye) > 0
            && core::length(core::cross(f.focus - f.eye, f.up)) > 0,
        "JIMAO-REFLECTION-CAMERA");
    auto& data = scene.reflection;
    scene.reflectionExtent = extent_;
    data[55] = 0;
    if (!enabled || quality_ <= 0 || double(f.eye.y) < .03)
        return;
    const auto originalView = core::lookAtRightHanded(f.eye, f.focus, f.up);
    const auto originalWorld = core::inverse(originalView);
    const auto forward = core::transformVector(originalWorld, {0, 0, -1});
    auto focus = f.eye + forward, up = core::transformVector(originalWorld, {0, 1, 0});
    const core::Vec3 eye{f.eye.x, -f.eye.y, f.eye.z};
    focus.y = -focus.y;
    up.y = -up.y;
    const auto view = core::lookAtRightHanded(eye, focus, up);
    auto projection = SourceFrameBuilder::sourceProjection(f.worldFov, float(f.width) / f.height);
    const auto bias = core::multiply(
        core::Mat4::translation({.5f, .5f, .5f}), core::Mat4::scale({.5f, .5f, .5f}));
    const auto texture = core::multiply(core::multiply(bias, projection), view);
    const auto normal = core::normalize(core::transformVector(view, {0, 1, 0}));
    const auto point = core::transformPoint(view, {0, -.01f, 0});
    const float plane[] = {normal.x, normal.y, normal.z, -core::dot(normal, point)};
    const auto& m = projection.m;
    const float q[] = {
        (sign(plane[0]) + m[2]) / m[0], (sign(plane[1]) + m[6]) / m[5], -1, (1 + m[10]) / m[11]};
    float denominator = 0;
    for (unsigned i = 0; i < 4; ++i)
        denominator += plane[i] * q[i];
    require(std::isfinite(denominator) && denominator != 0, "JIMAO-REFLECTION-CLIP-PLANE");
    const float scale = 2 / denominator;
    for (unsigned i = 0; i < 4; ++i)
        projection.m[8 + i] = plane[i] * scale + (i == 2 ? 1 : 0);
    std::copy(view.m.begin(), view.m.end(), data.begin());
    std::copy(projection.m.begin(), projection.m.end(), data.begin() + 16);
    data[32] = eye.x;
    data[33] = eye.y;
    data[34] = eye.z;
    data[35] = f.time;
    std::copy(texture.m.begin(), texture.m.end(), data.begin() + 36);
    const auto unclipped =
        SourceFrameBuilder::sourceProjection(f.worldFov, float(f.width) / f.height);
    data[52] = unclipped.m[0] * .5f;
    data[53] = unclipped.m[5] * .5f;
    data[54] = float(std::log2(double(std::max(extent_[1], 1u)) / 270));
    data[55] = 1;
    data[56] = float(extent_[0]);
    data[57] = float(extent_[1]);
    data[58] = float(1 + unsigned(std::floor(std::log2(std::max(extent_[0], extent_[1])))));
    data[59] = 0;
    for (float value : data)
        require(std::isfinite(value), "JIMAO-REFLECTION-NONFINITE");
}
} // namespace arp::jimao::native
