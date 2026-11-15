#pragma once

#include "3d/scene_3d_render_queue.h"
#include "renderer/scene/surface_mesh_resource.h"
#include "scene/scene_render_publisher.h"

namespace arp::scene3d {

// Producer catalog entry for one admitted immutable geometry/material pair.
// Numeric source handles stay here; the published payload retains only leases.
struct SurfaceRenderResourceBinding {
    Scene3DRenderItemKind kind = Scene3DRenderItemKind::Mesh;
    std::uint32_t geometryHandle = 0;
    renderer::MaterialHandle materialHandle;
    renderer::RenderResourceLease geometry, material;
};

struct SurfaceRenderCaptureDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxObjects = 0, maxResourceBindings = 0;
    std::uint32_t meshChannel = 0, terrainChannel = 1;
};

// Producer-only, composable surface contribution to SceneRenderPublisher.
// No asset capture, registry lookup, component pointer or traversal escapes.
// Caller composes lights/environment/other channels before publishing a full state.
class SurfaceRenderCapture final {
public:
    explicit SurfaceRenderCapture(SurfaceRenderCaptureDesc desc) : desc_(desc)
    {
        if (desc.contractVersion != 1 || !desc.maxObjects || !desc.maxResourceBindings
            || desc.meshChannel == desc.terrainChannel)
            throw core::DiagnosticError("SURFACE-PRESENTATION-DESCRIPTOR");
        bindings_.reserve(desc.maxObjects);
        scratch_.reserve(desc.maxObjects);
        resources_.reserve(desc.maxResourceBindings);
        objects_.reserve(desc.maxObjects);
        animated_.reserve(desc.maxObjects);
    }

    SurfaceRenderCapture(const SurfaceRenderCapture&) = delete;
    SurfaceRenderCapture& operator=(const SurfaceRenderCapture&) = delete;

    const char* capture(const Scene3DRenderQueue& queue,
        core::ArrayView<const SurfaceRenderResourceBinding> resources,
        renderer::RenderPositionMode positionMode = renderer::RenderPositionMode::Snap,
        std::uint64_t motionEpoch = 0)
    {
        if (owner_ != std::this_thread::get_id())
            return "SURFACE-PRESENTATION-WRONG-THREAD";
        scratch_.clear();
        const auto* diagnostic = prepare(queue, resources, positionMode, motionEpoch);
        if (!diagnostic)
            bindings_.swap(scratch_);
        // Failed candidates and the superseded successful candidate release
        // their leases immediately. The last accepted binding set is unchanged.
        scratch_.clear();
        return diagnostic;
    }

    core::ArrayView<const scene::SceneRenderBinding> bindings() const
    {
        if (owner_ != std::this_thread::get_id())
            throw core::DiagnosticError("SURFACE-PRESENTATION-WRONG-THREAD");
        return {bindings_.data(), bindings_.size()};
    }

private:
    using ResourceKey = std::array<std::uint32_t, 3>;

    struct ResourceIndex {
        ResourceKey key;
        std::size_t source;
    };

    using ObjectKey = std::array<std::uint64_t, 2>;

    static ResourceKey key(const SurfaceRenderResourceBinding& value)
    {
        return {std::uint32_t(value.kind), value.geometryHandle, value.materialHandle.id};
    }

