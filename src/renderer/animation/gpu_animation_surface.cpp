#include "renderer/animation/gpu_animation_surface.h"

#include <cmath>

namespace arp::renderer {
const char* validateGpuAnimationSurfaces(core::ArrayView<GpuAnimationSurfaceRecord> surfaces,
    core::ArrayView<std::uint32_t> mapped,
    core::ArrayView<core::Mat4> uv,
    const GpuAnimationSurfaceBatch& batch,
    const GpuAnimationSurfaceBudget& budget) noexcept
{
    if (!budget.maxSurfaces || !budget.maxPoseJoints || !budget.maxMappedJoints
        || !budget.maxOutputBytes || !budget.uniformOffsetAlignment)
        return "RENDER-ANIMATION-SURFACE-BUDGET";
    const auto rows = std::uint64_t(surfaces.size()) * batch.surfaceStrideRows;
    if (surfaces.empty() || surfaces.size() != batch.surfaceCount
        || surfaces.size() > budget.maxSurfaces || !batch.poseCount
        || batch.poseCount > budget.maxPoseJoints || mapped.empty()
        || mapped.size() != batch.mappedCount || mapped.size() > budget.maxMappedJoints
        || uv.size() != batch.uvCount || uv.size() > budget.maxUvMatrices || rows > UINT32_MAX
        || rows != batch.outputRows || rows * 16 > budget.maxOutputBytes
        || batch.surfaceStrideRows < kGpuAnimationSurfaceRows
        || (std::uint64_t(batch.surfaceStrideRows) * 16) % budget.uniformOffsetAlignment
        || batch.reserved1 || batch.reserved2)
        return "RENDER-ANIMATION-SURFACE-CAPACITY";
    for (const auto& matrix : uv)
        for (const auto value : matrix.m)
            if (!std::isfinite(value))
                return "RENDER-ANIMATION-SURFACE-UV";
    const auto identity = core::Mat4::identity();
    for (std::size_t i = 0; i < surfaces.size(); ++i) {
        const auto& s = surfaces[i];
        if (!s.jointCount || s.jointCount > kMaxGpuSkinningJoints || s.mapOffset > mapped.size()
            || s.jointCount > mapped.size() - s.mapOffset || s.poseOffset >= batch.poseCount
            || !s.sourceJointCount || s.sourceJointCount > batch.poseCount - s.poseOffset
            || s.uvOffset > uv.size() || s.uvCount > uv.size() - s.uvOffset
            || s.uvCount > kMaxGpuSkinningJoints - s.jointCount
            || s.outputRowOffset != i * batch.surfaceStrideRows)
            return "RENDER-ANIMATION-SURFACE-RANGE";
        if (s.flags > 1)
            return "RENDER-ANIMATION-SURFACE-INSTANCE-UNSUPPORTED";
        for (std::size_t j = 0; j < s.jointCount; ++j)
            if (mapped[s.mapOffset + j] >= s.sourceJointCount)
                return "RENDER-ANIMATION-SURFACE-JOINT";
        float norm = 0;
        for (unsigned j = 0; j < 4; ++j) {
            if (!std::isfinite(s.worldTranslationAndScale[j]) || !std::isfinite(s.worldRotation[j]))
                return "RENDER-ANIMATION-SURFACE-WORLD";
            norm += s.worldRotation[j] * s.worldRotation[j];
        }
        if (s.worldTranslationAndScale[3] < 0 || std::abs(norm - 1.f) >= .00001f)
            return "RENDER-ANIMATION-SURFACE-WORLD";
        for (const auto value : s.parentWorld.m)
            if (!std::isfinite(value))
                return "RENDER-ANIMATION-SURFACE-WORLD";
        if (s.flags) {
            if (s.worldTranslationAndScale != std::array<float, 4>{0, 0, 0, 1}
                || s.worldRotation != std::array<float, 4>{0, 0, 0, 1} || s.parentWorld.m[12]
                || s.parentWorld.m[13] || s.parentWorld.m[14] || s.parentWorld.m[15] != 1)
                return "RENDER-ANIMATION-SURFACE-MATRIX-WORLD";
        } else if (s.parentWorld.m != identity.m)
            return "RENDER-ANIMATION-SURFACE-MATRIX-WORLD";
    }
    return nullptr;
}
} // namespace arp::renderer
