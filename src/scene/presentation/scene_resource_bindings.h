#pragma once

#include "3d/terrain/terrain_runtime.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/runtime_handles.h"

#include <limits>
#include <new>
#include <stdexcept>
#include <thread>

namespace arp::assets {
struct MeshAsset;
}

namespace arp::renderer {
class TerrainSceneBinding;
class SceneTerrainPreparation;
} // namespace arp::renderer

namespace arp::scene {
using renderer::InstanceHandle;
using renderer::LightHandle;
using renderer::LightKind;
using renderer::MaterialHandle;
using renderer::MeshHandle;
using renderer::TerrainHandle;
using renderer::TextureHandle;

struct RuntimeMaterialDesc {
    core::pmr::String name{&core::defaultCpuMemoryResource()};
};

/// Producer-side source binding. Source ownership remains with the scene asset
/// system; render publication captures immutable versions separately.
struct RuntimeMeshAsset {
    core::pmr::String name{&core::defaultCpuMemoryResource()};
    const arp::assets::MeshAsset* asset = nullptr;
    bool resident = false;

    RuntimeMeshAsset(const core::pmr::String& meshName, const arp::assets::MeshAsset* meshAsset)
        : name(meshName, &core::defaultCpuMemoryResource()), asset(meshAsset),
          resident(meshAsset != nullptr)
    {}
};

struct RuntimeLightDesc {
    LightKind kind = LightKind::Directional;
    float intensity = 1.0f;
};

struct RuntimeRenderableDesc {
    MeshHandle mesh;
    MaterialHandle material;
    uint32_t transformIndex = 0;
};

struct RenderableBatch {
    MaterialHandle material;
    core::pmr::Vector<InstanceHandle> instances{&core::defaultCpuMemoryResource()};
};

// Scene-owner bindings only. Render consumers use immutable resource leases.
class SceneResourceBindings final {
public:
    SceneResourceBindings() = default;
    SceneResourceBindings(const SceneResourceBindings&) = delete;
    SceneResourceBindings& operator=(const SceneResourceBindings&) = delete;

    SceneResourceBindings(SceneResourceBindings&& other) : SceneResourceBindings()
    {
        *this = std::move(other);
    }

    SceneResourceBindings& operator=(SceneResourceBindings&& other)
    {
        requireOwner();
        other.requireOwner();
        if (this != &other) {
            meshes_ = std::move(other.meshes_);
            terrainRuntimes_ = std::move(other.terrainRuntimes_);
            textures_ = std::move(other.textures_);
            materials_ = std::move(other.materials_);
            lights_ = std::move(other.lights_);
            instances_ = std::move(other.instances_);
        }
        return *this;
    }

    bool onOwnerThread() const noexcept { return owner_ == std::this_thread::get_id(); }

    /// Registers a CPU mesh without transferring ownership. Handles are never
    /// recycled, so an unloaded handle remains stale even if another mesh is
    /// registered later.
    MeshHandle registerMesh(
        const core::pmr::String& name, const arp::assets::MeshAsset* asset = nullptr)
    {
        requireOwner();
        meshes_.emplace_back(name, asset);
        return MeshHandle{static_cast<uint32_t>(meshes_.size())};
    }

    MeshHandle addMesh(const core::pmr::String& name) { return registerMesh(name); }

    /// Rebinds a resident mesh handle to a newly produced CPU asset. The
    /// producer observes the new source during its next immutable publication.
    /// GPU replacement and retirement remain render-owned.
    bool updateMesh(MeshHandle handle, const arp::assets::MeshAsset* asset)
    {
        requireOwner();
        auto* entry = mutableMesh(handle);
        if (entry == nullptr) {
            return false;
        }
        entry->asset = asset;
        entry->resident = asset != nullptr;
        return true;
    }

    /// Removes the CPU binding while keeping the slot reserved so stale
    /// handles cannot accidentally resolve to a different mesh.
    bool unloadMesh(MeshHandle handle) { return updateMesh(handle, nullptr); }

    const RuntimeMeshAsset* mesh(MeshHandle handle) const
    {
        requireOwner();
        if (!handle.valid() || handle.id > meshes_.size()) {
            return nullptr;
        }
        const auto& entry = meshes_[handle.id - 1];
        return entry.resident ? &entry : nullptr;
    }

    const core::pmr::Vector<RuntimeMeshAsset>& meshes() const
    {
        requireOwner();
        return meshes_;
    }

    const arp::assets::MeshAsset* meshAsset(MeshHandle handle) const
    {
        const auto* entry = mesh(handle);
        return entry != nullptr ? entry->asset : nullptr;
    }

