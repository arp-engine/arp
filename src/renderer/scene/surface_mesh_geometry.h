#pragma once

#include "assets/asset_pipeline.h"
#include "renderer/scene/render_resource_registry.h"
#include "renderer/scene/surface_mesh_profile.h"

namespace arp::renderer {

// Cold, immutable resource versions. Capture once when an asset version is
// admitted; frames and persistent proxies share the resulting registry lease.
// Copying here severs mutable authoring aliases, including mesh vertex arrays.
class SurfaceMeshResource final : public RenderResourceData {
public:
    SurfaceMeshResource(const assets::MeshAsset& source,
        BasicWorldMeshProfile profile,
        RenderResourceKind kind = RenderResourceKind::Mesh)
        : kind_(kind), profile_(profile)
    {
        mesh_.vertices.assign(source.vertices.begin(), source.vertices.end());
        mesh_.indices.assign(source.indices.begin(), source.indices.end());
        mesh_.submeshes.assign(source.submeshes.begin(), source.submeshes.end());
        mesh_.bounds = source.bounds;
    }

    SurfaceMeshResource(const SurfaceMeshResource&) = delete;
    SurfaceMeshResource& operator=(const SurfaceMeshResource&) = delete;

    RenderResourceKind kind() const noexcept override { return kind_; }

    std::size_t ownedBytes() const noexcept override
    {
        return sizeof(*this) + mesh_.vertices.capacity() * sizeof(assets::MeshVertex)
            + mesh_.indices.capacity() * sizeof(std::uint32_t)
            + mesh_.submeshes.capacity() * sizeof(assets::Submesh);
    }

    const assets::MeshAsset& mesh() const noexcept { return mesh_; }

    const BasicWorldMeshProfile& profile() const noexcept { return profile_; }

private:
    RenderResourceKind kind_;
    BasicWorldMeshProfile profile_;
    assets::MeshAsset mesh_{
        core::pmr::Vector<assets::MeshVertex>{&core::defaultCpuMemoryResource()},
        core::pmr::Vector<std::uint32_t>{&core::defaultCpuMemoryResource()},
        core::pmr::Vector<assets::Submesh>{&core::defaultCpuMemoryResource()}};
};

} // namespace arp::renderer
