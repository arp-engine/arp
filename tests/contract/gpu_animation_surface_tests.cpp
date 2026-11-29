#include "renderer/animation/gpu_animation_surface.h"

#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
using namespace arp;
using namespace renderer;

void check(bool value, const char* id)
{
    if (!value)
        throw std::runtime_error(id);
}

struct Fixture {
    std::array<GpuAnimationSurfaceRecord, 2> records;
    std::array<std::uint32_t, 3> mapping{4, 1, 0};
    std::array<core::Mat4, 1> uv{core::Mat4::identity()};
    GpuAnimationSurfaceBatch batch{2, 2080, 10, 3, 1, 1040, 0, 0};
    GpuAnimationSurfaceBudget budget{2, 10, 3, 1, 2080 * 16, 256};

    Fixture()
    {
        records[0].jointCount = 3;
        records[0].sourceJointCount = 5;
        records[0].uvCount = 1;
        records[1] = records[0];
        records[1].poseOffset = 5;
        records[1].outputRowOffset = 1040;
        records[1].flags = 1;
        records[1].parentWorld.m[3] = 7;
        records[1].parentWorld.m[1] = .25f;
    }

    const char* validate() const
    {
        return validateGpuAnimationSurfaces(records, mapping, uv, batch, budget);
    }
};
} // namespace

int main()
try {
    Fixture valid;
    check(!valid.validate(), "Valid aligned surface export refused");
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0; i < 1000; ++i)
        check(!valid.validate(), "Warm surface admission failed");
    check(allocations == core::defaultCpuAllocator().stats().allocationCount,
        "Surface admission allocated");
    auto bad = valid;
    bad.records[0].sourceJointCount = 4;
    check(std::string_view(bad.validate()) == "RENDER-ANIMATION-SURFACE-JOINT",
        "Mapping crossed actor pose range");
    bad = valid;
    bad.records[1].outputRowOffset = 0;
    check(bad.validate(), "Overlapping output slices accepted");
    bad = valid;
    bad.batch.surfaceStrideRows = kGpuAnimationSurfaceRows;
    bad.batch.outputRows = 2 * kGpuAnimationSurfaceRows;
    bad.records[1].outputRowOffset = kGpuAnimationSurfaceRows;
    check(bad.validate(), "Misaligned uniform-buffer slice accepted");
    bad = valid;
    bad.budget.maxOutputBytes--;
    check(bad.validate(), "Output byte budget ignored");
    bad = valid;
    bad.records[1].flags = 2;
    check(std::string_view(bad.validate()) == "RENDER-ANIMATION-SURFACE-INSTANCE-UNSUPPORTED",
        "Unsupported normal palette approximated");
    bad = valid;
    bad.records[1].worldTranslationAndScale[0] = 1;
    check(bad.validate(), "Folded world transform applied twice");
    bad = valid;
    bad.records[0].uvCount = 254;
    check(bad.validate(), "UV palette exceeded fixed vertex ABI");
    bad = valid;
    bad.uv[0].m[2] = std::numeric_limits<float>::quiet_NaN();
    check(bad.validate(), "Nonfinite UV matrix accepted");
    bad = valid;
    bad.records[1].parentWorld.m[12] = 1;
    check(bad.validate(), "Projective instance accepted");
    bad = valid;
    bad.records[0].worldRotation = {0, 0, 0, 2};
    check(bad.validate(), "Non-unit world rotation accepted");
    bad = valid;
    bad.records[0].worldTranslationAndScale[3] = -1;
    check(bad.validate(), "Negative world scale accepted");
    bad = valid;
    bad.records[1].sourceJointCount = UINT32_MAX;
    check(bad.validate(), "Wrapped pose range accepted");
    std::puts(
        "PASS surface export identity/ranges, aligned slices, instance semantics; warm allocations=0");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
