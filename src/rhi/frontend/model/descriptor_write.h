#pragma once

#include "rhi/frontend/model/descriptor_buffer_binding_range.h"
#include "rhi/frontend/model/descriptor_types.h"

namespace arp::rhi {

enum class DescriptorResourceKind { Buffer, TextureView, Sampler };

struct DescriptorBindingWrite {
    std::uint32_t binding = 0;
    DescriptorType type = DescriptorType::SampledTexture;
    GpuResourceId resource;
    DescriptorResourceKind resourceKind = DescriptorResourceKind::TextureView;
    // The image layout required while this descriptor is consumed. Sampled
    // reads normally use ShaderRead, but a texture can legally be sampled
    // from GENERAL while another mip is bound for storage in the same pass.
    // Keeping this explicit prevents backend-specific layout guessing.
    ResourceState resourceState = ResourceState::ShaderRead;

    /// The logical descriptor type remains `type`. When enabled, the RHI
    /// backend must validate and consume `physicalType` for the resource
    /// payload. This is the only code-level escape from logical type equality
    /// and is reserved for an explicit lowering context.
    struct PhysicalLowering {
        bool enabled = false;
        DescriptorType physicalType = DescriptorType::SampledTexture;
        std::uint32_t logicalAttachmentIndex = UINT32_MAX;
        /// Stable identity of the validated shader package that authorized
        /// this physical lowering. Zero is invalid for an enabled ticket.
        std::uint64_t shaderPackageHash = 0;
    } physicalLowering;

    /// Element selected by this write for an array binding. Scalar bindings
    /// must use element zero. One write per element keeps resource identity
    /// explicit and lets backends lower arrays without inferring a physical
    /// slot from the logical binding number.
    std::uint32_t arrayElement = 0;
    DescriptorBufferBindingRange bufferBindingRange;
};

/// A descriptor write plus its logical descriptor-set identity. FrameGraph
/// uses this value to route a lowered input attachment to the correct set
/// without asking a backend to infer a set from a resource or name.
struct SubpassInputDescriptorWrite {
    std::uint32_t set = 0;
    DescriptorBindingWrite write;
};

inline DescriptorType physicalDescriptorType(const DescriptorBindingWrite& write) noexcept
{
    return write.physicalLowering.enabled ? write.physicalLowering.physicalType : write.type;
}

} // namespace arp::rhi
