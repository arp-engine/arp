#pragma once

#include "renderer/particles/particle_types.h"
#include "renderer/scene/render_resource_registry.h"
#include "rhi/gpu_common.h"

#include <cmath>
#include <optional>

namespace arp::renderer::particles {

class ParticleResourceCapture;

class ParticleCaptureToken {
    ParticleCaptureToken() = default;
    friend class ParticleResourceCapture;
};

class ParticleDrawResource final : public RenderResourceData {
public:
    ParticleDrawResource(ParticleCaptureToken, core::ArrayView<ParticleInstance> source)
    {
        if (!source.empty())
            values_.assign(source.begin(), source.end());
    }

    ParticleDrawResource(const ParticleDrawResource&) = delete;
    ParticleDrawResource& operator=(const ParticleDrawResource&) = delete;

    RenderResourceKind kind() const noexcept override { return RenderResourceKind::Particles; }

    std::size_t ownedBytes() const noexcept override
    {
        std::size_t bytes = sizeof(*this) + values_.capacity() * sizeof(ParticleInstance);
        for (const auto& value : values_)
            bytes += value.textureAssetId.capacity() + value.meshAssetId.capacity()
                + value.meshMaterialId.capacity() + 3;
        return bytes;
    }

    const core::pmr::Vector<ParticleInstance>& values() const noexcept { return values_; }

private:
    core::pmr::Vector<ParticleInstance> values_{&core::defaultCpuMemoryResource()};
};

struct ParticleTextureImageDesc {
    std::uint32_t width = 0, height = 0;
    rhi::TextureFormat format = rhi::TextureFormat::Unknown;
    std::uint32_t bytesPerRow = 0, rowsPerImage = 0;
};

class ParticleTextureImage final : public RenderResourceData {
public:
    ParticleTextureImage(
        ParticleCaptureToken, core::ArrayView<std::uint8_t> bytes, ParticleTextureImageDesc desc)
        : desc_(desc)
    {
        bytes_.assign(bytes.begin(), bytes.end());
    }

    ParticleTextureImage(const ParticleTextureImage&) = delete;
    ParticleTextureImage& operator=(const ParticleTextureImage&) = delete;

    RenderResourceKind kind() const noexcept override { return RenderResourceKind::Texture; }

    std::size_t ownedBytes() const noexcept override { return sizeof(*this) + bytes_.capacity(); }

    const ParticleTextureImageDesc& desc() const noexcept { return desc_; }

    core::ArrayView<std::uint8_t> bytes() const noexcept { return bytes_; }

private:
    ParticleTextureImageDesc desc_;
    core::pmr::Vector<std::uint8_t> bytes_{&core::defaultCpuMemoryResource()};
};

class ParticleMaterialResource final : public RenderResourceData {
public:
    ParticleMaterialResource(ParticleCaptureToken, std::optional<RenderResourceLease> texture)
        : texture_(std::move(texture))
    {}

    ParticleMaterialResource(const ParticleMaterialResource&) = delete;
    ParticleMaterialResource& operator=(const ParticleMaterialResource&) = delete;

    RenderResourceKind kind() const noexcept override { return RenderResourceKind::Material; }

    std::size_t ownedBytes() const noexcept override { return sizeof(*this); }

    const std::optional<RenderResourceLease>& texture() const noexcept { return texture_; }

private:
    std::optional<RenderResourceLease> texture_;
};

struct ParticleResourceCaptureDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxParticles = 0, maxStringBytes = 0, maxTextureBytes = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
};

class ParticleResourceCapture final {
public:
    static const char* captureParticles(core::ArrayView<ParticleInstance> source,
        const ParticleResourceCaptureDesc& desc,
        core::SharedPtr<const ParticleDrawResource>& output)
    try {
        if (const auto* id = budgetDiagnostic(desc))
            return id;
        if (!source.empty() && !source.data())
            return "PARTICLE-RESOURCE-SOURCE";
        if (source.size() > desc.maxParticles)
            return "PARTICLE-RESOURCE-CAPACITY";
        std::size_t strings = desc.maxStringBytes;
        for (const auto& p : source) {
            if (!finite(p.position) || !finite(p.velocity) || !std::isfinite(p.color.r)
                || !std::isfinite(p.color.g) || !std::isfinite(p.color.b)
                || !std::isfinite(p.color.a) || !nonnegative(p.size) || !nonnegative(p.ageSeconds)
                || !std::isfinite(p.lifetimeSeconds) || p.lifetimeSeconds <= 0
                || !std::isfinite(p.rotation) || !nonnegative(p.depthFadeDistance)
                || (p.depthFadeEnabled && p.depthFadeDistance == 0) || !nonnegative(p.trailWidth)
                || !nonnegative(p.beamLength))
                return "PARTICLE-RESOURCE-VALUE";
            if (p.visualFamily <= ParticleVisualFamily::Unknown
                || p.visualFamily >= ParticleVisualFamily::Count || p.billboardMode > 2
                || !p.flipbookTilesX || !p.flipbookTilesY
                || p.flipbookFrame >= std::uint64_t(p.flipbookTilesX) * p.flipbookTilesY)
                return "PARTICLE-RESOURCE-ENUM-OR-FLIPBOOK";
            for (const auto* text : {&p.textureAssetId, &p.meshAssetId, &p.meshMaterialId}) {
                if (text->size() >= strings)
                    return "PARTICLE-RESOURCE-STRINGS";
                strings -= text->size() + 1;
            }
        }
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next = core::makeShared<ParticleDrawResource>(ParticleCaptureToken{}, source);
        if (next->ownedBytes() > desc.maxCpuBytes)
            return "PARTICLE-RESOURCE-BUDGET";
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "PARTICLE-RESOURCE-CPU-BUDGET";
    }

