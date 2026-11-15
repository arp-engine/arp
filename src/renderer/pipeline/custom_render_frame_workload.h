#pragma once

#include "core/memory/cpu_allocator.h"
#include "gui/draw_data.h"
#include "renderer/particles/particle_scene_draw_input.h"
#include "renderer/particles/prepared_particle_frame.h"
#include "renderer/pipeline/owned_render_payload.h"
#include "renderer/ui/ui_scene_draw_input.h"
#include "rhi/gpu_resources.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace arp::renderer {

inline constexpr std::size_t kMaxCustomWorkloadResourceContracts = 8u;

// On failure output retains its previous valid payload.
template <class Storage>
const char* captureCustomWorkloadPayload(
    const Storage& value, const RenderPayloadCaptureDesc& desc, OwnedRenderPayload& output)
{
    return OwnedRenderPayload::capture(value, desc, output);
}

inline constexpr const char* kCustomParticleGraphPayloadContract =
    "renderer/CustomParticleGraphPayload";
inline constexpr std::uint32_t kCustomParticleGraphPayloadVersion = 5u;
inline constexpr const char* kCustomGuiGraphPayloadContract = "renderer/CustomGuiGraphPayload";
inline constexpr std::uint32_t kCustomGuiGraphPayloadVersion = 2u;
inline constexpr const char* kCustomUiGraphPayloadContract = "renderer/CustomUiGraphPayload";
inline constexpr std::uint32_t kCustomUiGraphPayloadVersion = 2u;

struct CustomParticleGraphPayload {
    particles::ParticleSceneDrawInput draws;
    ParticleFramePreparationDesc preparation;

    bool isValid() const { return draws.valid() && preparation.valid(); }
};

struct CustomGuiGraphPayload {
    ui::UiSceneDrawInput draws;

    bool isValid() const { return draws.valid() && draws.debugOnly(); }
};

struct CustomUiGraphPayload {
    ui::UiSceneDrawInput draws;

    bool isValid() const { return draws.valid(); }
};

template <> struct RenderPayloadTraits<CustomParticleGraphPayload> {
    static constexpr bool registered = true;
    static constexpr auto kind = CustomWorkloadPayloadKind::ParticleDrawPlan;
    static constexpr auto name = kCustomParticleGraphPayloadContract;
    static constexpr auto version = kCustomParticleGraphPayloadVersion;

    static const char* validate(const CustomParticleGraphPayload& value) noexcept
    {
        return value.isValid() ? nullptr : "RENDER-PAYLOAD-PARTICLE-INVALID";
    }
};

template <> struct RenderPayloadTraits<CustomGuiGraphPayload> {
    static constexpr bool registered = true;
    static constexpr auto kind = CustomWorkloadPayloadKind::GuiDrawData;
    static constexpr auto name = kCustomGuiGraphPayloadContract;
    static constexpr auto version = kCustomGuiGraphPayloadVersion;

    static const char* validate(const CustomGuiGraphPayload& value) noexcept
    {
        return value.isValid() ? nullptr : "RENDER-PAYLOAD-GUI-INVALID";
    }
};

template <> struct RenderPayloadTraits<CustomUiGraphPayload> {
    static constexpr bool registered = true;
    static constexpr auto kind = CustomWorkloadPayloadKind::UiDrawPlan;
    static constexpr auto name = kCustomUiGraphPayloadContract;
    static constexpr auto version = kCustomUiGraphPayloadVersion;

    static const char* validate(const CustomUiGraphPayload& value) noexcept
    {
        return value.isValid() ? nullptr : "RENDER-PAYLOAD-UI-INVALID";
    }
};

class CustomWorkloadSection final {
public:
    static CustomWorkloadSection disabled() { return {}; }

    static CustomWorkloadSection enabled(OwnedRenderPayload payload)
    {
        CustomWorkloadSection section;
        section.enabled_ = true;
        section.payload_ = std::move(payload);
        return section;
    }

    bool enabled() const { return enabled_; }

    const OwnedRenderPayload& payload() const { return payload_; }

private:
    bool enabled_ = false;
    OwnedRenderPayload payload_;
};

