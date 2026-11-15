#pragma once

#include "core/math/matrix_validation.h"

namespace arp::core {

// Exact affine corner enclosure, preserving shear/reflection. Invalid inputs
// and float overflow leave both output bounds unchanged.
inline bool tryTransformAffineBounds(
    const Mat4& matrix, Vec3 low, Vec3 high, Vec3& outputLow, Vec3& outputHigh) noexcept
{
    const auto finite = [](Vec3 value) {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    };
    if (!isFinite(matrix) || matrix.m[12] != 0 || matrix.m[13] != 0 || matrix.m[14] != 0
        || matrix.m[15] != 1 || !finite(low) || !finite(high) || low.x > high.x || low.y > high.y
        || low.z > high.z)
        return false;
    Vec3 resultLow{}, resultHigh{};
    for (unsigned corner = 0; corner < 8; ++corner) {
        const auto point = transformPoint(matrix,
            {corner & 1 ? high.x : low.x,
                corner & 2 ? high.y : low.y,
                corner & 4 ? high.z : low.z});
        if (!finite(point))
            return false;
        if (!corner)
            resultLow = resultHigh = point;
        else {
            resultLow = {std::min(resultLow.x, point.x),
                std::min(resultLow.y, point.y),
                std::min(resultLow.z, point.z)};
            resultHigh = {std::max(resultHigh.x, point.x),
                std::max(resultHigh.y, point.y),
                std::max(resultHigh.z, point.z)};
        }
    }
    outputLow = resultLow;
    outputHigh = resultHigh;
    return true;
}
} // namespace arp::core