    static const char* captureTexture(core::ArrayView<std::uint8_t> bytes,
        ParticleTextureImageDesc image,
        const ParticleResourceCaptureDesc& desc,
        core::SharedPtr<const ParticleTextureImage>& output)
    try {
        if (const auto* id = budgetDiagnostic(desc))
            return id;
        if (!bytes.data() || !image.width || !image.height
            || std::uint64_t(image.width) * 4 > image.bytesPerRow
            || image.rowsPerImage < image.height
            || (image.format != rhi::TextureFormat::Rgba8Unorm
                && image.format != rhi::TextureFormat::Rgba8UnormSrgb)
            || std::uint64_t(image.bytesPerRow) * image.rowsPerImage != bytes.size())
            return "PARTICLE-TEXTURE-METADATA";
        if (bytes.size() > desc.maxTextureBytes)
            return "PARTICLE-TEXTURE-CAPACITY";
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next = core::makeShared<ParticleTextureImage>(ParticleCaptureToken{}, bytes, image);
        if (next->ownedBytes() > desc.maxCpuBytes)
            return "PARTICLE-RESOURCE-BUDGET";
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "PARTICLE-RESOURCE-CPU-BUDGET";
    }

    static const char* captureMaterial(std::optional<RenderResourceLease> texture,
        const ParticleResourceCaptureDesc& desc,
        core::SharedPtr<const ParticleMaterialResource>& output)
    try {
        if (const auto* id = budgetDiagnostic(desc))
            return id;
        if (texture
            && (!texture->valid(RenderResourceKind::Texture)
                || !dynamic_cast<const ParticleTextureImage*>(texture->data.get())))
            return "PARTICLE-MATERIAL-TEXTURE";
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next =
            core::makeShared<ParticleMaterialResource>(ParticleCaptureToken{}, std::move(texture));
        if (next->ownedBytes() > desc.maxCpuBytes)
            return "PARTICLE-RESOURCE-BUDGET";
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "PARTICLE-RESOURCE-CPU-BUDGET";
    }

private:
    static const char* budgetDiagnostic(const ParticleResourceCaptureDesc& desc) noexcept
    {
        if (desc.contractVersion != 1)
            return "PARTICLE-RESOURCE-VERSION";
        return !desc.maxParticles || !desc.maxStringBytes || !desc.maxTextureBytes
                || !desc.maxCpuBytes || !desc.quota || desc.quota->limitBytes() != desc.maxCpuBytes
            ? "PARTICLE-RESOURCE-BUDGET"
            : nullptr;
    }

    static bool nonnegative(float value) noexcept { return std::isfinite(value) && value >= 0; }

    static bool finite(core::Vec3 value) noexcept
    {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    }
};

inline bool validParticleMaterial(const RenderResourceLease& lease,
    const RenderResourceRegistry& registry,
    RenderResourceValidation validation = RenderResourceValidation::Published)
{
    if (!registry.validates(lease, RenderResourceKind::Material, validation))
        return false;
    const auto* material = dynamic_cast<const ParticleMaterialResource*>(lease.data.get());
    if (!material)
        return false;
    const auto& texture = material->texture();
    return !texture
        || (registry.validates(*texture, RenderResourceKind::Texture, validation)
            && dynamic_cast<const ParticleTextureImage*>(texture->data.get()));
}

inline bool particleTextureRequired(const ParticleDrawResource& particles) noexcept
{
    return std::any_of(particles.values().begin(), particles.values().end(), [](const auto& value) {
        return value.isTextured;
    });
}

inline bool validParticleResources(const RenderResourceLease& values,
    const RenderResourceLease& material,
    const RenderResourceRegistry& registry,
    RenderResourceValidation validation)
{
    if (!registry.validates(values, RenderResourceKind::Particles, validation)
        || !validParticleMaterial(material, registry, validation))
        return false;
    const auto* particles = dynamic_cast<const ParticleDrawResource*>(values.data.get());
    const auto* binding = static_cast<const ParticleMaterialResource*>(material.data.get());
    return particles && (!particleTextureRequired(*particles) || binding->texture().has_value());
}

inline bool finalParticleTransform(const core::Mat4& transform, bool screenSpace) noexcept
{
    if (screenSpace)
        return false;
    const auto identity = core::Mat4::identity();
    for (std::size_t i = 0; i < 16; ++i)
        if (transform.m[i] != identity.m[i])
            return false;
    return true;
}

} // namespace arp::renderer::particles
