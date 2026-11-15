#pragma once
#include "core/memory/cpu_allocator.h"
#include "rhi/frontend/model/shader_types.h"

namespace arp::rhi {
struct ShaderReflectionBinding {
    std::uint32_t set = 0;
    std::uint32_t binding = 0;
    DescriptorType type = DescriptorType::SampledTexture;
    ShaderStage stages = ShaderStage::None;
    std::uint32_t arrayCount = 1;
    /// Logical FrameGraph attachment consumed by an InputAttachment binding.
    /// UINT32_MAX means that the binding is not an input attachment.
    std::uint32_t subpassAttachmentIndex = UINT32_MAX;
    /// True for an input attachment backed by a depth texture. This is
    /// reflected separately because WebGPU requires a depth sample type.
    bool depthTexture = false;
};

struct ShaderPushConstantMemberDesc {
    core::pmr::String name{&core::defaultCpuMemoryResource()};
    core::pmr::String scalarType{&core::defaultCpuMemoryResource()};
    std::uint32_t scalarWidth = 0;
    std::uint32_t vecSize = 0;
    std::uint32_t matrixRows = 0;
    std::uint32_t matrixCols = 0;
    std::uint32_t matrixStride = 0;
    bool rowMajor = false;
    core::pmr::Vector<std::uint32_t> arrayDims{&core::defaultCpuMemoryResource()};
    std::uint32_t arrayStride = 0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::uint32_t decorations = 0;
};

struct ShaderReflectionDesc {
    core::pmr::String reflectionContractVersion{&core::defaultCpuMemoryResource()};
    core::pmr::String sourceSha256{&core::defaultCpuMemoryResource()};
    core::pmr::String bindlessContractVersion{&core::defaultCpuMemoryResource()};
    core::pmr::String bindlessExecution{&core::defaultCpuMemoryResource()};
    core::pmr::String bindlessLoweringSha256{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<ShaderReflectionBinding> descriptorBindings{
        &core::defaultCpuMemoryResource()};
    core::pmr::Vector<ShaderPushConstantMemberDesc> pushConstantMembers{
        &core::defaultCpuMemoryResource()};
    std::uint32_t pushConstantByteCount = 0;
    // Track A P5: enriched reflection metadata consumed by runtime.
    core::pmr::String pushConstantContractVersion{&core::defaultCpuMemoryResource()};
    core::pmr::String pushConstantStages{&core::defaultCpuMemoryResource()};
    // UINT32_MAX means the generated WGSL artifact did not publish a physical
    // push-constant slot. WebGPU must reject that package rather than infer a
    // historical group/binding convention.
    std::uint32_t pushConstantWebGpuBindingGroup = UINT32_MAX;
    std::uint32_t pushConstantWebGpuBindingIndex = UINT32_MAX;
    // UINT32_MAX means the selected MSL artifact did not declare the
    // physical push-constant slot. Metal must reject that shader rather than
    // guessing buffer(0).
    std::uint32_t pushConstantMetalBufferIndex = UINT32_MAX;
    // Compute dispatch dimensions are part of the shader lowering contract:
    // RHI dispatch arguments are workgroup counts, while Metal additionally
    // requires the compiled threadgroup dimensions.
    std::uint32_t computeWorkgroupSizeX = 0;
    std::uint32_t computeWorkgroupSizeY = 0;
    std::uint32_t computeWorkgroupSizeZ = 0;
    std::uint32_t tessellationControlPointCount = 0;
    // Metal GPU-counted indirect lowering is an explicit shader ABI. The
    // vertex artifact must consume [[draw_id]] and make every draw whose id
    // is >= the GPU-written count produce no raster/depth side effects.
    core::pmr::String metalGpuCountedIndirectContractVersion{&core::defaultCpuMemoryResource()};
    core::pmr::String metalGpuCountedIndirectStatus{&core::defaultCpuMemoryResource()};
    std::uint32_t metalGpuCountedIndirectCountBufferIndex = UINT32_MAX;
    bool metalGpuCountedIndirectUsesDrawId = false;
    bool metalGpuCountedIndirectMasksOutOfRange = false;
    // Metal tessellation uses a generated post-tessellation vertex ABI. The
    // separate L2 control/evaluation entry points are not themselves native
    // Metal function slots; the generated entry point and its factor ABI must
    // be reflected explicitly before a PatchList pipeline is executable.
    core::pmr::String metalTessellationContractVersion{&core::defaultCpuMemoryResource()};
    core::pmr::String metalTessellationStatus{&core::defaultCpuMemoryResource()};
    core::pmr::String metalTessellationVertexEntryPoint{&core::defaultCpuMemoryResource()};
    std::uint32_t metalTessellationFactorBufferIndex = UINT32_MAX;
    std::uint32_t metalTessellationControlPointCount = 0;
    /// Target ABI values required to configure the Metal tessellation
    /// pipeline. UINT32_MAX means that the generated artifact did not expose
    /// the corresponding executable fact.
    std::uint32_t metalTessellationPatchType = UINT32_MAX;
    std::uint32_t metalTessellationFactorFormat = UINT32_MAX;
    std::uint32_t metalTessellationFactorBytesPerPatch = 0;
    std::uint32_t metalTessellationFactorInstanceStrideBytes = 0;
};

} // namespace arp::rhi
