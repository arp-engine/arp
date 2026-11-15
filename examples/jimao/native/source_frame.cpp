#include "source_frame.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
bool finite(core::Vec3 p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

void require(bool valid, const char* id)
{
    if (!valid)
        throw core::DiagnosticError(id);
}

void bounds(core::Vec3 lo, core::Vec3 hi)
{
    require(finite(lo) && finite(hi) && lo.x < hi.x && lo.y < hi.y && lo.z < hi.z,
        "JIMAO-FRAME-BOUNDS");
}
} // namespace

core::Vec3 SourceFrameBuilder::sunDirection()
{
    return {float(.9163473614874841), float(.22508532350948027), float(.33112552036283543)};
}

SourceFrameBuilder::SourceFrameBuilder(
    core::Vec3 receiverMin, core::Vec3 receiverMax, core::Vec3 casterMin, core::Vec3 casterMax)
{
    bounds(receiverMin, receiverMax);
    bounds(casterMin, casterMax);
    const auto center = core::scale(receiverMin + receiverMax, .5f);
    const auto view = core::lookAtRightHanded(center + core::scale(sunDirection(), 200), center);
    std::copy(view.m.begin(), view.m.end(), shadow_.begin());
    float left = std::numeric_limits<float>::infinity(), right = -left, bottom = left, top = -left,
          nearDepth = left, farDepth = -left;
    const auto visit = [&](core::Vec3 lo, core::Vec3 hi, bool receiver) {
        for (unsigned corner = 0; corner < 8; ++corner) {
            const auto p = core::transformPoint(view,
                {corner & 1 ? hi.x : lo.x, corner & 2 ? hi.y : lo.y, corner & 4 ? hi.z : lo.z});
            nearDepth = std::min(nearDepth, -p.z);
            if (receiver) {
                left = std::min(left, p.x);
                right = std::max(right, p.x);
                bottom = std::min(bottom, p.y);
                top = std::max(top, p.y);
                farDepth = std::max(farDepth, -p.z);
            }
        }
    };
    visit(receiverMin, receiverMax, true);
    visit(casterMin, casterMax, false);
    shadow_[16] = left - 1;
    shadow_[17] = right + 1;
    shadow_[18] = bottom - 1;
    shadow_[19] = top + 1;
    shadow_[20] = std::max(1.f, nearDepth - 4);
    shadow_[21] = farDepth + 4;
    shadow_[22] = shadow_[17] - shadow_[16];
    shadow_[23] = shadow_[19] - shadow_[18];
}

core::Mat4 SourceFrameBuilder::sourceProjection(float fov, float aspect)
{
    require(std::isfinite(fov) && std::isfinite(aspect) && fov > 0 && fov < 180 && aspect > 0,
        "JIMAO-FRAME-CAMERA");
    const auto projection = core::perspectiveRightHanded(fov, aspect, .08f, 900);
    // Source post reconstructs z*2-1 and bottom-left UV. This explicit numerical
    // clip transform retains the source ABI; it never selects a native backend.
    core::Mat4 clip = core::Mat4::identity();
    clip.m[5] = -1;
    clip.m[10] = 2;
    clip.m[11] = -1;
    return core::multiply(clip, projection);
}

