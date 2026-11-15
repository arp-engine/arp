#pragma once

#include "core/cpu_allocator.h"
#include "core/math.h"

namespace arp::jimao::native {
enum class GroundImageSemantic { Mask, Detail, DetailNormal, RoadMarks };
enum class GroundMaskChannel : unsigned { Puddle, Porosity, Moss, Rut };

struct GroundImage {
    GroundImageSemantic semantic;
    unsigned resolution;
    bool repeat;
    core::pmr::Vector<std::uint8_t> pixels{&core::defaultCpuMemoryResource()};
};

struct GroundDetail {
    GroundImage detail, normal;
};

struct GroundImageBudget {
    std::size_t maximumPixels, maximumWorkingBytes;
};

struct GroundInterior {
    core::Vec3 minimum, maximum;
};

// SourceGroundData/1 ports F1/Ab/fs/SR/Rb/Cb/U1 and Lb. These packed linear
// RGBA data images are generated at runtime; they are not color/normal assets.
// In particular DetailNormal stores two unnormalized slope pairs in RG/BA.
class SourceGroundFactory final {
public:
    explicit SourceGroundFactory(GroundImageBudget);
    GroundImage mask(unsigned resolution) const;
    GroundDetail detail(unsigned resolution) const;
    static double seaHeight(double x, double z, double time);

private:
    void admit(unsigned resolution, unsigned bytesPerPixel) const;
    GroundImageBudget budget_;
};

// Borrows an admitted mask and explicit interior metadata for its lifetime.
// Sampling follows the original half-texel and resolution-1.001 clamp policy.
class SourceGroundSampler final {
public:
    SourceGroundSampler(const GroundImage&, const GroundInterior*, std::size_t interiorCount);
    double sample(double x, double z, GroundMaskChannel) const;
    double puddleDepth(double x, double z) const;
    bool isPuddle(double x, double z) const;
    double wetness(double x, double z) const;

private:
    bool interior(double x, double z) const;
    static bool inMask(double x, double z);
    const GroundImage& mask_;
    const GroundInterior* interiors_;
    std::size_t interiorCount_;
};
} // namespace arp::jimao::native
