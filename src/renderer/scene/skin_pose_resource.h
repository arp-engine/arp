#pragma once

#include "core/math/math.h"
#include "renderer/scene/render_resource_registry.h"
#include "renderer/scene/skin_rig_resource.h"

#include <cmath>

namespace arp::renderer {

struct SkinPoseCaptureDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxJoints = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
    core::SharedPtr<const SkinRigResource> rig;
};

// Immutable, row-major model-space skin matrices. The final object transform
// remains in ProxyProperties. Attachments are resolved in the presentation phase.
class SkinPoseResource final : public RenderResourceData {
public:
    SkinPoseResource(const SkinPoseResource&) = delete;
    SkinPoseResource& operator=(const SkinPoseResource&) = delete;

    RenderResourceKind kind() const noexcept override { return RenderResourceKind::Pose; }

    std::size_t ownedBytes() const noexcept override
    {
        return sizeof(*this) + matrices_.capacity() * sizeof(core::Mat4) + rig_->ownedBytes();
    }

    core::ArrayView<core::Mat4> matrices() const noexcept { return matrices_; }

    const core::SharedPtr<const SkinRigResource>& rig() const noexcept { return rig_; }

    static const char* capture(core::ArrayView<core::Mat4> matrices,
        const SkinPoseCaptureDesc& desc,
        core::SharedPtr<const SkinPoseResource>& output)
    try {
        if (desc.contractVersion != 1 || !desc.maxJoints || !desc.maxCpuBytes || !desc.quota
            || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "SKIN-POSE-DESCRIPTOR";
        if (matrices.empty() || !matrices.data() || matrices.size() > desc.maxJoints)
            return "SKIN-POSE-JOINT-CAPACITY";
        if (!desc.rig || desc.rig->joints().size() != matrices.size())
            return "SKIN-POSE-RIG";
        if (desc.maxCpuBytes < sizeof(SkinPoseResource)
            || desc.rig->ownedBytes() > desc.maxCpuBytes - sizeof(SkinPoseResource)
            || matrices.size()
                > (desc.maxCpuBytes - sizeof(SkinPoseResource) - desc.rig->ownedBytes())
                    / sizeof(core::Mat4))
            return "SKIN-POSE-CPU-BUDGET";
        for (const auto& matrix : matrices) {
            for (const auto value : matrix.m)
                if (!std::isfinite(value))
                    return "SKIN-POSE-NONFINITE-MATRIX";
            if (matrix.m[12] != 0 || matrix.m[13] != 0 || matrix.m[14] != 0 || matrix.m[15] != 1)
                return "SKIN-POSE-AFFINE-REQUIRED";
        }
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next = core::makeShared<SkinPoseResource>(ConstructionKey{}, matrices, desc.rig);
        if (next->ownedBytes() > desc.maxCpuBytes)
            return "SKIN-POSE-CPU-BUDGET";
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "SKIN-POSE-CPU-BUDGET";
    }

    class ConstructionKey {
        friend class SkinPoseResource;
        ConstructionKey() = default;
    };

    SkinPoseResource(ConstructionKey,
        core::ArrayView<core::Mat4> matrices,
        core::SharedPtr<const SkinRigResource> rig)
        : rig_(std::move(rig))
    {
        matrices_.assign(matrices.begin(), matrices.end());
    }

private:
    core::SharedPtr<const SkinRigResource> rig_;
    core::pmr::Vector<core::Mat4> matrices_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::renderer
