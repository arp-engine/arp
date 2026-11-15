#pragma once
#include "3d/scene_3d_render_queue.h"
#include "renderer/pipeline/scene_opaque_producer.h"
#include "renderer/scene/surface_mesh_resource_capture.h"

#include <cassert>

namespace arp::tests {
class SceneOpaqueFixture final {
public:
    static constexpr const char* shaderId = "00000000-0000-4000-8000-000000000008";
    std::shared_ptr<assets::MeshAsset> mesh =
        core::makeShared<assets::MeshAsset>(assets::MeshAsset::debugTriangle());
    std::shared_ptr<resource::MaterialResource> material =
        core::makeShared<resource::MaterialResource>();
    resource::ShaderPackageResource shader;
    std::array<std::shared_ptr<const resource::MaterialResource>, 1u> materials;
    scene3d::Scene3DRenderItem item;
    renderer::BasicWorldMeshProfile profile{1u,
        false,
        renderer::BasicWorldMeshIndexPolicy::Uint16Exact,
        3u,
        3u,
        1u,
        1u,
        1u,
        3u * sizeof(assets::MeshVertex),
        6u};
    renderer::SceneOpaqueGeometryBudget budget{
        1u, true, 2u, 6u, 65536u, core::makeShared<core::CpuMemoryQuota>(65536u)};

    SceneOpaqueFixture()
    {
        material->materialContractVersion = shader.materialInterfaceVersion = 1u;
        material->surfaceModel = shader.materialInterfaceContract =
            renderer::kBasicForwardMaterialContract;
        material->shaderPackageId = shaderId;
        material->metallicFactor = 0.f;
        material->roughnessFactor = 1.f;
        material->alphaMode = "Opaque";
        material->baseColorR = .5f;
        material->baseColorG = .25f;
        material->baseColorB = .125f;
        materials[0] = material;
        item.objectId = scene::GameObjectId::fromValue(1u);
        item.mesh = {1u};
        item.material = {1u};
    }

    scene3d::Scene3DRenderQueue queue() const
    {
        scene3d::Scene3DRenderQueue q;
        q.addItem(item);
        return q;
    }

    renderer::RenderDrawPacket packet() const
    {
        renderer::RenderDrawPacket result(2u);
        renderer::RenderProxy proxy;
        proxy.properties.id = {0u, 1u};
        const auto& t = item.worldTransform;
        core::Quat rotation;
        assert(core::tryNormalize(t.rotation, rotation));
        proxy.properties.worldTransform = core::multiply(
            core::multiply(core::Mat4::translation(t.translation), core::Mat4::rotation(rotation)),
            core::Mat4::scale(t.scale));
        renderer::SurfaceResourceVersions frozen;
        const renderer::SurfaceResourceCaptureDesc captureBudget{
            1, 8, 65536, core::makeShared<core::CpuMemoryQuota>(65536)};
        const auto* diagnostic = renderer::SurfaceMeshResourceCapture::capture(
            *mesh, profile, materials, renderer::RenderResourceKind::Mesh, captureBudget, frozen);
        assert(!diagnostic);
        proxy.payload = renderer::MeshProxy{{{0u, 1u, 1u}, std::move(frozen.mesh)},
            {{1u, 1u, 1u}, std::move(frozen.material)},
            item.baseColorTint};
        result.proxies.push_back(std::move(proxy));
        return result;
    }

    mutable renderer::RenderDrawPacket publishedPacket{2u};

    const char* create(std::shared_ptr<const renderer::SceneOpaqueGeometry>& output) const
    {
        auto next = packet();
        if (const auto* id =
                renderer::SceneOpaqueGeometry::create(next, shader, shaderId, budget, output))
            return id;
        publishedPacket = std::move(next);
        return nullptr;
    }
};
} // namespace arp::tests
