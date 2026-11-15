#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/frontend/model/shader_types.h"
#include "rhi/gpu_resource_types.h"

namespace arp::rhi {

struct DescriptorBindingDesc {
    std::uint32_t binding = 0;
    DescriptorType type = DescriptorType::SampledTexture;
    ShaderStage stages = ShaderStage::None;
    std::uint32_t arrayCount = 1;
    bool tableBacked = false;
    bool dynamicOffset = false;
    bool textureViewDimensionConstrained = false;
    TextureViewDimension textureViewDimension = TextureViewDimension::Texture2D;
    /// SampledDepthView/1: true requires a depth-format, depth-aspect sampled
    /// view on every backend. False adds no depth requirement. InputAttachment
    /// retains its separate depth/color identity contract. Null validates;
    /// Vulkan/Metal validate before native binding; WebGPU also lowers this
    /// requirement to its depth sample type. No backend may bind color as depth.
    bool depthTexture = false;
    /// Storage texture format for StorageTexture bindings. WebGPU requires
    /// the bind group layout to declare a concrete WGPUTextureFormat (it
    /// cannot be inferred from the bound view at bind-group creation time),
    /// so this field is the L2 contract source for the WebGPU lowering.
    /// Vulkan/Metal/Null ignore it - they derive the format from the bound
    /// texture view. Default Unknown is a contract error for StorageTexture
    /// bindings on WebGPU (caught at bind group layout creation).
    TextureFormat storageTextureFormat = TextureFormat::Unknown;
    /// A sampled texture is filterable unless its L2 declaration says
    /// otherwise. For Sampler bindings this same flag declares whether the
    /// sampler is filtering; WebGPU uses it to reject invalid pairings with
    /// depth or unfilterable-float textures. Backends that do not distinguish
    /// the types retain their native sampled-texture lowering. Kept last to
    /// preserve positional aggregate initializers used by existing
    /// descriptor declarations.
    bool sampledTextureFilterable = true;
    /// A sampler used with textureSampleCompare / texture_depth_* resources.
    /// WebGPU validates this at bind-group-layout creation, while Vulkan and
    /// Metal derive it from the sampler state at descriptor binding time.
    bool comparisonSampler = false;
    // Native storage images may support both directions. WebGPU's explicit
    // bind-group layout must match the compiled WGSL access declaration.
    StorageTextureAccess storageTextureAccess = StorageTextureAccess::WriteOnly;
};

struct DescriptorLayoutDesc {
    core::pmr::String name{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<DescriptorBindingDesc> bindings{&core::defaultCpuMemoryResource()};
};

struct DescriptorArenaDesc {
    core::pmr::String label{&core::defaultCpuMemoryResource()};
    std::uint32_t maxSets = 0;
    std::uint32_t maxDescriptors = 0;
};

} // namespace arp::rhi
