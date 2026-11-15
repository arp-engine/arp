#pragma once

#include "core/cpu_allocator.h"
#include "core/math.h"

#include <array>
#include <optional>

namespace arp::jimao::native {
struct EnvironmentBudget {
    std::size_t geometryBytes;
    std::size_t passes;
};

struct EnvironmentLod {
    std::array<float, 36 * 6> vertices;
};

struct EnvironmentBlurPass {
    unsigned geometry, target;
    std::array<unsigned, 4> viewport;
    std::array<float, 32> constants;
};

struct EnvironmentCaptureCamera {
    std::array<float, 20> constants;
    std::array<unsigned, 4> viewport;
};

// SourceCubeUvPlan/1: source nT/_applyPMREM/_halfBlur CPU algorithms.
// The plan contains ordinary geometry/constants, never backend GPU handles.
class SourceEnvironmentPlan final {
public:
    SourceEnvironmentPlan(
        unsigned size, EnvironmentBudget, std::optional<core::Vec3> capturePosition = std::nullopt);

    unsigned size() const { return size_; }

    unsigned lodMax() const { return lodMax_; }

    unsigned width() const { return 3 * size_; }

    unsigned height() const { return 4 * size_; }

    const core::pmr::Vector<EnvironmentLod>& geometries() const { return geometries_; }

    const core::pmr::Vector<EnvironmentBlurPass>& passes() const { return passes_; }

    const core::pmr::Vector<EnvironmentCaptureCamera>& cameras() const { return cameras_; }

private:
    EnvironmentBlurPass halfBlur(unsigned input,
        unsigned output,
        double sigma,
        bool latitudinal,
        std::array<double, 3> pole) const;
    unsigned size_, lodMax_;
    core::pmr::Vector<EnvironmentLod> geometries_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<unsigned> sizes_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<EnvironmentBlurPass> passes_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<EnvironmentCaptureCamera> cameras_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::jimao::native
