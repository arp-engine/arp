#pragma once
#include "core/math/math.h"

#include <algorithm>
#include <cmath>

namespace arp::renderer {
// XY world, +Y up, positive Z rotation counterclockwise, screen +Y down.
// Atlas input is straight RGBA; shader output/blend is premultiplied linear.
class Viewport2DMapping final {
public:
    bool configure(std::uint32_t width, std::uint32_t height, core::Vec2 logical, bool integerScale)
    {
        valid_ = false;
        if (!width || !height || !std::isfinite(logical.x) || !std::isfinite(logical.y)
            || logical.x <= 0 || logical.y <= 0)
            return false;
        const float fit = std::min(float(width) / logical.x, float(height) / logical.y);
        // An integer scale cannot fit a canvas larger than the physical surface.
        const float scale = integerScale ? std::floor(fit) : fit;
        if (scale <= 0)
            return false;
        scale_ = scale;
        logical_ = logical;
        origin_ = {(width - logical.x * scale) * .5f, (height - logical.y * scale) * .5f};
        valid_ = true;
        return true;
    }

    bool screenToWorld(
        core::Vec2 screen, core::Vec2 camera, float pixelsPerUnit, core::Vec2& result) const
    {
        if (!valid_ || !std::isfinite(pixelsPerUnit) || pixelsPerUnit <= 0
            || !std::isfinite(screen.x) || !std::isfinite(screen.y))
            return false;
        const auto x = (screen.x - origin_.x) / scale_;
        const auto y = (screen.y - origin_.y) / scale_;
        if (x < 0 || y < 0 || x >= logical_.x || y >= logical_.y)
            return false;
        result = {camera.x + (x - logical_.x * .5f) / pixelsPerUnit,
            camera.y - (y - logical_.y * .5f) / pixelsPerUnit};
        return true;
    }

    core::Vec2 worldToScreen(core::Vec2 world, core::Vec2 camera, float pixelsPerUnit) const
    {
        return {origin_.x + (logical_.x * .5f + (world.x - camera.x) * pixelsPerUnit) * scale_,
            origin_.y + (logical_.y * .5f - (world.y - camera.y) * pixelsPerUnit) * scale_};
    }

    core::Vec2 origin() const { return origin_; }

    float scale() const { return scale_; }

    bool valid() const { return valid_; }

private:
    core::Vec2 origin_{}, logical_{};
    float scale_ = 0;
    bool valid_ = false;
};

} // namespace arp::renderer