inline const CustomParticleGraphPayload* customParticleGraphPayloadFrom(
    const CustomWorkloadSection& section)
{
    if (!section.enabled()) {
        return nullptr;
    }
    // Concrete storage authenticates the registered kind/name/version. The
    // preparation quota is mutable, so its live budget check remains necessary.
    const auto* graphPayload = section.payload().as<CustomParticleGraphPayload>();
    return graphPayload && graphPayload->isValid() ? graphPayload : nullptr;
}

inline const CustomGuiGraphPayload* customGuiGraphPayloadFrom(const CustomWorkloadSection& section)
{
    if (!section.enabled()) {
        return nullptr;
    }
    // Owning UI input and its debug-only classification are immutable after capture.
    return section.payload().as<CustomGuiGraphPayload>();
}

inline const CustomUiGraphPayload* customUiGraphPayloadFrom(const CustomWorkloadSection& section)
{
    if (!section.enabled()) {
        return nullptr;
    }
    // Owning UI input and its debug-only classification are immutable after capture.
    return section.payload().as<CustomUiGraphPayload>();
}

enum class CustomResourceSemantic {
    Unsupported,
    ExplicitTextureUpload,
    ExplicitBufferUpload,
    PrototypeLegacyFallback
};

enum class CustomUploadMetadataSource { None, ExplicitContract, GuessedFallback };

struct CustomResourceContract {
    CustomResourceContract(std::string_view name = {},
        CustomResourceSemantic semantic = CustomResourceSemantic::Unsupported,
        CustomUploadMetadataSource uploadMetadata = CustomUploadMetadataSource::None,
        rhi::Extent2D extent = {},
        rhi::TextureFormat format = rhi::TextureFormat::Unknown,
        std::uint32_t bytesPerRow = 0,
        std::uint32_t rowsPerImage = 0,
        std::uint64_t sizeBytes = 0,
        std::string_view prototypeLegacyFallbackReason = {})
        : name(name, &core::defaultCpuMemoryResource()), semantic(semantic),
          uploadMetadata(uploadMetadata), extent(extent), format(format), bytesPerRow(bytesPerRow),
          rowsPerImage(rowsPerImage), sizeBytes(sizeBytes),
          prototypeLegacyFallbackReason(
              prototypeLegacyFallbackReason, &core::defaultCpuMemoryResource())
    {}

    // A descriptor copy must own its labels, even when the caller installs a
    // different process-wide PMR default or destroys its source memory resource.
    CustomResourceContract(const CustomResourceContract& other)
        : CustomResourceContract(other.name,
              other.semantic,
              other.uploadMetadata,
              other.extent,
              other.format,
              other.bytesPerRow,
              other.rowsPerImage,
              other.sizeBytes,
              other.prototypeLegacyFallbackReason)
    {}

    CustomResourceContract(CustomResourceContract&&) noexcept = default;
    CustomResourceContract& operator=(const CustomResourceContract&) = default;
    CustomResourceContract& operator=(CustomResourceContract&&) = default;

    core::pmr::String name;
    CustomResourceSemantic semantic = CustomResourceSemantic::Unsupported;
    CustomUploadMetadataSource uploadMetadata = CustomUploadMetadataSource::None;
    rhi::Extent2D extent;
    rhi::TextureFormat format = rhi::TextureFormat::Unknown;
    std::uint32_t bytesPerRow = 0;
    std::uint32_t rowsPerImage = 0;
    std::uint64_t sizeBytes = 0;
    core::pmr::String prototypeLegacyFallbackReason;
};

struct CustomRenderFrameWorkloadDesc {
    std::optional<rhi::Extent2D> extent;
    std::optional<rhi::TextureFormat> colorFormat;
    std::optional<std::uint64_t> frameSerial;
    std::optional<rhi::ResourceState> backbufferState;
    CustomWorkloadSection scene;
    CustomWorkloadSection legacySceneFallback;
    CustomWorkloadSection particles;
    CustomWorkloadSection gui;
    CustomWorkloadSection postprocess;
    CustomWorkloadSection globalIllumination;
    std::array<CustomResourceContract, kMaxCustomWorkloadResourceContracts> resourceContracts{};
    std::size_t resourceContractCount = 0;
};

