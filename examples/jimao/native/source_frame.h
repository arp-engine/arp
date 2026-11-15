#pragma once

#include "source_scene.h"

namespace arp::jimao::native {
struct SourceFrameInput {
    core::Vec3 eye{}, focus{0, 0, -1}, up{0, 1, 0};
    core::Vec3 interiorMin{-5, 0, -5}, interiorMax{5, 4, 5};
    float time = 0, dt = 1.f / 60, worldFov = 74, viewFov = 54;
    float exposure = 1, fade = 0, flash = 0, damage = 0, lowHealth = 0, ads = 0;
    unsigned width = 1280, height = 720, shadowSize = 2048;
    bool ao = true, bloom = true, motionBlur = true, autoExposure = true;
    unsigned volumeSteps = 16, aoTaps = 12, shadowTaps = 16;
};

// Source Gy shadow fitting and capture() frame projection. CPU matrices always
// use core row-major; OpenGL clip conversion is explicit at the source post ABI.
class SourceFrameBuilder final {
public:
    SourceFrameBuilder(
        core::Vec3 receiverMin, core::Vec3 receiverMax, core::Vec3 casterMin, core::Vec3 casterMax);
    void update(SourceSceneData&, const SourceFrameInput&);
    static core::Vec3 sunDirection();
    static core::Mat4 sourceProjection(float fov, float aspect);

private:
    std::array<float, 24> shadow_{};
    core::Mat4 previous_ = core::Mat4::identity();
    unsigned frame_ = 0;
};
} // namespace arp::jimao::native
