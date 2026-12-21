#pragma once

#include "renderer/materials/texture_upload.h"
#include "resource/prefab_asset_resources.h"
#include "rhi/frontend/transfer/original_texture_upload_device.h"

namespace arp::renderer {

class ScenePbrGeometry;

// Window uploads consume owned, pitch-aligned rows, not Original command views.
// The source owner can check for replacements before handing off this snapshot.
class ARP_API ScenePbrWindowAssets final {
    class Key {
        friend class ScenePbrWindowAssets;
        Key() = default;
    };

public:
    struct Budget {
        std::uint32_t contractVersion = 0;
        bool prototypeOptIn = false;
        std::uint32_t frameSlots = 0, maxSections = 0;
        std::uint64_t maxTextureBytes = 0, maxStagingBytes = 0, maxBufferBytes = 0;
        core::SharedPtr<core::CpuMemoryQuota> quota;
    };

    explicit ScenePbrWindowAssets(Key) {}

    ScenePbrWindowAssets(const ScenePbrWindowAssets&) = delete;
    ScenePbrWindowAssets& operator=(const ScenePbrWindowAssets&) = delete;
    static RendererResult capture(const resource::ResourceManager&,
        const core::SharedPtr<const ScenePbrGeometry>&,
        const Budget&,
        core::SharedPtr<const ScenePbrWindowAssets>&);
    const char* validateCurrent(const resource::ResourceManager&) const;

private:
    friend class ScenePbrWindowPipeline;

    struct Texture {
        core::pmr::String id{&core::defaultCpuMemoryResource()},
            sourceId{&core::defaultCpuMemoryResource()};
        resource::ResourceGeneration generation = 0, sourceGeneration = 0;
        const resource::TextureResource* identity = nullptr;
        const resource::ResourceBase* sourceIdentity = nullptr;
        std::uint32_t width = 0, height = 0;
        bool srgb = false;
        PackedRgba8TextureRows rows;
    };

    Budget budget_;
    core::SharedPtr<const ScenePbrGeometry> geometry_;
    core::pmr::String slangPath_{&core::defaultCpuMemoryResource()},
        spirvPath_{&core::defaultCpuMemoryResource()};
    core::pmr::String mslPath_{&core::defaultCpuMemoryResource()},
        reflectionPath_{&core::defaultCpuMemoryResource()};
    const resource::ShaderPackageResource* shaderIdentity_ = nullptr;
    resource::ResourceGeneration shaderGeneration_ = 0;
    core::pmr::Vector<Texture> textures_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::array<std::size_t, 5>> bindings_{&core::defaultCpuMemoryResource()};
};

// A renderer-owned immutable join. ResourceManager's unique object is an
// identity token only; its borrowed address is never dereferenced after capture.
class ARP_API ScenePbrTexturePublication final {
    class Key {
        friend class ScenePbrTexturePublication;
        Key() = default;
    };

public:
    struct Budget {
        std::uint32_t contractVersion = 0u;
        bool prototypeOptIn = false;
        std::uint64_t maxReferenceBytes = 0u, maxPixelBytes = 0u, maxCpuBytes = 0u;
        std::shared_ptr<core::CpuMemoryQuota> quota;
    };

    explicit ScenePbrTexturePublication(Key) {}

    ScenePbrTexturePublication(const ScenePbrTexturePublication&) = delete;
    ScenePbrTexturePublication& operator=(const ScenePbrTexturePublication&) = delete;

    static const char* create(const resource::ResourceManager&,
        std::string_view resourceId,
        const std::shared_ptr<const rhi::OriginalTextureUploadPublication>&,
        const std::shared_ptr<const rhi::OriginalCommandTextureViewSource>&,
        const Budget&,
        std::shared_ptr<const ScenePbrTexturePublication>&);
    const char* validate() const noexcept;
    const char* validateCurrent(const resource::ResourceManager&) const;

    const auto& resourceId() const noexcept { return id_; }

    const auto& view() const noexcept { return view_; }

    const auto& upload() const noexcept { return upload_; }

private:
    const char* compare(const resource::TextureResource&) const noexcept;
    Budget budget_;
    std::thread::id owner_;
    core::pmr::String id_, sourceId_, sourcePath_, usage_;
    const resource::TextureResource* identity_ = nullptr;
    resource::ResourceGeneration generation_ = 0u;
    std::uint64_t sourceGeneration_ = 0u;
    bool srgb_ = false, alpha_ = false;
    std::shared_ptr<const rhi::OriginalTextureUploadPublication> upload_;
    std::shared_ptr<const rhi::OriginalCommandTextureViewSource> view_;
};

} // namespace arp::renderer