struct CustomRenderFrameValidationResult {
    bool success = false;
    std::pmr::string diagnostics;
};

class CustomRenderFrameWorkload final {
public:
    explicit CustomRenderFrameWorkload(CustomRenderFrameWorkloadDesc desc) : desc_(std::move(desc))
    {}

    CustomRenderFrameValidationResult validate() const
    {
        if (!desc_.extent.has_value() || desc_.extent->width == 0u || desc_.extent->height == 0u) {
            return fail("CustomRenderFrameWorkload requires an explicit extent.");
        }

        if (!desc_.colorFormat.has_value()
            || desc_.colorFormat.value() == rhi::TextureFormat::Unknown) {
            return fail("CustomRenderFrameWorkload requires a known color format.");
        }

        if (!desc_.frameSerial.has_value()) {
            return fail("CustomRenderFrameWorkload requires an explicit frame serial.");
        }

        if (!desc_.backbufferState.has_value()
            || desc_.backbufferState.value() == rhi::ResourceState::Undefined) {
            return fail("CustomRenderFrameWorkload requires an explicit backbuffer state.");
        }

        if (const auto result =
                validateSection("scene", desc_.scene, CustomWorkloadPayloadKind::SceneDrawPlan);
            !result.success) {
            return result;
        }

        if (const auto result = validateSection("legacy scene fallback",
                desc_.legacySceneFallback,
                CustomWorkloadPayloadKind::SceneDrawPlan);
            !result.success) {
            return result;
        }

        if (const auto result = validateSection(
                "particles", desc_.particles, CustomWorkloadPayloadKind::ParticleDrawPlan);
            !result.success) {
            return result;
        }

        if (const auto result = validateGuiSection(desc_.gui); !result.success) {
            return result;
        }

        if (const auto result = validateSection(
                "postprocess", desc_.postprocess, CustomWorkloadPayloadKind::PostprocessSettings);
            !result.success) {
            return result;
        }

        if (const auto result = validateSection("global illumination",
                desc_.globalIllumination,
                CustomWorkloadPayloadKind::GlobalIlluminationPlan);
            !result.success) {
            return result;
        }

        if (desc_.resourceContractCount > desc_.resourceContracts.size()) {
            return fail(
                "CustomRenderFrameWorkload resource contract count exceeds the bounded contract capacity.");
        }

        for (std::size_t i = 0; i < desc_.resourceContractCount; ++i) {
            if (const auto result = validateResourceContract(desc_.resourceContracts[i]);
                !result.success) {
                return result;
            }
        }

        return {true, {}};
    }

    rhi::Extent2D extent() const { return desc_.extent.value_or(rhi::Extent2D{}); }

    rhi::TextureFormat colorFormat() const
    {
        return desc_.colorFormat.value_or(rhi::TextureFormat::Unknown);
    }

    std::uint64_t frameSerial() const { return desc_.frameSerial.value_or(0u); }

    rhi::ResourceState backbufferState() const
    {
        return desc_.backbufferState.value_or(rhi::ResourceState::Undefined);
    }

    const CustomWorkloadSection& scene() const { return desc_.scene; }

    const CustomWorkloadSection& legacySceneFallback() const { return desc_.legacySceneFallback; }

    const char* scenePayloadContractName() const
    {
        return desc_.scene.enabled() ? desc_.scene.payload().contractName() : nullptr;
    }

    std::uint32_t scenePayloadContractVersion() const
    {
        return desc_.scene.enabled() ? desc_.scene.payload().contractVersion() : 0u;
    }

    const CustomWorkloadSection& particles() const { return desc_.particles; }

    const CustomWorkloadSection& gui() const { return desc_.gui; }

    const CustomWorkloadSection& postprocess() const { return desc_.postprocess; }

    const CustomWorkloadSection& globalIllumination() const { return desc_.globalIllumination; }

