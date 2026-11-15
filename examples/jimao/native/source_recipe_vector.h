#pragma once

#include "source_geometry.h"

#include <cmath>

namespace arp::jimao::native {
// Double arithmetic for source construction formulas; conversion occurs at
// the original Float32 attribute write, not during intermediate vector work.
struct RecipeVector3 {
    double x = 0, y = 0, z = 0;

    RecipeVector3 operator+(RecipeVector3 b) const { return {x + b.x, y + b.y, z + b.z}; }

    RecipeVector3 operator-(RecipeVector3 b) const { return {x - b.x, y - b.y, z - b.z}; }

    RecipeVector3 operator*(double s) const { return {x * s, y * s, z * s}; }

    double dot(RecipeVector3 b) const { return x * b.x + y * b.y + z * b.z; }

    RecipeVector3 cross(RecipeVector3 b) const
    {
        return {y * b.z - z * b.y, z * b.x - x * b.z, x * b.y - y * b.x};
    }

    double length() const { return std::sqrt(dot(*this)); }

    RecipeVector3 normalized() const
    {
        const double l = length();
        return l == 0 ? *this : *this * (1 / l);
    }

    MappedPoint array() const { return {x, y, z}; }

    core::Vec3 f32() const { return {float(x), float(y), float(z)}; }
};
} // namespace arp::jimao::native
