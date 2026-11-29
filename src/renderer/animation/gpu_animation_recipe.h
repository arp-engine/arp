#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace arp::renderer {
// Ordered local-TRS expression. The first sample is copied, each later sample
// is blended into the accumulated pose with normalized quaternion interpolation.
// Keeping the order preserves interrupted transitions; weights cannot be folded.
inline constexpr std::uint32_t kGpuAnimationRecipeSteps = 64;

struct GpuAnimationSample {
    std::uint32_t clip = 0;
    float time = 0, weight = 1, duration = 0;

    bool operator==(const GpuAnimationSample& b) const noexcept
    {
        return clip == b.clip && time == b.time && weight == b.weight && duration == b.duration;
    }
};

struct GpuAnimationRecipe {
    std::uint32_t count = 0;
    std::array<GpuAnimationSample, kGpuAnimationRecipeSteps> steps{};

    bool valid() const noexcept
    {
        if (!count || count > steps.size())
            return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto& s = steps[i];
            if (!std::isfinite(s.time) || !std::isfinite(s.duration) || s.duration < 0
                || !std::isfinite(s.weight) || s.weight < 0 || s.weight > 1)
                return false;
        }
        return steps[0].weight == 1;
    }

    bool operator==(const GpuAnimationRecipe& b) const noexcept
    {
        if (count != b.count || count > steps.size())
            return false;
        for (std::uint32_t i = 0; i < count; ++i)
            if (!(steps[i] == b.steps[i]))
                return false;
        return true;
    }
};

static_assert(sizeof(GpuAnimationSample) == 16);
} // namespace arp::renderer
