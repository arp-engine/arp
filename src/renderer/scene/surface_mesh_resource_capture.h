#pragma once
#include "renderer/scene/surface_mesh_resource.h"

namespace arp::renderer {
struct SurfaceResourceCaptureDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxMaterials = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
};

struct SurfaceResourceVersions {
    core::SharedPtr<const SurfaceMeshResource> mesh;
    core::SharedPtr<const SurfaceMaterialSetResource> material;
};

// Called once per admitted asset version, before publishing its immutable
// versions. This is not display-frame work. Failure retains the previous pair.
class SurfaceMeshResourceCapture final {
public:
    static const char* capture(const assets::MeshAsset& source,
        const BasicWorldMeshProfile& profile,
        core::ArrayView<std::shared_ptr<const resource::MaterialResource>> materials,
        RenderResourceKind kind,
        const SurfaceResourceCaptureDesc& desc,
        SurfaceResourceVersions& output)
    try {
        if (desc.contractVersion != 1)
            return "SURFACE-RESOURCE-CAPTURE-VERSION";
        if (!desc.maxMaterials || !desc.maxCpuBytes || !desc.quota
            || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "SURFACE-RESOURCE-CAPTURE-BUDGET";
        if (kind != RenderResourceKind::Mesh && kind != RenderResourceKind::Terrain)
            return "SURFACE-RESOURCE-CAPTURE-KIND";
        if (source.vertices.size() > profile.maxVertices
            || source.indices.size() > profile.maxIndices
            || source.submeshes.size() > profile.maxSections
            || materials.size() > desc.maxMaterials)
            return "SURFACE-RESOURCE-CAPTURE-CAPACITY";
        core::CpuMemoryQuotaScope scope(desc.quota);
        SurfaceResourceVersions next;
        next.mesh = core::makeShared<SurfaceMeshResource>(source, profile, kind);
        next.material = core::makeShared<SurfaceMaterialSetResource>(materials);
        const auto meshBytes = next.mesh->ownedBytes();
        if (meshBytes > desc.maxCpuBytes
            || next.material->ownedBytes() > desc.maxCpuBytes - meshBytes)
            return "SURFACE-RESOURCE-CAPTURE-BUDGET";
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "SURFACE-RESOURCE-CAPTURE-CPU-BUDGET";
    }
};
} // namespace arp::renderer