    std::size_t resourceContractCount() const { return desc_.resourceContractCount; }

    const CustomResourceContract& resourceContract(std::size_t index) const
    {
        return desc_.resourceContracts[index];
    }

    bool allowsPrototypeLegacyFallback() const
    {
        for (std::size_t i = 0; i < desc_.resourceContractCount; ++i) {
            if (desc_.resourceContracts[i].semantic
                == CustomResourceSemantic::PrototypeLegacyFallback) {
                return true;
            }
        }
        return false;
    }

private:
    static CustomRenderFrameValidationResult fail(const char* diagnostic)
    {
        return {false, diagnostic};
    }

    static bool hasText(const core::pmr::String& text)
    {
        return !text.empty() && text.front() != '\0';
    }

    static CustomRenderFrameValidationResult validateSection(const char* name,
        const CustomWorkloadSection& section,
        CustomWorkloadPayloadKind expectedKind)
    {
        if (!section.enabled()) {
            return {true, {}};
        }

        const auto& payload = section.payload();
        if (!payload.valid()) {
            std::pmr::string diagnostic = "CustomRenderFrameWorkload requires ";
            diagnostic += name;
            diagnostic +=
                " payload when that section is enabled; captured owning storage is required.";
            return {false, diagnostic};
        }

        if (payload.kind() != expectedKind) {
            std::pmr::string diagnostic = "CustomRenderFrameWorkload ";
            diagnostic += name;
            diagnostic += " payload kind does not match its section contract.";
            return {false, diagnostic};
        }

        return {true, {}};
    }

    static CustomRenderFrameValidationResult validateGuiSection(
        const CustomWorkloadSection& section)
    {
        if (!section.enabled()) {
            return {true, {}};
        }
        const auto& payload = section.payload();
        if (!payload.valid()) {
            return {false,
                "CustomRenderFrameWorkload requires GUI payload when that section is enabled; captured owning storage is required."};
        }
        if (payload.kind() != CustomWorkloadPayloadKind::GuiDrawData
            && payload.kind() != CustomWorkloadPayloadKind::UiDrawPlan) {
            return {false,
                "CustomRenderFrameWorkload GUI payload kind does not match its section contract."};
        }
        return {true, {}};
    }

    static CustomRenderFrameValidationResult validateResourceContract(
        const CustomResourceContract& resource)
    {
        if (!hasText(resource.name)) {
            return fail("CustomRenderFrameWorkload resource contract requires an explicit name.");
        }

        if (resource.semantic == CustomResourceSemantic::Unsupported) {
            return fail("CustomRenderFrameWorkload rejects unsupported resource semantics.");
        }

        if (resource.semantic == CustomResourceSemantic::PrototypeLegacyFallback) {
            if (!hasText(resource.prototypeLegacyFallbackReason)) {
                return fail(
                    "CustomRenderFrameWorkload Prototype/Legacy fallback requires an explicit diagnostic label.");
            }
            return {true, {}};
        }

        if (resource.uploadMetadata != CustomUploadMetadataSource::ExplicitContract) {
            return fail(
                "CustomRenderFrameWorkload requires explicit upload metadata; guessed fallback metadata is rejected.");
        }

        if (resource.semantic == CustomResourceSemantic::ExplicitTextureUpload) {
            if (resource.extent.width == 0u || resource.extent.height == 0u
                || resource.format == rhi::TextureFormat::Unknown || resource.bytesPerRow == 0u
                || resource.rowsPerImage == 0u) {
                return fail(
                    "CustomRenderFrameWorkload texture upload contract requires explicit extent, format, row pitch, and rows per image.");
            }
            return {true, {}};
        }

        if (resource.semantic == CustomResourceSemantic::ExplicitBufferUpload) {
            if (resource.sizeBytes == 0u) {
                return fail(
                    "CustomRenderFrameWorkload buffer upload contract requires an explicit byte size.");
            }
            return {true, {}};
        }

        return fail("CustomRenderFrameWorkload rejects unsupported resource semantics.");
    }

    CustomRenderFrameWorkloadDesc desc_;
};

} // namespace arp::renderer