    const char* prepare(const Scene3DRenderQueue& queue,
        core::ArrayView<const SurfaceRenderResourceBinding> resources,
        renderer::RenderPositionMode positionMode,
        std::uint64_t motionEpoch)
    {
        if (queue.items().size() > desc_.maxObjects || queue.animations().size() > desc_.maxObjects
            || resources.size() > desc_.maxResourceBindings)
            return "SURFACE-PRESENTATION-CAPACITY";
        if (positionMode != renderer::RenderPositionMode::Snap
            && positionMode != renderer::RenderPositionMode::Interpolate)
            return "SURFACE-PRESENTATION-POSITION-MODE";
        resources_.clear();
        objects_.clear();
        animated_.clear();
        for (const auto& animation : queue.animations())
            animated_.push_back(animation.objectId.value());
        std::sort(animated_.begin(), animated_.end());
        for (std::size_t i = 0; i < resources.size(); ++i) {
            const auto& r = resources[i];
            if (r.kind != Scene3DRenderItemKind::Mesh && r.kind != Scene3DRenderItemKind::Terrain)
                return "SURFACE-PRESENTATION-KIND";
            const auto kind = r.kind == Scene3DRenderItemKind::Mesh
                ? renderer::RenderResourceKind::Mesh
                : renderer::RenderResourceKind::Terrain;
            if (!r.geometryHandle || !r.materialHandle.valid() || !r.geometry.valid(kind)
                || !r.material.valid(renderer::RenderResourceKind::Material)
                || !dynamic_cast<const renderer::SurfaceMeshResource*>(r.geometry.data.get())
                || !dynamic_cast<const renderer::SurfaceMaterialSetResource*>(
                    r.material.data.get()))
                return "SURFACE-PRESENTATION-RESOURCE";
            resources_.push_back({key(r), i});
        }
        std::sort(resources_.begin(), resources_.end(), [](const auto& a, const auto& b) {
            return a.key < b.key;
        });
        for (std::size_t i = 1; i < resources_.size(); ++i)
            if (resources_[i - 1].key == resources_[i].key)
                return "SURFACE-PRESENTATION-DUPLICATE-RESOURCE";
        for (const auto& item : queue.items()) {
            if (item.kind != Scene3DRenderItemKind::Mesh
                && item.kind != Scene3DRenderItemKind::Terrain)
                return "SURFACE-PRESENTATION-KIND";
            const auto channel =
                item.kind == Scene3DRenderItemKind::Mesh ? desc_.meshChannel : desc_.terrainChannel;
            if (!item.objectId.value())
                return "SURFACE-PRESENTATION-OBJECT";
            objects_.push_back({item.objectId.value(), channel});
            // An animated source requires the domain player and an immutable
            // pose. Never silently publish its mesh as a static surface.
            if (std::binary_search(animated_.begin(), animated_.end(), item.objectId.value()))
                return "SURFACE-PRESENTATION-POSE-REQUIRED";
            const ResourceKey wanted{std::uint32_t(item.kind),
                item.kind == Scene3DRenderItemKind::Mesh ? item.mesh.id : item.terrain.id,
                item.material.id};
            const auto found = std::lower_bound(resources_.begin(),
                resources_.end(),
                wanted,
                [](const auto& value, const auto& target) {
                    return value.key < target;
                });
            if (found == resources_.end() || found->key != wanted)
                return "SURFACE-PRESENTATION-RESOURCE-MISSING";
            const auto& r = resources[found->source];
            const auto& mesh = static_cast<const renderer::SurfaceMeshResource&>(*r.geometry.data);
            if (mesh.profile().worldSpaceStatic)
                return "SURFACE-PRESENTATION-LOCAL-GEOMETRY-REQUIRED";
            const auto& bounds = mesh.mesh().bounds;
            if (!bounds.valid)
                return "SURFACE-PRESENTATION-BOUNDS";
            for (unsigned axis = 0; axis < 3; ++axis)
                if (!std::isfinite(bounds.min[axis]) || !std::isfinite(bounds.max[axis])
                    || bounds.min[axis] > bounds.max[axis])
                    return "SURFACE-PRESENTATION-BOUNDS";
            const auto tint = item.baseColorTint;
            if (!std::isfinite(tint.x) || !std::isfinite(tint.y) || !std::isfinite(tint.z)
                || !std::isfinite(tint.w))
                return "SURFACE-PRESENTATION-TINT";
            scene::SceneRenderBinding binding;
            binding.object = item.objectId;
            binding.channel = channel;
            binding.boundsSpace = scene::RenderBoundsSpace::Local;
            binding.properties.boundsMin = {bounds.min[0], bounds.min[1], bounds.min[2]};
            binding.properties.boundsMax = {bounds.max[0], bounds.max[1], bounds.max[2]};
            binding.properties.sortKey = item.sortKey;
            binding.positionMode = positionMode;
            binding.motionEpoch = motionEpoch;
            if (item.kind == Scene3DRenderItemKind::Mesh)
                binding.payload = renderer::MeshProxy{r.geometry, r.material, tint};
            else
                binding.payload = renderer::TerrainProxy{r.geometry, r.material, tint};
            scratch_.push_back(std::move(binding));
        }
        std::sort(objects_.begin(), objects_.end());
        for (std::size_t i = 1; i < objects_.size(); ++i)
            if (objects_[i - 1] == objects_[i])
                return "SURFACE-PRESENTATION-DUPLICATE-OBJECT";
        return nullptr;
    }

    SurfaceRenderCaptureDesc desc_;
    std::thread::id owner_ = std::this_thread::get_id();
    core::pmr::Vector<scene::SceneRenderBinding> bindings_{&core::defaultCpuMemoryResource()},
        scratch_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<ResourceIndex> resources_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<ObjectKey> objects_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint64_t> animated_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::scene3d