void SourceFrameBuilder::update(SourceSceneData& scene, const SourceFrameInput& f)
{
    bounds(f.interiorMin, f.interiorMax);
    require(finite(f.eye) && finite(f.focus) && finite(f.up) && core::length(f.focus - f.eye) > 0
            && core::length(core::cross(f.focus - f.eye, f.up)) > 0,
        "JIMAO-FRAME-CAMERA");
    for (float v : {f.time,
             f.dt,
             f.worldFov,
             f.viewFov,
             f.exposure,
             f.fade,
             f.flash,
             f.damage,
             f.lowHealth,
             f.ads})
        require(std::isfinite(v), "JIMAO-FRAME-NONFINITE");
    require(f.width && f.height && f.shadowSize && f.dt > 0 && f.exposure > 0 && f.worldFov > 0
            && f.worldFov < 180 && f.viewFov > 0 && f.viewFov < 180,
        "JIMAO-FRAME-CAMERA");
    const auto sun = sunDirection();
    const auto view = core::lookAtRightHanded(f.eye, f.focus, f.up);
    const auto world = core::inverse(view);
    const float aspect = float(f.width) / f.height;
    const auto projection = sourceProjection(f.worldFov, aspect);
    const auto vp = core::multiply(projection, view);
    auto& camera = scene.camera;
    std::copy(view.m.begin(), view.m.end(), camera.begin());
    std::copy(view.m.begin(), view.m.end(), camera.begin() + 16);
    for (auto& material : scene.materials)
        if (material.effect)
            std::copy(view.m.begin(), view.m.end(), material.effectUniforms.begin());
    camera[32] = f.eye.x;
    camera[33] = f.eye.y;
    camera[34] = f.eye.z;
    camera[35] = f.time;
    camera[36] = f.worldFov;
    camera[37] = f.viewFov;
    camera[38] = aspect;
    camera[39] = f.exposure;
    camera[40] = sun.x;
    camera[41] = sun.y;
    camera[42] = sun.z;
    camera[43] = std::clamp(f.fade, 0.f, 1.f);
    camera[44] = f.flash;
    scene.shadow = shadow_;
    scene.shadowSize = f.shadowSize;
    auto& lighting = scene.lighting;
    lighting.fill(0);
    lighting[0] = shadow_[22];
    lighting[1] = shadow_[23];
    lighting[2] = shadow_[21] - shadow_[20];
    lighting[3] = float(f.shadowTaps);
    for (unsigned i = 0; i < 6; ++i) {
        lighting[7 + i * 8] = 12;
        lighting[11 + i * 8] = 2;
    }
    lighting[52] = sun.x;
    lighting[53] = sun.y;
    lighting[54] = sun.z;
    lighting[55] = float(f.shadowSize);
    lighting[56] = 9;
    lighting[57] = .72f * 9;
    lighting[58] = .42f * 9;
    lighting[60] = float(f.eye.x > f.interiorMin.x && f.eye.x < f.interiorMax.x
        && f.eye.z > f.interiorMin.z && f.eye.z < f.interiorMax.z && f.eye.y < f.interiorMax.y);
    auto& post = scene.post;
    post.fill(0);
    std::copy(world.m.begin(), world.m.end(), post.begin() + 16);
    const auto put = [&](unsigned slot, std::array<float, 4> values) {
        std::copy(values.begin(), values.end(), post.begin() + 32 + slot * 4);
    };
    const float tangent = float(std::tan(double(f.worldFov) * 3.14159265358979323846 / 360));
    const auto projected = core::transformPoint(vp, f.eye + core::scale(sun, 500));
    const auto direction = core::normalize(f.focus - f.eye);
    const float sunOn = core::dot(direction, sun) > .05f ? 1
            - std::clamp(
                (std::max(std::abs(projected.x), std::abs(projected.y)) - 1) / .3f, 0.f, 1.f)
                                                         : 0;
    put(0, {f.eye.x, f.eye.y, f.eye.z, f.time});
    put(1, {tangent * aspect, tangent, .08f, 900});
    put(2, {f.exposure, .12f, .6f, 2});
    put(3,
        {float(f.autoExposure),
            frame_ < 2 ? 1.f : 1 - std::exp(-f.dt / 1.5f),
            frame_ < 2 ? 1.f : 1 - std::exp(-f.dt / .12f),
            aspect});
    put(4,
        {projected.x * .5f + .5f, projected.y * .5f + .5f, sunOn, std::clamp(f.flash, 0.f, 1.f)});
    put(5, {9 * .85f, .72f * 9 * .85f, .42f * 9 * .85f, 0});
    put(6, {.42f * .2f, .47f * .2f, .52f * .2f, camera[43]});
    put(7, {f.interiorMin.x, f.interiorMin.y, f.interiorMin.z, 6});
    put(8, {f.interiorMax.x, f.interiorMax.y, f.interiorMax.z, 0});
    put(9,
        {std::clamp(f.damage, 0.f, 1.f),
            std::clamp(f.lowHealth, 0.f, 1.f),
            std::clamp(f.ads, 0.f, 1.f),
            1});
    put(10, {f.bloom ? .065f : 0, f.bloom ? .1f : 0, f.bloom ? .03f : 0, .16f});
    put(11, {.0013f, .3f, .02f, .3f});
    put(12, {.25f, float(f.ao), float(f.volumeSteps > 0), 1});
    put(13, {float(f.volumeSteps), float(f.aoTaps), 0, 0});
    put(14,
        {f.motionBlur && frame_ ? std::min(.5f, 1.f / 190 / std::max(f.dt, .001f)) : 0,
            float(f.width),
            float(f.height),
            0});
    const auto inverse = core::inverse(vp);
    std::copy(inverse.m.begin(), inverse.m.end(), post.begin() + 96);
    std::copy(
        (frame_ ? previous_ : vp).m.begin(), (frame_ ? previous_ : vp).m.end(), post.begin() + 112);
    previous_ = vp;
    ++frame_;
}
} // namespace arp::jimao::native