    TerrainHandle registerTerrain(core::SharedPtr<terrain::TerrainRuntime> runtime)
    {
        requireOwner();
        terrainRuntimes_.push_back(std::move(runtime));
        return TerrainHandle{static_cast<uint32_t>(terrainRuntimes_.size())};
    }

    bool updateTerrain(TerrainHandle handle, core::SharedPtr<terrain::TerrainRuntime> runtime)
    {
        requireOwner();
        auto* entry = mutableTerrain(handle);
        if (entry == nullptr)
            return false;
        *entry = std::move(runtime);
        return true;
    }

    bool unloadTerrain(TerrainHandle handle) { return updateTerrain(handle, nullptr); }

    const core::SharedPtr<terrain::TerrainRuntime>* terrain(TerrainHandle handle) const
    {
        requireOwner();
        if (!handle.valid() || handle.id > terrainRuntimes_.size()) {
            return nullptr;
        }
        const auto& entry = terrainRuntimes_[handle.id - 1];
        return entry != nullptr ? &entry : nullptr;
    }

    TextureHandle addTexture(const core::pmr::String& name)
    {
        requireOwner();
        textures_.push_back(name);
        return TextureHandle{static_cast<uint32_t>(textures_.size())};
    }

    MaterialHandle addMaterial(const core::pmr::String& name)
    {
        requireOwner();
        materials_.push_back(
            RuntimeMaterialDesc{core::pmr::String(name, &core::defaultCpuMemoryResource())});
        return MaterialHandle{static_cast<uint32_t>(materials_.size())};
    }

    LightHandle addLight(RuntimeLightDesc desc)
    {
        requireOwner();
        lights_.push_back(desc);
        return LightHandle{static_cast<uint32_t>(lights_.size())};
    }

    InstanceHandle addInstance(RuntimeRenderableDesc desc)
    {
        requireOwner();
        instances_.push_back(desc);
        return InstanceHandle{static_cast<uint32_t>(instances_.size())};
    }

    RenderableBatch buildRenderableBatch(MaterialHandle material) const
    {
        requireOwner();
        RenderableBatch batch;
        batch.material = material;
        for (size_t index = 0; index < instances_.size(); ++index) {
            if (instances_[index].material == material) {
                batch.instances.push_back(InstanceHandle{static_cast<uint32_t>(index + 1)});
            }
        }
        return batch;
    }

    size_t meshCount() const
    {
        requireOwner();
        return meshes_.size();
    }

    size_t textureCount() const
    {
        requireOwner();
        return textures_.size();
    }

    size_t materialCount() const
    {
        requireOwner();
        return materials_.size();
    }

    size_t lightCount() const
    {
        requireOwner();
        return lights_.size();
    }

    size_t instanceCount() const
    {
        requireOwner();
        return instances_.size();
    }

private:
    void requireOwner() const
    {
        if (!onOwnerThread())
            throw std::runtime_error("SCENE-RESOURCE-BINDINGS-WRONG-THREAD");
    }

    std::thread::id owner_ = std::this_thread::get_id();
    friend class renderer::TerrainSceneBinding;
    friend class renderer::SceneTerrainPreparation;

    // Cold capacity preparation only; no handles or residency are published.
    bool reserveTerrainRegistrations(std::size_t count)
    {
        requireOwner();
        if (terrainRuntimes_.size() > std::numeric_limits<std::uint32_t>::max()
            || count > std::numeric_limits<std::uint32_t>::max() - terrainRuntimes_.size()
            || count > terrainRuntimes_.max_size() - terrainRuntimes_.size())
            return false;
        try {
            terrainRuntimes_.reserve(terrainRuntimes_.size() + count);
        } catch (const std::bad_alloc&) {
            return false;
        }
        return true;
    }

    RuntimeMeshAsset* mutableMesh(MeshHandle handle)
    {
        requireOwner();
        if (!handle.valid() || handle.id > meshes_.size()) {
            return nullptr;
        }
        auto& entry = meshes_[handle.id - 1];
        return entry.resident ? &entry : nullptr;
    }

    core::SharedPtr<terrain::TerrainRuntime>* mutableTerrain(TerrainHandle handle)
    {
        requireOwner();
        if (!handle.valid() || handle.id > terrainRuntimes_.size()) {
            return nullptr;
        }
        auto& entry = terrainRuntimes_[handle.id - 1];
        return entry != nullptr ? &entry : nullptr;
    }

    core::pmr::Vector<RuntimeMeshAsset> meshes_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::SharedPtr<terrain::TerrainRuntime>> terrainRuntimes_{
        &core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::pmr::String> textures_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<RuntimeMaterialDesc> materials_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<RuntimeLightDesc> lights_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<RuntimeRenderableDesc> instances_{&core::defaultCpuMemoryResource()};
};

} // namespace arp::scene
