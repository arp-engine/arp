#pragma once
#include "core/ownership/shared_owner_projection.h"
#include "renderer/pipeline/scene_opaque_producer.h"

namespace arp::renderer::detail {
// Shared scene-raster contracts; resource/material interpretation stays in renderer.
class SceneMeshContract final {
public:
    struct Surface {
        const RenderResourceLease* mesh = nullptr;
        const RenderResourceLease* material = nullptr;
        core::Vec4 tint{1, 1, 1, 1};
    };

    static Surface surface(const RenderProxy& proxy) noexcept
    {
        if (const auto* p = std::get_if<MeshProxy>(&proxy.payload))
            return {&p->mesh, &p->material, p->baseColorTint};
        if (const auto* p = std::get_if<TerrainProxy>(&proxy.payload))
            return {&p->terrain, &p->material, p->baseColorTint};
        return {};
    }

    static const char* validateItem(const RenderProxy& proxy) noexcept
    {
        const auto s = surface(proxy);
        if (!s.mesh)
            return "SCENE-OPAQUE-ITEM-KIND";
        const auto kind = std::holds_alternative<MeshProxy>(proxy.payload)
            ? RenderResourceKind::Mesh
            : RenderResourceKind::Terrain;
        if (!proxy.properties.id.valid() || !s.mesh->valid(kind)
            || !s.material->valid(RenderResourceKind::Material))
            return "SCENE-OPAQUE-ITEM-IDENTITY";
        if (!dynamic_cast<const SurfaceMeshResource*>(s.mesh->data.get())
            || !dynamic_cast<const SurfaceMaterialSetResource*>(s.material->data.get()))
            return "SCENE-OPAQUE-RESOURCE-TYPE";
        for (float f : {s.tint.x, s.tint.y, s.tint.z})
            if (!std::isfinite(f) || f < 0.f || f > 1.f)
                return "SCENE-OPAQUE-TINT";
        return s.tint.w == 1.f ? nullptr : "SCENE-OPAQUE-TINT";
    }

    static bool sameItem(const RenderProxy& a, const RenderProxy& b) noexcept
    {
        const auto x = surface(a), y = surface(b);
        return x.mesh && y.mesh && a.payload.index() == b.payload.index()
            && a.properties.id == b.properties.id
            && a.properties.worldTransform.m == b.properties.worldTransform.m
            && x.tint.x == y.tint.x && x.tint.y == y.tint.y && x.tint.z == y.tint.z
            && x.tint.w == y.tint.w;
    }

    static bool sameResources(const RenderProxy& a, const RenderProxy& b) noexcept
    {
        const auto x = surface(a), y = surface(b);
        if (!x.mesh || !y.mesh)
            return false;
        const auto same = [](const RenderResourceLease& x, const RenderResourceLease& y) {
            return x.id.slot == y.id.slot && x.id.generation == y.id.generation
                && x.id.version == y.id.version
                && core::SharedOwnerProjection::sameOwner(x.data, y.data);
        };
        return same(*x.mesh, *y.mesh) && same(*x.material, *y.material);
    }
};

class SceneRasterContract final {
public:
    static const char* validateState(const rhi::RenderPipelineDesc& d)
    {
        using namespace rhi;
        if (!d.layout || !d.shaderPackage || !d.vertexBuffers.empty() || !d.dynamicViewportScissor
            || d.topology != PrimitiveTopology::TriangleList || d.cullMode != CullMode::None
            || d.frontFace != FrontFace::CounterClockwise || d.hasViewport || d.hasScissor
            || d.multisample.sampleCount != 1u || d.multisample.alphaToCoverageEnabled
            || d.colorFormat != TextureFormat::Rgba16Float || d.colorTargets.size() != 1u
            || d.colorTargets[0].format != d.colorFormat || d.colorTargets[0].blendEnabled
            || d.colorTargets[0].writeMask != ColorWriteMask::All
            || d.colorTargets[0].resolveTargetRequired || d.depthFormat != TextureFormat::D32Float
            || !d.depthStencil.depthTestEnabled || !d.depthStencil.depthWriteEnabled
            || d.depthStencil.depthCompare != CompareOp::Less || d.depthStencil.stencilEnabled
            || d.depthStencil.depthBiasEnabled)
            return "SCENE-OPAQUE-PIPELINE-STATE";
        return nullptr;
    }

    static rhi::Result<std::shared_ptr<const rhi::OriginalCommandBufferLease>> makeBuffer(
        rhi::GpuDevice& device,
        const void* data,
        std::uint64_t size,
        rhi::ResourceUsage usage,
        const SceneOpaqueProducerBudget& budget)
    {
        using namespace rhi;
        using Lease = OriginalCommandBufferLease;
        using Output = Result<std::shared_ptr<const Lease>>;
        auto capacity = core::makeShared<core::AtomicCapacityLease>(budget.retainedGpuBytes, size);
        if (!capacity->charged())
            return Output::failure("SCENE-OPAQUE-GPU-BUDGET");
        auto bufferCreation0 = device.createBuffer({"SceneOpaque.Immutable",
            size,
            usage,
            MemoryUsage::CpuToGpu,
            ResourceState::ShaderRead});
        if (!bufferCreation0)
            return Output::failure(bufferCreation0.status());
        auto object = std::move(bufferCreation0).takeValue();
        if (const auto* id = device.validateOriginalResourceRegistration(*object))
            return Output::failure(id);
        const auto initialized = device.writeBuffer(*object, data, size);
        if (!initialized.ok())
            return Output::failure(initialized);
        object->sealWrites();
        const char* id = nullptr;
        auto lease = Lease::prepareColdOriginal(object,
            {1u, true, Lease::retainedOwnerCount, budget.sourceQuota->limitBytes()},
            budget.sourceQuota,
            id,
            {capacity, {}});
        if (!lease)
            return Output::failure(id ? id : "SCENE-OPAQUE-BUFFER-LEASE");
        if (const auto* adopted = Lease::adoptOriginal(lease, object))
            return Output::failure(adopted);
        return Output::success(std::move(lease));
    }
};
} // namespace arp::renderer::detail
