#pragma once
#include <cstdint>

namespace arp::rhi {
enum class DescriptorType {
    SampledTexture,
    StorageTexture,
    Sampler,
    UniformBuffer,
    StorageBuffer,
    /// Read-only storage buffer. WebGPU encodes this access mode in the
    /// bind-group layout; Vulkan/Metal/Null retain their storage-buffer form.
    ReadOnlyStorageBuffer,
    /// Tile-local attachment read within a render pass (Vulkan input
    /// attachment / Metal framebuffer fetch). On backends without subpass
    /// support (WebGPU), the FrameGraph compiler auto-lowers this to a
    /// cross-pass sampled texture binding.
    InputAttachment
};

enum class ShaderStage : std::uint32_t {
    None = 0,
    Vertex = 1u << 0,
    Fragment = 1u << 1,
    Compute = 1u << 2,
    TessellationControl = 1u << 3,
    TessellationEvaluation = 1u << 4
};

enum class StorageTextureAccess : std::uint8_t {
    WriteOnly,
    ReadOnly,
    ReadWrite,
};

inline ShaderStage operator|(ShaderStage lhs, ShaderStage rhs)
{
    return static_cast<ShaderStage>(
        static_cast<std::uint32_t>(lhs) | static_cast<std::uint32_t>(rhs));
}

inline ShaderStage operator&(ShaderStage lhs, ShaderStage rhs)
{
    return static_cast<ShaderStage>(
        static_cast<std::uint32_t>(lhs) & static_cast<std::uint32_t>(rhs));
}

struct PushConstantRange {
    ShaderStage stages = ShaderStage::None;
    std::uint32_t offsetBytes = 0;
    std::uint32_t sizeBytes = 0;
};

} // namespace arp::rhi
