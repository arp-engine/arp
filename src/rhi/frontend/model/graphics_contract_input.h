#pragma once

#include "core/container/array_view.h"
#include "rhi/frontend/model/attachment_operations.h"
#include "rhi/frontend/model/pipeline_state.h"
#include "rhi/frontend/model/shader_types.h"

#include <string_view>

namespace arp::rhi {

// Transient borrowed values for synchronous decisions, never resource custody,
// pipeline acceptance or an executable proof. The source descriptors outlive use.
struct GraphicsShaderEntryInput {
    ShaderStage stage = ShaderStage::None;
    std::string_view entryPoint;
    std::string_view modulePath;
};

struct GraphicsPipelineStateInput {
    static constexpr std::uint32_t currentVersion = 1u;
    std::uint32_t contractVersion = 0u;
    TextureFormat colorFormat = TextureFormat::Unknown;
    TextureFormat depthFormat = TextureFormat::Unknown;
    core::ArrayView<ColorTargetState> colorTargets;
    DepthStencilState depthStencil;
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    MultisampleState multisample;
    bool hasViewport = false, hasScissor = false, dynamicViewportScissor = false;
    core::ArrayView<VertexBufferLayoutDesc> vertexBuffers;
    std::uint32_t subpassIndex = 0u, patchControlPointCount = 0u;
    bool renderPassCompatibilityEnabled = false;
    GraphicsShaderEntryInput tessellationControlShader, tessellationEvaluationShader;
    std::uint32_t effectiveColorTargetCount = 0u;
    TextureFormat effectiveDepthStencilFormat = TextureFormat::Unknown;
    ColorTargetState effectiveFirstColorTarget;
};

struct OpaqueDepthAttachmentInput {
    static constexpr std::uint32_t currentVersion = 1u;
    std::uint32_t contractVersion = 0u;
    TextureFormat pipelineFormat = TextureFormat::Unknown;
    DepthStencilState pipelineDepth;
    bool hasDepthStencilAttachment = false;
    TextureFormat attachmentFormat = TextureFormat::Unknown;
    bool depthReadOnly = false;
    LoadOp depthLoadOp = LoadOp::Load, stencilLoadOp = LoadOp::Load;
    StoreOp depthStoreOp = StoreOp::Store, stencilStoreOp = StoreOp::Store;
};
} // namespace arp::rhi
