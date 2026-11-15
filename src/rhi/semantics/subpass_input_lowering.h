#pragma once

#include "rhi/frontend/model/attachment_operations.h"
#include "rhi/gpu_capabilities.h"
#include "rhi/gpu_resource_types.h"

#include <cstdint>

namespace arp::rhi::semantics {

enum class RenderPassCompatibilityIssue { None, Attachment, ColorFormat, SubpassGraph };

// Pure format/graph comparison. Load/store operations and scheduling dependencies
// are not pipeline compatibility keys. Native sample-count and payload checks
// remain with the backend that owns those facts.
inline RenderPassCompatibilityIssue renderPassCompatibilityIssue(
    const RenderPassCompatibilityDesc& expected,
    const core::pmr::Vector<TextureFormat>& colorFormats,
    TextureFormat depthStencilFormat,
    const RenderPassDesc& actual) noexcept
{
    if (expected.enabled() != !actual.subpasses.empty())
        return RenderPassCompatibilityIssue::SubpassGraph;
    if (!expected.enabled()) {
        if (colorFormats.size() != actual.colorAttachments.size()
            || depthStencilFormat
                != (actual.hasDepthStencilAttachment ? actual.depthStencilAttachment.format
                                                     : TextureFormat::Unknown))
            return RenderPassCompatibilityIssue::Attachment;
        for (std::size_t i = 0u; i < colorFormats.size(); ++i)
            if (colorFormats[i] != actual.colorAttachments[i].format)
                return RenderPassCompatibilityIssue::ColorFormat;
        return RenderPassCompatibilityIssue::None;
    }
    if (expected.subpasses.size() != actual.subpasses.size())
        return RenderPassCompatibilityIssue::SubpassGraph;
    const auto referencesMatch = [&](const auto& from, const auto& to) {
        if (from.size() != to.size())
            return false;
        for (std::size_t j = 0u; j < from.size(); ++j)
            if (from[j] >= expected.colorAttachmentFormats.size()
                || to[j] >= actual.colorAttachments.size()
                || expected.colorAttachmentFormats[from[j]]
                    != actual.colorAttachments[to[j]].format)
                return false;
        return true;
    };
    for (std::size_t i = 0u; i < actual.subpasses.size(); ++i) {
        const auto& from = expected.subpasses[i];
        const auto& to = actual.subpasses[i];
        if (from.useDepthStencilAttachment != to.useDepthStencilAttachment
            || from.readDepthInputAttachment != to.readDepthInputAttachment
            || !referencesMatch(from.colorAttachmentIndices, to.colorAttachmentIndices)
            || !referencesMatch(from.inputAttachmentIndices, to.inputAttachmentIndices))
            return RenderPassCompatibilityIssue::SubpassGraph;
        if (from.useDepthStencilAttachment
            && (!actual.hasDepthStencilAttachment
                || expected.depthStencilFormat != actual.depthStencilAttachment.format))
            return RenderPassCompatibilityIssue::Attachment;
    }
    return RenderPassCompatibilityIssue::None;
}

/// Code-owned lowering selected for a logical SubpassGraph. The renderer
/// consumes this result and never selects a backend or shader target itself.
enum class SubpassInputLoweringMode {
    Native,
    SeparatePass,
    DiagnosticFailure,
};

/// Physical resource contract selected by code-owned subpass lowering. The
/// logical shader declaration is identical for every backend; this describes
/// what the compiler/RHI must execute after capability selection.
enum class SubpassInputPhysicalBinding {
    NativeInputAttachment,
    SampledTexture,
    Unsupported,
};

enum class SubpassInputLoadSemantics {
    CurrentFragment,
};

inline constexpr std::uint32_t kInvalidSubpassShaderBinding = UINT32_MAX;

/// Explicit logical shader binding selected by the render graph.  The graph
/// owns the attachment identity; the shader package owns the reflected
/// binding.  Keeping both in this code-level record prevents either backend
/// from inferring a route from a resource or descriptor name.
struct SubpassInputBindingReference {
    std::uint32_t set = kInvalidSubpassShaderBinding;
    std::uint32_t binding = kInvalidSubpassShaderBinding;
    std::uint32_t logicalAttachmentIndex = kInvalidSubpassShaderBinding;
    SubpassInputPhysicalBinding physicalBinding = SubpassInputPhysicalBinding::Unsupported;
    bool depthTexture = false;

    bool specified() const noexcept
    {
        return set != kInvalidSubpassShaderBinding && binding != kInvalidSubpassShaderBinding;
    }
};

/// Resource route produced by FrameGraph after the source attachment view has
/// been materialized. The logical binding remains separate from the physical
/// texture-view identity so descriptor consumers cannot infer either one.
struct SubpassInputDescriptorRoute {
    SubpassInputBindingReference shaderBinding;
    GpuResourceId sourceTexture;
    GpuResourceId textureView;
    std::uint32_t loweringId = UINT32_MAX;
};

struct SubpassInputLoweringContract {
    SubpassInputLoweringMode mode = SubpassInputLoweringMode::DiagnosticFailure;
    SubpassInputPhysicalBinding physicalBinding = SubpassInputPhysicalBinding::Unsupported;
    SubpassInputLoadSemantics loadSemantics = SubpassInputLoadSemantics::CurrentFragment;
    bool requiresSampler = false;
    bool executable = false;
};

inline SubpassInputLoweringMode subpassInputLoweringMode(const DeviceCapabilities& caps) noexcept
{
    if (caps.features.subpassInputAttachment) {
        return SubpassInputLoweringMode::Native;
    }
    if (caps.features.subpassInputAttachmentDegraded) {
        return SubpassInputLoweringMode::SeparatePass;
    }
    return SubpassInputLoweringMode::DiagnosticFailure;
}

inline SubpassInputLoweringContract subpassInputLoweringContract(
    const DeviceCapabilities& caps) noexcept
{
    const auto mode = subpassInputLoweringMode(caps);
    switch (mode) {
    case SubpassInputLoweringMode::Native:
        return {
            mode,
            SubpassInputPhysicalBinding::NativeInputAttachment,
            SubpassInputLoadSemantics::CurrentFragment,
            false,
            true,
        };
    case SubpassInputLoweringMode::SeparatePass:
        return {
            mode,
            SubpassInputPhysicalBinding::SampledTexture,
            SubpassInputLoadSemantics::CurrentFragment,
            // Current-fragment lowering uses textureLoad, which addresses a
            // texel directly and therefore does not require a sampler.
            false,
            true,
        };
    case SubpassInputLoweringMode::DiagnosticFailure:
        return {};
    }
    return {};
}

} // namespace arp::rhi::semantics
