#pragma once

#include "renderer/mesh/gpu_skinning_contract.h"
#include "renderer/scene/skin_pose_resource.h"
#include "renderer/scene/surface_mesh_geometry.h"

namespace arp::renderer {

struct SkinMeshCaptureDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxVertices = 0, maxJoints = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
    core::SharedPtr<const SkinRigResource> rig;
};

// Immutable bind geometry plus the existing backend-neutral influence stream.
// This is CPU resource authority only. GPU admission must still enforce its
// palette/capability limits and the surface/material shader contract.
class SkinMeshResource final : public RenderResourceData {
public:
    SkinMeshResource(const SkinMeshResource&) = delete;
    SkinMeshResource& operator=(const SkinMeshResource&) = delete;

    RenderResourceKind kind() const noexcept override { return RenderResourceKind::Mesh; }

    std::size_t ownedBytes() const noexcept override
    {
        return sizeof(*this) + influences_.capacity() * sizeof(GpuSkinningInfluenceVertex)
            + surface_->ownedBytes() + rig_->ownedBytes();
    }

    const SurfaceMeshResource& surface() const noexcept { return *surface_; }

    core::ArrayView<GpuSkinningInfluenceVertex> influences() const noexcept { return influences_; }

    std::size_t jointCount() const noexcept { return jointCount_; }

    const core::SharedPtr<const SkinRigResource>& rig() const noexcept { return rig_; }

    static const char* capture(core::SharedPtr<const SurfaceMeshResource> surface,
        core::ArrayView<GpuSkinningInfluenceVertex> influences,
        std::size_t jointCount,
        const SkinMeshCaptureDesc& desc,
        core::SharedPtr<const SkinMeshResource>& output)
    try {
        if (desc.contractVersion != 1 || !desc.maxVertices || !desc.maxJoints || !desc.maxCpuBytes
            || !desc.quota || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "SKIN-MESH-DESCRIPTOR";
        if (!surface || surface->kind() != RenderResourceKind::Mesh
            || surface->profile().worldSpaceStatic || !surface->mesh().validForIndexedDraw())
            return "SKIN-MESH-BIND-GEOMETRY";
        if (!jointCount || jointCount > desc.maxJoints)
            return "SKIN-MESH-JOINT-CAPACITY";
        if (!desc.rig || desc.rig->joints().size() != jointCount)
            return "SKIN-MESH-RIG";
        if (!influences.data() || influences.empty() || influences.size() > desc.maxVertices
            || influences.size() != surface->mesh().vertices.size())
            return "SKIN-MESH-VERTEX-CAPACITY";
        if (desc.maxCpuBytes < sizeof(SkinMeshResource)
            || surface->ownedBytes() > desc.maxCpuBytes - sizeof(SkinMeshResource)
            || desc.rig->ownedBytes()
                > desc.maxCpuBytes - sizeof(SkinMeshResource) - surface->ownedBytes()
            || influences.size() > (desc.maxCpuBytes - sizeof(SkinMeshResource)
                                       - surface->ownedBytes() - desc.rig->ownedBytes())
                    / sizeof(GpuSkinningInfluenceVertex))
            return "SKIN-MESH-CPU-BUDGET";
        for (const auto& vertex : influences) {
            double sum = 0;
            for (std::size_t lane = 0; lane < 4; ++lane) {
                const auto joint = vertex.joints[lane], weight = vertex.weights[lane];
                // Zero-weight lanes are validated too: shaders may index all
                // four lanes before multiplying by their weights.
                if (!std::isfinite(joint) || joint < 0 || std::floor(joint) != joint
                    || double(joint) >= double(jointCount))
                    return "SKIN-MESH-JOINT-INDEX";
                if (!std::isfinite(weight) || weight < 0 || weight > 1)
                    return "SKIN-MESH-WEIGHT-RANGE";
                sum += weight;
            }
            // Preserve admitted values. Do not silently normalize bad input.
            if (std::abs(sum - 1.) > .00001)
                return "SKIN-MESH-WEIGHT-SUM";
        }
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next = core::makeShared<SkinMeshResource>(
            ConstructionKey{}, std::move(surface), influences, jointCount, desc.rig);
        if (next->ownedBytes() > desc.maxCpuBytes)
            return "SKIN-MESH-CPU-BUDGET";
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "SKIN-MESH-CPU-BUDGET";
    }

    class ConstructionKey {
        friend class SkinMeshResource;
        ConstructionKey() = default;
    };

    SkinMeshResource(ConstructionKey,
        core::SharedPtr<const SurfaceMeshResource> surface,
        core::ArrayView<GpuSkinningInfluenceVertex> influences,
        std::size_t jointCount,
        core::SharedPtr<const SkinRigResource> rig)
        : surface_(std::move(surface)), jointCount_(jointCount), rig_(std::move(rig))
    {
        influences_.assign(influences.begin(), influences.end());
    }

private:
    core::SharedPtr<const SurfaceMeshResource> surface_;
    std::size_t jointCount_ = 0;
    core::SharedPtr<const SkinRigResource> rig_;
    core::pmr::Vector<GpuSkinningInfluenceVertex> influences_{&core::defaultCpuMemoryResource()};
};

inline bool validSkinResources(const RenderResourceLease& mesh, const RenderResourceLease& pose)
{
    const auto* skin = dynamic_cast<const SkinMeshResource*>(mesh.data.get());
    const auto* matrices = dynamic_cast<const SkinPoseResource*>(pose.data.get());
    return skin && matrices && skin->jointCount() == matrices->matrices().size()
        && skin->rig() == matrices->rig() && !skin->rig().owner_before(matrices->rig())
        && !matrices->rig().owner_before(skin->rig());
}
} // namespace arp::renderer
