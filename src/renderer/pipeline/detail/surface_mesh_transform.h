#pragma once
#include "core/math/math.h"

namespace arp::renderer::detail {
// Final affine matrices may contain shear. Never decompose them back to TRS.
// Double intermediates keep valid very small/large float scales representable.
class SurfaceMeshTransform final {
public:
    const char* prepare(const core::Mat4& matrix) noexcept
    {
        for (float f : matrix.m)
            if (!std::isfinite(f))
                return "SCENE-OPAQUE-TRANSFORM-NONFINITE";
        const auto& m = matrix.m;
        if (m[12] != 0.f || m[13] != 0.f || m[14] != 0.f || m[15] != 1.f)
            return "SCENE-OPAQUE-TRANSFORM-PROJECTIVE";
        matrix_ = matrix;
        cofactor_ = {double(m[5]) * m[10] - double(m[6]) * m[9],
            double(m[6]) * m[8] - double(m[4]) * m[10],
            double(m[4]) * m[9] - double(m[5]) * m[8],
            double(m[2]) * m[9] - double(m[1]) * m[10],
            double(m[0]) * m[10] - double(m[2]) * m[8],
            double(m[1]) * m[8] - double(m[0]) * m[9],
            double(m[1]) * m[6] - double(m[2]) * m[5],
            double(m[2]) * m[4] - double(m[0]) * m[6],
            double(m[0]) * m[5] - double(m[1]) * m[4]};
        determinant_ =
            double(m[0]) * cofactor_[0] + double(m[1]) * cofactor_[1] + double(m[2]) * cofactor_[2];
        return determinant_ == 0. ? "SCENE-OPAQUE-TRANSFORM-SINGULAR" : nullptr;
    }

    core::Vec3 position(const float* v) const noexcept
    {
        const auto& m = matrix_.m;
        return {float(double(m[0]) * v[0] + double(m[1]) * v[1] + double(m[2]) * v[2] + m[3]),
            float(double(m[4]) * v[0] + double(m[5]) * v[1] + double(m[6]) * v[2] + m[7]),
            float(double(m[8]) * v[0] + double(m[9]) * v[1] + double(m[10]) * v[2] + m[11])};
    }

    bool normal(const float* v, core::Vec3& output) const noexcept
    {
        return unit(
            (cofactor_[0] * v[0] + cofactor_[1] * v[1] + cofactor_[2] * v[2]) / determinant_,
            (cofactor_[3] * v[0] + cofactor_[4] * v[1] + cofactor_[5] * v[2]) / determinant_,
            (cofactor_[6] * v[0] + cofactor_[7] * v[1] + cofactor_[8] * v[2]) / determinant_,
            output);
    }

    bool tangent(const float* v, core::Vec3 normal, core::Vec3& output) const noexcept
    {
        const auto& m = matrix_.m;
        const double x = double(m[0]) * v[0] + double(m[1]) * v[1] + double(m[2]) * v[2];
        const double y = double(m[4]) * v[0] + double(m[5]) * v[1] + double(m[6]) * v[2];
        const double z = double(m[8]) * v[0] + double(m[9]) * v[1] + double(m[10]) * v[2];
        const double projection = x * normal.x + y * normal.y + z * normal.z;
        return unit(x - projection * normal.x,
            y - projection * normal.y,
            z - projection * normal.z,
            output);
    }

    float handedness() const noexcept { return determinant_ < 0. ? -1.f : 1.f; }

private:
    static bool unit(double x, double y, double z, core::Vec3& output) noexcept
    {
        const double length = std::hypot(x, y, z);
        if (!std::isfinite(length) || length == 0.)
            return false;
        output = {float(x / length), float(y / length), float(z / length)};
        return true;
    }

    core::Mat4 matrix_;
    std::array<double, 9> cofactor_{};
    double determinant_ = 0.;
};
} // namespace arp::renderer::detail
