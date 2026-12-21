#pragma once

#include "renderer/pipeline/basic_forward_contract.h"
#include "renderer/scene/surface_mesh_geometry.h"

namespace arp::renderer {

class SurfaceMaterialSetResource final : public RenderResourceData {
public:
    explicit SurfaceMaterialSetResource(
        core::ArrayView<std::shared_ptr<const resource::MaterialResource>> source)
    {
        materials_.reserve(source.size());
        for (const auto& material : source) {
            if (!material) {
                materials_.push_back({});
                continue;
            }
            auto frozen = core::makeShared<resource::MaterialResource>();
            // Preserve each destination's core allocator. Only surface fields
            // cross this boundary; authoring metadata/reflection are not input.
            frozen->materialContractVersion = material->materialContractVersion;
            frozen->textureBindingCount = material->textureBindingCount;
            frozen->propertyCount = material->propertyCount;
            frozen->shaderPackageId = material->shaderPackageId;
            frozen->sourceResourceId = material->sourceResourceId;
            frozen->surfaceModel = material->surfaceModel;
            frozen->baseColorR = material->baseColorR;
            frozen->baseColorG = material->baseColorG;
            frozen->baseColorB = material->baseColorB;
            frozen->baseColorA = material->baseColorA;
            frozen->emissiveR = material->emissiveR;
            frozen->emissiveG = material->emissiveG;
            frozen->emissiveB = material->emissiveB;
            frozen->metallicFactor = material->metallicFactor;
            frozen->roughnessFactor = material->roughnessFactor;
            frozen->alphaMode = material->alphaMode;
            frozen->alphaCutoff = material->alphaCutoff;
            frozen->doubleSided = material->doubleSided;
            frozen->baseColorTextureId = material->baseColorTextureId;
            frozen->normalTextureId = material->normalTextureId;
            frozen->metallicRoughnessTextureId = material->metallicRoughnessTextureId;
            frozen->occlusionTextureId = material->occlusionTextureId;
            frozen->emissiveTextureId = material->emissiveTextureId;
            materials_.push_back(std::move(frozen));
        }
    }

    SurfaceMaterialSetResource(const SurfaceMaterialSetResource&) = delete;
    SurfaceMaterialSetResource& operator=(const SurfaceMaterialSetResource&) = delete;

    RenderResourceKind kind() const noexcept override { return RenderResourceKind::Material; }

    std::size_t ownedBytes() const noexcept override
    {
        auto bytes = sizeof(*this) + materials_.capacity() * sizeof(materials_[0]);
        for (const auto& m : materials_) {
            if (!m)
                continue;
            bytes += sizeof(*m);
            for (const auto* s : {&m->shaderPackageId,
                     &m->sourceResourceId,
                     &m->surfaceModel,
                     &m->alphaMode,
                     &m->baseColorTextureId,
                     &m->normalTextureId,
                     &m->metallicRoughnessTextureId,
                     &m->occlusionTextureId,
                     &m->emissiveTextureId})
                bytes += s->capacity() + 1u;
        }
        return bytes;
    }

    core::ArrayView<std::shared_ptr<const resource::MaterialResource>> materials() const noexcept
    {
        return materials_;
    }

private:
    core::pmr::Vector<std::shared_ptr<const resource::MaterialResource>> materials_{
        &core::defaultCpuMemoryResource()};
};

} // namespace arp::renderer
