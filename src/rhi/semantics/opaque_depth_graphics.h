#pragma once

#include "rhi/frontend/model/graphics_contract_input.h"

namespace arp::rhi::semantics {

// OpaqueDepthGraphics/1 is an independently opted-in subdomain of ordinary
// Preparation6/Recording3. Existing budgets own every resource and visit.
// It grants no optional native feature or public execution capability.
class OpaqueDepthGraphicsContract final {
public:
    static constexpr const char* validateIntent(std::uint32_t version, bool optIn) noexcept
    {
        if (!version && !optIn)
            return nullptr;
        if (version != 1u)
            return "RHI-OPAQUE-DEPTH-GRAPHICS-VERSION";
        return optIn ? nullptr : "RHI-OPAQUE-DEPTH-GRAPHICS-OPT-IN";
    }

    static const char* validateAttachments(
        const OpaqueDepthAttachmentInput& input, bool admitted) noexcept
    {
        if (input.contractVersion != OpaqueDepthAttachmentInput::currentVersion)
            return "RHI-GRAPHICS-CONTRACT-INPUT-VERSION";
        const auto format = input.pipelineFormat;
        if (format == TextureFormat::Unknown && !input.hasDepthStencilAttachment)
            return nullptr;
        if (!admitted)
            return "RHI-ORDINARY-GRAPHICS-PIPELINE-PASS-PROFILE";
        const auto& depth = input.pipelineDepth;
        if (format != TextureFormat::D32Float || !input.hasDepthStencilAttachment
            || input.attachmentFormat != format || input.depthReadOnly
            || input.depthLoadOp != LoadOp::Clear || input.depthStoreOp != StoreOp::Store
            || input.stencilLoadOp != LoadOp::DontCare || input.stencilStoreOp != StoreOp::DontCare
            || !depth.depthTestEnabled || !depth.depthWriteEnabled
            || depth.depthCompare != CompareOp::Less || depth.stencilEnabled
            || depth.depthBiasEnabled || depth.depthBiasConstantFactor != 0.f
            || depth.depthBiasSlopeFactor != 0.f || depth.depthBiasClamp != 0.f)
            return "RHI-OPAQUE-DEPTH-GRAPHICS-ATTACHMENT-PROFILE";
        return nullptr;
    }
};

} // namespace arp::rhi::semantics
