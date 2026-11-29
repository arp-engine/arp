#include "rhi/backends/vulkan/vulkan_native_resources.h"

#include "core/memory/cpu_allocator.h"
#include "rhi/backends/vulkan/vulkan_allocator.h"
#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/backends/vulkan/vulkan_bindless.h"
#include "rhi/backends/vulkan/vulkan_command_domain.h"
#include "rhi/backends/vulkan/vulkan_native_commands_impl.h"
#include "rhi/backends/vulkan/vulkan_native_resources.h"
#include "rhi/backends/vulkan/vulkan_original_bindless_command.h"
#include "rhi/backends/vulkan/vulkan_original_geometry_content.h"
#include "rhi/backends/vulkan/vulkan_runtime.h"
#include "rhi/backends/vulkan/vulkan_texture_descriptor.h"
#include "rhi/frontend/bindless/bindless_compute_binding.h"
#include "rhi/frontend/bindless/bindless_graphics_binding.h"
#include "rhi/frontend/bindless/bindless_graphics_execution.h"
#include "rhi/frontend/bindless/bindless_initialized_graphics.h"
#include "rhi/frontend/bindless/bindless_produced_program.h"
#include "rhi/frontend/bindless/bindless_root_execution.h"
#include "rhi/frontend/bindless/bindless_root_fence_execution.h"
#include "rhi/frontend/bindless/bindless_shader_package.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/frontend/command/command_recording.h"
#include "rhi/frontend/descriptor/descriptor_set_validation.h"
#include "rhi/frontend/descriptor/descriptor_state_copy.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/model/completed_color_texture_view.h"
#include "rhi/frontend/pipeline/graphics_contract_input.h"
#include "rhi/frontend/pipeline/pipeline_lowering_input.h"
#include "rhi/gpu_bindless.h"
#include "rhi/semantics/bindless_ordinary_color_domain.h"
#include "rhi/semantics/bindless_ordinary_depth_pipeline.h"
#include "rhi/semantics/bindless_original_execution_lowering.h"
#include "rhi/semantics/bindless_original_preparation_lowering.h"
#include "rhi/semantics/bindless_push_consumption_lowering.h"
#include "rhi/semantics/bindless_scene_raster.h"
#include "rhi/semantics/native_backend_capabilities.h"
#include "rhi/semantics/native_pipeline_state_lowering.h"
#include "rhi/semantics/transfer_validation.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <sstream>
#include <utility>
#include <vector>

// Vulkan native resources
namespace arp::rhi_vulkan {

namespace {

template <typename Fn> Fn vulkanNativeResourcesFunctionFrom(PFN_vkVoidFunction value)
{
    Fn result = nullptr;
    static_assert(sizeof(result) == sizeof(value), "unexpected Vulkan function pointer size");
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

VkBufferUsageFlags bufferUsageFor(rhi::ResourceUsage usage)
{
    VkBufferUsageFlags flags = 0;
    if ((usage & rhi::ResourceUsage::VertexBuffer) != rhi::ResourceUsage::None) {
        flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    }
    if ((usage & rhi::ResourceUsage::IndexBuffer) != rhi::ResourceUsage::None) {
        flags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    }
    if ((usage & rhi::ResourceUsage::UniformBuffer) != rhi::ResourceUsage::None) {
        flags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    }
    if ((usage & rhi::ResourceUsage::StorageBuffer) != rhi::ResourceUsage::None) {
        flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    }
    if ((usage & rhi::ResourceUsage::CopySrc) != rhi::ResourceUsage::None) {
        flags |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    }
    if ((usage & rhi::ResourceUsage::CopyDst) != rhi::ResourceUsage::None) {
        flags |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }
    if ((usage & rhi::ResourceUsage::IndirectBuffer) != rhi::ResourceUsage::None) {
        flags |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    }
    return flags;
}

VkDescriptorType vulkanNativeResourcesDescriptorTypeFor(
    rhi::DescriptorType type, bool dynamicOffset = false)
{
    switch (type) {
    case rhi::DescriptorType::SampledTexture:
        return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    case rhi::DescriptorType::StorageTexture:
        return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    case rhi::DescriptorType::Sampler:
        return VK_DESCRIPTOR_TYPE_SAMPLER;
    case rhi::DescriptorType::UniformBuffer:
        return dynamicOffset ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                             : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case rhi::DescriptorType::StorageBuffer:
    case rhi::DescriptorType::ReadOnlyStorageBuffer:
        return dynamicOffset ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC
                             : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    case rhi::DescriptorType::InputAttachment:
        return VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    }
    return VK_DESCRIPTOR_TYPE_MAX_ENUM;
}

VkFilter filterFor(rhi::SamplerFilter filter)
{
    switch (filter) {
    case rhi::SamplerFilter::Nearest:
        return VK_FILTER_NEAREST;
    case rhi::SamplerFilter::Linear:
        return VK_FILTER_LINEAR;
    }
    return VK_FILTER_LINEAR;
}

VkSamplerAddressMode addressModeFor(rhi::SamplerAddressMode mode)
{
    switch (mode) {
    case rhi::SamplerAddressMode::ClampToEdge:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case rhi::SamplerAddressMode::Repeat:
        return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
    return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
}

VkCompareOp vulkanNativeResourcesCompareOpFor(rhi::CompareOp compare)
{
    switch (compare) {
    case rhi::CompareOp::Never:
        return VK_COMPARE_OP_NEVER;
    case rhi::CompareOp::Less:
        return VK_COMPARE_OP_LESS;
    case rhi::CompareOp::LessEqual:
        return VK_COMPARE_OP_LESS_OR_EQUAL;
    case rhi::CompareOp::Equal:
        return VK_COMPARE_OP_EQUAL;
    case rhi::CompareOp::Greater:
        return VK_COMPARE_OP_GREATER;
    case rhi::CompareOp::GreaterEqual:
        return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case rhi::CompareOp::NotEqual:
        return VK_COMPARE_OP_NOT_EQUAL;
    case rhi::CompareOp::Always:
        return VK_COMPARE_OP_ALWAYS;
    }
    // Defensive default for an out-of-range enum value. Unified across backends
    // to Never (most conservative: reject all comparisons) to avoid divergent
    // fallback semantics — previously Vulkan/WebGPU returned Always here while
    // Metal returned Never, an inconsistent silent-fallback that violates the
    // "no guesswork fallback" constraint.
    return VK_COMPARE_OP_NEVER;
}

VkShaderStageFlags vulkanNativeResourcesShaderStagesFor(rhi::ShaderStage stages)
{
    VkShaderStageFlags flags = 0;
    if ((stages & rhi::ShaderStage::Vertex) != rhi::ShaderStage::None) {
        flags |= VK_SHADER_STAGE_VERTEX_BIT;
    }
    if ((stages & rhi::ShaderStage::Fragment) != rhi::ShaderStage::None) {
        flags |= VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    if ((stages & rhi::ShaderStage::Compute) != rhi::ShaderStage::None) {
        flags |= VK_SHADER_STAGE_COMPUTE_BIT;
    }
    return flags;
}

class NativeBufferPayload final : public VulkanRhiNativeResourcePayload {
public:
    NativeBufferPayload(VkDevice device,
        VkBuffer buffer,
        void* mappedData,
        std::shared_ptr<void> allocationPayload,
        std::shared_ptr<VulkanRhiMappedBufferWriteFlusher> writeFlusher,
        std::shared_ptr<VulkanRhiMappedBufferReadback> readback)
        : device_(device), buffer_(buffer), mappedData_(mappedData),
          allocationPayload_(std::move(allocationPayload)), writeFlusher_(std::move(writeFlusher)),
          readback_(std::move(readback))
    {}

    VkDevice backendVulkanDeviceHandle() const override { return device_; }

    VkBuffer backendVulkanBufferHandle() const override { return buffer_; }

    void* backendMappedData() const override { return mappedData_; }

    rhi::Status backendFlushMappedWriteBounded(
        std::uint64_t offsetBytes, std::uint64_t sizeBytes) const noexcept override
    {
        if (!writeFlusher_)
            return rhi::Status::failure("RHI-VULKAN-MAPPED-WRITE-BOUNDED-UNAVAILABLE");
        if (const auto* id = writeFlusher_->flushMappedWriteBounded(offsetBytes, sizeBytes))
            return rhi::Status::failure(id);
        return rhi::Status::success();
    }

    bool backendFlushMappedWrite(const std::uint64_t offsetBytes,
        const std::uint64_t sizeBytes,
        std::pmr::string& diagnostics) const override
    {
        if (!writeFlusher_) {
            diagnostics = "Vulkan RHI native mapped buffer write requires a flush contract";
            return false;
        }
        return writeFlusher_->flushMappedWrite(offsetBytes, sizeBytes, diagnostics);
    }

    bool backendInvalidateMappedRead(const std::uint64_t offsetBytes,
        const std::uint64_t sizeBytes,
        std::pmr::string& diagnostics) override
    {
        if (!readback_) {
            diagnostics = "Vulkan RHI native mapped buffer read requires an invalidation contract";
            return false;
        }
        return readback_->invalidateMappedRead(offsetBytes, sizeBytes, diagnostics);
    }

private:
    VkDevice device_ = VK_NULL_HANDLE;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    void* mappedData_ = nullptr;
    std::shared_ptr<void> allocationPayload_;
    std::shared_ptr<VulkanRhiMappedBufferWriteFlusher> writeFlusher_;
    std::shared_ptr<VulkanRhiMappedBufferReadback> readback_;
};

class NativeImagePayload final : public VulkanRhiNativeResourcePayload {
public:
    NativeImagePayload(const VulkanRhiRuntime& device,
        VkImage image,
        VkFormat format,
        rhi::Extent3D extent,
        std::shared_ptr<void> allocationPayload,
        bool originalContentExclusive)
        : device_(device), image_(image), format_(format), extent_(extent),
          allocationPayload_(std::move(allocationPayload)),
          originalContentExclusive_(originalContentExclusive)
    {}

    ~NativeImagePayload() override
    {
        // The allocation payload keeps this runtime alive. Command retention
        // protects in-flight images; idle cache views must die before the image.
        device_.commandDomain().framebufferCache.retireImage(image_, [&](auto& resources) {
            (void)destroyVulkanRhiUncachedRenderPassResources(device_.logicalDevice(),
                vulkanNativeResourcesFunctionFrom<PFN_vkDestroyFramebuffer>(
                    device_.getDeviceProcAddr("vkDestroyFramebuffer")),
                vulkanNativeResourcesFunctionFrom<PFN_vkDestroyImageView>(
                    device_.getDeviceProcAddr("vkDestroyImageView")),
                vulkanNativeResourcesFunctionFrom<PFN_vkDestroyRenderPass>(
                    device_.getDeviceProcAddr("vkDestroyRenderPass")),
                device_.commandDomain().renderPassCache,
                resources);
        });
    }

    VkDevice backendVulkanDeviceHandle() const override { return device_.logicalDevice(); }

    VkImage backendVulkanImageHandle() const override { return image_; }

    bool backendVulkanOriginalContentExclusive() const noexcept override
    {
        return originalContentExclusive_;
    }

    VkFormat backendVulkanImageFormat() const override { return format_; }

    rhi::Extent3D backendVulkanImageExtent() const override { return extent_; }

private:
    const VulkanRhiRuntime& device_;
    VkImage image_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    rhi::Extent3D extent_;
    std::shared_ptr<void> allocationPayload_;
    const bool originalContentExclusive_;
};

} // namespace

// Logical sets and recorded submissions each retain their page. An arena reset
// drops the allocation cursor without recycling a pool that is still in flight.
class VulkanRhiDescriptorPoolPage final {
public:
    VulkanRhiDescriptorPoolPage(std::shared_ptr<VulkanRhiRuntime> runtime,
        const rhi::DescriptorLayoutDesc& desc,
        std::uint32_t capacity)
        : device(std::move(runtime)), shape(rhi::DescriptorStateCopy::copy(desc)),
          remaining(capacity)
    {}

    ~VulkanRhiDescriptorPoolPage()
    {
        if (pool)
            destroyPool(device->logicalDevice(), pool, nullptr);
        if (layout)
            destroyLayout(device->logicalDevice(), layout, nullptr);
    }

    bool matches(const rhi::DescriptorLayoutDesc& desc) const
    {
        return std::equal(shape.bindings.begin(),
            shape.bindings.end(),
            desc.bindings.begin(),
            desc.bindings.end(),
            [](const auto& a, const auto& b) {
                return a.stages == b.stages && rhi::descriptorBindingLayoutMatches(a, b);
            });
    }

    std::shared_ptr<VulkanRhiRuntime> device;
    rhi::DescriptorLayoutDesc shape;
    std::uint32_t remaining;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    PFN_vkAllocateDescriptorSets allocate = nullptr;
    PFN_vkDestroyDescriptorPool destroyPool = nullptr;
    PFN_vkDestroyDescriptorSetLayout destroyLayout = nullptr;
};

namespace {
class NativeDescriptorSetPayload final : public VulkanRhiNativeResourcePayload {
public:
    explicit NativeDescriptorSetPayload(std::shared_ptr<VulkanRhiDescriptorPoolPage> page)
        : page_(std::move(page))
    {}

    VkDevice backendVulkanDeviceHandle() const override { return page_->device->logicalDevice(); }

    VkDescriptorSet backendVulkanDescriptorSetHandle() const override { return set; }

    VkDescriptorSetLayout backendVulkanDescriptorSetLayoutHandle() const override
    {
        return page_->layout;
    }

    VkDescriptorSet set = VK_NULL_HANDLE;

private:
    std::shared_ptr<VulkanRhiDescriptorPoolPage> page_;
};

class NativeSamplerPayload final : public VulkanRhiNativeResourcePayload {
public:
    NativeSamplerPayload(std::shared_ptr<VulkanRhiRuntime> device, VkSampler sampler)
        : device_(std::move(device)), sampler_(sampler)
    {}

    ~NativeSamplerPayload() override
    {
        auto* destroySampler = vulkanNativeResourcesFunctionFrom<PFN_vkDestroySampler>(
            device_->getDeviceProcAddr("vkDestroySampler"));
        if (destroySampler && sampler_) {
            destroySampler(device_->logicalDevice(), sampler_, nullptr);
        }
    }

    VkDevice backendVulkanDeviceHandle() const override { return device_->logicalDevice(); }

    VkSampler backendVulkanSamplerHandle() const override { return sampler_; }

private:
    std::shared_ptr<VulkanRhiRuntime> device_;
    VkSampler sampler_ = VK_NULL_HANDLE;
};

std::pmr::string vulkanNativeResourcesVkFailure(const char* operation, VkResult result)
{
    std::ostringstream message;
    message << operation << " failed: " << static_cast<int>(result);
    return arp::core::toPmrString(message.str());
}

} // namespace

VulkanRhiNativeResourceAllocator::VulkanRhiNativeResourceAllocator(
    std::shared_ptr<VulkanRhiRuntime> runtime, VulkanRhiAllocator* allocator)
    : runtime_(std::move(runtime)), allocator_(allocator),
      stats_(arp::core::makeShared<VulkanRhiNativeResourceStats>())
{
    stats_->runtimeConnected = runtime_ != nullptr && runtime_->valid();
    stats_->nativeHandlesHiddenFromPublicApi = true;
}

bool VulkanRhiNativeResourceAllocator::connected() const
{
    return stats_->runtimeConnected;
}

VulkanRhiNativeResourceStats VulkanRhiNativeResourceAllocator::stats() const
{
    return *stats_;
}

std::shared_ptr<VulkanRhiRuntime> VulkanRhiNativeResourceAllocator::runtime() const
{
    return runtime_;
}

VulkanRhiAllocator* VulkanRhiNativeResourceAllocator::allocator() const
{
    return allocator_;
}

std::shared_ptr<VulkanRhiNativeResourceStats> VulkanRhiNativeResourceAllocator::sharedStats() const
{
    return stats_;
}

VulkanRhiNativeResourceResult VulkanRhiNativeResourceAllocator::createBuffer(
    const rhi::BufferDesc& desc)
{
    VulkanRhiNativeResourceResult result;
    if (!connected()) {
        result.diagnostics = "Vulkan RHI native buffer allocation requires a native device";
        return result;
    }
    if (desc.sizeBytes == 0 || bufferUsageFor(desc.usage) == 0) {
        result.diagnostics = "Vulkan RHI native buffer allocation desc is invalid";
        return result;
    }
    if (!allocator_) {
        result.diagnostics = "Vulkan RHI native buffer allocation requires a VMA allocator";
        return result;
    }
    if (runtime_->syntheticRuntime()) {
        result.allocation = allocator_->allocate({desc.label, desc.sizeBytes, desc.memory});
        if (!result.allocation.success) {
            result.diagnostics = result.allocation.diagnostics;
            return result;
        }
        ++stats_->nativeBufferCreateCount;
        ++stats_->nativeMemoryAllocationCount;
        result.payload = arp::core::makeShared<VulkanRhiNativeResourcePayload>();
        result.success = true;
        return result;
    }

    const auto allocated = allocator_->createBuffer(desc, bufferUsageFor(desc.usage));
    if (!allocated.success) {
        result.diagnostics = allocated.diagnostics;
        return result;
    }

    ++stats_->nativeBufferCreateCount;
    ++stats_->nativeMemoryAllocationCount;
    result.allocation = allocated.allocation;
    result.payload = arp::core::makeShared<NativeBufferPayload>(runtime_->logicalDevice(),
        allocated.buffer,
        allocated.mappedData,
        allocated.payload,
        allocated.writeFlusher,
        allocated.readback);
    result.readback = allocated.readback;
    result.success = true;
    return result;
}

std::uint64_t VulkanRhiNativeResourceAllocator::queryBufferAllocationBytes(
    const rhi::BufferDesc& desc, const char*& diagnostic) const
{
    diagnostic = "RHI-VULKAN-GEOMETRY-CONTENT-AUTHENTIC-RUNTIME";
    if (!runtime_ || !runtime_->valid() || runtime_->syntheticRuntime())
        return 0u;
    diagnostic = "RHI-VULKAN-GEOMETRY-CONTENT-ALLOCATION-QUERY";
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = desc.sizeBytes;
    info.usage = bufferUsageFor(desc.usage);
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!info.size || !info.usage)
        return 0u;
    const auto vkCreateBuffer =
        reinterpret_cast<PFN_vkCreateBuffer>(runtime_->getDeviceProcAddr("vkCreateBuffer"));
    const auto vkDestroyBuffer =
        reinterpret_cast<PFN_vkDestroyBuffer>(runtime_->getDeviceProcAddr("vkDestroyBuffer"));
    const auto vkGetBufferMemoryRequirements = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(
        runtime_->getDeviceProcAddr("vkGetBufferMemoryRequirements"));
    if (!vkCreateBuffer || !vkDestroyBuffer || !vkGetBufferMemoryRequirements) {
        diagnostic = "RHI-VULKAN-ALLOCATION-QUERY-ENTRYPOINT-MISSING";
        return 0u;
    }
    VkBuffer buffer = VK_NULL_HANDLE;
    const auto created = vkCreateBuffer(runtime_->logicalDevice(), &info, nullptr, &buffer);
    if (created != VK_SUCCESS) {
        runtime_->captureOriginalDeviceLoss(created);
        return 0u;
    }
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(runtime_->logicalDevice(), buffer, &requirements);
    vkDestroyBuffer(runtime_->logicalDevice(), buffer, nullptr);
    if (!requirements.size)
        return 0u;
    diagnostic = nullptr;
    return requirements.size;
}

std::uint64_t VulkanRhiNativeResourceAllocator::queryTextureAllocationBytes(
    const rhi::TextureDesc& desc, const char*& diagnostic) const
{
    diagnostic = "RHI-VULKAN-CONTENT-CREATION-AUTHENTIC-RUNTIME";
    if (!runtime_ || !runtime_->valid() || runtime_->syntheticRuntime())
        return 0u;
    const auto info = VulkanTextureDescriptor::imageInfo(desc, 0u, VK_SAMPLE_COUNT_1_BIT);
    diagnostic = "RHI-VULKAN-CONTENT-CREATION-ALLOCATION-QUERY";
    if (info.format == VK_FORMAT_UNDEFINED || !info.usage)
        return 0u;
    const auto vkCreateImage =
        reinterpret_cast<PFN_vkCreateImage>(runtime_->getDeviceProcAddr("vkCreateImage"));
    const auto vkDestroyImage =
        reinterpret_cast<PFN_vkDestroyImage>(runtime_->getDeviceProcAddr("vkDestroyImage"));
    const auto vkGetImageMemoryRequirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(
        runtime_->getDeviceProcAddr("vkGetImageMemoryRequirements"));
    if (!vkCreateImage || !vkDestroyImage || !vkGetImageMemoryRequirements) {
        diagnostic = "RHI-VULKAN-ALLOCATION-QUERY-ENTRYPOINT-MISSING";
        return 0u;
    }
    VkImage image = VK_NULL_HANDLE;
    const auto created = vkCreateImage(runtime_->logicalDevice(), &info, nullptr, &image);
    if (created != VK_SUCCESS) {
        runtime_->captureOriginalDeviceLoss(created);
        return 0u;
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(runtime_->logicalDevice(), image, &requirements);
    vkDestroyImage(runtime_->logicalDevice(), image, nullptr);
    if (!requirements.size)
        return 0u;
    diagnostic = nullptr;
    return requirements.size;
}

VulkanRhiNativeResourceResult VulkanRhiNativeResourceAllocator::createTexture(
    const rhi::TextureDesc& desc, std::uint64_t maxNativeAllocationBytes)
{
    VulkanRhiNativeResourceResult result;
    if (!connected()) {
        result.diagnostics = "Vulkan RHI native image allocation requires a native device";
        return result;
    }
    const auto format = VulkanTextureDescriptor::format(desc.format);
    const auto usage = VulkanTextureDescriptor::usage(desc.usage, desc.format);
    if (format == VK_FORMAT_UNDEFINED || usage == 0 || desc.extent.width == 0
        || desc.extent.height == 0 || desc.extent.depth == 0) {
        result.diagnostics = "Vulkan RHI native image allocation desc is invalid";
        return result;
    }
    if (!allocator_) {
        result.diagnostics = "Vulkan RHI native image allocation requires a VMA allocator";
        return result;
    }

    const auto imageInfo = VulkanTextureDescriptor::imageInfo(desc, 0u, VK_SAMPLE_COUNT_1_BIT);

    if (runtime_->syntheticRuntime()) {
        if (maxNativeAllocationBytes) {
            result.diagnostics = "RHI-VULKAN-CONTENT-CREATION-AUTHENTIC-RUNTIME";
            return result;
        }
        result.allocation = allocator_->createImage(desc, imageInfo).allocation;
        if (!result.allocation.success) {
            result.diagnostics = result.allocation.diagnostics;
            return result;
        }
        ++stats_->nativeImageCreateCount;
        ++stats_->nativeMemoryAllocationCount;
        result.payload = arp::core::makeShared<VulkanRhiNativeResourcePayload>();
        result.success = true;
        return result;
    }

    const auto allocated = allocator_->createImage(desc, imageInfo, maxNativeAllocationBytes);
    if (!allocated.success) {
        result.diagnostics = allocated.diagnostics;
        return result;
    }

    ++stats_->nativeImageCreateCount;
    ++stats_->nativeMemoryAllocationCount;
    result.allocation = allocated.allocation;
    if (std::getenv("ARP_VULKAN_TRACE_IMAGE_CREATES") != nullptr) {
        std::cerr << "[vulkan-image-create] label=" << desc.label.c_str() << " image=0x" << std::hex
                  << handleToUint(allocated.image) << std::dec
                  << " initial=Undefined format=" << static_cast<unsigned>(desc.format)
                  << " extent=" << desc.extent.width << 'x' << desc.extent.height << '\n';
    }
    result.payload = arp::core::makeShared<NativeImagePayload>(*runtime_,
        allocated.image,
        allocated.format,
        allocated.extent,
        allocated.payload,
        maxNativeAllocationBytes != 0u);
    result.success = true;
    return result;
}

VkResult VulkanRhiNativeResourceAllocator::createOriginalDescriptorImageView(
    const VkImageViewCreateInfo& info, VkImageView& output) const noexcept
{
    output = VK_NULL_HANDLE;
    if (!runtime_ || !runtime_->valid() || runtime_->syntheticRuntime())
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto create = vulkanNativeResourcesFunctionFrom<PFN_vkCreateImageView>(
        runtime_->getDeviceProcAddr("vkCreateImageView"));
    if (!create)
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = create(runtime_->logicalDevice(), &info, nullptr, &output);
    runtime_->captureOriginalDeviceLoss(result);
    return result;
}

VulkanRhiNativeResourceResult VulkanRhiNativeResourceAllocator::createDescriptorSet(
    const rhi::DescriptorLayoutDesc& layout,
    core::pmr::Vector<std::shared_ptr<VulkanRhiDescriptorPoolPage>>& pages,
    std::uint32_t availableSets)
{
    VulkanRhiNativeResourceResult result;
    if (!connected()) {
        result.diagnostics = "Vulkan RHI native descriptor allocation requires a native device";
        return result;
    }
    const auto validation = rhi::validateDescriptorLayout(layout);
    if (!validation.success) {
        result.diagnostics = validation.diagnostics;
        return result;
    }
    if (runtime_->syntheticRuntime()) {
        ++stats_->nativeDescriptorSetLayoutCreateCount;
        ++stats_->nativeDescriptorPoolCreateCount;
        ++stats_->nativeDescriptorSetAllocateCount;
        result.payload = arp::core::makeShared<VulkanRhiNativeResourcePayload>();
        result.success = true;
        return result;
    }

    auto found = std::find_if(pages.begin(), pages.end(), [&](const auto& page) {
        return page->matches(layout);
    });
    const bool newPage = found == pages.end();
    std::shared_ptr<VulkanRhiDescriptorPoolPage> page;
    if (newPage) {
        // Bound speculative backing for heterogeneous arenas. Small homogeneous
        // arenas (such as actor textures) fit in one page.
        constexpr std::uint32_t maxPageSets = 32;
        page = core::makeShared<VulkanRhiDescriptorPoolPage>(
            runtime_, layout, std::min(availableSets, maxPageSets));
        auto* createDescriptorSetLayout =
            vulkanNativeResourcesFunctionFrom<PFN_vkCreateDescriptorSetLayout>(
                runtime_->getDeviceProcAddr("vkCreateDescriptorSetLayout"));
        auto* destroyDescriptorSetLayout =
            vulkanNativeResourcesFunctionFrom<PFN_vkDestroyDescriptorSetLayout>(
                runtime_->getDeviceProcAddr("vkDestroyDescriptorSetLayout"));
        auto* createDescriptorPool = vulkanNativeResourcesFunctionFrom<PFN_vkCreateDescriptorPool>(
            runtime_->getDeviceProcAddr("vkCreateDescriptorPool"));
        auto* destroyDescriptorPool =
            vulkanNativeResourcesFunctionFrom<PFN_vkDestroyDescriptorPool>(
                runtime_->getDeviceProcAddr("vkDestroyDescriptorPool"));
        auto* allocateDescriptorSets =
            vulkanNativeResourcesFunctionFrom<PFN_vkAllocateDescriptorSets>(
                runtime_->getDeviceProcAddr("vkAllocateDescriptorSets"));
        if (!createDescriptorSetLayout || !destroyDescriptorSetLayout || !createDescriptorPool
            || !destroyDescriptorPool || !allocateDescriptorSets) {
            result.diagnostics =
                "Vulkan RHI native descriptor allocation missing Vulkan entrypoints";
            return result;
        }

        page->allocate = allocateDescriptorSets;
        page->destroyLayout = destroyDescriptorSetLayout;
        page->destroyPool = destroyDescriptorPool;
        core::pmr::Vector<VkDescriptorSetLayoutBinding> nativeBindings{
            &core::defaultCpuMemoryResource()};
        core::pmr::Vector<VkDescriptorPoolSize> poolSizes{&core::defaultCpuMemoryResource()};
        nativeBindings.reserve(layout.bindings.size());
        poolSizes.reserve(layout.bindings.size());
        for (const auto& binding : layout.bindings) {
            const auto nativeType =
                vulkanNativeResourcesDescriptorTypeFor(binding.type, binding.dynamicOffset);
            const auto nativeStages = vulkanNativeResourcesShaderStagesFor(binding.stages);
            if (nativeType == VK_DESCRIPTOR_TYPE_MAX_ENUM || nativeStages == 0
                || binding.arrayCount == 0) {
                std::cerr << "[wocc] binding invalid: type=" << static_cast<int>(binding.type)
                          << " nativeType=" << nativeType
                          << " stages=" << static_cast<unsigned>(binding.stages)
                          << " nativeStages=" << nativeStages
                          << " arrayCount=" << binding.arrayCount << "\n";
                result.diagnostics = "Vulkan RHI native descriptor binding is invalid";
                return result;
            }
            nativeBindings.push_back(VkDescriptorSetLayoutBinding{
                binding.binding,
                nativeType,
                binding.arrayCount,
                nativeStages,
                nullptr,
            });
            if (std::getenv("ARP_FORWARD_PLUS_LAYOUT_TRACE") != nullptr) {
                std::cerr << "[vulkan-layout-trace] descriptor-set name=" << layout.name.c_str()
                          << " binding=" << binding.binding
                          << " type=" << static_cast<unsigned>(nativeType)
                          << " count=" << binding.arrayCount << " stages=" << nativeStages << '\n';
            }
            auto poolSize = std::find_if(poolSizes.begin(),
                poolSizes.end(),
                [nativeType](const VkDescriptorPoolSize& candidate) {
                    return candidate.type == nativeType;
                });
            if (poolSize == poolSizes.end()) {
                poolSizes.push_back(VkDescriptorPoolSize{
                    nativeType,
                    binding.arrayCount,
                });
            } else {
                poolSize->descriptorCount += binding.arrayCount;
            }
        }

        VkDescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = static_cast<std::uint32_t>(nativeBindings.size());
        layoutInfo.pBindings = nativeBindings.data();

        VkDescriptorSetLayout nativeLayout = VK_NULL_HANDLE;
        const auto layoutCreated = createDescriptorSetLayout(
            runtime_->logicalDevice(), &layoutInfo, nullptr, &nativeLayout);
        if (layoutCreated != VK_SUCCESS) {
            result.diagnostics =
                vulkanNativeResourcesVkFailure("vkCreateDescriptorSetLayout", layoutCreated);
            return result;
        }

        page->layout = nativeLayout;
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = page->remaining;
        for (auto& size : poolSizes)
            size.descriptorCount *= poolInfo.maxSets;
        poolInfo.poolSizeCount = static_cast<std::uint32_t>(poolSizes.size());
        poolInfo.pPoolSizes = poolSizes.data();

        VkDescriptorPool nativePool = VK_NULL_HANDLE;
        auto poolCreated =
            createDescriptorPool(runtime_->logicalDevice(), &poolInfo, nullptr, &nativePool);
        if (page->remaining > 1
            && (poolCreated == VK_ERROR_OUT_OF_DEVICE_MEMORY
                || poolCreated == VK_ERROR_OUT_OF_HOST_MEMORY)) {
            for (auto& size : poolSizes)
                size.descriptorCount /= page->remaining;
            page->remaining = poolInfo.maxSets = 1;
            poolCreated =
                createDescriptorPool(runtime_->logicalDevice(), &poolInfo, nullptr, &nativePool);
        }
        if (poolCreated != VK_SUCCESS) {
            result.diagnostics =
                vulkanNativeResourcesVkFailure("vkCreateDescriptorPool", poolCreated);
            return result;
        }

        page->pool = nativePool;
        ++stats_->nativeDescriptorSetLayoutCreateCount;
        ++stats_->nativeDescriptorPoolCreateCount;
        if (page->remaining > 1u)
            pages.reserve(pages.size() + 1u);
    } else {
        page = *found;
    }
    auto payload = core::makeShared<NativeDescriptorSetPayload>(page);
    VkDescriptorSetAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocateInfo.descriptorPool = page->pool;
    allocateInfo.descriptorSetCount = 1;
    allocateInfo.pSetLayouts = &page->layout;

    const auto setAllocated =
        page->allocate(runtime_->logicalDevice(), &allocateInfo, &payload->set);
    if (setAllocated != VK_SUCCESS) {
        result.diagnostics =
            vulkanNativeResourcesVkFailure("vkAllocateDescriptorSets", setAllocated);
        return result;
    }

    --page->remaining;
    if (newPage && page->remaining)
        pages.push_back(page);
    else if (!newPage && !page->remaining)
        pages.erase(found);
    ++stats_->nativeDescriptorSetAllocateCount;
    result.payload = std::move(payload);
    result.success = true;
    return result;
}

VulkanRhiNativeResourceResult VulkanRhiNativeResourceAllocator::createSampler(
    const rhi::SamplerDesc& desc)
{
    VulkanRhiNativeResourceResult result;
    if (!connected()) {
        result.diagnostics = "Vulkan RHI native sampler allocation requires a native device";
        return result;
    }
    if (runtime_->syntheticRuntime()) {
        result.payload = arp::core::makeShared<VulkanRhiNativeResourcePayload>();
        result.success = true;
        return result;
    }

    auto* createSampler = vulkanNativeResourcesFunctionFrom<PFN_vkCreateSampler>(
        runtime_->getDeviceProcAddr("vkCreateSampler"));
    if (!createSampler) {
        result.diagnostics = "Vulkan RHI native sampler allocation missing vkCreateSampler";
        return result;
    }

    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = filterFor(desc.magFilter);
    samplerInfo.minFilter = filterFor(desc.minFilter);
    // Mipmap filter mode is driven by SamplerDesc::mipFilter. Linear blends
    // between adjacent levels (trilinear); Nearest selects a single level;
    // None pins sampling to level 0 by clamping the LOD range to [0, 0].
    switch (desc.mipFilter) {
    case rhi::SamplerMipFilter::Nearest:
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        break;
    case rhi::SamplerMipFilter::None:
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.minLod = 0.0f;
        samplerInfo.maxLod = 0.0f;
        break;
    default:
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        break;
    }
    samplerInfo.addressModeU = addressModeFor(desc.addressU);
    samplerInfo.addressModeV = addressModeFor(desc.addressV);
    samplerInfo.addressModeW = addressModeFor(desc.addressW);
    if (desc.mipFilter != rhi::SamplerMipFilter::None) {
        samplerInfo.minLod = 0.0f;
        samplerInfo.maxLod = VK_LOD_CLAMP_NONE;
    }
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;

    // Anisotropic filtering. Requires the samplerAnisotropy device feature to
    // be enabled (see render_system_vulkan.cpp device creation). The requested
    // level is clamped to the device's limits.maxSamplerAnisotropy so
    // vkCreateSampler never returns VK_ERROR_FEATURE_NOT_PRESENT.
    if (desc.maxAnisotropy > 1.0f) {
        samplerInfo.anisotropyEnable = VK_TRUE;
        samplerInfo.maxAnisotropy = std::min(desc.maxAnisotropy, runtime_->maxSamplerAnisotropy());
    }

    // Hardware depth comparison for shadow map sampling. When compareOp is
    // not Never, the sampler performs a compare op between the sampled depth
    // and the shader-provided reference value, enabling hardware PCF.
    if (desc.compareOp != rhi::CompareOp::Never) {
        samplerInfo.compareEnable = VK_TRUE;
        samplerInfo.compareOp = vulkanNativeResourcesCompareOpFor(desc.compareOp);
    } else {
        samplerInfo.compareEnable = VK_FALSE;
    }

    VkSampler sampler = VK_NULL_HANDLE;
    const auto created = createSampler(runtime_->logicalDevice(), &samplerInfo, nullptr, &sampler);
    if (created != VK_SUCCESS) {
        result.diagnostics = vulkanNativeResourcesVkFailure("vkCreateSampler", created);
        return result;
    }

    result.payload = arp::core::makeShared<NativeSamplerPayload>(runtime_, sampler);
    result.success = true;
    return result;
}

} // namespace arp::rhi_vulkan

// Vulkan native pipelines
namespace arp::rhi_vulkan {

namespace {
// Cold preparation freezes the real native payloads. Owners retain the original
// pipeline, immutable descriptor snapshot, authorization and pool reservations.
template <class Base, class Owners, rhi::BindlessBindingDomain Domain>
class VulkanPreparedBinding final : public Base {
public:
    VulkanPreparedBinding(std::shared_ptr<const Owners> owners, VkDevice device)
        : Base(std::move(owners)), device_(device),
          pipeline_(vulkanRhiNativePayload(*this->owners()->desc().pipeline)),
          descriptors_(this->owners()->desc().snapshot->descriptorSet()
                  ? descriptorPayload(*this->owners()->desc().snapshot)
                  : nullptr),
          pipelineHandle_(pipeline_ ? nativePipeline(*pipeline_) : VK_NULL_HANDLE),
          layoutHandle_(pipeline_ ? nativeLayout(*pipeline_) : VK_NULL_HANDLE),
          setHandle_(
              descriptors_ ? descriptors_->backendVulkanDescriptorSetHandle() : VK_NULL_HANDLE)
    {}

    rhi::ValidationResult validatePayload() const override
    {
        const auto valid = this->validateOwners();
        if (!valid.success)
            return valid;
        const auto* descriptor = this->owners()->desc().snapshot->descriptorSet();
        if (!descriptor)
            return {false,
                rhi::bindlessBindingDiagnostic(
                    Domain, rhi::BindlessBindingDiagnostic::PayloadMismatch)};
        const auto payload = validateRecordPayload(*descriptor);
        if (!payload.success)
            return payload;
        const auto& desc = this->owners()->desc();
        return rhi::validateDescriptorSetBinding(
            desc.pipeline->layout(), desc.snapshot->setIndex(), *descriptor);
    }

private:
    rhi::ValidationResult validateRecordPayload(const rhi::DescriptorSet& descriptor) const override
    {
        const auto& desc = this->owners()->desc();
        const auto livePipeline = vulkanRhiNativePayload(*desc.pipeline);
        // Ordinary payloads consume the already checked descriptor directly.
        // Image-cell exports additionally authenticate their specialized current
        // proof; the ordinary exporter intentionally cannot grant that authority.
        const auto liveSet =
            rhi::semantics::OriginalBindlessPreparationLowering::hasImageCellBindingPlan(desc.plan)
            ? vulkanRhiImageCellPayload(descriptor, desc.plan)
            : vulkanRhiNativePayload(descriptor);
        if (desc.plan.execution != rhi::BindlessExecution::Native
            || (!desc.plan.executable
                && !rhi::semantics::OriginalBindlessPreparationLowering::hasPlan(desc.plan, 6u)
                && !rhi::semantics::OriginalBindlessPreparationLowering::hasImageCellBindingPlan(
                    desc.plan))
            || desc.pipeline->validationReport().backend != rhi::Backend::Vulkan
            || !desc.pipeline->validationReport().success || !device_ || !pipeline_ || !descriptors_
            || !core::SharedOwnerProjection::sameOwner(pipeline_, livePipeline)
            || !core::SharedOwnerProjection::sameOwner(descriptors_, liveSet)
            || livePipeline.get() != pipeline_.get() || liveSet.get() != descriptors_.get()
            || pipeline_->backendVulkanDeviceHandle() != device_
            || descriptors_->backendVulkanDeviceHandle() != device_ || !pipelineHandle_
            || pipelineHandle_ != nativePipeline(*pipeline_) || !layoutHandle_
            || layoutHandle_ != nativeLayout(*pipeline_) || !setHandle_
            || setHandle_ != descriptors_->backendVulkanDescriptorSetHandle())
            return {false,
                rhi::bindlessBindingDiagnostic(
                    Domain, rhi::BindlessBindingDiagnostic::PayloadMismatch)};
        return {true, {}};
    }

public:
    std::uint32_t argumentBufferCount() const noexcept override { return 0u; }

    std::uint64_t argumentBufferBytes() const noexcept override { return 0u; }

private:
    static auto descriptorPayload(const rhi::BindlessSnapshot& snapshot)
    {
        return rhi::semantics::OriginalBindlessPreparationLowering::hasImageCellBindingPlan(
                   snapshot.plan())
            ? prepareVulkanOriginalImageCellDescriptors(snapshot)
            : vulkanRhiNativePayload(*snapshot.descriptorSet());
    }

    static VkPipeline nativePipeline(const VulkanRhiNativeResourcePayload& payload) noexcept
    {
        if constexpr (Domain == rhi::BindlessBindingDomain::Compute)
            return payload.backendVulkanComputePipelineHandle();
        else
            return payload.backendVulkanRenderPipelineHandle();
    }

    static VkPipelineLayout nativeLayout(const VulkanRhiNativeResourcePayload& payload) noexcept
    {
        if constexpr (Domain == rhi::BindlessBindingDomain::Compute)
            return payload.backendVulkanComputePipelineLayoutHandle();
        else
            return payload.backendVulkanRenderPipelineLayoutHandle();
    }

    VkDevice device_;
    std::shared_ptr<VulkanRhiNativeResourcePayload> pipeline_, descriptors_;
    VkPipeline pipelineHandle_;
    VkPipelineLayout layoutHandle_;
    VkDescriptorSet setHandle_;
};

using VulkanPreparedComputeBinding = VulkanPreparedBinding<rhi::BindlessPreparedComputeBinding,
    rhi::BindlessComputeBindingOwners,
    rhi::BindlessBindingDomain::Compute>;
using VulkanPreparedGraphicsBinding = VulkanPreparedBinding<rhi::BindlessPreparedGraphicsBinding,
    rhi::BindlessGraphicsBindingOwners,
    rhi::BindlessBindingDomain::Graphics>;

template <class Binding, class Owners, rhi::BindlessBindingDomain Domain>
std::shared_ptr<const Binding> prepareVulkanBinding(const rhi::BindlessCrossExtension& issuer,
    const VulkanRhiRuntime* runtime,
    std::shared_ptr<const Owners> owners,
    core::pmr::String& diagnostic)
{
    diagnostic.clear();
    if (!runtime || !runtime->valid() || runtime->syntheticRuntime() || !owners
        || !owners->sharedOwnerMatches(owners)) {
        diagnostic =
            rhi::bindlessBindingDiagnostic(Domain, rhi::BindlessBindingDiagnostic::PayloadMismatch);
        return {};
    }
    const auto valid = owners->validate();
    if (!valid.success) {
        diagnostic = valid.diagnostics;
        return {};
    }
    if (!owners->authorization()->issuedBy(&issuer, owners->authorization())) {
        diagnostic = rhi::bindlessBindingDiagnostic(
            Domain, rhi::BindlessBindingDiagnostic::AuthorizationInvalid);
        return {};
    }
    auto binding = core::makeShared<Binding>(std::move(owners), runtime->logicalDevice());
    const auto payload = binding->validatePayload();
    if (!payload.success) {
        diagnostic = payload.diagnostics;
        return {};
    }
    return binding;
}
} // namespace

bool isVulkanPreparedComputeBinding(const rhi::BindlessPreparedComputeBinding& binding) noexcept
{
    return dynamic_cast<const VulkanPreparedComputeBinding*>(&binding) != nullptr;
}

bool isVulkanPreparedGraphicsBinding(const rhi::BindlessPreparedGraphicsBinding& binding) noexcept
{
    return dynamic_cast<const VulkanPreparedGraphicsBinding*>(&binding) != nullptr;
}

std::shared_ptr<const rhi::BindlessPreparedComputeBinding>
VulkanBindlessCrossExtension::prepareComputeBinding(
    std::shared_ptr<const rhi::BindlessComputeBindingOwners> owners,
    const rhi::BindlessComputeBindingBudget&,
    core::pmr::String& diagnostic) const
{
    return prepareVulkanBinding<VulkanPreparedComputeBinding,
        rhi::BindlessComputeBindingOwners,
        rhi::BindlessBindingDomain::Compute>(*this, runtime_, std::move(owners), diagnostic);
}

std::shared_ptr<const rhi::BindlessPreparedGraphicsBinding>
VulkanBindlessCrossExtension::prepareGraphicsBinding(
    std::shared_ptr<const rhi::BindlessGraphicsBindingOwners> owners,
    const rhi::BindlessGraphicsBindingBudget&,
    core::pmr::String& diagnostic) const
{
    return prepareVulkanBinding<VulkanPreparedGraphicsBinding,
        rhi::BindlessGraphicsBindingOwners,
        rhi::BindlessBindingDomain::Graphics>(*this, runtime_, std::move(owners), diagnostic);
}

VulkanBindlessCrossExtension::VulkanBindlessCrossExtension(const VulkanRhiRuntime* runtime,
    VulkanRhiNativeResourceAllocator* nativeResources,
    std::shared_ptr<rhi::semantics::DirectObjectBudgetTracker> directObjectBudget)
    : runtime_(runtime), nativeResources_(nativeResources),
      directObjectBudget_(std::move(directObjectBudget))
{
    caps_.deviceIdentity = rhi::allocateGpuResourceId().value;
    if (!runtime || !runtime->valid() || runtime->syntheticRuntime() || !nativeResources_
        || !nativeResources_->connected())
        return;
    const auto& indexing = runtime->descriptorIndexing();
    if (!indexing.enablementVerified())
        return;
    caps_.indirectFirstInstance = runtime->indirectFirstInstanceEnabled();
    const auto& limits = indexing.limits;
    caps_.limitsQueried = true;
    caps_.maxBindGroups = limits.maxBoundDescriptorSets;
    const std::uint64_t descriptorBindings = std::uint64_t(limits.maxDescriptorSetSampledImages)
        + limits.maxDescriptorSetSamplers + limits.maxDescriptorSetStorageImages
        + limits.maxDescriptorSetUniformBuffers + limits.maxDescriptorSetStorageBuffers;
    caps_.maxBindingsPerGroup = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(descriptorBindings, std::numeric_limits<std::uint32_t>::max()));
    caps_.maxUniformBufferBindingSize = limits.maxUniformBufferRange;
    caps_.maxStorageBufferBindingSize = limits.maxStorageBufferRange;
    caps_.uniformBufferOffsetAlignment = limits.minUniformBufferOffsetAlignment;
    caps_.storageBufferOffsetAlignment = limits.minStorageBufferOffsetAlignment;
    caps_.workloadResourceLimits = {1u,
        indexing.maintenance4Queried ? indexing.maxBufferSize : 0u,
        limits.maxUniformBufferRange,
        limits.maxStorageBufferRange,
        0u,
        0u,
        // ResourceDemand/1 shares one dimension for 2D and cube faces.
        std::min(limits.maxImageDimension2D, limits.maxImageDimensionCube),
        limits.maxImageDimension3D,
        limits.maxImageArrayLayers};
    // Preserve representability; unavailable alignment must refuse preflight.
    if (limits.minUniformBufferOffsetAlignment <= UINT32_MAX)
        caps_.workloadResourceLimits.uniformOffsetAlignment =
            static_cast<std::uint32_t>(limits.minUniformBufferOffsetAlignment);
    if (limits.minStorageBufferOffsetAlignment <= UINT32_MAX)
        caps_.workloadResourceLimits.storageOffsetAlignment =
            static_cast<std::uint32_t>(limits.minStorageBufferOffsetAlignment);
    for (auto& stage : caps_.stageLimits) {
        stage.sampledTextures = limits.maxPerStageDescriptorSampledImages;
        stage.samplers = limits.maxPerStageDescriptorSamplers;
        stage.storageTextures = limits.maxPerStageDescriptorStorageImages;
        stage.uniformBuffers = limits.maxPerStageDescriptorUniformBuffers;
        stage.storageBuffers = limits.maxPerStageDescriptorStorageBuffers;
    }

    const auto& enabled = indexing.enabled;
    const auto publish = [&](std::size_t stage,
                             std::size_t resource,
                             rhi::BindlessOperation operations,
                             bool writable) {
        const bool writeStageEnabled = stage == 2u
            || (stage == 1u && enabled.fragmentStoresAndAtomics)
            || (stage == 0u && enabled.vertexStoresAndAtomics);
        if (writable && !writeStageEnabled)
            return;
        caps_.support[stage][resource] = {
            operations,
            enabled.nonUniform[resource == 0u || resource == 1u ? 0u
                    : resource == 2u                            ? 1u
                    : resource == 3u                            ? 2u
                                                                : 3u],
        };
    };
    using Op = rhi::BindlessOperation;
    // Explicit LOD sampling has no derivative requirement in Compute. The
    // selected package emits OpImageSampleExplicitLod with separate native
    // image/sampler descriptors; non-uniform support remains driver-enabled.
    const auto sampledComputeOps = Op::Load | Op::Query | Op::SampleLevel;
    const auto sampledVertexOps = Op::Load | Op::Query;
    const auto storageTextureOps = Op::Load | Op::Query | Op::Store;
    const auto readOnlyBufferOps = Op::Load | Op::Query;
    const auto writableBufferOps = Op::Load | Op::Query | Op::Store | Op::Atomic;
    const std::size_t computeStage = 2u;
    publish(computeStage, 0u, sampledComputeOps, false);
    publish(computeStage, 1u, Op::None, false);
    publish(computeStage, 2u, storageTextureOps, true);
    publish(computeStage, 3u, Op::Load, false);
    publish(computeStage, 4u, readOnlyBufferOps, false);
    publish(computeStage, 5u, writableBufferOps, true);
    const std::size_t vertexStage = 0u;
    publish(vertexStage, 0u, sampledVertexOps, false);
    publish(vertexStage, 1u, Op::None, false);
    publish(vertexStage, 2u, storageTextureOps, true);
    publish(vertexStage, 3u, Op::Load, false);
    publish(vertexStage, 4u, readOnlyBufferOps, false);
    publish(vertexStage, 5u, writableBufferOps, true);
    if (enabled.fragmentStoresAndAtomics) {
        const std::size_t fragmentStage = 1u;
        const auto sampledFragmentOps = sampledComputeOps | Op::SampleLevel | Op::SampleGrad;
        publish(fragmentStage, 0u, sampledFragmentOps, true);
        publish(fragmentStage, 1u, Op::None, true);
        // The original Graphics /9 issuer consumes the same registered buffer
        // closure and journal as Vertex/Compute. Fault reporting itself writes
        // in Fragment, so all three buffer classes require the enabled stage
        // side-effect feature as well as their actual indexing feature above.
        publish(fragmentStage, 3u, Op::Load, true);
        publish(fragmentStage, 4u, readOnlyBufferOps, true);
        publish(fragmentStage, 5u, writableBufferOps, true);
    }
    caps_.execution = rhi::BindlessExecution::Native;
    caps_.executablePayload = true;
    caps_.faultReadbackContractVersion = 1u;
    caps_.preparedComputeBindingContractVersion = 1u;
    caps_.ordinaryDescriptorDomains[3u] = true;
    caps_.ordinaryDescriptorDomains[4u] = true;
    caps_.ordinaryDescriptorDomains[5u] = true;
    // Cold Native depth preparation requires actual queried sampled/attachment
    // support. It cannot grant a native command, state claim or completion.
    const auto queryFormat = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        runtime->getInstanceProcAddr("vkGetPhysicalDeviceFormatProperties"));
    if (queryFormat) {
        VkFormatProperties format{};
        queryFormat(runtime->physicalDevice(), VK_FORMAT_R8G8B8A8_UNORM, &format);
        const auto colorRequired =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((format.optimalTilingFeatures & colorRequired) == colorRequired
            && limits.maxDescriptorSetSampledImages && limits.maxDescriptorSetSamplers) {
            caps_.ordinaryDescriptorDomains[0u] = true;
            caps_.ordinaryDescriptorDomains[1u] = true;
            // Public color8 consumes the existing native lifecycle8 command.
            // Require real format filtering and per-stage descriptor budgets;
            // table operations/non-uniform enablement are checked by the plan.
            if (limits.maxPerStageDescriptorSampledImages && limits.maxPerStageDescriptorSamplers
                && limits.maxPerStageDescriptorStorageBuffers && limits.maxStorageBufferRange)
                caps_.originalNativeColorComputeExecutionContractVersion = 8u;
        }
        queryFormat(runtime->physicalDevice(), VK_FORMAT_D32_SFLOAT, &format);
        const auto required =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if ((format.optimalTilingFeatures & required) == required) {
            caps_.originalNativeDepthRootPreparationContractVersion = 6u;
            caps_.originalNativeDepthComputeExecutionContractVersion = 6u;
        }
        queryFormat(runtime->physicalDevice(), VK_FORMAT_R16G16B16A16_SFLOAT, &format);
        const auto storageRequired = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
            | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        if ((format.optimalTilingFeatures & storageRequired) == storageRequired
            && limits.maxPerStageDescriptorStorageImages
            && limits.maxPerStageDescriptorSampledImages
            && limits.maxPerStageDescriptorStorageBuffers && limits.maxStorageBufferRange) {
            caps_.originalStoragePreparationContractVersion = 7u;
            caps_.originalStorageRootPreparationContractVersion = 8u;
            if (caps_.originalNativeDepthRootPreparationContractVersion == 6u) {
                caps_.originalMixedImageSnapshotPreparationContractVersion = 9u;
                caps_.originalMixedImageRootPreparationContractVersion = 10u;
            }
            // Execution9 uses full native clear/store and the original queue
            // fence. Publish only with queried attachment extent/capacity and
            // every cold-pass/native execution entrypoint on this real device.
            bool storageCommands = limits.maxColorAttachments && limits.maxFramebufferWidth
                && limits.maxFramebufferHeight;
            for (const char* entry : {"vkCreateRenderPass",
                     "vkCreateImageView",
                     "vkCreateFramebuffer",
                     "vkDestroyRenderPass",
                     "vkDestroyImageView",
                     "vkDestroyFramebuffer",
                     "vkCmdBeginRenderPass",
                     "vkCmdEndRenderPass",
                     "vkCmdPipelineBarrier",
                     "vkCmdDispatch",
                     "vkCmdBindPipeline",
                     "vkCmdBindDescriptorSets",
                     "vkCmdFillBuffer",
                     "vkCmdCopyBuffer",
                     "vkEndCommandBuffer",
                     "vkQueueSubmit",
                     "vkGetFenceStatus"})
                storageCommands = storageCommands && runtime->getDeviceProcAddr(entry);
            if (storageCommands) {
                caps_.originalNativeStorageComputeExecutionContractVersion = 9u;
                if (caps_.originalMixedImageRootPreparationContractVersion == 10u)
                    caps_.originalNativeMixedComputeExecutionContractVersion = 11u;
            }
        }
    }
    caps_.preparedGraphicsBindingContractVersion = 1u;
    if (enabled.fragmentStoresAndAtomics) {
        caps_.originalGraphicsExecutionContractVersion = 1u;
        if (caps_.originalNativeDepthRootPreparationContractVersion == 6u
            && caps_.ordinaryDescriptorDomains[0u] && caps_.ordinaryDescriptorDomains[1u]
            && limits.maxPerStageDescriptorSampledImages && limits.maxPerStageDescriptorSamplers
            && limits.maxColorAttachments && limits.maxFramebufferWidth
            && limits.maxFramebufferHeight)
            caps_.originalGraphicsDepthExecutionContractVersion = 2u;
        if (limits.maxPushConstantsSize && runtime_->getDeviceProcAddr("vkCmdPushConstants"))
            caps_.originalGraphicsPushContractVersion = 1u;
    }
}

std::uint64_t VulkanBindlessCrossExtension::queryOriginalSnapshotBufferAllocation(
    const rhi::BufferDesc& desc, const char*& diagnostic) const
{
    diagnostic = "RHI-VULKAN-BINDLESS-SNAPSHOT-ALLOCATION-RUNTIME";
    if (!nativeResources_ || !runtime_ || !runtime_->valid() || runtime_->syntheticRuntime())
        return 0u;
    return nativeResources_->queryBufferAllocationBytes(desc, diagnostic);
}

rhi::ValidationResult VulkanBindlessCrossExtension::validateSnapshotCreation(
    const rhi::BindlessLoweringPlan& plan) const
{
    if (plan.originalExecutionContractVersion) {
        const auto execution = rhi::semantics::OriginalBindlessExecutionLowering::lowering(
            rhi::Backend::Vulkan, plan.originalExecutionContractVersion);
        if (!execution.executionAvailable || execution.diagnostic
            || !rhi::semantics::OriginalBindlessExecutionLowering::capabilityAvailable(
                caps_, plan.originalExecutionContractVersion))
            return {false,
                execution.diagnostic ? execution.diagnostic
                                     : "RHI-BINDLESS-ORIGINAL-EXECUTION-UNAVAILABLE"};
    }
    if (plan.execution != rhi::BindlessExecution::Native
        || (!plan.executable
            && !(rhi::semantics::OriginalBindlessPreparationLowering::hasPlan(plan, 6u)
                && rhi::semantics::OriginalBindlessPreparationLowering::capabilityAvailable(
                    caps_, 6u))
            && !(rhi::semantics::OriginalBindlessPreparationLowering::hasPlan(plan, 7u)
                && rhi::semantics::OriginalBindlessPreparationLowering::capabilityAvailable(
                    caps_, 7u))
            && !((rhi::semantics::OriginalBindlessPreparationLowering::hasMixedImageSnapshotPlan(
                      plan)
                     || rhi::semantics::OriginalBindlessPreparationLowering::
                         hasMixedImageResourcePlan(plan))
                && rhi::semantics::OriginalBindlessPreparationLowering::capabilityAvailable(
                    caps_, plan.originalPreparationContractVersion))
            && !(rhi::semantics::OriginalBindlessPreparationLowering::hasImageCellBindingPlan(plan)
                && rhi::semantics::OriginalBindlessPreparationLowering::capabilityAvailable(
                    caps_, plan.originalPreparationContractVersion == 10u ? 10u : 8u)))
        || plan.deviceIdentity != caps_.deviceIdentity || !caps_.limitsQueried
        || !caps_.executablePayload || caps_.faultReadbackContractVersion != 1u || !runtime_
        || !runtime_->valid() || runtime_->syntheticRuntime() || !nativeResources_
        || !nativeResources_->connected() || !runtime_->descriptorIndexing().enablementVerified()) {
        return {false, "RHI-VULKAN-BINDLESS-SNAPSHOT-EXECUTION-UNAVAILABLE"};
    }
    return {true, {}};
}

rhi::ValidationResult VulkanBindlessCrossExtension::validateAuthorization(
    const rhi::BindlessShaderPackage& package, const rhi::BindlessSnapshot& snapshot) const
{
    if (snapshot.plan().originalPreparationContractVersion == 7u)
        return {false, "RHI-BINDLESS-ORIGINAL-STORAGE-PREPARATION-SNAPSHOT-ONLY"};
    if (rhi::semantics::OriginalBindlessPreparationLowering::hasMixedImageSnapshotPlan(
            snapshot.plan()))
        return {false, "RHI-BINDLESS-ORIGINAL-MIXED-IMAGE-SNAPSHOT-ONLY"};
    const auto& artifact = package.artifact();
    if ((!snapshot.plan().executable
            && !(rhi::semantics::OriginalBindlessPreparationLowering::hasPlan(snapshot.plan(), 6u)
                && rhi::semantics::OriginalBindlessPreparationLowering::capabilityAvailable(
                    caps_, 6u))
            && !(rhi::semantics::OriginalBindlessPreparationLowering::hasImageCellBindingPlan(
                     snapshot.plan())
                && rhi::semantics::OriginalBindlessPreparationLowering::capabilityAvailable(
                    caps_, snapshot.plan().originalPreparationContractVersion == 10u ? 10u : 8u)))
        || snapshot.plan().execution != rhi::BindlessExecution::Native
        || artifact.execution != rhi::BindlessExecution::Native
        || artifact.faultReportingContractVersion != 1u || artifact.faultLatch.contractVersion != 1u
        || !snapshot.faultLatchBuffer() || !snapshot.faultReadbackBuffer()
        || !snapshot.descriptorSet()) {
        return {false, "RHI-VULKAN-BINDLESS-AUTHORIZATION-PAYLOAD-INCOMPLETE"};
    }
    const auto latch = rhi_vulkan::vulkanRhiNativePayload(*snapshot.faultLatchBuffer());
    const auto readback = rhi_vulkan::vulkanRhiNativePayload(*snapshot.faultReadbackBuffer());
    const auto descriptorSet =
        rhi::semantics::OriginalBindlessPreparationLowering::hasImageCellBindingPlan(
            snapshot.plan())
        ? prepareVulkanOriginalImageCellDescriptors(snapshot)
        : rhi_vulkan::vulkanRhiNativePayload(*snapshot.descriptorSet());
    if (!latch || !latch->backendVulkanBufferHandle() || !readback
        || !readback->backendVulkanBufferHandle() || !readback->backendMappedData()
        || !descriptorSet || !descriptorSet->backendVulkanDescriptorSetHandle()) {
        return {false, "RHI-VULKAN-BINDLESS-AUTHORIZATION-NATIVE-PAYLOAD-MISSING"};
    }
    return {true, {}};
}

core::UniquePtr<rhi::ComputePipeline> VulkanBindlessCrossExtension::createComputePipeline(
    std::shared_ptr<const rhi::BindlessAuthorization> authorization,
    std::string_view entry,
    core::pmr::String& diagnostic) const
{
    diagnostic.clear();
    if (!authorization || !authorization->issuedBy(this, authorization)
        || authorization->plan().execution != rhi::BindlessExecution::Native
        || (!authorization->plan().executable
            && !(rhi::semantics::OriginalBindlessPreparationLowering::hasPlan(
                     authorization->plan(), 6u)
                && rhi::semantics::OriginalBindlessPreparationLowering::capabilityAvailable(
                    caps_, 6u))
            && !(rhi::semantics::OriginalBindlessPreparationLowering::hasImageCellBindingPlan(
                     authorization->plan())
                && rhi::semantics::OriginalBindlessPreparationLowering::capabilityAvailable(caps_,
                    authorization->plan().originalPreparationContractVersion == 10u ? 10u : 8u)))
        || authorization->plan().deviceIdentity != caps_.deviceIdentity
        || authorization->plan().shaderPackageIdentity
            != authorization->package().artifact().shaderPackageIdentity) {
        diagnostic = "RHI-VULKAN-BINDLESS-PIPELINE-AUTHORIZATION-INVALID";
        return {};
    }
    if (!runtime_ || !runtime_->valid() || runtime_->syntheticRuntime() || !nativeResources_
        || !nativeResources_->connected()) {
        diagnostic = "RHI-VULKAN-BINDLESS-NATIVE-RUNTIME-REQUIRED";
        return {};
    }

    const auto& package = authorization->package();
    const auto& artifact = package.artifact();
    if (artifact.execution != rhi::BindlessExecution::Native
        || artifact.shaderPackageIdentity != authorization->plan().shaderPackageIdentity) {
        diagnostic = "RHI-VULKAN-BINDLESS-PIPELINE-PACKAGE-MISMATCH";
        return {};
    }
    rhi::ShaderPackageDesc interface;
    interface.label = artifact.physicalLayout.name;
    interface.generatedReflectionHydrated = true;
    if (!rhi::appendBindlessShaderEntry(
            package, entry, rhi::ShaderStage::Compute, interface, diagnostic))
        return {};

    const auto layoutDesc = rhi::bindlessPipelineLayout(artifact);
    auto layoutReservation = directObjectBudget_
        ? directObjectBudget_->reserve(rhi::semantics::DirectObjectBudgetKind::PipelineLayout)
        : rhi::semantics::DirectObjectBudgetReservation{true, {}};
    if (!layoutReservation.success) {
        diagnostic = "RHI-DIRECT-PIPELINE-BUDGET";
        return {};
    }
    auto layout = createVulkanRhiPipelineLayout(layoutDesc, std::move(layoutReservation.lease));
    if (!layout) {
        diagnostic = "RHI-VULKAN-BINDLESS-PIPELINE-LAYOUT-INVALID";
        return {};
    }
    const auto reflection =
        rhi::validatePipelineLayoutAgainstShaderReflection(layoutDesc, interface.reflection);
    if (!reflection.success) {
        diagnostic = reflection.diagnostics;
        return {};
    }

    rhi::ComputePipelineDesc desc;
    desc.label = interface.label;
    desc.layout = layout.get();
    desc.shaderPackage = &interface;
    desc.computeShader = interface.entrypoints.front();
    auto pipelineReservation = directObjectBudget_
        ? directObjectBudget_->reserve(rhi::semantics::DirectObjectBudgetKind::ComputePipeline)
        : rhi::semantics::DirectObjectBudgetReservation{true, {}};
    if (!pipelineReservation.success) {
        diagnostic = "RHI-DIRECT-PIPELINE-BUDGET";
        return {};
    }
    auto native = nativeResources_->createBindlessComputePayload(package, entry);
    if (!native.success || !native.payload) {
        diagnostic = native.diagnostics.empty() ? "RHI-VULKAN-BINDLESS-COMPUTE-PAYLOAD-MISSING"
                                                : native.diagnostics;
        return {};
    }
    if (directObjectBudget_)
        native.payload->directObjectBudgetReleaseToken =
            core::makeShared<rhi::semantics::DirectObjectBudgetLease>(
                std::move(pipelineReservation.lease));
    auto pipeline = createVulkanRhiAuthorizedBindlessComputePipeline(
        desc, std::move(native.payload), std::move(authorization), std::move(layout));
    if (!pipeline)
        diagnostic = "RHI-VULKAN-BINDLESS-PIPELINE-CREATION-FAILED";
    return pipeline;
}

core::UniquePtr<rhi::RenderPipeline> VulkanBindlessCrossExtension::createRenderPipeline(
    std::shared_ptr<const rhi::BindlessAuthorization> authorization,
    const rhi::RenderPipelineDesc& state,
    std::string_view vertexEntry,
    std::string_view fragmentEntry,
    core::pmr::String& diagnostic) const
{
    return createRenderPipelineImpl(
        std::move(authorization), state, vertexEntry, fragmentEntry, nullptr, diagnostic);
}

core::UniquePtr<rhi::RenderPipeline> VulkanBindlessCrossExtension::createRenderPipeline(
    std::shared_ptr<const rhi::BindlessAuthorization> authorization,
    const rhi::RenderPipelineDesc& state,
    std::string_view vertexEntry,
    std::string_view fragmentEntry,
    const rhi::BindlessGraphicsPushRequest& request,
    core::pmr::String& diagnostic) const
{
    if (const auto* id = request.diagnostic()) {
        diagnostic = id;
        return {};
    }
    if (caps_.originalGraphicsPushContractVersion != request.contractVersion) {
        diagnostic = "RHI-BINDLESS-GRAPHICS-PUSH-PIPELINE-UNAVAILABLE";
        return {};
    }
    return createRenderPipelineImpl(
        std::move(authorization), state, vertexEntry, fragmentEntry, &request, diagnostic);
}

core::UniquePtr<rhi::RenderPipeline> VulkanBindlessCrossExtension::createRenderPipelineImpl(
    std::shared_ptr<const rhi::BindlessAuthorization> authorization,
    const rhi::RenderPipelineDesc& state,
    std::string_view vertexEntry,
    std::string_view fragmentEntry,
    const rhi::BindlessGraphicsPushRequest* push,
    core::pmr::String& diagnostic) const
{
    diagnostic.clear();
    if (!authorization || !authorization->issuedBy(this, authorization)
        || !authorization->current(authorization)
        || authorization->plan().execution != rhi::BindlessExecution::Native
        || !authorization->plan().executable
        || authorization->plan().deviceIdentity != caps_.deviceIdentity
        || authorization->plan().shaderPackageIdentity
            != authorization->package().artifact().shaderPackageIdentity) {
        diagnostic = "RHI-VULKAN-BINDLESS-PIPELINE-AUTHORIZATION-INVALID";
        return {};
    }
    if (!runtime_ || !runtime_->valid() || runtime_->syntheticRuntime() || !nativeResources_
        || !nativeResources_->connected()) {
        diagnostic = "RHI-VULKAN-BINDLESS-NATIVE-RUNTIME-REQUIRED";
        return {};
    }
    const auto authored = rhi::validateBindlessAuthoredRenderState(state, !fragmentEntry.empty());
    if (!authored.success) {
        diagnostic = authored.diagnostics;
        return {};
    }

    const auto scene = rhi::selectBindlessInitializedGraphics(
        authorization->package(), vertexEntry, fragmentEntry);
    if (scene.diagnostic) {
        diagnostic = scene.diagnostic;
        return {};
    }
    if (scene.recognized)
        if (const auto* id = rhi::semantics::BindlessSceneRasterContract::inspect(
                rhi::Backend::Vulkan, ::arp::rhi::buildGraphicsPipelineStateInput(state))) {
            diagnostic = id;
            return {};
        }

    const auto& package = authorization->package();
    const auto& artifact = package.artifact();
    if (artifact.execution != rhi::BindlessExecution::Native
        || artifact.shaderPackageIdentity != authorization->plan().shaderPackageIdentity) {
        diagnostic = "RHI-VULKAN-BINDLESS-PIPELINE-PACKAGE-MISMATCH";
        return {};
    }
    rhi::ShaderPackageDesc interface;
    interface.label = artifact.physicalLayout.name;
    interface.generatedReflectionHydrated = true;
    auto layoutDesc = rhi::bindlessPipelineLayout(artifact);
    if (push) {
        rhi::BindlessGraphicsPipelineEntries entries;
        const auto composed =
            rhi::BindlessGraphicsPipelineEntries::compose(authorization->originalPackageOwner(),
                vertexEntry,
                fragmentEntry,
                interface,
                layoutDesc,
                entries);
        if (!composed.success) {
            diagnostic = composed.diagnostics;
            return {};
        }
        if (const auto* id =
                rhi::semantics::OriginalBindlessPushConsumptionLowering::validateNativeSize(
                    interface.reflection.pushConstantByteCount,
                    push->maxBytes,
                    runtime_->descriptorIndexing().limits.maxPushConstantsSize)) {
            diagnostic = id;
            return {};
        }
    } else {
        if (!rhi::appendBindlessShaderEntry(
                package, vertexEntry, rhi::ShaderStage::Vertex, interface, diagnostic)
            || (!fragmentEntry.empty()
                && !rhi::appendBindlessShaderEntry(
                    package, fragmentEntry, rhi::ShaderStage::Fragment, interface, diagnostic))) {
            return {};
        }
    }
    auto layoutReservation = directObjectBudget_
        ? directObjectBudget_->reserve(rhi::semantics::DirectObjectBudgetKind::PipelineLayout)
        : rhi::semantics::DirectObjectBudgetReservation{true, {}};
    if (!layoutReservation.success) {
        diagnostic = "RHI-DIRECT-PIPELINE-BUDGET";
        return {};
    }
    auto layout = createVulkanRhiPipelineLayout(layoutDesc, std::move(layoutReservation.lease));
    if (!layout) {
        diagnostic = "RHI-VULKAN-BINDLESS-PIPELINE-LAYOUT-INVALID";
        return {};
    }
    const auto reflection =
        rhi::validatePipelineLayoutAgainstShaderReflection(layoutDesc, interface.reflection);
    if (!reflection.success) {
        diagnostic = reflection.diagnostics;
        return {};
    }

    auto desc = state;
    desc.label = interface.label;
    desc.layout = layout.get();
    desc.shaderPackage = &interface;
    desc.vertexShader = interface.entrypoints[0];
    if (!fragmentEntry.empty())
        desc.fragmentShader = interface.entrypoints[1];
    auto pipelineReservation = directObjectBudget_
        ? directObjectBudget_->reserve(rhi::semantics::DirectObjectBudgetKind::RenderPipeline)
        : rhi::semantics::DirectObjectBudgetReservation{true, {}};
    if (!pipelineReservation.success) {
        diagnostic = "RHI-DIRECT-PIPELINE-BUDGET";
        return {};
    }
    auto native = nativeResources_->createBindlessRenderPayload(
        authorization->originalPackageOwner(), state, vertexEntry, fragmentEntry, push);
    if (!native.success || !native.payload) {
        diagnostic = native.diagnostics.empty() ? "RHI-VULKAN-BINDLESS-RENDER-PAYLOAD-MISSING"
                                                : native.diagnostics;
        return {};
    }
    const auto pipelineValidation = validateVulkanRhiAuthorizedBindlessRenderPipeline(desc);
    if (!pipelineValidation.success) {
        diagnostic = pipelineValidation.diagnostics;
        return {};
    }
    if (directObjectBudget_)
        native.payload->directObjectBudgetReleaseToken =
            core::makeShared<rhi::semantics::DirectObjectBudgetLease>(
                std::move(pipelineReservation.lease));
    auto pipeline = createVulkanRhiAuthorizedBindlessRenderPipeline(
        desc, std::move(native.payload), std::move(authorization), std::move(layout));
    if (!pipeline)
        diagnostic = "RHI-VULKAN-BINDLESS-RENDER-PIPELINE-CREATION-FAILED";
    return pipeline;
}

namespace {

template <typename Fn> Fn vulkanNativePipelinesFunctionFrom(PFN_vkVoidFunction value)
{
    Fn result = nullptr;
    static_assert(sizeof(result) == sizeof(value), "unexpected Vulkan function pointer size");
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

std::pmr::string vulkanNativePipelinesVkFailure(const char* operation, VkResult result)
{
    core::pmr::String message(operation, &core::defaultCpuMemoryResource());
    message += " failed: ";
    core::appendUnsigned(message, static_cast<int>(result));
    return message;
}

VkFormat formatFor(rhi::TextureFormat format)
{
    switch (format) {
    case rhi::TextureFormat::Rgba8Unorm:
        return VK_FORMAT_R8G8B8A8_UNORM;
    case rhi::TextureFormat::Rgba8UnormSrgb:
        return VK_FORMAT_R8G8B8A8_SRGB;
    case rhi::TextureFormat::Bgra8Unorm:
        return VK_FORMAT_B8G8R8A8_UNORM;
    case rhi::TextureFormat::R8Unorm:
        return VK_FORMAT_R8_UNORM;
    case rhi::TextureFormat::Rgba16Float:
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    case rhi::TextureFormat::Rg16Float:
        return VK_FORMAT_R16G16_SFLOAT;
    case rhi::TextureFormat::R32Float:
        return VK_FORMAT_R32_SFLOAT;
    case rhi::TextureFormat::D32Float:
        return VK_FORMAT_D32_SFLOAT;
    case rhi::TextureFormat::Depth24Stencil8:
        return VK_FORMAT_D24_UNORM_S8_UINT;
    case rhi::TextureFormat::Unknown:
        break;
    }
    return VK_FORMAT_UNDEFINED;
}

VkSampleCountFlagBits sampleCountFor(std::uint32_t sampleCount)
{
    switch (sampleCount) {
    case 1:
        return VK_SAMPLE_COUNT_1_BIT;
    case 2:
        return VK_SAMPLE_COUNT_2_BIT;
    case 4:
        return VK_SAMPLE_COUNT_4_BIT;
    case 8:
        return VK_SAMPLE_COUNT_8_BIT;
    }
    return static_cast<VkSampleCountFlagBits>(0);
}

VkPrimitiveTopology topologyFor(rhi::PrimitiveTopology topology)
{
    switch (topology) {
    case rhi::PrimitiveTopology::TriangleList:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case rhi::PrimitiveTopology::TriangleStrip:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case rhi::PrimitiveTopology::LineList:
        return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case rhi::PrimitiveTopology::PointList:
        return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case rhi::PrimitiveTopology::PatchList:
        break;
    }
    return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

VkCullModeFlags cullModeFor(rhi::CullMode cullMode)
{
    switch (cullMode) {
    case rhi::CullMode::None:
        return VK_CULL_MODE_NONE;
    case rhi::CullMode::Front:
        return VK_CULL_MODE_FRONT_BIT;
    case rhi::CullMode::Back:
        return VK_CULL_MODE_BACK_BIT;
    }
    return VK_CULL_MODE_NONE;
}

VkFrontFace frontFaceFor(rhi::FrontFace frontFace)
{
    return frontFace == rhi::FrontFace::Clockwise ? VK_FRONT_FACE_CLOCKWISE
                                                  : VK_FRONT_FACE_COUNTER_CLOCKWISE;
}

VkCompareOp vulkanNativePipelinesCompareOpFor(rhi::CompareOp compare)
{
    switch (compare) {
    case rhi::CompareOp::Never:
        return VK_COMPARE_OP_NEVER;
    case rhi::CompareOp::Less:
        return VK_COMPARE_OP_LESS;
    case rhi::CompareOp::LessEqual:
        return VK_COMPARE_OP_LESS_OR_EQUAL;
    case rhi::CompareOp::Equal:
        return VK_COMPARE_OP_EQUAL;
    case rhi::CompareOp::Greater:
        return VK_COMPARE_OP_GREATER;
    case rhi::CompareOp::GreaterEqual:
        return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case rhi::CompareOp::NotEqual:
        return VK_COMPARE_OP_NOT_EQUAL;
    case rhi::CompareOp::Always:
        return VK_COMPARE_OP_ALWAYS;
    }
    return VK_COMPARE_OP_ALWAYS;
}

VkStencilOp stencilOpFor(rhi::StencilOp operation)
{
    switch (operation) {
    case rhi::StencilOp::Keep:
        return VK_STENCIL_OP_KEEP;
    case rhi::StencilOp::Zero:
        return VK_STENCIL_OP_ZERO;
    case rhi::StencilOp::Replace:
        return VK_STENCIL_OP_REPLACE;
    case rhi::StencilOp::IncrementClamp:
        return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case rhi::StencilOp::DecrementClamp:
        return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case rhi::StencilOp::Invert:
        return VK_STENCIL_OP_INVERT;
    }
    return VK_STENCIL_OP_KEEP;
}

VkStencilOpState stencilFaceFor(
    const rhi::StencilFaceState& face, const rhi::DepthStencilState& state)
{
    VkStencilOpState native{};
    native.failOp = stencilOpFor(face.failOp);
    native.passOp = stencilOpFor(face.passOp);
    native.depthFailOp = stencilOpFor(face.depthFailOp);
    native.compareOp = vulkanNativePipelinesCompareOpFor(face.compare);
    native.compareMask = state.stencilReadMask;
    native.writeMask = state.stencilWriteMask;
    native.reference = 0;
    return native;
}

VkFormat vertexFormatFor(rhi::VertexFormat format)
{
    switch (format) {
    case rhi::VertexFormat::Float32x1:
        return VK_FORMAT_R32_SFLOAT;
    case rhi::VertexFormat::Float32x2:
        return VK_FORMAT_R32G32_SFLOAT;
    case rhi::VertexFormat::Float32x3:
        return VK_FORMAT_R32G32B32_SFLOAT;
    case rhi::VertexFormat::Float32x4:
        return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
    return VK_FORMAT_UNDEFINED;
}

VkBlendFactor blendFactorFor(rhi::BlendFactor factor)
{
    switch (factor) {
    case rhi::BlendFactor::Zero:
        return VK_BLEND_FACTOR_ZERO;
    case rhi::BlendFactor::One:
        return VK_BLEND_FACTOR_ONE;
    case rhi::BlendFactor::SrcAlpha:
        return VK_BLEND_FACTOR_SRC_ALPHA;
    case rhi::BlendFactor::OneMinusSrcAlpha:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case rhi::BlendFactor::DstAlpha:
        return VK_BLEND_FACTOR_DST_ALPHA;
    case rhi::BlendFactor::OneMinusDstAlpha:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case rhi::BlendFactor::SrcColor:
        return VK_BLEND_FACTOR_SRC_COLOR;
    case rhi::BlendFactor::OneMinusSrcColor:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case rhi::BlendFactor::DstColor:
        return VK_BLEND_FACTOR_DST_COLOR;
    case rhi::BlendFactor::OneMinusDstColor:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    }
    return VK_BLEND_FACTOR_ONE;
}

VkBlendOp blendOpFor(rhi::BlendOp operation)
{
    switch (operation) {
    case rhi::BlendOp::Add:
        return VK_BLEND_OP_ADD;
    case rhi::BlendOp::Subtract:
        return VK_BLEND_OP_SUBTRACT;
    case rhi::BlendOp::ReverseSubtract:
        return VK_BLEND_OP_REVERSE_SUBTRACT;
    case rhi::BlendOp::Min:
        return VK_BLEND_OP_MIN;
    case rhi::BlendOp::Max:
        return VK_BLEND_OP_MAX;
    }
    return VK_BLEND_OP_ADD;
}

VkColorComponentFlags colorWriteMaskFor(rhi::ColorWriteMask mask)
{
    VkColorComponentFlags flags = 0;
    if ((mask & rhi::ColorWriteMask::Red) != rhi::ColorWriteMask::None) {
        flags |= VK_COLOR_COMPONENT_R_BIT;
    }
    if ((mask & rhi::ColorWriteMask::Green) != rhi::ColorWriteMask::None) {
        flags |= VK_COLOR_COMPONENT_G_BIT;
    }
    if ((mask & rhi::ColorWriteMask::Blue) != rhi::ColorWriteMask::None) {
        flags |= VK_COLOR_COMPONENT_B_BIT;
    }
    if ((mask & rhi::ColorWriteMask::Alpha) != rhi::ColorWriteMask::None) {
        flags |= VK_COLOR_COMPONENT_A_BIT;
    }
    return flags;
}

VkDescriptorType vulkanNativePipelinesDescriptorTypeFor(
    rhi::DescriptorType type, bool dynamicOffset = false)
{
    switch (type) {
    case rhi::DescriptorType::SampledTexture:
        return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    case rhi::DescriptorType::StorageTexture:
        return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    case rhi::DescriptorType::Sampler:
        return VK_DESCRIPTOR_TYPE_SAMPLER;
    case rhi::DescriptorType::UniformBuffer:
        return dynamicOffset ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                             : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case rhi::DescriptorType::StorageBuffer:
    case rhi::DescriptorType::ReadOnlyStorageBuffer:
        return dynamicOffset ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC
                             : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    case rhi::DescriptorType::InputAttachment:
        return VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    }
    return VK_DESCRIPTOR_TYPE_MAX_ENUM;
}

VkShaderStageFlags vulkanNativePipelinesShaderStagesFor(rhi::ShaderStage stages)
{
    VkShaderStageFlags flags = 0;
    if ((stages & rhi::ShaderStage::Vertex) != rhi::ShaderStage::None) {
        flags |= VK_SHADER_STAGE_VERTEX_BIT;
    }
    if ((stages & rhi::ShaderStage::Fragment) != rhi::ShaderStage::None) {
        flags |= VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    if ((stages & rhi::ShaderStage::Compute) != rhi::ShaderStage::None) {
        flags |= VK_SHADER_STAGE_COMPUTE_BIT;
    }
    return flags;
}

const rhi::DescriptorLayoutDesc* findDescriptorLayout(
    const rhi::PipelineLayoutDesc& desc, const std::pmr::string& name)
{
    for (const auto& layout : desc.descriptorLayouts) {
        if (layout.name == name) {
            return &layout;
        }
    }
    return nullptr;
}

// Owns the native objects produced while lowering an L2 PipelineLayoutDesc.
// A pipeline creation can fail after this lowering has succeeded (for example
// while loading shader code or creating the VkPipeline), so this intermediate
// must have the same deterministic destruction rule as the final payload.
// Ownership is transferred exactly once into NativePipelinePayload on success.
class NativePipelineLayoutBuild final {
public:
    explicit NativePipelineLayoutBuild(const VulkanRhiRuntime& device) : device_(&device) {}

    ~NativePipelineLayoutBuild() { reset(); }

    NativePipelineLayoutBuild(const NativePipelineLayoutBuild&) = delete;
    NativePipelineLayoutBuild& operator=(const NativePipelineLayoutBuild&) = delete;

    NativePipelineLayoutBuild(NativePipelineLayoutBuild&& other) noexcept
        : success(other.success), diagnostics(std::move(other.diagnostics)),
          layout(std::exchange(other.layout, VK_NULL_HANDLE)),
          descriptorSetLayouts(std::move(other.descriptorSetLayouts)),
          device_(std::exchange(other.device_, nullptr))
    {}

    NativePipelineLayoutBuild& operator=(NativePipelineLayoutBuild&&) = delete;

    VkPipelineLayout releaseLayout() { return std::exchange(layout, VK_NULL_HANDLE); }

    std::pmr::vector<VkDescriptorSetLayout> releaseDescriptorSetLayouts()
    {
        // Do not rely on moved-from vector contents for native ownership:
        // swap makes the source observably empty before this guard destructs.
        std::pmr::vector<VkDescriptorSetLayout> released(descriptorSetLayouts.get_allocator());
        released.swap(descriptorSetLayouts);
        return released;
    }

    bool success = false;
    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
    VkPipelineLayout layout = VK_NULL_HANDLE;
    core::pmr::Vector<VkDescriptorSetLayout> descriptorSetLayouts{
        &core::defaultCpuMemoryResource()};

private:
    void reset()
    {
        if (!device_) {
            return;
        }
        auto* destroyPipelineLayout =
            vulkanNativePipelinesFunctionFrom<PFN_vkDestroyPipelineLayout>(
                device_->getDeviceProcAddr("vkDestroyPipelineLayout"));
        auto* destroyDescriptorSetLayout =
            vulkanNativePipelinesFunctionFrom<PFN_vkDestroyDescriptorSetLayout>(
                device_->getDeviceProcAddr("vkDestroyDescriptorSetLayout"));
        if (destroyPipelineLayout && layout) {
            destroyPipelineLayout(device_->logicalDevice(), layout, nullptr);
        }
        if (destroyDescriptorSetLayout) {
            for (const auto descriptorSetLayout : descriptorSetLayouts) {
                destroyDescriptorSetLayout(device_->logicalDevice(), descriptorSetLayout, nullptr);
            }
        }
        layout = VK_NULL_HANDLE;
        descriptorSetLayouts.clear();
    }

    const VulkanRhiRuntime* device_ = nullptr;
};

struct NativePipelineResultUnobserved {
    void operator()(VkResult) const noexcept {}
};

template <class Observe = NativePipelineResultUnobserved>
NativePipelineLayoutBuild createPipelineLayout(const VulkanRhiRuntime& device,
    const rhi::PipelineLayoutDesc& desc,
    VulkanRhiNativeResourceStats& stats,
    Observe observe = {})
{
    NativePipelineLayoutBuild result(device);
    auto* createDescriptorSetLayout =
        vulkanNativePipelinesFunctionFrom<PFN_vkCreateDescriptorSetLayout>(
            device.getDeviceProcAddr("vkCreateDescriptorSetLayout"));
    auto* destroyDescriptorSetLayout =
        vulkanNativePipelinesFunctionFrom<PFN_vkDestroyDescriptorSetLayout>(
            device.getDeviceProcAddr("vkDestroyDescriptorSetLayout"));
    auto* createPipelineLayout = vulkanNativePipelinesFunctionFrom<PFN_vkCreatePipelineLayout>(
        device.getDeviceProcAddr("vkCreatePipelineLayout"));
    if (!createDescriptorSetLayout || !destroyDescriptorSetLayout || !createPipelineLayout) {
        result.diagnostics = "Vulkan RHI native pipeline layout missing Vulkan entrypoints";
        return result;
    }

    std::uint32_t maxDescriptorSetIndex = 0;
    for (const auto& setSlot : desc.descriptorSets) {
        maxDescriptorSetIndex = std::max(maxDescriptorSetIndex, setSlot.set);
    }
    const auto descriptorSetLayoutCount =
        desc.descriptorSets.empty() ? 0u : maxDescriptorSetIndex + 1u;
    result.descriptorSetLayouts.reserve(descriptorSetLayoutCount);
    for (std::uint32_t setIndex = 0; setIndex < descriptorSetLayoutCount; ++setIndex) {
        const auto foundSetSlot = std::find_if(desc.descriptorSets.begin(),
            desc.descriptorSets.end(),
            [setIndex](const rhi::DescriptorSetSlotDesc& setSlot) {
                return setSlot.set == setIndex;
            });
        const auto* layout = foundSetSlot == desc.descriptorSets.end()
            ? nullptr
            : findDescriptorLayout(desc, foundSetSlot->layoutName);
        if (foundSetSlot != desc.descriptorSets.end() && !layout) {
            result.diagnostics =
                "Vulkan RHI native pipeline layout references missing descriptor layout";
            return result;
        }
        core::pmr::Vector<VkDescriptorSetLayoutBinding> bindings{&core::defaultCpuMemoryResource()};
        if (layout) {
            bindings.reserve(layout->bindings.size());
            for (const auto& binding : layout->bindings) {
                bindings.push_back(VkDescriptorSetLayoutBinding{
                    binding.binding,
                    vulkanNativePipelinesDescriptorTypeFor(binding.type, binding.dynamicOffset),
                    binding.arrayCount,
                    vulkanNativePipelinesShaderStagesFor(binding.stages),
                    nullptr,
                });
                if (std::getenv("ARP_FORWARD_PLUS_LAYOUT_TRACE") != nullptr) {
                    std::cerr << "[vulkan-layout-trace] pipeline-set=" << setIndex
                              << " name=" << layout->name.c_str() << " binding=" << binding.binding
                              << " type=" << static_cast<unsigned>(bindings.back().descriptorType)
                              << " count=" << binding.arrayCount
                              << " stages=" << bindings.back().stageFlags << '\n';
                }
            }
        }
        VkDescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = static_cast<std::uint32_t>(bindings.size());
        layoutInfo.pBindings = bindings.data();

        VkDescriptorSetLayout nativeLayout = VK_NULL_HANDLE;
        const auto created =
            createDescriptorSetLayout(device.logicalDevice(), &layoutInfo, nullptr, &nativeLayout);
        observe(created);
        if (created != VK_SUCCESS) {
            result.diagnostics =
                vulkanNativePipelinesVkFailure("vkCreateDescriptorSetLayout", created);
            return result;
        }
        ++stats.nativeDescriptorSetLayoutCreateCount;
        result.descriptorSetLayouts.push_back(nativeLayout);
    }

    core::pmr::Vector<VkPushConstantRange> pushRanges{&core::defaultCpuMemoryResource()};
    pushRanges.reserve(desc.pushConstantRanges.size());
    for (const auto& range : desc.pushConstantRanges) {
        pushRanges.push_back(VkPushConstantRange{
            vulkanNativePipelinesShaderStagesFor(range.stages),
            range.offsetBytes,
            range.sizeBytes,
        });
    }

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = static_cast<std::uint32_t>(result.descriptorSetLayouts.size());
    layoutInfo.pSetLayouts = result.descriptorSetLayouts.data();
    layoutInfo.pushConstantRangeCount = static_cast<std::uint32_t>(pushRanges.size());
    layoutInfo.pPushConstantRanges = pushRanges.data();

    const auto created =
        createPipelineLayout(device.logicalDevice(), &layoutInfo, nullptr, &result.layout);
    observe(created);
    if (created != VK_SUCCESS) {
        result.diagnostics = vulkanNativePipelinesVkFailure("vkCreatePipelineLayout", created);
        return result;
    }

    if (std::getenv("ARP_FORWARD_PLUS_LAYOUT_TRACE") != nullptr) {
        std::cerr << "[vulkan-layout-trace] pipeline-layout=" << result.layout
                  << " set-count=" << result.descriptorSetLayouts.size();
        for (std::size_t i = 0; i < result.descriptorSetLayouts.size(); ++i) {
            std::cerr << " set" << i << "=" << result.descriptorSetLayouts[i];
        }
        std::cerr << '\n';
    }

    ++stats.nativePipelineLayoutCreateCount;
    result.success = true;
    return result;
}

template <class Observe = NativePipelineResultUnobserved>
VkShaderModule createShaderModule(const VulkanRhiRuntime& device,
    const std::uint32_t* words,
    std::size_t wordCount,
    VulkanRhiNativeResourceStats& stats,
    std::pmr::string& diagnostics,
    Observe observe = {})
{
    if (!words || wordCount < 5 || words[0] != 0x07230203u) {
        diagnostics = "Vulkan RHI native pipeline requires readable SPIR-V artifact";
        return VK_NULL_HANDLE;
    }
    auto* createShaderModule = vulkanNativePipelinesFunctionFrom<PFN_vkCreateShaderModule>(
        device.getDeviceProcAddr("vkCreateShaderModule"));
    if (!createShaderModule) {
        diagnostics = "Vulkan RHI native pipeline missing vkCreateShaderModule";
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo moduleInfo{};
    moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    moduleInfo.codeSize = wordCount * sizeof(std::uint32_t);
    moduleInfo.pCode = words;
    VkShaderModule module = VK_NULL_HANDLE;
    const auto created = createShaderModule(device.logicalDevice(), &moduleInfo, nullptr, &module);
    observe(created);
    if (created != VK_SUCCESS) {
        diagnostics = vulkanNativePipelinesVkFailure("vkCreateShaderModule", created);
        return VK_NULL_HANDLE;
    }
    ++stats.nativeShaderModuleCreateCount;
    return module;
}

class NativePipelinePayload final : public VulkanRhiNativeResourcePayload {
public:
    NativePipelinePayload(std::shared_ptr<VulkanRhiRuntime> device,
        VkPipeline pipeline,
        VkPipelineLayout layout,
        VkRenderPass renderPass,
        VkShaderStageFlags pushConstantStages,
        std::pmr::vector<VkDescriptorSetLayout> descriptorSetLayouts)
        : device_(std::move(device)), pipeline_(pipeline), layout_(layout), renderPass_(renderPass),
          pushConstantStages_(pushConstantStages),
          descriptorSetLayouts_(std::move(descriptorSetLayouts))
    {}

    ~NativePipelinePayload() override
    {
        auto* destroyPipeline = vulkanNativePipelinesFunctionFrom<PFN_vkDestroyPipeline>(
            device_->getDeviceProcAddr("vkDestroyPipeline"));
        auto* destroyPipelineLayout =
            vulkanNativePipelinesFunctionFrom<PFN_vkDestroyPipelineLayout>(
                device_->getDeviceProcAddr("vkDestroyPipelineLayout"));
        auto* destroyRenderPass = vulkanNativePipelinesFunctionFrom<PFN_vkDestroyRenderPass>(
            device_->getDeviceProcAddr("vkDestroyRenderPass"));
        auto* destroyDescriptorSetLayout =
            vulkanNativePipelinesFunctionFrom<PFN_vkDestroyDescriptorSetLayout>(
                device_->getDeviceProcAddr("vkDestroyDescriptorSetLayout"));
        if (destroyPipeline && pipeline_) {
            destroyPipeline(device_->logicalDevice(), pipeline_, nullptr);
        }
        if (destroyPipelineLayout && layout_) {
            destroyPipelineLayout(device_->logicalDevice(), layout_, nullptr);
        }
        if (destroyRenderPass && renderPass_) {
            destroyRenderPass(device_->logicalDevice(), renderPass_, nullptr);
        }
        if (destroyDescriptorSetLayout) {
            for (auto descriptorSetLayout : descriptorSetLayouts_) {
                destroyDescriptorSetLayout(device_->logicalDevice(), descriptorSetLayout, nullptr);
            }
        }
    }

    VkDevice backendVulkanDeviceHandle() const override { return device_->logicalDevice(); }

    VkPipeline backendVulkanRenderPipelineHandle() const override { return pipeline_; }

    VkPipeline backendVulkanComputePipelineHandle() const override { return pipeline_; }

    VkPipelineLayout backendVulkanRenderPipelineLayoutHandle() const override { return layout_; }

    VkPipelineLayout backendVulkanComputePipelineLayoutHandle() const override { return layout_; }

    VkShaderStageFlags backendVulkanPushConstantStageFlags() const override
    {
        return pushConstantStages_;
    }

private:
    std::shared_ptr<VulkanRhiRuntime> device_;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkShaderStageFlags pushConstantStages_ = 0;
    std::pmr::vector<VkDescriptorSetLayout> descriptorSetLayouts_;
};

void destroyShaderModule(const VulkanRhiRuntime& device, VkShaderModule module)
{
    auto* destroyShaderModule = vulkanNativePipelinesFunctionFrom<PFN_vkDestroyShaderModule>(
        device.getDeviceProcAddr("vkDestroyShaderModule"));
    if (destroyShaderModule && module) {
        destroyShaderModule(device.logicalDevice(), module, nullptr);
    }
}

// Stack custody throughout pipeline lowering, including exceptions from CPU
// containers and final shared payload allocation. Native creation remains the
// existing builder; this owner adds no alternate native construction path.
class NativePipelineObjects final {
public:
    explicit NativePipelineObjects(const VulkanRhiRuntime& runtime) noexcept : runtime_(runtime) {}

    ~NativePipelineObjects()
    {
        destroyShaderModule(runtime_, vertex);
        destroyShaderModule(runtime_, fragment);
        destroyShaderModule(runtime_, compute);
        if (pipeline)
            if (auto fn = vulkanNativePipelinesFunctionFrom<PFN_vkDestroyPipeline>(
                    runtime_.getDeviceProcAddr("vkDestroyPipeline")))
                fn(runtime_.logicalDevice(), pipeline, nullptr);
        if (renderPass)
            if (auto fn = vulkanNativePipelinesFunctionFrom<PFN_vkDestroyRenderPass>(
                    runtime_.getDeviceProcAddr("vkDestroyRenderPass")))
                fn(runtime_.logicalDevice(), renderPass, nullptr);
    }

    void releasePipeline() noexcept
    {
        pipeline = VK_NULL_HANDLE;
        renderPass = VK_NULL_HANDLE;
    }

    VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE, compute = VK_NULL_HANDLE;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;

private:
    const VulkanRhiRuntime& runtime_;
};

template <class Observe>
VulkanRhiNativeResourceResult createComputePayload(const std::shared_ptr<VulkanRhiRuntime>& runtime,
    const rhi::PipelineLayoutDesc& layout,
    const core::pmr::String& entry,
    const std::uint32_t* words,
    std::size_t wordCount,
    VulkanRhiNativeResourceStats& stats,
    Observe observe)
{
    VulkanRhiNativeResourceResult result;
    auto* createComputePipelines = vulkanNativePipelinesFunctionFrom<PFN_vkCreateComputePipelines>(
        runtime->getDeviceProcAddr("vkCreateComputePipelines"));
    if (!createComputePipelines) {
        result.diagnostics = "Vulkan RHI native compute pipeline missing vkCreateComputePipelines";
        return result;
    }

    auto layoutBuild = createPipelineLayout(*runtime, layout, stats, observe);
    if (!layoutBuild.success) {
        result.diagnostics = layoutBuild.diagnostics;
        return result;
    }

    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
    NativePipelineObjects objects(*runtime);
    auto& computeModule = objects.compute;
    computeModule = createShaderModule(*runtime, words, wordCount, stats, diagnostics, observe);
    if (!computeModule) {
        result.diagnostics = diagnostics;
        return result;
    }

    VkPipelineShaderStageCreateInfo stage{};
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = computeModule;
    stage.pName = entry.c_str();

    VkComputePipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage = stage;
    pipelineInfo.layout = layoutBuild.layout;

    auto& pipeline = objects.pipeline;
    const auto pipelineCreated =
        runtime->createCachedComputePipeline(createComputePipelines, pipelineInfo, pipeline);
    observe(pipelineCreated);
    if (pipelineCreated != VK_SUCCESS) {
        result.diagnostics =
            vulkanNativePipelinesVkFailure("vkCreateComputePipelines", pipelineCreated);
        return result;
    }

    ++stats.nativeComputePipelineCreateCount;
    const auto pushConstantStages = layout.pushConstantRanges.empty()
        ? 0u
        : vulkanNativePipelinesShaderStagesFor(layout.pushConstantRanges.front().stages);
    result.payload = arp::core::makeShared<NativePipelinePayload>(runtime,
        pipeline,
        layoutBuild.layout,
        VK_NULL_HANDLE,
        pushConstantStages,
        std::move(layoutBuild.descriptorSetLayouts));
    layoutBuild.releaseLayout();
    layoutBuild.descriptorSetLayouts.clear();
    objects.releasePipeline();
    result.success = true;
    return result;
}

} // namespace

const char* inspectVulkanBindlessOrdinaryBinding(const rhi::DescriptorBindingDesc& binding) noexcept
{
    using namespace rhi;
    if (binding.arrayCount != 1u || binding.dynamicOffset || binding.tableBacked)
        return "RHI-VULKAN-BINDLESS-ORDINARY-RESOURCE-UNSUPPORTED";
    switch (binding.type) {
    case DescriptorType::UniformBuffer:
    case DescriptorType::ReadOnlyStorageBuffer:
    case DescriptorType::StorageBuffer:
        return nullptr;
    case DescriptorType::Sampler:
        if (!semantics::OriginalBindlessOrdinaryColorDomain::acceptsStages(binding.stages))
            return "RHI-VULKAN-BINDLESS-ORDINARY-SAMPLER-STAGE-UNSUPPORTED";
        return binding.comparisonSampler ? "RHI-VULKAN-BINDLESS-ORDINARY-COMPARISON-UNSUPPORTED"
                                         : nullptr;
    case DescriptorType::SampledTexture:
        if (!semantics::OriginalBindlessOrdinaryColorDomain::acceptsStages(binding.stages))
            return "RHI-VULKAN-BINDLESS-ORDINARY-IMAGE-STAGE-UNSUPPORTED";
        if (semantics::OriginalBindlessOrdinaryColorDomain::acceptsBinding(binding))
            return nullptr;
        return "RHI-VULKAN-BINDLESS-ORDINARY-IMAGE-UNSUPPORTED";
    default:
        return "RHI-VULKAN-BINDLESS-ORDINARY-RESOURCE-UNSUPPORTED";
    }
}

rhi::ValidationResult validateVulkanBindlessDescriptorRequirements(
    const VulkanDescriptorIndexingInspection& device, const rhi::BindlessShaderArtifact& artifact)
{
    if (!device.enablementVerified())
        return {false, device.diagnosticId};
    if (artifact.execution != rhi::BindlessExecution::Native)
        return {false, "RHI-VULKAN-BINDLESS-PACKAGE-MODE"};
    if (artifact.otherBindGroups
        || (!artifact.additionalDomains.empty() && artifact.pipelineInterfaceContractVersion != 1u))
        return {false, "RHI-VULKAN-BINDLESS-DOMAINS-INCOMPLETE"};
    for (const auto& domain : artifact.additionalDomains) {
        if (domain.set >= device.limits.maxBoundDescriptorSets)
            return {false, "RHI-VULKAN-BINDLESS-SET-LIMIT"};
        for (const auto& binding : domain.layout.bindings) {
            // A cold pipeline may retain an explicitly declared ordinary
            // depth/comparison interface. The Root's native closure uses the
            // separate validator above and still rejects this resource domain.
            const bool depthDeclaration = binding.type == rhi::DescriptorType::SampledTexture
                ? binding.depthTexture
                : binding.type == rhi::DescriptorType::Sampler && binding.comparisonSampler;
            const auto* id = depthDeclaration
                ? rhi::semantics::OriginalBindlessOrdinaryDepthPipelineDeclaration::inspect(
                      rhi::Backend::Vulkan, binding)
                : inspectVulkanBindlessOrdinaryBinding(binding);
            if (id)
                return {false, id};
        }
    }
    for (const auto& reserved : artifact.reservedPerStage)
        if (reserved.sampledTextures || reserved.samplers || reserved.storageTextures
            || reserved.uniformBuffers || reserved.storageBuffers)
            return {false, "RHI-VULKAN-BINDLESS-DOMAINS-INCOMPLETE"};
    const auto& limits = device.limits;
    if (artifact.set >= limits.maxBoundDescriptorSets)
        return {false, "RHI-VULKAN-BINDLESS-SET-LIMIT"};
    if (std::uint64_t(artifact.snapshotMetadata.wordCount) * 4u > limits.maxStorageBufferRange)
        return {false, "RHI-VULKAN-BINDLESS-BUFFER-RANGE-LIMIT"};
    using Counts = std::array<std::uint64_t, 5>;
    const Counts perStageLimits{{limits.maxPerStageDescriptorSampledImages,
        limits.maxPerStageDescriptorSamplers,
        limits.maxPerStageDescriptorStorageImages,
        limits.maxPerStageDescriptorUniformBuffers,
        limits.maxPerStageDescriptorStorageBuffers}};
    const Counts totalLimits{{limits.maxDescriptorSetSampledImages,
        limits.maxDescriptorSetSamplers,
        limits.maxDescriptorSetStorageImages,
        limits.maxDescriptorSetUniformBuffers,
        limits.maxDescriptorSetStorageBuffers}};
    Counts total{};
    std::array<Counts, 3> stages{};
    const auto inspect = [&](const rhi::DescriptorLayoutDesc& layout) -> rhi::ValidationResult {
        for (const auto& binding : layout.bindings) {
            const auto type = rhi::bindlessResourceClass(binding.type);
            const auto mask = static_cast<std::uint32_t>(binding.stages);
            if (type >= rhi::kBindlessResourceClasses || !binding.arrayCount || !mask
                || (mask & ~7u) || binding.dynamicOffset)
                return {false, "RHI-VULKAN-BINDLESS-BINDING-ABI"};
            const auto countClass = type == 5u ? 4u : type;
            total[countClass] += binding.arrayCount;
            for (std::size_t stage = 0; stage < stages.size(); ++stage)
                if (mask & (1u << stage))
                    stages[stage][countClass] += binding.arrayCount;
            // Writable ordinary descriptors also require stage-side-effect features.
            if (binding.type == rhi::DescriptorType::StorageBuffer
                || binding.type == rhi::DescriptorType::StorageTexture) {
                if ((mask & 1u) && !device.enabled.vertexStoresAndAtomics)
                    return {false, "RHI-VULKAN-BINDLESS-STAGE-WRITES-NOT-ENABLED"};
                if ((mask & 2u) && !device.enabled.fragmentStoresAndAtomics)
                    return {false, "RHI-VULKAN-BINDLESS-STAGE-WRITES-NOT-ENABLED"};
            }
        }
        return {true, {}};
    };
    auto inspected = inspect(artifact.physicalLayout);
    if (!inspected.success)
        return inspected;
    for (const auto& domain : artifact.additionalDomains) {
        inspected = inspect(domain.layout);
        if (!inspected.success)
            return inspected;
    }
    for (std::size_t type = 0; type < total.size(); ++type) {
        if (total[type] > totalLimits[type])
            return {false, "RHI-VULKAN-BINDLESS-PIPELINE-DESCRIPTOR-LIMIT"};
        for (const auto& stage : stages)
            if (stage[type] > perStageLimits[type])
                return {false, "RHI-VULKAN-BINDLESS-STAGE-DESCRIPTOR-LIMIT"};
    }
    for (const auto& stage : stages)
        // Separate sampler descriptors are excluded from maxPerStageResources.
        if (stage[0] + stage[2] + stage[3] + stage[4] > limits.maxPerStageResources)
            return {false, "RHI-VULKAN-BINDLESS-STAGE-RESOURCE-LIMIT"};
    for (const auto& table : artifact.tables) {
        const auto found = std::find_if(artifact.physicalLayout.bindings.begin(),
            artifact.physicalLayout.bindings.end(),
            [&](const auto& b) {
                return b.binding == table.firstBinding;
            });
        if (found == artifact.physicalLayout.bindings.end())
            return {false, "RHI-VULKAN-BINDLESS-BINDING-ABI"};
        const auto resource = found->type == rhi::DescriptorType::SampledTexture
                || found->type == rhi::DescriptorType::Sampler
            ? VulkanIndexedResource::SampledImage
            : found->type == rhi::DescriptorType::StorageTexture
            ? VulkanIndexedResource::StorageImage
            : found->type == rhi::DescriptorType::UniformBuffer
            ? VulkanIndexedResource::UniformBuffer
            : VulkanIndexedResource::StorageBuffer;
        const auto feature = static_cast<std::size_t>(resource);
        if (table.nonUniform ? !device.enabled.nonUniform[feature]
                             : !device.enabled.dynamicallyUniform[feature])
            return {false, "RHI-VULKAN-BINDLESS-INDEXING-NOT-ENABLED"};
        if (found->type == rhi::DescriptorType::UniformBuffer
            && table.bufferLayout.minBindingSizeBytes > limits.maxUniformBufferRange)
            return {false, "RHI-VULKAN-BINDLESS-BUFFER-RANGE-LIMIT"};
        if ((found->type == rhi::DescriptorType::StorageBuffer
                || found->type == rhi::DescriptorType::ReadOnlyStorageBuffer)
            && table.bufferLayout.minBindingSizeBytes > limits.maxStorageBufferRange)
            return {false, "RHI-VULKAN-BINDLESS-BUFFER-RANGE-LIMIT"};
    }
    return {true, {}};
}

rhi::ValidationResult validateVulkanBindlessComputeRequirements(
    const VulkanDescriptorIndexingInspection& device,
    const rhi::BindlessShaderArtifact& artifact,
    const std::array<std::uint32_t, 3>& workgroup)
{
    const auto descriptors = validateVulkanBindlessDescriptorRequirements(device, artifact);
    if (!descriptors.success)
        return descriptors;
    const auto& limits = device.limits;
    for (std::size_t i = 0; i < 3; ++i)
        if (!workgroup[i] || workgroup[i] > limits.maxComputeWorkGroupSize[i])
            return {false, "RHI-VULKAN-BINDLESS-WORKGROUP-LIMIT"};
    const auto xy = std::uint64_t(workgroup[0]) * workgroup[1];
    if (xy > limits.maxComputeWorkGroupInvocations
        || xy * workgroup[2] > limits.maxComputeWorkGroupInvocations)
        return {false, "RHI-VULKAN-BINDLESS-WORKGROUP-LIMIT"};
    return {true, {}};
}

namespace {
rhi::ValidationResult validateBindlessStorageFormats(
    const VulkanRhiRuntime& runtime, const rhi::BindlessShaderArtifact& artifact)
{
    for (const auto& binding : artifact.physicalLayout.bindings) {
        if (binding.type != rhi::DescriptorType::StorageTexture)
            continue;
        auto* getFormat =
            vulkanNativePipelinesFunctionFrom<PFN_vkGetPhysicalDeviceFormatProperties>(
                runtime.getInstanceProcAddr("vkGetPhysicalDeviceFormatProperties"));
        const auto format = formatFor(binding.storageTextureFormat);
        VkFormatProperties properties{};
        if (getFormat && format != VK_FORMAT_UNDEFINED)
            getFormat(runtime.physicalDevice(), format, &properties);
        if (!(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
            return {false, "RHI-VULKAN-BINDLESS-STORAGE-FORMAT-UNSUPPORTED"};
    }
    return {true, {}};
}

core::pmr::Vector<std::uint32_t> moduleWords(
    const rhi::BindlessShaderPackage& package, const rhi::BindlessPackageModule& module)
{
    const auto& bytes = package.files()[module.spirvFile].bytes;
    core::pmr::Vector<std::uint32_t> words(
        bytes.size() / sizeof(std::uint32_t), &core::defaultCpuMemoryResource());
    std::memcpy(words.data(), bytes.data(), bytes.size());
    return words;
}
} // namespace

VulkanRhiNativeResourceResult VulkanRhiNativeResourceAllocator::createBindlessComputePayload(
    const rhi::BindlessShaderPackage& package, core::StringView entry)
{
    VulkanRhiNativeResourceResult result;
    if (!connected() || runtime_->syntheticRuntime()) {
        result.diagnostics = "RHI-VULKAN-BINDLESS-NATIVE-RUNTIME-REQUIRED";
        return result;
    }
    const auto selected =
        std::find_if(package.modules().begin(), package.modules().end(), [&](const auto& module) {
            return module.entry == entry;
        });
    if (selected == package.modules().end()
        || selected->reflection.reflection.entryPoints[0].stage != shader::ShaderStage::Compute) {
        result.diagnostics = "RHI-VULKAN-BINDLESS-COMPUTE-ENTRY";
        return result;
    }
    const auto& compiledEntry = selected->reflection.reflection.entryPoints[0];
    const auto validation =
        validateVulkanBindlessComputeRequirements(runtime_->descriptorIndexing(),
            package.artifact(),
            {{compiledEntry.computeWorkgroupSizeX,
                compiledEntry.computeWorkgroupSizeY,
                compiledEntry.computeWorkgroupSizeZ}});
    if (!validation.success) {
        result.diagnostics = validation.diagnostics;
        return result;
    }
    const auto formats = validateBindlessStorageFormats(*runtime_, package.artifact());
    if (!formats.success) {
        result.diagnostics = formats.diagnostics;
        return result;
    }
    const auto layout = rhi::bindlessPipelineLayout(package.artifact());
    // Copy into aligned words during preparation, never during recording.
    const auto words = moduleWords(package, *selected);
    const auto observe = [this](VkResult result) noexcept {
        runtime_->captureOriginalDeviceLoss(result);
    };
    return createComputePayload(
        runtime_, layout, selected->entry, words.data(), words.size(), *stats_, observe);
}

VulkanRhiNativeResourceResult VulkanRhiNativeResourceAllocator::createBindlessRenderPayload(
    std::shared_ptr<const rhi::BindlessShaderPackage> owner,
    const rhi::RenderPipelineDesc& authored,
    std::string_view vertexEntry,
    std::string_view fragmentEntry,
    const rhi::BindlessGraphicsPushRequest* push)
{
    VulkanRhiNativeResourceResult result;
    if (!owner || !owner->sharedOwnerMatches(owner)) {
        result.diagnostics = "RHI-BINDLESS-GRAPHICS-INTERFACE-ORIGINAL-OWNER";
        return result;
    }
    const auto& package = *owner;
    if (!connected() || runtime_->syntheticRuntime()) {
        result.diagnostics = "RHI-VULKAN-BINDLESS-NATIVE-RUNTIME-REQUIRED";
        return result;
    }
    const auto authoredValidation =
        rhi::validateBindlessAuthoredRenderState(authored, !fragmentEntry.empty());
    if (!authoredValidation.success) {
        result.diagnostics = authoredValidation.diagnostics;
        return result;
    }
    const auto requirements = validateVulkanBindlessDescriptorRequirements(
        runtime_->descriptorIndexing(), package.artifact());
    if (!requirements.success) {
        result.diagnostics = requirements.diagnostics;
        return result;
    }
    const auto formats = validateBindlessStorageFormats(*runtime_, package.artifact());
    if (!formats.success) {
        result.diagnostics = formats.diagnostics;
        return result;
    }
    rhi::ShaderPackageDesc interface;
    interface.label = package.artifact().physicalLayout.name;
    interface.generatedReflectionHydrated = true;
    auto layoutDesc = rhi::bindlessPipelineLayout(package.artifact());
    if (push) {
        if (const auto* id = push->diagnostic()) {
            result.diagnostics = id;
            return result;
        }
        rhi::BindlessGraphicsPipelineEntries entries;
        const auto composed = rhi::BindlessGraphicsPipelineEntries::compose(
            owner, vertexEntry, fragmentEntry, interface, layoutDesc, entries);
        if (!composed.success) {
            result.diagnostics = composed.diagnostics;
            return result;
        }
        if (const auto* id =
                rhi::semantics::OriginalBindlessPushConsumptionLowering::validateNativeSize(
                    interface.reflection.pushConstantByteCount,
                    push->maxBytes,
                    runtime_->descriptorIndexing().limits.maxPushConstantsSize)) {
            result.diagnostics = id;
            return result;
        }
    } else {
        if (!rhi::appendBindlessShaderEntry(
                package, vertexEntry, rhi::ShaderStage::Vertex, interface, result.diagnostics)
            || (!fragmentEntry.empty()
                && !rhi::appendBindlessShaderEntry(package,
                    fragmentEntry,
                    rhi::ShaderStage::Fragment,
                    interface,
                    result.diagnostics)))
            return result;
    }
    auto layout = createVulkanRhiPipelineLayout(layoutDesc);
    if (!layout) {
        result.diagnostics = "RHI-BINDLESS-PIPELINE-LAYOUT-INVALID";
        return result;
    }
    const auto reflected =
        rhi::validatePipelineLayoutAgainstShaderReflection(layoutDesc, interface.reflection);
    if (!reflected.success) {
        result.diagnostics = reflected.diagnostics;
        return result;
    }
    auto desc = authored;
    desc.layout = layout.get();
    desc.shaderPackage = &interface;
    desc.vertexShader = interface.entrypoints[0];
    if (!fragmentEntry.empty())
        desc.fragmentShader = interface.entrypoints[1];
    const auto lowered = rhi::semantics::lowerRenderPipelineState(
        rhi::semantics::nativeBackendCapabilityContract(rhi::Backend::Vulkan),
        ::arp::rhi::buildRenderPipelineLoweringInput(desc));
    if (!lowered.success) {
        result.diagnostics = lowered.diagnostics;
        return result;
    }
    auto* getFormat = vulkanNativePipelinesFunctionFrom<PFN_vkGetPhysicalDeviceFormatProperties>(
        runtime_->getInstanceProcAddr("vkGetPhysicalDeviceFormatProperties"));
    for (std::uint32_t i = 0; i < rhi::effectiveColorTargetCount(desc); ++i) {
        const auto format = formatFor(rhi::effectiveColorTargetAt(desc, i).format);
        VkFormatProperties properties{};
        if (getFormat && format != VK_FORMAT_UNDEFINED)
            getFormat(runtime_->physicalDevice(), format, &properties);
        if (!(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) {
            result.diagnostics = "RHI-VULKAN-BINDLESS-COLOR-FORMAT-UNSUPPORTED";
            return result;
        }
    }
    if (const auto depthFormat = rhi::effectiveDepthStencilFormat(desc);
        depthFormat != rhi::TextureFormat::Unknown) {
        const auto format = formatFor(depthFormat);
        VkFormatProperties properties{};
        if (getFormat && format != VK_FORMAT_UNDEFINED)
            getFormat(runtime_->physicalDevice(), format, &properties);
        if (!(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
            result.diagnostics = "RHI-VULKAN-BINDLESS-DEPTH-FORMAT-UNSUPPORTED";
            return result;
        }
    }
    const auto vertex =
        std::find_if(package.modules().begin(), package.modules().end(), [&](const auto& m) {
            return m.entry == vertexEntry;
        });
    const auto vertexWords = moduleWords(package, *vertex);
    if (fragmentEntry.empty())
        return createRenderPipelineFromBytes(
            desc, vertexWords.data(), vertexWords.size(), nullptr, 0);
    const auto fragment =
        std::find_if(package.modules().begin(), package.modules().end(), [&](const auto& m) {
            return m.entry == fragmentEntry;
        });
    const auto fragmentWords = moduleWords(package, *fragment);
    return createRenderPipelineFromBytes(
        desc, vertexWords.data(), vertexWords.size(), fragmentWords.data(), fragmentWords.size());
}

VulkanRhiNativeResourceResult VulkanRhiNativeResourceAllocator::createRenderPipeline(
    const rhi::RenderPipelineDesc& desc)
{
    if (!connected() || !desc.layout || !desc.shaderPackage || runtime_->syntheticRuntime())
        return createRenderPipelineFromBytes(desc, nullptr, 0, nullptr, 0);
    rhi::GeneratedShaderTargetInput input;
    const auto selected = rhi::selectGeneratedShaderPackageTarget(
        *desc.shaderPackage, shader::TargetBackend::SpirV, input);
    if (!selected.success) {
        VulkanRhiNativeResourceResult result;
        result.diagnostics = selected.diagnostics;
        return result;
    }
    const auto& words = *input.spirvWords;
    return createRenderPipelineFromBytes(
        desc, words.data(), words.size(), words.data(), words.size());
}

VulkanRhiNativeResourceResult VulkanRhiNativeResourceAllocator::createRenderPipelineFromBytes(
    const rhi::RenderPipelineDesc& desc,
    const std::uint32_t* vertexWords,
    std::size_t vertexCount,
    const std::uint32_t* fragmentWords,
    std::size_t fragmentCount)
{
    VulkanRhiNativeResourceResult result{
        false, core::pmr::String{&core::defaultCpuMemoryResource()}};
    if (!connected()) {
        result.diagnostics = "Vulkan RHI native render pipeline requires a native device";
        return result;
    }
    if (!desc.layout || !desc.shaderPackage) {
        result.diagnostics = "Vulkan RHI native render pipeline requires layout and shader package";
        return result;
    }
    if (desc.topology == rhi::PrimitiveTopology::PatchList) {
        result.diagnostics = "RHI-VULKAN-PATCH-LIST-TESSELLATION-ABI-NOT-LOWERED";
        return result;
    }
    const auto stateValidation = rhi::validateRenderPipelineState(desc);
    if (!stateValidation.success) {
        result.diagnostics = stateValidation.diagnostics;
        return result;
    }
    if (runtime_->syntheticRuntime()) {
        stats_->nativeShaderModuleCreateCount += desc.fragmentShader.entryPoint.empty() ? 1u : 2u;
        ++stats_->nativePipelineLayoutCreateCount;
        ++stats_->nativeRenderPassCreateCount;
        ++stats_->nativeRenderPipelineCreateCount;
        result.payload = arp::core::makeShared<VulkanRhiNativeResourcePayload>();
        result.success = true;
        return result;
    }

    const bool hasFragment =
        fragmentWords && fragmentCount && !desc.fragmentShader.entryPoint.empty();
    if (!hasFragment
        && (!stateValidation.depthOnlyStateValidated || fragmentWords || fragmentCount
            || !desc.fragmentShader.entryPoint.empty())) {
        result.diagnostics = "RHI-VULKAN-DEPTH-ONLY-FRAGMENT-ABI";
        return result;
    }

    const auto rasterizationSamples = sampleCountFor(desc.multisample.sampleCount);
    if (rasterizationSamples == static_cast<VkSampleCountFlagBits>(0)) {
        result.diagnostics = "Vulkan RHI native render pipeline MSAA sample count is unsupported";
        return result;
    }

    auto* createRenderPass = vulkanNativePipelinesFunctionFrom<PFN_vkCreateRenderPass>(
        runtime_->getDeviceProcAddr("vkCreateRenderPass"));
    auto* createGraphicsPipelines =
        vulkanNativePipelinesFunctionFrom<PFN_vkCreateGraphicsPipelines>(
            runtime_->getDeviceProcAddr("vkCreateGraphicsPipelines"));
    auto* destroyRenderPass = vulkanNativePipelinesFunctionFrom<PFN_vkDestroyRenderPass>(
        runtime_->getDeviceProcAddr("vkDestroyRenderPass"));
    if (!createRenderPass || !createGraphicsPipelines || !destroyRenderPass) {
        result.diagnostics = "Vulkan RHI native render pipeline missing Vulkan entrypoints";
        return result;
    }

    const auto observe = [this](VkResult result) noexcept {
        runtime_->captureOriginalDeviceLoss(result);
    };
    auto layoutBuild = createPipelineLayout(*runtime_, desc.layout->desc(), *stats_, observe);
    if (!layoutBuild.success) {
        result.diagnostics = layoutBuild.diagnostics;
        return result;
    }

    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
    NativePipelineObjects objects(*runtime_);
    auto& vertexModule = objects.vertex;
    vertexModule =
        createShaderModule(*runtime_, vertexWords, vertexCount, *stats_, diagnostics, observe);
    if (!vertexModule) {
        result.diagnostics = diagnostics;
        return result;
    }
    auto& fragmentModule = objects.fragment;
    fragmentModule = hasFragment
        ? createShaderModule(*runtime_, fragmentWords, fragmentCount, *stats_, diagnostics, observe)
        : VK_NULL_HANDLE;
    if (hasFragment && !fragmentModule) {
        result.diagnostics = diagnostics;
        return result;
    }

    const bool depthOnlyRenderPipeline = stateValidation.depthOnlyStateValidated;
    const auto colorTargetCount =
        depthOnlyRenderPipeline ? 0u : rhi::effectiveColorTargetCount(desc);
    const auto& compatibility = desc.renderPassCompatibility;
    const bool hasCompatibility = compatibility.enabled();
    const auto renderPassColorCount = hasCompatibility
        ? static_cast<std::uint32_t>(compatibility.colorAttachmentFormats.size())
        : colorTargetCount;
    core::pmr::Vector<VkAttachmentDescription> attachments{&core::defaultCpuMemoryResource()};
    attachments.resize(renderPassColorCount
        + (rhi::isDepthStencilFormat(hasCompatibility ? compatibility.depthStencilFormat
                                                      : rhi::effectiveDepthStencilFormat(desc))
                ? 1u
                : 0u));
    core::pmr::Vector<VkAttachmentReference> colorAttachmentRefs{&core::defaultCpuMemoryResource()};
    const auto depthFormat = hasCompatibility ? compatibility.depthStencilFormat
                                              : rhi::effectiveDepthStencilFormat(desc);
    const bool hasDepthStencilAttachment = rhi::isDepthStencilFormat(depthFormat);
    std::uint32_t attachmentCount = renderPassColorCount;
    for (std::uint32_t index = 0u; index < renderPassColorCount; ++index) {
        const auto format = hasCompatibility ? compatibility.colorAttachmentFormats[index]
                                             : rhi::effectiveColorTargetAt(desc, index).format;
        auto& attachment = attachments[index];
        attachment.format = formatFor(format);
        if (attachment.format == VK_FORMAT_UNDEFINED) {

            result.diagnostics =
                "Vulkan RHI pipeline color attachment format has no native lowering";
            return result;
        }
        attachment.samples = rasterizationSamples;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }

    VkAttachmentReference depthAttachmentRef{};
    if (hasDepthStencilAttachment) {
        const auto depthAttachmentIndex = attachmentCount;
        attachments[depthAttachmentIndex].format = formatFor(depthFormat);
        if (attachments[depthAttachmentIndex].format == VK_FORMAT_UNDEFINED) {

            result.diagnostics = "Vulkan RHI pipeline depth target format has no native lowering";
            return result;
        }
        attachments[depthAttachmentIndex].samples = rasterizationSamples;
        attachments[depthAttachmentIndex].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[depthAttachmentIndex].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[depthAttachmentIndex].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[depthAttachmentIndex].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[depthAttachmentIndex].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[depthAttachmentIndex].finalLayout =
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthAttachmentRef.attachment = depthAttachmentIndex;
        depthAttachmentRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        ++attachmentCount;
    }

    std::pmr::vector<VkSubpassDescription> subpasses{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::pmr::Vector<VkAttachmentReference>> subpassColorRefs{
        &core::defaultCpuMemoryResource()};
    subpassColorRefs.resize(rhi::RenderPassCompatibilityDesc::kMaxSubpasses);
    core::pmr::Vector<core::pmr::Vector<VkAttachmentReference>> subpassInputRefs{
        &core::defaultCpuMemoryResource()};
    subpassInputRefs.resize(rhi::RenderPassCompatibilityDesc::kMaxSubpasses);
    std::array<VkAttachmentReference, rhi::RenderPassCompatibilityDesc::kMaxSubpasses>
        subpassDepthRefs{};
    std::pmr::vector<VkSubpassDependency> dependencies{&core::defaultCpuMemoryResource()};

    if (hasCompatibility) {
        subpasses.resize(compatibility.subpasses.size());
        for (std::uint32_t sp = 0u; sp < static_cast<std::uint32_t>(compatibility.subpasses.size());
            ++sp) {
            const auto& source = compatibility.subpasses[sp];
            auto& colorRefs = subpassColorRefs[sp];
            auto& inputRefs = subpassInputRefs[sp];
            for (const auto index : source.colorAttachmentIndices) {
                if (index >= renderPassColorCount) {

                    result.diagnostics =
                        "Vulkan RHI pipeline compatible color subpass index is out of range";
                    return result;
                }
                colorRefs.push_back({index, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
            }
            for (const auto index : source.inputAttachmentIndices) {
                if (index >= renderPassColorCount) {

                    result.diagnostics =
                        "Vulkan RHI pipeline compatible input subpass index is out of range";
                    return result;
                }
                inputRefs.push_back({index, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            }
            auto& native = subpasses[sp];
            native.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            native.colorAttachmentCount = static_cast<std::uint32_t>(colorRefs.size());
            native.pColorAttachments = colorRefs.empty() ? nullptr : colorRefs.data();
            native.inputAttachmentCount = static_cast<std::uint32_t>(inputRefs.size());
            native.pInputAttachments = inputRefs.empty() ? nullptr : inputRefs.data();
            if (source.useDepthStencilAttachment) {
                if (!hasDepthStencilAttachment) {

                    result.diagnostics =
                        "Vulkan RHI compatible subpass requires a depth attachment";
                    return result;
                }
                subpassDepthRefs[sp] = depthAttachmentRef;
                native.pDepthStencilAttachment = &subpassDepthRefs[sp];
            }
            if (source.readDepthInputAttachment) {

                result.diagnostics =
                    "Vulkan RHI pipeline compatible depth input attachment lowering is unsupported";
                return result;
            }
        }
        dependencies.reserve(compatibility.subpassDependencies.size());
        for (const auto& source : compatibility.subpassDependencies) {
            VkSubpassDependency dependency{};
            dependency.srcSubpass = source.srcSubpass;
            dependency.dstSubpass = source.dstSubpass;
            dependency.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
            dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            dependency.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
            dependency.srcAccessMask =
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            dependency.dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT
                | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            dependencies.push_back(dependency);
        }
        const auto& selected = compatibility.subpasses[desc.subpassIndex];
        colorAttachmentRefs.resize(selected.colorAttachmentIndices.size());
        for (std::uint32_t index = 0u; index < colorTargetCount; ++index) {
            colorAttachmentRefs[index] = {
                selected.colorAttachmentIndices[index], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        }
    } else {
        subpasses.resize(1u);
        auto& colorRefs = subpassColorRefs[0];
        colorRefs.resize(colorTargetCount);
        for (std::uint32_t index = 0u; index < colorTargetCount; ++index) {
            colorRefs[index] = {index, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        }
        subpasses[0].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpasses[0].colorAttachmentCount = colorTargetCount;
        subpasses[0].pColorAttachments = colorRefs.empty() ? nullptr : colorRefs.data();
        if (hasDepthStencilAttachment) {
            subpasses[0].pDepthStencilAttachment = &depthAttachmentRef;
        }
        colorAttachmentRefs = colorRefs;
    }

    VkRenderPassCreateInfo renderPassInfo{};
    renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    renderPassInfo.attachmentCount = attachmentCount;
    renderPassInfo.pAttachments = attachments.data();
    renderPassInfo.subpassCount = static_cast<std::uint32_t>(subpasses.size());
    renderPassInfo.pSubpasses = subpasses.data();
    renderPassInfo.dependencyCount = static_cast<std::uint32_t>(dependencies.size());
    renderPassInfo.pDependencies = dependencies.empty() ? nullptr : dependencies.data();

    auto& renderPass = objects.renderPass;
    const auto renderPassCreated =
        createRenderPass(runtime_->logicalDevice(), &renderPassInfo, nullptr, &renderPass);
    observe(renderPassCreated);
    if (renderPassCreated != VK_SUCCESS) {

        result.diagnostics =
            vulkanNativePipelinesVkFailure("vkCreateRenderPass", renderPassCreated);
        return result;
    }
    ++stats_->nativeRenderPassCreateCount;

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertexModule;
    stages[0].pName = desc.vertexShader.entryPoint.c_str();
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragmentModule;
    stages[1].pName = desc.fragmentShader.entryPoint.c_str();

    core::pmr::Vector<VkVertexInputBindingDescription> vertexBindings{
        &core::defaultCpuMemoryResource()};
    core::pmr::Vector<VkVertexInputAttributeDescription> vertexAttributes{
        &core::defaultCpuMemoryResource()};
    vertexBindings.reserve(desc.vertexBuffers.size());
    for (const auto& vertexBuffer : desc.vertexBuffers) {
        const VkVertexInputRate rate = (vertexBuffer.inputRate == rhi::VertexInputRate::Instance)
            ? VK_VERTEX_INPUT_RATE_INSTANCE
            : VK_VERTEX_INPUT_RATE_VERTEX;
        vertexBindings.push_back({
            vertexBuffer.slot,
            vertexBuffer.strideBytes,
            rate,
        });
        for (const auto& attribute : vertexBuffer.attributes) {
            vertexAttributes.push_back({
                attribute.shaderLocation,
                vertexBuffer.slot,
                vertexFormatFor(attribute.format),
                attribute.offsetBytes,
            });
        }
    }

    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = static_cast<std::uint32_t>(vertexBindings.size());
    vertexInput.pVertexBindingDescriptions =
        vertexBindings.empty() ? nullptr : vertexBindings.data();
    vertexInput.vertexAttributeDescriptionCount =
        static_cast<std::uint32_t>(vertexAttributes.size());
    vertexInput.pVertexAttributeDescriptions =
        vertexAttributes.empty() ? nullptr : vertexAttributes.data();

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = topologyFor(desc.topology);

    VkViewport viewport{};
    viewport.x = desc.hasViewport ? desc.viewport.x : 0.0f;
    viewport.y = desc.hasViewport ? desc.viewport.y : 0.0f;
    viewport.width = desc.hasViewport ? desc.viewport.width : 1.0f;
    viewport.height = desc.hasViewport ? desc.viewport.height : 1.0f;
    viewport.minDepth = desc.hasViewport ? desc.viewport.minDepth : 0.0f;
    viewport.maxDepth = desc.hasViewport ? desc.viewport.maxDepth : 1.0f;

    VkRect2D scissor{};
    scissor.offset = {
        desc.hasScissor ? desc.scissor.x : 0,
        desc.hasScissor ? desc.scissor.y : 0,
    };
    scissor.extent = {
        desc.hasScissor ? desc.scissor.width : 1u,
        desc.hasScissor ? desc.scissor.height : 1u,
    };

    // Dynamic viewport/scissor: when the pipeline opts in via
    // desc.dynamicViewportScissor, Vulkan must emit
    // VkPipelineDynamicStateCreateInfo with VK_DYNAMIC_STATE_VIEWPORT +
    // VK_DYNAMIC_STATE_SCISSOR. The viewport/scissor values above are then
    // ignored at draw time; the actual values come from
    // vkCmdSetViewport / vkCmdSetScissor issued by the render pass encoder.
    // The VkPipelineViewportStateCreateInfo still requires viewportCount=1
    // and scissorCount=1 (Vulkan spec: counts are static, only the data
    // pointers may be null when the state is dynamic), but pViewports /
    // pScissors are left null so Vulkan does not read the dummy values.
    // L2 validation (validateRenderPipelineState in gpu_pipeline.h) rejects
    // mixing dynamicViewportScissor with hasViewport/hasScissor, so reaching
    // here with dynamicViewportScissor=true implies hasViewport=hasScissor=false.
    VkPipelineDynamicStateCreateInfo dynamicState{};
    VkDynamicState dynamicStates[2] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
    };
    if (desc.dynamicViewportScissor) {
        dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamicState.dynamicStateCount = 2;
        dynamicState.pDynamicStates = dynamicStates;
    }

    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.pViewports = desc.dynamicViewportScissor ? nullptr : &viewport;
    viewportState.scissorCount = 1;
    viewportState.pScissors = desc.dynamicViewportScissor ? nullptr : &scissor;

    VkPipelineRasterizationStateCreateInfo rasterization{};
    rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterization.polygonMode = VK_POLYGON_MODE_FILL;
    rasterization.cullMode = cullModeFor(desc.cullMode);
    rasterization.frontFace = frontFaceFor(desc.frontFace);
    rasterization.depthBiasEnable = desc.depthStencil.depthBiasEnabled ? VK_TRUE : VK_FALSE;
    rasterization.depthBiasConstantFactor = desc.depthStencil.depthBiasConstantFactor;
    rasterization.depthBiasClamp = desc.depthStencil.depthBiasClamp;
    rasterization.depthBiasSlopeFactor = desc.depthStencil.depthBiasSlopeFactor;
    rasterization.lineWidth = 1.0f;

    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = desc.depthStencil.depthTestEnabled ? VK_TRUE : VK_FALSE;
    depthStencil.depthWriteEnable = desc.depthStencil.depthWriteEnabled ? VK_TRUE : VK_FALSE;
    depthStencil.depthCompareOp = vulkanNativePipelinesCompareOpFor(desc.depthStencil.depthCompare);
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = desc.depthStencil.stencilEnabled ? VK_TRUE : VK_FALSE;
    depthStencil.front = stencilFaceFor(desc.depthStencil.front, desc.depthStencil);
    depthStencil.back = stencilFaceFor(desc.depthStencil.back, desc.depthStencil);

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    VkSampleMask sampleMask =
        static_cast<VkSampleMask>(desc.multisample.sampleMask & 0xffffffffull);
    multisample.rasterizationSamples = rasterizationSamples;
    multisample.pSampleMask = &sampleMask;
    multisample.alphaToCoverageEnable =
        desc.multisample.alphaToCoverageEnabled ? VK_TRUE : VK_FALSE;

    const auto colorBlendTargetCount = rhi::effectiveColorTargetCount(desc);
    core::pmr::Vector<VkPipelineColorBlendAttachmentState> colorBlendAttachments{
        &core::defaultCpuMemoryResource()};
    colorBlendAttachments.resize(colorBlendTargetCount);
    for (std::uint32_t index = 0; index < colorBlendTargetCount; ++index) {
        const auto target = rhi::effectiveColorTargetAt(desc, index);
        auto& attachment = colorBlendAttachments[index];
        attachment.blendEnable = target.blendEnabled ? VK_TRUE : VK_FALSE;
        attachment.srcColorBlendFactor = blendFactorFor(target.colorBlend.sourceFactor);
        attachment.dstColorBlendFactor = blendFactorFor(target.colorBlend.destinationFactor);
        attachment.colorBlendOp = blendOpFor(target.colorBlend.operation);
        attachment.srcAlphaBlendFactor = blendFactorFor(target.alphaBlend.sourceFactor);
        attachment.dstAlphaBlendFactor = blendFactorFor(target.alphaBlend.destinationFactor);
        attachment.alphaBlendOp = blendOpFor(target.alphaBlend.operation);
        attachment.colorWriteMask = colorWriteMaskFor(target.writeMask);
    }

    VkPipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.attachmentCount = depthOnlyRenderPipeline ? 0u : colorBlendTargetCount;
    colorBlend.pAttachments = depthOnlyRenderPipeline ? nullptr : colorBlendAttachments.data();

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = hasFragment ? 2u : 1u;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterization;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pColorBlendState = &colorBlend;
    // Only wire pDynamicState when the pipeline opts into dynamic
    // viewport/scissor. Leaving it null for static pipelines preserves the
    // existing behavior of all 20 WoCC pipelines (they set hasViewport /
    // hasScissor, not dynamicViewportScissor).
    pipelineInfo.pDynamicState = desc.dynamicViewportScissor ? &dynamicState : nullptr;
    pipelineInfo.layout = layoutBuild.layout;
    pipelineInfo.renderPass = renderPass;
    // Subpass index: 0 = first/only subpass (default). Non-zero targets a
    // later subpass in a multi-subpass render pass; the throwaway renderPass
    // above is single-subpass, so non-zero subpassIndex requires a compatible
    // multi-subpass render pass (Prototype: renderer does not yet author
    // non-zero subpassIndex pipelines).
    pipelineInfo.subpass = desc.subpassIndex;

    auto& pipeline = objects.pipeline;
    const auto pipelineCreated =
        runtime_->createCachedGraphicsPipeline(createGraphicsPipelines, pipelineInfo, pipeline);
    observe(pipelineCreated);

    if (pipelineCreated != VK_SUCCESS) {

        result.diagnostics =
            vulkanNativePipelinesVkFailure("vkCreateGraphicsPipelines", pipelineCreated);
        return result;
    }

    ++stats_->nativeRenderPipelineCreateCount;
    const auto pushConstantStages = desc.layout->desc().pushConstantRanges.empty()
        ? 0u
        : vulkanNativePipelinesShaderStagesFor(
              desc.layout->desc().pushConstantRanges.front().stages);
    result.payload = arp::core::makeShared<NativePipelinePayload>(runtime_,
        pipeline,
        layoutBuild.layout,
        renderPass,
        pushConstantStages,
        std::move(layoutBuild.descriptorSetLayouts));
    layoutBuild.releaseLayout();
    layoutBuild.descriptorSetLayouts.clear();
    objects.releasePipeline();
    result.success = true;
    return result;
}

VulkanRhiNativeResourceResult VulkanRhiNativeResourceAllocator::createComputePipeline(
    const rhi::ComputePipelineDesc& desc)
{
    VulkanRhiNativeResourceResult result;
    if (!connected()) {
        result.diagnostics = "Vulkan RHI native compute pipeline requires a native device";
        return result;
    }
    if (!desc.layout || !desc.shaderPackage) {
        result.diagnostics =
            "Vulkan RHI native compute pipeline requires layout and shader package";
        return result;
    }
    if (runtime_->syntheticRuntime()) {
        ++stats_->nativeShaderModuleCreateCount;
        ++stats_->nativePipelineLayoutCreateCount;
        ++stats_->nativeComputePipelineCreateCount;
        result.payload = arp::core::makeShared<VulkanRhiNativeResourcePayload>();
        result.success = true;
        return result;
    }
    rhi::GeneratedShaderTargetInput input;
    const auto selected = rhi::selectGeneratedShaderPackageTarget(
        *desc.shaderPackage, shader::TargetBackend::SpirV, input);
    if (!selected.success) {
        result.diagnostics = selected.diagnostics;
        return result;
    }
    const auto& words = *input.spirvWords;
    return createComputePipelineFromBytes(desc, words.data(), words.size());
}

VulkanRhiNativeResourceResult VulkanRhiNativeResourceAllocator::createComputePipelineFromBytes(
    const rhi::ComputePipelineDesc& desc, const std::uint32_t* words, std::size_t count)
{
    VulkanRhiNativeResourceResult result;
    if (!connected() || runtime_->syntheticRuntime() || !desc.layout || !desc.shaderPackage
        || !words || !count) {
        result.diagnostics = "RHI-VULKAN-ORIGINAL-COMPUTE-BYTES-INVALID";
        return result;
    }
    const auto observe = [this](VkResult result) noexcept {
        runtime_->captureOriginalDeviceLoss(result);
    };
    return createComputePayload(runtime_,
        desc.layout->desc(),
        desc.computeShader.entryPoint,
        words,
        count,
        *stats_,
        observe);
}

} // namespace arp::rhi_vulkan

// Vulkan original bindless command
namespace arp::rhi_vulkan {
using namespace rhi;

namespace {
// Same complete custody count before the public seal claim and at command
// preparation. A rejected cold owner budget must leave the original Root usable.
std::uint64_t rootFenceSubmissionOwners(const VulkanBindlessRootNativeClosure& closure,
    std::uint64_t reservationOwners,
    const OriginalCommandBufferReadbackBinding& binding,
    const VulkanOriginalBindlessGraphicsPass* graphics = nullptr,
    const VulkanBindlessRootNativeClosure* next = nullptr,
    std::size_t clearPasses = 0u,
    const VulkanBindlessRootNativeClosure* final = nullptr) noexcept
{
    return std::uint64_t(closure.retainedOwnerCount()) + reservationOwners
        + binding.originalProgram()->retainedOwnerCount()
        + OriginalCommandBufferReadbackBinding::retainedOwnerCount + 2u
        + (graphics ? graphics->retainedOwnerCount() : 0u)
        + (next ? next->retainedOwnerCount() + clearPasses * 4u + 6u : 0u)
        + (final ? final->retainedOwnerCount() : 0u);
}
} // namespace

// Retains the existing command and its original transaction/Result observations.
// The original custody owns the seal,
// journal, closure, pass and Result; the queue pool remains the only in-flight
// owner after caller drop. No wrapper completion flag can commit the journal.
class VulkanOriginalBindlessGraphicsExecutionView final : public OriginalBindlessGraphicsExecution {
    friend class VulkanBindlessCrossExtension;

    class ConstructionKey {
        friend class VulkanBindlessCrossExtension;
        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };

public:
    static std::shared_ptr<VulkanOriginalBindlessGraphicsExecutionView> share(
        core::UniquePtr<VulkanOriginalBindlessGraphicsExecutionView> view)
    {
        return shareOriginal(std::move(view));
    }

    VulkanOriginalBindlessGraphicsExecutionView(
        ConstructionKey, std::size_t diagnostics, std::uint32_t version)
        : version_(version)
    {
        diagnostic_.reserve(diagnostics);
    }

    const char* cancel() const noexcept override
    {
        if (!command_)
            return "RHI-BINDLESS-GRAPHICS-EXECUTION-CANCELLED";
        if (command_->impl_->submitted || command_->impl_->originalSubmissionUnproven)
            return "RHI-BINDLESS-GRAPHICS-EXECUTION-CANCEL-IN-FLIGHT";
        command_.reset();
        return nullptr;
    }

    bool pollCompletion() const noexcept override
    {
        if (!command_)
            return false;
        const bool done = command_->submittedFenceCompleted();
        if (done)
            retireCompletedVulkanRhiSubmittedCommands(*command_->runtime());
        return done;
    }

    bool recordingProven() const noexcept override { return command_ && command_->impl_->ended; }

    bool submissionCompleted() const noexcept override
    {
        return command_ && command_->impl_->submitFenceCompleted && !completionDiagnostic();
    }

    const char* completionDiagnostic() const noexcept override
    {
        if (!command_)
            return "RHI-BINDLESS-GRAPHICS-EXECUTION-CANCELLED";
        // The original native completion releases custody after committing the
        // journal. Read the same retained transaction/Result after that drain;
        // never preserve a wrapper-only completion flag or extend pass custody.
        return command_->impl_->submitFenceCompleted && transaction_ && result_
                && transaction_->status() == OriginalCommandStateTransaction::Status::Committed
                && result_->publishedBytes()
            ? nullptr
            : "RHI-BINDLESS-GRAPHICS-EXECUTION-COMPLETION-UNPROVEN";
    }

protected:
    std::uint32_t executionContractVersion() const noexcept override { return version_; }

    const char* recordOriginal() const noexcept override
    {
        if (!command_)
            return "RHI-BINDLESS-GRAPHICS-EXECUTION-CANCELLED";
        auto custody = std::dynamic_pointer_cast<VulkanOriginalBindlessCommand>(
            command_->impl_->originalBindlessCustody);
        if (!custody || custody->command_ != command_.get()
            || custody->phase_ != OriginalCommandNativeLifecycleContract::Phase::Claimed)
            return "RHI-BINDLESS-GRAPHICS-EXECUTION-RECORD-PHASE";
        try {
            core::CpuMemoryQuotaScope scope(originalMetadataQuota());
            if (custody->record(*command_, diagnostic_))
                return nullptr;
        } catch (const std::bad_alloc&) {
            command_.reset();
            return "RHI-BINDLESS-GRAPHICS-EXECUTION-DIAGNOSTIC-CAPACITY";
        }
        command_.reset();
        return diagnostic_.c_str();
    }

    const char* submitOriginal() const noexcept override
    {
        if (!command_)
            return "RHI-BINDLESS-GRAPHICS-EXECUTION-CANCELLED";
        if (!command_->impl_->ended || command_->impl_->submitted
            || command_->impl_->originalSubmissionUnproven)
            return "RHI-BINDLESS-GRAPHICS-EXECUTION-SUBMIT-PHASE";
        try {
            core::CpuMemoryQuotaScope scope(originalMetadataQuota());
            return command_->submit(diagnostic_) ? nullptr : diagnostic_.c_str();
        } catch (const std::bad_alloc&) {
            return "RHI-BINDLESS-GRAPHICS-EXECUTION-DIAGNOSTIC-CAPACITY";
        }
    }

private:
    const std::uint32_t version_;
    mutable std::shared_ptr<VulkanRhiNativeCommandPayload> command_;
    std::shared_ptr<const OriginalCommandStateTransaction> transaction_;
    std::shared_ptr<const OriginalCommandBufferReadbackResultSnapshot> result_;
    mutable core::pmr::String diagnostic_{&core::defaultCpuMemoryResource()};
};

std::shared_ptr<const OriginalBindlessGraphicsExecution>
VulkanBindlessCrossExtension::prepareOriginalGraphicsExecutionPayload(GpuDevice& device,
    const OriginalBindlessGraphicsExecutionInputs& inputs,
    const OriginalBindlessGraphicsExecutionBudget& budget,
    core::pmr::String& diagnostic) const
{
    const auto fail =
        [&](const char* id) -> std::shared_ptr<const OriginalBindlessGraphicsExecution> {
        diagnostic = id;
        return {};
    };
    const char* id = nullptr;
    try {
        core::CpuMemoryQuotaScope scope(inputs.viewQuota);
        auto view = VulkanOriginalBindlessGraphicsExecutionView::share(
            core::makeUnique<VulkanOriginalBindlessGraphicsExecutionView>(
                VulkanOriginalBindlessGraphicsExecutionView::ConstructionKey{},
                budget.maxDiagnosticBytes,
                budget.intent.contractVersion));
        core::pmr::Vector<std::shared_ptr<const VulkanOriginalGeometryContent>> geometry{
            &core::defaultCpuMemoryResource()};
        geometry.reserve(inputs.geometryCount);
        for (std::size_t i = 0u; i < inputs.geometryCount; ++i) {
            auto actor =
                std::dynamic_pointer_cast<const VulkanOriginalGeometryContent>(inputs.geometry[i]);
            if ((id = VulkanOriginalGeometryContent::validateOriginal(actor)))
                return fail(id);
            geometry.push_back(std::move(actor));
        }
        core::pmr::Vector<std::shared_ptr<const VulkanOriginalGeometryContent>> shader{
            &core::defaultCpuMemoryResource()};
        if ((id = OriginalBindlessInitializedShaderContract::project(
                 budget.closure.initializedShader,
                 inputs.initializedShader,
                 inputs.initializedShaderCount,
                 shader)))
            return fail(id);
        auto closure = VulkanBindlessRootNativeClosure::prepareOriginal(inputs.root,
            inputs.inventory,
            device,
            budget.closure,
            inputs.closureQuota,
            id,
            {geometry.data(), geometry.size(), shader.data(), shader.size()});
        if (!closure)
            return fail(id);
        if ((id = OriginalBindlessInitializedGraphicsContract::inspectNative(
                 closure, inputs.readback->originalProgram(), inputs.initializedGraphics)))
            return fail(id);
        auto pass = VulkanOriginalBindlessGraphicsPass::prepareOriginal(closure,
            inputs.transaction,
            inputs.readback->originalProgram(),
            device,
            budget.pass,
            inputs.passCapacity,
            inputs.passQuota,
            id);
        if (!pass)
            return fail(id);
        if (budget.closure.contractVersion == 3u)
            if ((id = VulkanOriginalBindlessCommand::validateGeometryFetch(
                     closure, inputs.readback->originalProgram(), budget.fetch)))
                return fail(id);
        const auto reservationOwners = std::uint64_t(inputs.transaction->retainedOwnerCount())
            + OriginalCommandRecordingSeal::additionalOwnerCountFor(budget.lifecycle)
            + OriginalCommandLifecycleReservation::additionalOwnerCount;
        const auto baseOwners =
            rootFenceSubmissionOwners(*closure, reservationOwners, *inputs.readback, pass.get());
        if (baseOwners > budget.lifecycle.maxSubmissionOwners
            || OriginalBindlessRootReadbackSequence::additionalOwnerBound(inputs.readbacks)
                > budget.lifecycle.maxSubmissionOwners - baseOwners)
            return fail("RHI-VULKAN-ROOT-FENCE-OWNER-CAPACITY");
        auto seal = OriginalCommandRecordingSeal::prepareOriginal(
            inputs.transaction, device, budget.lifecycle, inputs.submissionQuota, {}, id);
        if (!seal)
            return fail(id);
        auto reservation =
            OriginalCommandLifecycleReservation::prepareOriginal(seal, budget.capacity, id);
        if (!reservation)
            return fail(id);
        view->command_ = VulkanOriginalBindlessCommand::prepareOriginal(closure,
            reservation,
            inputs.readback,
            device,
            diagnostic,
            pass,
            budget.fetch,
            true,
            {},
            {},
            {},
            inputs.readbacks);
        if (!view->command_)
            return {};
        view->transaction_ = inputs.transaction;
        view->result_ = inputs.readback->originalResult();
        diagnostic.clear();
        return view;
    } catch (const std::bad_alloc&) {
        return fail("RHI-BINDLESS-GRAPHICS-EXECUTION-VIEW-CAPACITY");
    }
}

VulkanOriginalBindlessCommand::VulkanOriginalBindlessCommand(ConstructionKey,
    std::shared_ptr<const Closure> closure,
    std::shared_ptr<const Reservation> reservation,
    std::shared_ptr<const Binding> binding,
    BindlessFaultSubmissionLease fault,
    std::shared_ptr<const VulkanOriginalBindlessGraphicsPass> graphics,
    std::shared_ptr<const Closure> nextClosure,
    std::shared_ptr<const Closure> finalClosure,
    const rhi::OriginalBindlessRootReadbackSequence::Input& readbackInput,
    const OriginalBindlessRootNativeSequence<Closure>::Input& rootInput,
    const PassInput& passInput)
    : roots_({std::move(closure), std::move(nextClosure), std::move(finalClosure)}, rootInput),
      closure_(roots_.atOrEmpty(0u)), nextClosure_(roots_.atOrEmpty(1u)),
      finalClosure_(roots_.atOrEmpty(2u)), reservation_(std::move(reservation)),
      readbacks_(std::move(binding), readbackInput), binding_(readbacks_.faultBinding()),
      graphics_(std::move(graphics)), fault_(std::move(fault))
{
    producedPasses_.reserve(passInput.count);
    for (std::size_t i = 0u; i < passInput.count; ++i)
        producedPasses_.push_back(passInput.passes[i]);
}

VulkanOriginalBindlessCommand::~VulkanOriginalBindlessCommand()
{
    for (auto& pass : clearPasses_)
        destroyVulkanRhiNativeRenderPassResources(*closure_->runtime_, pass.native);
    if (phase_ == Life::Phase::Claimed || phase_ == Life::Phase::RecordingPending
        || phase_ == Life::Phase::Recorded || phase_ == Life::Phase::SubmitReserved)
        reservation_->originalSeal()->rollbackOriginalRecordingPlan();
    else if (phase_ != Life::Phase::Completed)
        reservation_->originalSeal()->invalidateOriginalOwnership();
}

const char* VulkanOriginalBindlessCommand::advance(Life::Event event) noexcept
{
    const auto transition = Life::inspectTransition(phase_, event);
    if (!transition.accepted())
        return transition.diagnostic;
    phase_ = transition.next;
    return nullptr;
}

const char* VulkanOriginalBindlessCommand::validateGeometryFetch(
    const std::shared_ptr<const Closure>& closure,
    const std::shared_ptr<const rhi::OriginalCommandStreamProgram>& program,
    const rhi::OriginalIndexedDrawFetchContract::Budget& fetch) noexcept
{
    if (fetch.contractVersion != 2u)
        return "RHI-VULKAN-GEOMETRY-FENCE-FETCH-VERSION";
    const auto fetched =
        program->inspectInitializedGeometry(fetch, [&](std::size_t source) noexcept {
            return closure->initializedGeometry(source);
        });
    if (fetched.diagnostic)
        return fetched.diagnostic;
    if (!fetched.draws || !fetched.streams || !fetched.analyzedIndices)
        return "RHI-VULKAN-GEOMETRY-FENCE-FETCH-COVERAGE";
    return nullptr;
}

std::shared_ptr<VulkanRhiNativeCommandPayload> VulkanOriginalBindlessCommand::prepareOriginal(
    std::shared_ptr<const Closure> closure,
    std::shared_ptr<const Reservation> reservation,
    std::shared_ptr<const Binding> binding,
    GpuDevice& device,
    core::pmr::String& diagnostic,
    std::shared_ptr<const VulkanOriginalBindlessGraphicsPass> graphics,
    const OriginalIndexedDrawFetchContract::Budget& geometryFetch,
    bool deferRecording,
    std::shared_ptr<const Closure> nextClosure,
    std::shared_ptr<core::AtomicCapacityBudget> attachmentCapacity,
    std::shared_ptr<const Closure> finalClosure,
    const rhi::OriginalBindlessRootReadbackSequence::Input& readbackInput,
    const OriginalBindlessRootNativeSequence<Closure>::Input& rootInput,
    const PassInput& passInput,
    const OriginalBindlessProducedGeometryInputs& producedGeometry)
{
    const auto reject = [&](const char* id) -> std::shared_ptr<VulkanRhiNativeCommandPayload> {
        diagnostic = id;
        return {};
    };
    if (const auto* id = Closure::validateOriginal(closure))
        return reject(id);
    if (const auto* id = Reservation::validateOriginal(reservation))
        return reject(id);
    if (const auto* id = OriginalBindlessRootReadbackSequence::inspectInput(binding, readbackInput))
        return reject(id);
    const bool produced =
        reservation->originalSeal()->originalRoot()->hasOriginalBindlessProducedGeometryProfile();
    if (produced) {
        const auto& limits =
            closure->runtime_->descriptorIndexing().limits.maxComputeWorkGroupCount;
        if (const auto* id = producedGeometry.inspectNative(rootInput.closures,
                rootInput.count,
                reservation->originalSeal()->originalRoot()->originalGraph(),
                binding->originalProgram(),
                binding,
                readbackInput,
                std::min(limits[0u], limits[1u]),
                closure->runtime_->indirectFirstInstanceEnabled()))
            return reject(id);
    } else if (!producedGeometry.empty())
        return reject("RHI-BINDLESS-PRODUCED-EXECUTION-INPUT-SCHEMA");
    const auto executionVersion =
        closure->root_->originalSnapshot()->plan().originalExecutionContractVersion;
    const bool mixed = !produced && executionVersion == 11u;
    const bool storage = !produced && (executionVersion == 9u || mixed);
    if (produced) {
        if (graphics || attachmentCapacity || passInput.empty() || !rootInput.closures
            || rootInput.count < 5u)
            return reject("RHI-VULKAN-PRODUCED-COMMAND-INPUTS");
    } else if (mixed) {
        if (const auto* id = Closure::validateOriginal(nextClosure))
            return reject(id);
        if (const auto* id = Closure::validateOriginal(finalClosure))
            return reject(id);
        if (!attachmentCapacity || graphics || closure->closureContractVersion() != 14u
            || nextClosure->closureContractVersion() != 14u
            || finalClosure->closureContractVersion() != 14u
            || !core::SharedOwnerProjection::sameOwner(closure->inventory_, nextClosure->inventory_)
            || !core::SharedOwnerProjection::sameOwner(
                closure->inventory_, finalClosure->inventory_))
            return reject("RHI-VULKAN-ROOT-MIXED-CORRESPONDENCE");
        const auto visits = std::uint64_t(closure->root_->size()) + nextClosure->root_->size()
            + finalClosure->root_->size();
        const auto flow = OriginalBindlessMixedEntryFlowContract::inspect(
            {closure->root_, nextClosure->root_, finalClosure->root_},
            closure->inventory_,
            {1u, true, visits});
        if (flow.diagnostic)
            return reject(flow.diagnostic);
    } else if (finalClosure)
        return reject("RHI-VULKAN-ROOT-COMMAND-INPUT-SCHEMA");
    else if (storage) {
        if (const auto* id = Closure::validateOriginal(nextClosure))
            return reject(id);
        if (!attachmentCapacity || graphics || closure->closureContractVersion() != 11u
            || nextClosure->closureContractVersion() != 11u
            || !closure->root_->ordinaryDomains().empty()
            || !nextClosure->root_->ordinaryDomains().empty()
            || !OriginalBindlessRootNativeExecutionContract::hasExecutionPlan(
                closure->root_->originalSnapshot()->plan(), 9u)
            || !core::SharedOwnerProjection::sameOwner(closure->inventory_, nextClosure->inventory_)
            || !core::SharedOwnerProjection::sameOwner(
                closure->root_->originalSnapshot(), nextClosure->root_->originalSnapshot())
            || !core::SharedOwnerProjection::sameOwner(
                closure->root_->authorization(), nextClosure->root_->authorization())
            || core::SharedOwnerProjection::sameOwner(closure->root_, nextClosure->root_))
            return reject("RHI-VULKAN-ROOT-STORAGE-CORRESPONDENCE");
        if (const auto* id =
                OriginalBindlessStorageExecutionContract::validateEntry(*closure->root_, true))
            return reject(id);
        if (const auto* id =
                OriginalBindlessStorageExecutionContract::validateEntry(*nextClosure->root_, false))
            return reject(id);
    } else if (nextClosure || attachmentCapacity)
        return reject("RHI-VULKAN-ROOT-COMMAND-INPUT-SCHEMA");
    if (const auto* id = Reservation::validateOriginal(reservation))
        return reject(id);
    if (const auto* id = OriginalBindlessRootReadbackSequence::inspectInput(binding, readbackInput))
        return reject(id);
    OriginalBindlessGraphicsPassSequenceContract::Footprint passFootprint;
    if (!passInput.empty()) {
        if (reservation->originalSeal()->originalBudget().contractVersion != 21u || graphics
            || attachmentCapacity)
            return reject("RHI-VULKAN-PRODUCED-PASS-LIFECYCLE");
        if (const auto* id = OriginalBindlessGraphicsPassSequenceContract::inspectPrepared<
                VulkanOriginalBindlessGraphicsPass,
                OriginalCommandStateTransaction,
                Closure>(passInput,
                reservation->originalSeal()->originalRoot(),
                binding->originalProgram(),
                rootInput,
                passFootprint))
            return reject(id);
    }
    using Roots = OriginalBindlessRootNativeSequence<Closure>;
    if (const auto* id = Roots::inspectHistorical(rootInput, {closure, nextClosure, finalClosure}))
        return reject(id);
    if (const auto* id = Roots::inspectInput(rootInput,
            closure->originalInventory(),
            binding->originalProgram(),
            [](const auto& selected) noexcept {
                return Closure::validateOriginal(selected);
            }))
        return reject(id);
    const auto& seal = reservation->originalSeal();
    const auto& tx = seal->originalRoot();
    const auto& program = binding->originalProgram();
    const auto& inputs = program->originalInputs();
    const auto& usage = *inputs->originalScalars()->originalUsage();
    if (!usage.originalSources()->originalBudget().maxNativePayloadObjects)
        return reject("RHI-VULKAN-ROOT-FENCE-NATIVE-PAYLOAD-CAPACITY");
    if (!passInput.empty()
        && (passFootprint.nativeObjects
                >= usage.originalSources()->originalBudget().maxNativePayloadObjects
            || passFootprint.owners > seal->originalBudget().maxSubmissionOwners
            || passFootprint.owners > seal->originalBudget().maxRecordingOwners))
        return reject("RHI-VULKAN-PRODUCED-PASS-CAPACITY");
    const auto lifecycle = seal->originalBudget().contractVersion;
    const bool graphicsDepth = lifecycle == 19u;
    const bool depthReads = lifecycle == 14u;
    const bool textureReads = lifecycle == 8u;
    const bool graphicsDraw = lifecycle == 9u || graphicsDepth;
    const bool geometryDraw = graphicsDraw && tx->hasOriginalBindlessGraphicsGeometryProfile();
    if (geometryDraw) {
        const auto geometryLowering =
            semantics::OriginalBindlessGeometryExecutionLowering::current(device.backend());
        if (!geometryLowering.executionAvailable || geometryLowering.diagnostic)
            return reject(geometryLowering.diagnostic);
        if (const auto* id = validateGeometryFetch(closure, program, geometryFetch))
            return reject(id);
    } else if (geometryFetch.contractVersion || geometryFetch.prototypeOptIn
        || geometryFetch.maxCommands || geometryFetch.maxDraws || geometryFetch.maxStreams
        || geometryFetch.maxBindingScans || geometryFetch.maxAnalyzedIndices)
        return reject("RHI-VULKAN-GEOMETRY-FENCE-FETCH-SCHEMA");
    const auto lowering =
        semantics::OriginalCommandNativeLifecycleLowering::lowering(device.backend(), lifecycle);
    if (!lowering.sealedIssuerAvailable || !lowering.executionAvailable || lowering.diagnostic)
        return reject(lowering.diagnostic ? lowering.diagnostic : "RHI-VULKAN-ROOT-FENCE-LOWERING");
    if (device.backend() != Backend::Vulkan
        || (lifecycle != 6u && !textureReads && !graphicsDraw && !depthReads && !storage
            && !produced)
        || reservation->originalRequest().contractVersion
            != (produced            ? 11u
                    : graphicsDepth ? 10u
                    : mixed         ? 9u
                    : storage       ? 8u
                    : depthReads    ? 7u
                    : graphicsDraw  ? 5u
                    : textureReads  ? 4u
                                    : 2u)
        || program->originalBudget().bindlessRoots.contractVersion
            != (produced           ? 6u
                    : geometryDraw ? 5u
                                   : 4u)
        || closure->closureContractVersion()
            != (produced ? OriginalBindlessRootNativeClosureContract::producedGeometryVersion
                    : graphicsDepth ? 16u
                    : mixed         ? 14u
                    : storage       ? 11u
                    : depthReads    ? 9u
                    : geometryDraw  ? 3u
                                    : 1u)
        || !core::SharedOwnerProjection::sameOwner(tx->originalGraph(), binding->originalGraph())
        || !core::SharedOwnerProjection::sameOwner(
            usage.originalSources(), closure->originalInventory())
        || (storage
            && (lifecycle != (mixed ? 17u : 15u)
                || tx->originalContentPlanContractVersion() != (mixed ? 15u : 13u)
                || !tx->hasOriginalBindlessRootShaderResourceProfile()))
        || seal->nativeColdCommandClaimed_)
        return reject("RHI-VULKAN-ROOT-FENCE-COLD-CORRESPONDENCE");
    if (produced && lifecycle != 21u)
        return reject("RHI-VULKAN-PRODUCED-COMMAND-LIFECYCLE");
    if (binding->rootSourceIndex() >= usage.originalSources()->sources().size())
        return reject("RHI-VULKAN-ROOT-FENCE-ROOT-INDEX");
    const auto* root = std::get_if<std::shared_ptr<const OriginalCommandBindlessRootSource>>(
        &usage.originalSources()->sources()[binding->rootSourceIndex()]);
    if (!root || !core::SharedOwnerProjection::sameOwner(*root, closure->originalRoot())
        || (graphicsDraw
                ? !std::holds_alternative<std::shared_ptr<const BindlessPreparedGraphicsBinding>>(
                      (*root)->originalPrepared())
                : !std::holds_alternative<std::shared_ptr<const BindlessPreparedComputeBinding>>(
                      (*root)->originalPrepared())))
        return reject("RHI-VULKAN-ROOT-FENCE-COMPUTE-ROOT");
    if (graphicsDraw) {
        if (const auto* id = VulkanOriginalBindlessGraphicsPass::validateOriginal(graphics))
            return reject(id);
        if (!core::SharedOwnerProjection::sameOwner(graphics->closure_, closure)
            || !core::SharedOwnerProjection::sameOwner(graphics->transaction_, tx)
            || !core::SharedOwnerProjection::sameOwner(graphics->stream_, program)
            || tx->originalContentPlanContractVersion() != (graphicsDepth ? 18u : 9u))
            return reject("RHI-VULKAN-GRAPHICS-FENCE-COLD-CORRESPONDENCE");
        if (usage.originalSources()->originalBudget().maxNativePayloadObjects
            < graphics->nativeObjectCount() + 1u)
            return reject("RHI-VULKAN-GRAPHICS-FENCE-NATIVE-PAYLOAD-CAPACITY");
    } else if (graphics)
        return reject("RHI-VULKAN-GRAPHICS-FENCE-LIFECYCLE");
    // /6 stays buffer-only. /8 admits only original whole RGBA8 sampled views
    // with genuine Completed control3 content and independent native samplers.
    // The same ContentPlan preflight below checks actual shader consumption.
    std::size_t sampledViews = 0u;
    for (const auto& entry : closure->entries_) {
        if (entry.resourcePayload.buffer)
            continue;
        if (produced)
            continue; // Actual produced content was inspected before this seal.
        if (storage)
            continue; // Content13 proves per-cell initialization/write/read in this stream.
        if (!textureReads && !graphicsDraw && !depthReads)
            return reject("RHI-VULKAN-ROOT-FENCE-BUFFER-DOMAIN");
        if (entry.resourcePayload.sampler) {
            const auto& sampler = std::get<std::shared_ptr<const OriginalCommandSamplerLease>>(
                usage.originalSources()->sources()[entry.sourceIndex]);
            if (!graphicsDepth && sampler->originalObject()->desc().compareOp != CompareOp::Never)
                return reject("RHI-VULKAN-TEXTURE-FENCE-COMPARISON-SAMPLER");
            continue;
        }
        const auto* view = std::get_if<std::shared_ptr<const OriginalCommandTextureViewSource>>(
            &usage.originalSources()->sources()[entry.sourceIndex]);
        if (!view)
            return reject("RHI-VULKAN-TEXTURE-FENCE-VIEW-SOURCE");
        const auto& object = *(*view)->originalParentLease()->originalObject();
        // The sealed package independently checks actual SPIR-V image shape,
        // while snapshot publication checks this exact physical view binding.
        // Metadata array support alone cannot authorize an array shader.
        const auto dimension = (*view)->originalObject()->desc().dimension;
        const bool ordinaryCube = (*root)->sourceContractVersion() == 2u
            && OriginalCompletedColorTextureViewContract::isSingleCube(
                object.desc(), (*view)->originalObject()->desc());
        if ((dimension != TextureViewDimension::Texture2D
                && dimension != TextureViewDimension::Texture2DArray && !ordinaryCube)
            || (dimension == TextureViewDimension::Texture2D
                && object.desc().arrayLayerCount != 1u))
            return reject("RHI-VULKAN-TEXTURE-FENCE-SHADER-DIMENSION");
        if (depthReads || (graphicsDepth && entry.completedDepth)) {
            if (dimension != TextureViewDimension::Texture2D || !entry.completedDepth
                || entry.completedDepth->budget().contractVersion != 2u)
                return reject("RHI-VULKAN-DEPTH-FENCE-SOURCE-PROFILE");
            ++sampledViews;
            continue;
        }
        const auto completed = object.observeOriginalContent();
        if (!completed)
            return reject("RHI-VULKAN-TEXTURE-FENCE-COMPLETED-CONTENT");
        const auto readVersion = graphicsDraw
            ? OriginalCompletedTextureReadPlanContract::graphicsReadVersion(
                  tx->originalBindlessCompletedReadContractVersion())
            : 8u;
        if (object.desc().format == TextureFormat::Rgba16Float && readVersion != 17u)
            return reject("RHI-VULKAN-GRAPHICS-HDR-READ-PROFILE");
        if (const auto* id = OriginalCompletedTextureReadPlanContract::validateObservation(
                completed->controlVersion(),
                completed->state() == common::OriginalTextureContentControl::State::Completed,
                completed->contentGeneration(),
                completed->revision(),
                readVersion))
            return reject(id);
        ++sampledViews;
    }
    if (textureReads
        && (!sampledViews || tx->originalContentPlanContractVersion() != 8u
            || !tx->hasOriginalBindlessRootShaderResourceProfile()))
        return reject("RHI-VULKAN-TEXTURE-FENCE-CONTENT-PROFILE");
    if (depthReads
        && (!sampledViews || tx->originalContentPlanContractVersion() != 12u
            || !tx->hasOriginalBindlessRootShaderResourceProfile()
            || !OriginalBindlessRootNativeExecutionContract::hasExecutionPlan(
                closure->root_->originalSnapshot()->plan(), 6u)))
        return reject("RHI-VULKAN-DEPTH-FENCE-CONTENT-PROFILE");
    auto* extension = dynamic_cast<VulkanBindlessCrossExtension*>(
        static_cast<BindlessCrossExtension*>(device.queryInterface(kExtensionBindlessCross)));
    if (!extension || extension->runtime_ != closure->runtime_.get() || !extension->nativeResources_
        || closure->runtime_->syntheticRuntime())
        return reject("RHI-VULKAN-ROOT-FENCE-DEVICE");
    if (const auto* id = tx->compareOriginalGraph(binding->originalGraph(), device))
        return reject(id);
    // Complete cold operation allowlist. Pending execution consumes this exact
    // immutable program; it cannot revalidate cold graph observations afterward.
    std::size_t clears = 0u, binds = 0u, dispatches = 0u, copies = 0u;
    std::size_t begins = 0u, ends = 0u, draws = 0u, viewports = 0u, scissors = 0u;
    std::size_t vertexBinds = 0u, indexBinds = 0u;
    OriginalCommandPushConsumption pushConsumer;
    const auto& pushBudget = program->originalBudget().bindlessRoots.pushConsumption;
    const auto* selectedPipeline = graphicsDraw
        ? std::get<std::shared_ptr<const BindlessPreparedGraphicsBinding>>(
              closure->root_->originalPrepared())
              ->owners()
              ->desc()
              .pipeline.get()
        : nullptr;
    if (selectedPipeline && selectedPipeline->shaderReflection().pushConstantByteCount) {
        if (!pushBudget.recordingOptIn || pushBudget.recordingContractVersion != 1u
            || extension->capabilities().originalGraphicsPushContractVersion != 1u)
            return reject("RHI-VULKAN-ROOT-PUSH-RECORDING-PROFILE");
        if (const auto* id = pushBudget.diagnostic())
            return reject(id);
        if (const auto* id = semantics::OriginalBindlessPushConsumptionLowering::validateNativeSize(
                selectedPipeline->shaderReflection().pushConstantByteCount,
                kL2AtomicPushConstantLimitBytes,
                closure->runtime_->descriptorIndexing().limits.maxPushConstantsSize))
            return reject(id);
    }
    if (produced) {
        if (const auto* id =
                OriginalBindlessProducedProgramContract::inspectNativePushRecording<Closure>(
                    program,
                    rootInput,
                    extension->capabilities().originalGraphicsPushContractVersion == 1u,
                    closure->runtime_->descriptorIndexing().limits.maxPushConstantsSize))
            return reject(id);
        const auto report = OriginalBindlessProducedProgramContract::inspectNative<Closure>(
            program, rootInput, binding, readbackInput, producedGeometry.commands);
        if (report.diagnostic)
            return reject(report.diagnostic);
        clears = 1u;
        binds = report.bindings;
        dispatches = report.dispatches;
        begins = ends = report.renderPasses;
        draws = report.draws;
        copies = report.copies;
    } else
        for (const auto& op : program->operations()) {
            using K = CommandUsageKind;
            switch (op.kind) {
            case K::BufferBarrier:
            case K::BeginTransferPass:
            case K::EndTransferPass:
            case K::Finish:
                break;
            case K::BeginComputePass:
            case K::EndComputePass:
                if (graphicsDraw)
                    return reject("RHI-VULKAN-GRAPHICS-FENCE-COMPUTE");
                break;
            case K::RetainIndexedSnapshot:
                if (!graphicsDraw)
                    return reject("RHI-VULKAN-ROOT-FENCE-OPERATION");
                break;
            case K::BeginRenderPass:
                if (!storage && (!graphicsDraw || op.commandIndex != graphics->commandIndex()))
                    return reject("RHI-VULKAN-GRAPHICS-FENCE-PASS");
                ++begins;
                break;
            case K::EndRenderPass:
                ++ends;
                if (!graphicsDraw && !storage)
                    return reject("RHI-VULKAN-GRAPHICS-FENCE-PASS");
                break;
            case K::BindPreparedGraphicsBinding:
                pushConsumer.onBind();
                if (!graphicsDraw)
                    return reject("RHI-VULKAN-GRAPHICS-FENCE-BIND");
                ++binds;
                break;
            case K::SetViewport:
                ++viewports;
                if (!graphicsDraw)
                    return reject("RHI-VULKAN-GRAPHICS-FENCE-VIEWPORT");
                break;
            case K::SetScissor:
                ++scissors;
                if (!graphicsDraw)
                    return reject("RHI-VULKAN-GRAPHICS-FENCE-SCISSOR");
                break;
            case K::Draw:
                ++draws;
                if (!graphicsDraw || geometryDraw)
                    return reject("RHI-VULKAN-GRAPHICS-FENCE-DRAW");
                if (const auto* id =
                        pushConsumer.consume(selectedPipeline->shaderReflection(), pushBudget))
                    return reject(id);
                break;
            case K::PushConstants: {
                if (!selectedPipeline || !selectedPipeline->layout() || !binds
                    || !pushBudget.recordingOptIn || pushBudget.recordingContractVersion != 1u)
                    return reject("RHI-VULKAN-ROOT-PUSH-RECORDING-PROFILE");
                PushConstantsDesc block;
                if (const auto* id =
                        pushConsumer.update(inputs->originalScalars()->originalArguments(),
                            op.commandIndex,
                            selectedPipeline->pushConstantBinding(),
                            ShaderStage::Vertex | ShaderStage::Fragment,
                            pushBudget,
                            block))
                    return reject(id);
                break;
            }
            case K::BindVertexBuffer:
                ++vertexBinds;
                if (!geometryDraw)
                    return reject("RHI-VULKAN-GEOMETRY-FENCE-BIND");
                break;
            case K::BindIndexBuffer:
                ++indexBinds;
                if (!geometryDraw)
                    return reject("RHI-VULKAN-GEOMETRY-FENCE-BIND");
                break;
            case K::DrawIndexed:
                ++draws;
                if (!geometryDraw)
                    return reject("RHI-VULKAN-GEOMETRY-FENCE-DRAW");
                if (const auto* id =
                        pushConsumer.consume(selectedPipeline->shaderReflection(), pushBudget))
                    return reject(id);
                break;
            case K::ClearSnapshotFault:
                ++clears;
                break;
            case K::BindPreparedComputeBinding:
                if (graphicsDraw)
                    return reject("RHI-VULKAN-GRAPHICS-FENCE-COMPUTE");
                if (storage
                    && (binds >= (mixed ? 3u : 2u) || binds != dispatches || op.referenceCount != 1u
                        || usage.references()[op.firstReference].sourceIndex
                            != closure->inventory_->originalLeaseIndex(binds == 2u
                                    ? finalClosure->root_
                                    : binds ? nextClosure->root_
                                            : closure->root_)))
                    return reject("RHI-VULKAN-ROOT-STORAGE-ENTRY-ORDER");
                ++binds;
                break;
            case K::Dispatch: {
                if (storage && binds != dispatches + 1u)
                    return reject("RHI-VULKAN-ROOT-STORAGE-ENTRY-ORDER");
                ++dispatches;
                if (graphicsDraw)
                    return reject("RHI-VULKAN-GRAPHICS-FENCE-COMPUTE");
                const auto* scalar = inputs->originalScalars()
                                         ->originalArguments()
                                         ->records()[op.commandIndex]
                                         .scalar.get<CommandScalarArguments::Dispatch>();
                const auto& limits = closure->runtime_->descriptorIndexing().limits;
                if (!scalar || scalar->x > limits.maxComputeWorkGroupCount[0]
                    || scalar->y > limits.maxComputeWorkGroupCount[1]
                    || scalar->z > limits.maxComputeWorkGroupCount[2])
                    return reject("RHI-VULKAN-ROOT-FENCE-DISPATCH-LIMIT");
                break;
            }
            case K::BufferCopy:
                if (!OriginalBindlessRootReadbackSequence::containsCopy(
                        binding, readbackInput, op.commandIndex))
                    return reject("RHI-VULKAN-ROOT-FENCE-COPY");
                ++copies;
                break;
            case K::TextureBarrier: {
                if ((!textureReads && !graphicsDraw && !depthReads && !storage)
                    || op.referenceCount != 1u)
                    return reject("RHI-VULKAN-TEXTURE-FENCE-BARRIER-PROFILE");
                const auto index = usage.references()[op.firstReference].sourceIndex;
                const auto* parent =
                    std::get_if<std::shared_ptr<const OriginalCommandTextureLease>>(
                        &usage.originalSources()->sources()[index]);
                if (!parent)
                    return reject("RHI-VULKAN-TEXTURE-FENCE-BARRIER-SOURCE");
                bool found = false;
                for (const auto& entry : closure->entries_)
                    found = found
                        || (entry.parentPayload.image
                            && core::SharedOwnerProjection::sameOwner(entry.parentPayload.payload,
                                vulkanRhiNativePayload(*(*parent)->originalObject())));
                if (graphicsDraw)
                    for (std::uint32_t i = 0u; i < graphics->attachmentCount_; ++i)
                        found = found
                            || core::SharedOwnerProjection::sameOwner(
                                graphics->attachments_[i].parent,
                                vulkanRhiNativePayload(*(*parent)->originalObject()));
                if (!found)
                    return reject("RHI-VULKAN-TEXTURE-FENCE-BARRIER-CLOSURE");
                break;
            }
            default:
                return reject("RHI-VULKAN-ROOT-FENCE-OPERATION");
            }
            if (op.kind == K::ClearSnapshotFault || op.kind == K::PushConstants
                || op.kind == K::BindPreparedComputeBinding
                || op.kind == K::BindPreparedGraphicsBinding
                || op.kind == K::RetainIndexedSnapshot) {
                if (op.referenceCount != 1u
                    || (usage.references()[op.firstReference].sourceIndex
                            != binding->rootSourceIndex()
                        && !(storage && op.kind == K::BindPreparedComputeBinding
                            && (usage.references()[op.firstReference].sourceIndex
                                    == closure->inventory_->originalLeaseIndex(nextClosure->root_)
                                || (mixed
                                    && usage.references()[op.firstReference].sourceIndex
                                        == closure->inventory_->originalLeaseIndex(
                                            finalClosure->root_))))))
                    return reject("RHI-VULKAN-ROOT-FENCE-FOREIGN-ROOT");
            }
            if (op.kind == K::BufferBarrier || op.kind == K::BufferCopy
                || op.kind == K::BindVertexBuffer || op.kind == K::BindIndexBuffer)
                for (std::size_t i = 0u; i < op.referenceCount; ++i) {
                    const auto index = usage.references()[op.firstReference + i].sourceIndex;
                    const auto* lease =
                        std::get_if<std::shared_ptr<const OriginalCommandBufferLease>>(
                            &usage.originalSources()->sources()[index]);
                    if (!lease)
                        return reject("RHI-VULKAN-ROOT-FENCE-BUFFER-SOURCE");
                    bool found = false;
                    for (const auto& entry : closure->entries_)
                        found = found
                            || ((*lease)->resource() == entry.resource
                                && core::SharedOwnerProjection::sameOwner(
                                    entry.resourcePayload.payload,
                                    vulkanRhiNativePayload(*(*lease)->originalObject())));
                    if (!found && op.kind == K::BufferCopy && i == 1u)
                        found = OriginalBindlessRootReadbackSequence::containsCopyDestination(
                            binding, readbackInput, op.commandIndex, *lease);
                    if (!found)
                        return reject("RHI-VULKAN-ROOT-FENCE-BUFFER-CLOSURE");
                    if ((op.kind == K::BindVertexBuffer || op.kind == K::BindIndexBuffer)
                        && !closure->initializedGeometry(index))
                        return reject("RHI-VULKAN-GEOMETRY-FENCE-CONTENT-COVERAGE");
                }
        }
    if (!produced
        && (clears != 1u
            || binds
                != (mixed         ? 3u
                        : storage ? 2u
                                  : 1u)
            || dispatches
                != (mixed              ? 3u
                        : storage      ? 2u
                        : graphicsDraw ? 0u
                                       : 1u)
            || copies != OriginalBindlessRootReadbackSequence::resultCount(readbackInput)
            || (storage
                && (!begins || begins != ends || begins > closure->budget_.maxAttachmentViews
                    || attachmentCapacity->capacity() != closure->budget_.maxAttachmentViews
                    || begins
                        > (usage.originalSources()->originalBudget().maxNativePayloadObjects - 1u)
                            / 3u))
            || (geometryDraw && (!vertexBinds || indexBinds != 1u))
            || (graphicsDraw
                && (begins != 1u || ends != 1u || draws != 1u || viewports != 1u
                    || scissors != 1u))))
        return reject("RHI-VULKAN-ROOT-FENCE-COMMAND-COUNTS");
    const auto& quota = seal->originalSubmissionQuota();
    const auto owners = passFootprint.owners
        + rootFenceSubmissionOwners(*closure,
            reservation->retainedOwnerCount(),
            *binding,
            graphics.get(),
            storage ? nextClosure.get() : nullptr,
            begins,
            mixed ? finalClosure.get() : nullptr);
    const auto readbackOwners =
        OriginalBindlessRootReadbackSequence::additionalOwnerBound(readbackInput);
    const auto rootOwners = Roots::additionalOwnerBound(rootInput, produced ? 1u : 3u);
    if (owners > seal->originalBudget().maxSubmissionOwners
        || readbackOwners > seal->originalBudget().maxSubmissionOwners - owners
        || rootOwners > seal->originalBudget().maxSubmissionOwners - owners - readbackOwners)
        return reject("RHI-VULKAN-ROOT-FENCE-OWNER-CAPACITY");
    if (core::SharedOwnerProjection::sameControlBlock(quota, closure->originalMetadataQuota())
        || core::SharedOwnerProjection::sameControlBlock(quota, binding->originalMetadataQuota())
        || core::SharedOwnerProjection::sameControlBlock(
            quota, binding->originalResult()->originalMetadataQuota()))
        return reject("RHI-VULKAN-ROOT-FENCE-QUOTA-DOMAIN");
    if (graphics
        && core::SharedOwnerProjection::sameControlBlock(quota, graphics->originalMetadataQuota()))
        return reject("RHI-VULKAN-GRAPHICS-FENCE-QUOTA-DOMAIN");
    if (graphicsDraw || storage || produced)
        for (const char* entrypoint : {"vkCmdBeginRenderPass",
                 "vkCmdEndRenderPass",
                 "vkCmdDraw",
                 "vkCmdSetViewport",
                 "vkCmdSetScissor"})
            if (!closure->runtime_->getDeviceProcAddr(entrypoint))
                return reject("RHI-VULKAN-GRAPHICS-FENCE-ENTRYPOINT");
    if (geometryDraw)
        for (const char* entrypoint :
            {"vkCmdBindVertexBuffers", "vkCmdBindIndexBuffer", "vkCmdDrawIndexed"})
            if (!closure->runtime_->getDeviceProcAddr(entrypoint))
                return reject("RHI-VULKAN-GEOMETRY-FENCE-ENTRYPOINT");
    if (produced)
        for (const char* entrypoint : {"vkCmdBindVertexBuffers",
                 "vkCmdBindIndexBuffer",
                 "vkCmdDrawIndexedIndirect",
                 "vkCmdPushConstants"})
            if (!closure->runtime_->getDeviceProcAddr(entrypoint))
                return reject("RHI-VULKAN-PRODUCED-COMMAND-ENTRYPOINT");
    for (const char* entrypoint : {"vkCmdFillBuffer",
             "vkCmdPipelineBarrier",
             "vkCmdBindPipeline",
             "vkCmdBindDescriptorSets",
             "vkCmdDispatch",
             "vkCmdCopyBuffer",
             "vkEndCommandBuffer",
             "vkQueueSubmit",
             "vkGetFenceStatus"})
        if (!closure->runtime_->getDeviceProcAddr(entrypoint))
            return reject("RHI-VULKAN-ROOT-FENCE-ENTRYPOINT");
    auto fault = Binding::acquireOriginalFaultCustody(binding, diagnostic);
    if (!fault.valid())
        return {};
    try {
        core::CpuMemoryQuotaScope scope(quota);
        auto command =
            createVulkanRhiNativeCommandPayload(*extension->nativeResources_, diagnostic);
        if (!command)
            return {};
        if (!command->prepareOriginalSubmissionFence(diagnostic))
            return {};
        command->impl_->pendingBufferBarriers.reserve(program->operations().size());
        if (textureReads || graphicsDraw || depthReads || storage || produced)
            command->impl_->pendingImageBarriers.reserve(program->operations().size());
        auto custody =
            shareOriginal(core::makeUnique<VulkanOriginalBindlessCommand>(ConstructionKey{},
                std::move(closure),
                std::move(reservation),
                std::move(binding),
                std::move(fault),
                std::move(graphics),
                std::move(nextClosure),
                std::move(finalClosure),
                readbackInput,
                rootInput,
                passInput));
        if (const auto* id = custody->readbacks_.diagnostic())
            return reject(id);
        if (const auto* id = custody->additionalFaults_.prepare(custody->readbacks_))
            return reject(id);
        if (const auto* id = custody->additionalFaults_.acquire(
                custody->readbacks_, custody->fault_, diagnostic))
            return reject(id);
        if (const auto* id = custody->roots_.validate(
                custody->closure_->originalInventory(), program, [](const auto& selected) noexcept {
                    return Closure::validateOriginal(selected);
                }))
            return reject(id);
        if (storage && !custody->prepareStoragePasses(attachmentCapacity, diagnostic))
            return {};
        custody->command_ = command.get();
        seal->nativeColdCommandClaimed_ = true;
        command->impl_->originalBindlessCustody = custody;
        if (!deferRecording && !custody->record(*command, diagnostic))
            return {};
        diagnostic.clear();
        return command;
    } catch (const std::bad_alloc&) {
        return reject("RHI-VULKAN-ROOT-FENCE-ALLOCATION");
    }
}

const char* VulkanOriginalBindlessCommand::validatePending() const noexcept
{
    const auto& seal = reservation_->originalSeal();
    if (const auto* id = reservation_->validateRetainedOwnership())
        return id;
    if (const auto* id =
            additionalFaults_.validatePending(readbacks_, seal->originalRoot(), fault_))
        return id;
    for (const auto& selected : roots_.closures())
        if (const auto* id = Closure::validateOriginalPending(selected, seal))
            return id;
    if (graphics_)
        if (const auto* id = graphics_->validateNativeOwners(seal))
            return id;
    for (const auto& pass : producedPasses_)
        if (const auto* id = pass->validateNativeOwners(seal))
            return id;
    if (nextClosure_ && producedPasses_.empty()) {
        if (finalClosure_) {
            for (const auto& entry : closure_->entries_)
                if (entry.completedDepth)
                    if (const auto* id = seal->validateCompletedDepthReadPending(
                            {entry.completedDepth,
                                ResourceState::ShaderRead,
                                PipelineStage::ComputeShader,
                                ResourceAccess::ShaderRead},
                            2u))
                        return id;
        }
        return validateStoragePasses();
    }
    if (lifecycleVersion() != 8u && lifecycleVersion() != 9u && lifecycleVersion() != 14u
        && lifecycleVersion() != 19u)
        return nullptr;
    const auto validateTexture = [&](const Closure::Entry& entry) noexcept -> const char* {
        if (!entry.parentPayload.image)
            return nullptr;
        const auto& view = std::get<std::shared_ptr<const OriginalCommandTextureViewSource>>(
            closure_->inventory_->sources()[entry.sourceIndex]);
        const auto& object = *view->originalParentLease()->originalObject();
        const bool graphicsDepth = lifecycleVersion() == 19u;
        if (lifecycleVersion() == 14u || (graphicsDepth && entry.completedDepth)) {
            if (const auto* id = seal->validateCompletedDepthReadPending(
                    {entry.completedDepth,
                        ResourceState::ShaderRead,
                        graphicsDepth ? PipelineStage::FragmentShader
                                      : PipelineStage::ComputeShader,
                        ResourceAccess::ShaderRead},
                    graphicsDepth ? 3u : 2u))
                return id;
            return nullptr;
        }
        const auto completed = object.observeOriginalContent();
        if (!completed)
            return "RHI-VULKAN-TEXTURE-FENCE-COMPLETED-CONTENT";
        if (const auto* id = seal->validateCompletedTextureReadPending(object,
                *completed,
                graphicsDepth ? 8u
                    : lifecycleVersion() == 9u
                    ? (seal->originalRoot()->originalBindlessCompletedReadContractVersion() == 2u
                              ? 7u
                              : 5u)
                    : 4u))
            return id;
        return nullptr;
    };
    const auto& root = *closure_->originalRoot();
    if (seal->originalRoot()->hasOriginalBindlessGraphicsGeometryProfile()
        && root.originalShaderEntryAccessVersion() == 4u) {
        // Physical descriptor ordinals include samplers/readback slots. Resolve
        // the authenticated shader declaration's canonical source instead.
        for (std::size_t i = 0u; i < root.size(); ++i) {
            BindlessResourceAccess access;
            std::size_t source = SIZE_MAX;
            bool active = false;
            if (const auto* id = root.readOriginalShaderDeclaration(
                    i, ShaderStage::Vertex | ShaderStage::Fragment, access, source, active, 4u))
                return id;
            if (!active || access.kind != BindlessAccessKind::Texture)
                continue;
            const auto entry = std::find_if(closure_->entries_.begin(),
                closure_->entries_.end(),
                [&](const auto& candidate) noexcept {
                    return candidate.sourceIndex == source;
                });
            if (entry == closure_->entries_.end() || !entry->parentPayload.image)
                return "RHI-VULKAN-ROOT-PENDING-TEXTURE-SOURCE";
            if (const auto* id = validateTexture(*entry))
                return id;
        }
    } else {
        for (const auto& entry : closure_->entries_)
            if (const auto* id = validateTexture(entry))
                return id;
    }
    return nullptr;
}

const char* VulkanOriginalBindlessCommand::validateStoragePasses(bool nativeObjects) const noexcept
{
    if (!nextClosure_ || !attachmentLease_ || !attachmentLease_->charged()
        || attachmentLease_->units() != clearPasses_.size() || clearPasses_.empty())
        return "RHI-VULKAN-ROOT-STORAGE-PASS-CUSTODY";
    for (const auto& pass : clearPasses_) {
        if (nativeObjects
            && (!pass.native.renderPass || !pass.native.framebuffer
                || pass.native.imageViewCount != 1u || !pass.native.imageViews[0u]))
            return "RHI-VULKAN-ROOT-STORAGE-PASS-NATIVE-OWNER";
        if (const auto* id = OriginalCommandTextureViewSource::validateOriginal(pass.source))
            return id;
        const auto& object = *pass.source->originalParentLease()->originalObject();
        const auto parent = vulkanRhiNativePayload(object),
                   view = vulkanRhiNativePayload(*pass.source->originalObject());
        const auto* nativeView = view ? view->backendVulkanOriginalTextureViewDesc() : nullptr;
        if (!parent || !view || !parent->backendVulkanOriginalContentExclusive()
            || !pass.parent.matches(parent) || !pass.view.matches(view) || !nativeView
            || !view->backendVulkanTextureViewDescAvailable()
            || !pass.source->originalViewLease()->layout().matches(*nativeView)
            || pass.parent.format != VK_FORMAT_R16G16B16A16_SFLOAT
            || pass.parent.image != pass.view.image || pass.parent.format != pass.view.format
            || !core::SharedOwnerProjection::sameOwner(
                parent, view->backendVulkanTextureViewParentPayload())
            || parent->backendVulkanDeviceHandle() != closure_->runtime_->logicalDevice()
            || parent->backendVulkanSwapchainFrameSyncAvailable())
            return "RHI-VULKAN-ROOT-STORAGE-PASS-NATIVE-IDENTITY";
        const auto& d = pass.source->originalObject()->desc();
        bool retained = false;
        for (const auto& element : closure_->root_->elements())
            if (const auto* source =
                    std::get_if<std::shared_ptr<const OriginalCommandTextureViewSource>>(
                        &element.owner)) {
                const auto& other = (*source)->originalObject()->desc();
                retained = retained
                    || (core::SharedOwnerProjection::sameOwner(
                            (*source)->originalParentLease(), pass.source->originalParentLease())
                        && other.baseMipLevel == d.baseMipLevel
                        && other.mipLevelCount == d.mipLevelCount
                        && other.baseArrayLayer == d.baseArrayLayer
                        && other.arrayLayerCount == d.arrayLayerCount && other.aspect == d.aspect);
            }
        if (!retained)
            return "RHI-VULKAN-ROOT-STORAGE-PASS-RANGE-CLOSURE";
    }
    return nullptr;
}

bool VulkanOriginalBindlessCommand::prepareStoragePasses(
    const std::shared_ptr<core::AtomicCapacityBudget>& capacity, core::pmr::String& diagnostic)
{
    const auto reject = [&](const char* id) {
        diagnostic = id;
        return false;
    };
    const auto& program = binding_->originalProgram();
    const auto& usage = *program->originalInputs()->originalScalars()->originalUsage();
    const auto& runtime = *closure_->runtime_;
    const auto count = std::count_if(
        program->operations().begin(), program->operations().end(), [](const auto& op) {
            return op.kind == CommandUsageKind::BeginRenderPass;
        });
    if (!capacity || !count || count > closure_->budget_.maxAttachmentViews)
        return reject("RHI-VULKAN-ROOT-STORAGE-PASS-CAPACITY");
    for (const char* name : {"vkCreateRenderPass",
             "vkCreateImageView",
             "vkCreateFramebuffer",
             "vkDestroyRenderPass",
             "vkDestroyImageView",
             "vkDestroyFramebuffer"})
        if (!runtime.getDeviceProcAddr(name))
            return reject("RHI-VULKAN-ROOT-STORAGE-PASS-ENTRYPOINT");
    attachmentLease_ = core::makeUnique<core::AtomicCapacityLease>(capacity, count);
    if (!attachmentLease_->charged())
        return reject("RHI-VULKAN-ROOT-STORAGE-PASS-CAPACITY");
    clearPasses_.reserve(count);
    for (const auto& op : program->operations()) {
        if (op.kind != CommandUsageKind::BeginRenderPass)
            continue;
        const auto* value = program->originalInputs()->descriptorAt(op.commandIndex);
        const auto* args =
            value ? std::get_if<std::shared_ptr<const RenderPassArguments>>(value) : nullptr;
        if (!args || !*args || op.referenceCount != 1u)
            return reject("RHI-VULKAN-ROOT-STORAGE-PASS-DESCRIPTOR");
        const auto& desc = (*args)->desc();
        if (desc.colorAttachments.size() != 1u || desc.hasDepthStencilAttachment
            || desc.layeredRendering || !desc.subpasses.empty()
            || desc.colorAttachments.front().loadOp != LoadOp::Clear
            || desc.colorAttachments.front().storeOp != StoreOp::Store
            || desc.colorAttachments.front().hasResolveTarget)
            return reject("RHI-VULKAN-ROOT-STORAGE-PASS-CLEAR-STORE");
        const auto index = usage.references()[op.firstReference].sourceIndex;
        const auto* source = std::get_if<std::shared_ptr<const OriginalCommandTextureViewSource>>(
            &closure_->inventory_->sources()[index]);
        if (!source || !*source)
            return reject("RHI-VULKAN-ROOT-STORAGE-PASS-SOURCE");
        const auto& d = (*source)->originalObject()->desc();
        const auto& object = *(*source)->originalParentLease()->originalObject();
        if ((*source)->resource() != desc.colorAttachments.front().target
            || d.format != TextureFormat::Rgba16Float
            || desc.colorAttachments.front().format != d.format || object.desc().format != d.format
            || d.dimension != TextureViewDimension::Texture2D
            || d.usage != TextureUsage::RenderAttachment || d.aspect != TextureAspect::Color
            || d.mipLevelCount != 1u || d.arrayLayerCount != 1u || d.baseArrayLayer
            || object.desc().arrayLayerCount != 1u || object.desc().sampleCount != 1u
            || object.desc().extent.depth != 1u)
            return reject("RHI-VULKAN-ROOT-STORAGE-PASS-VIEW");
        const auto parent = vulkanRhiNativePayload(object),
                   view = vulkanRhiNativePayload(*(*source)->originalObject());
        if (!parent || !view)
            return reject("RHI-VULKAN-ROOT-STORAGE-PASS-PAYLOAD");
        const Extent3D range{semantics::TextureTransferValidation::mipExtent(
                                 object.desc().extent.width, d.baseMipLevel),
            semantics::TextureTransferValidation::mipExtent(
                object.desc().extent.height, d.baseMipLevel),
            1u};
        const auto& limits = runtime.descriptorIndexing().limits;
        if (!range.width || !range.height || range.width > limits.maxFramebufferWidth
            || range.height > limits.maxFramebufferHeight)
            return reject("RHI-VULKAN-ROOT-STORAGE-PASS-EXTENT");
        ClearPass pass;
        pass.commandIndex = op.commandIndex;
        pass.source = *source;
        pass.extent = range;
        pass.parent = Closure::Observation::capture(parent);
        pass.view = Closure::Observation::capture(view);
        clearPasses_.push_back(std::move(pass));
    }
    if (const auto* id = validateStoragePasses(false))
        return reject(id);
    for (auto& pass : clearPasses_) {
        const auto& d = pass.source->originalObject()->desc();
        const VulkanRhiNativeClearStorePassFactory::Attachment a{pass.parent.image,
            pass.parent.format,
            {VK_IMAGE_ASPECT_COLOR_BIT,
                d.baseMipLevel,
                d.mipLevelCount,
                d.baseArrayLayer,
                d.arrayLayerCount}};
        if (!VulkanRhiNativeClearStorePassFactory::create(
                runtime, &a, 1u, false, pass.extent, pass.native))
            return reject("RHI-VULKAN-ROOT-STORAGE-PASS-CREATE");
    }
    return true;
}

bool VulkanOriginalBindlessCommand::record(
    VulkanRhiNativeCommandPayload& command, core::pmr::String& diagnostic)
{
    const auto& seal = reservation_->originalSeal();
    const auto fail = [&](const char* id) {
        diagnostic = id;
        return false;
    };
    if (const auto* id = seal->applyOriginalRecordingPlan())
        return fail(id);
    if (const auto* id = advance(Life::Event::BeginRecording))
        return fail(id);
    if (const auto* id = validatePending())
        return fail(id);
    const auto& program = binding_->originalProgram();
    const auto& inputs = program->originalInputs();
    const auto& usage = *inputs->originalScalars()->originalUsage();
    const auto payload = [&](const auto& op, std::size_t reference) {
        const auto index = usage.references()[op.firstReference + reference].sourceIndex;
        const auto& lease = std::get<std::shared_ptr<const OriginalCommandBufferLease>>(
            usage.originalSources()->sources()[index]);
        return vulkanRhiNativePayload(*lease->originalObject());
    };
    for (const auto& op : program->operations()) {
        using K = CommandUsageKind;
        if (op.kind != K::BufferBarrier && op.kind != K::TextureBarrier
            && !command.flushPendingBarriers(diagnostic))
            return false;
        switch (op.kind) {
        case K::BeginRenderPass: {
            const VulkanOriginalBindlessGraphicsPass* graphics = graphics_.get();
            if (!producedPasses_.empty()) {
                graphics = nullptr;
                for (const auto& pass : producedPasses_)
                    if (pass->commandIndex() == op.commandIndex)
                        graphics = pass.get();
            }
            if (producedPasses_.empty() && nextClosure_) {
                const ClearPass* pass = nullptr;
                for (const auto& value : clearPasses_)
                    if (value.commandIndex == op.commandIndex)
                        pass = &value;
                if (!pass || command.impl_->activeRenderPass.renderPass)
                    return fail("RHI-VULKAN-ROOT-STORAGE-PASS");
                const auto& desc = std::get<std::shared_ptr<const RenderPassArguments>>(
                    *inputs->descriptorAt(op.commandIndex))
                                       ->desc();
                const auto& c = desc.colorAttachments.front().clearColor;
                VkClearValue clear{};
                clear.color = {{c.r, c.g, c.b, c.a}};
                VkRenderPassBeginInfo begin{};
                begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
                begin.renderPass = pass->native.renderPass;
                begin.framebuffer = pass->native.framebuffer;
                begin.renderArea.extent = {pass->extent.width, pass->extent.height};
                begin.clearValueCount = 1u;
                begin.pClearValues = &clear;
                auto call = reinterpret_cast<PFN_vkCmdBeginRenderPass>(
                    closure_->runtime_->getDeviceProcAddr("vkCmdBeginRenderPass"));
                call(command.impl_->commandBuffer, &begin, VK_SUBPASS_CONTENTS_INLINE);
                command.impl_->activeRenderPass = pass->native;
                command.impl_->originalRenderPassBorrowed = true;
                break;
            }
            if (!graphics || command.impl_->activeRenderPass.renderPass)
                return fail("RHI-VULKAN-GRAPHICS-FENCE-PASS");
            std::array<VkClearValue, OriginalBindlessGraphicsPassContract::maxAttachments> clears{};
            const auto* desc = graphics->descriptor();
            for (std::size_t i = 0u; i < desc->colorAttachments.size(); ++i) {
                const auto& c = desc->colorAttachments[i].clearColor;
                clears[i].color = {{c.r, c.g, c.b, c.a}};
            }
            if (desc->hasDepthStencilAttachment)
                clears[desc->colorAttachments.size()].depthStencil = {
                    desc->depthStencilAttachment.depthClearValue, 0u};
            VkRenderPassBeginInfo begin{};
            begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            begin.renderPass = graphics->native_.renderPass;
            begin.framebuffer = graphics->native_.framebuffer;
            begin.renderArea.extent = {graphics->extent_.width, graphics->extent_.height};
            begin.clearValueCount = graphics->attachmentCount_;
            begin.pClearValues = clears.data();
            auto call = reinterpret_cast<PFN_vkCmdBeginRenderPass>(
                closure_->runtime_->getDeviceProcAddr("vkCmdBeginRenderPass"));
            call(command.impl_->commandBuffer, &begin, VK_SUBPASS_CONTENTS_INLINE);
            command.impl_->activeRenderPass = graphics->native_;
            command.impl_->originalRenderPassBorrowed = true;
            break;
        }
        case K::BindPreparedGraphicsBinding: {
            const auto sourceIndex = usage.references()[op.firstReference].sourceIndex;
            const auto* selected = roots_.select(closure_->inventory_, sourceIndex);
            if (!selected)
                return fail("RHI-VULKAN-ROOT-COMMAND-UNRETAINED-ROOT");
            if (!command.recordGraphicsPipelineBind(*selected->pipeline_, diagnostic)
                || !command.recordDescriptorSetBind(*selected->descriptors_,
                    selected->root_->authorization()->package().artifact().set,
                    nullptr,
                    0u,
                    diagnostic))
                return false;
            for (const auto& domain : selected->ordinaryDescriptors_)
                if (!command.recordDescriptorSetBind(
                        *domain.payload, domain.set, nullptr, 0u, diagnostic))
                    return false;
            break;
        }
        case K::PushConstants: {
            const auto& arguments = inputs->originalScalars()->originalArguments();
            const auto* push =
                arguments->records()[op.commandIndex].scalar.get<CommandScalarArguments::Push>();
            if (!push
                || !command.recordPushConstants(push->stages,
                    push->offset,
                    push->size,
                    arguments->bytes(op.commandIndex),
                    diagnostic))
                return false;
            break;
        }
        case K::SetViewport:
            if (!command.recordSetViewport(*inputs->originalScalars()
                                               ->originalArguments()
                                               ->records()[op.commandIndex]
                                               .scalar.get<ViewportState>(),
                    diagnostic))
                return false;
            break;
        case K::SetScissor:
            if (!command.recordSetScissor(*inputs->originalScalars()
                                              ->originalArguments()
                                              ->records()[op.commandIndex]
                                              .scalar.get<ScissorState>(),
                    diagnostic))
                return false;
            break;
        case K::Draw: {
            const auto* draw = inputs->originalScalars()
                                   ->originalArguments()
                                   ->records()[op.commandIndex]
                                   .scalar.get<CommandScalarArguments::Draw>();
            if (!command.recordDraw(draw->vertices,
                    draw->instances,
                    draw->firstVertex,
                    draw->firstInstance,
                    diagnostic))
                return false;
            break;
        }
        case K::BindVertexBuffer: {
            const auto* binding = inputs->originalScalars()
                                      ->originalArguments()
                                      ->records()[op.commandIndex]
                                      .scalar.get<CommandScalarArguments::VertexBinding>();
            if (!binding
                || !command.recordVertexBufferBind(
                    binding->slot, *payload(op, 0u), binding->offset, diagnostic))
                return false;
            break;
        }
        case K::BindIndexBuffer: {
            const auto* binding = inputs->originalScalars()
                                      ->originalArguments()
                                      ->records()[op.commandIndex]
                                      .scalar.get<CommandScalarArguments::IndexBinding>();
            if (!binding
                || !command.recordIndexBufferBind(
                    *payload(op, 0u), binding->format, binding->offset, diagnostic))
                return false;
            break;
        }
        case K::DrawIndexed: {
            const auto* draw = inputs->originalScalars()
                                   ->originalArguments()
                                   ->records()[op.commandIndex]
                                   .scalar.get<CommandScalarArguments::DrawIndexed>();
            // The canonical latest-binding/fetch preflight proves this bind.
            // Refuse before calling the legacy helper's scratch-index fallback.
            if (!draw || !command.impl_->indexBufferBound)
                return fail("RHI-VULKAN-GEOMETRY-FENCE-INDEX-NOT-BOUND");
            if (!command.recordDrawIndexed(draw->indices,
                    draw->instances,
                    draw->firstIndex,
                    draw->vertexOffset,
                    draw->firstInstance,
                    diagnostic))
                return false;
            break;
        }
        case K::DrawIndexedIndirect: {
            const auto* draw = inputs->originalScalars()
                                   ->originalArguments()
                                   ->records()[op.commandIndex]
                                   .scalar.get<CommandScalarArguments::DrawIndirect>();
            if (!draw || !command.impl_->indexBufferBound || op.referenceCount != 1u)
                return fail("RHI-VULKAN-ROOT-PRODUCED-DRAW-OPERAND");
            const auto arguments = payload(op, 0u);
            if (!arguments)
                return fail("RHI-VULKAN-ROOT-PRODUCED-DRAW-CUSTODY");
            // A bounded sequence of single-record commands preserves holes and
            // needs neither multiDrawIndirect nor a fabricated count prefix.
            for (std::uint32_t i = 0u; i < draw->count; ++i)
                if (!command.recordDrawIndexedIndirect(*arguments,
                        draw->offset + std::uint64_t(i) * draw->stride,
                        1u,
                        draw->stride,
                        diagnostic))
                    return false;
            break;
        }
        case K::EndRenderPass: {
            if ((!graphics_ && !nextClosure_ && producedPasses_.empty())
                || !command.impl_->originalRenderPassBorrowed)
                return fail("RHI-VULKAN-GRAPHICS-FENCE-PASS");
            auto call = reinterpret_cast<PFN_vkCmdEndRenderPass>(
                closure_->runtime_->getDeviceProcAddr("vkCmdEndRenderPass"));
            call(command.impl_->commandBuffer);
            command.impl_->activeRenderPass = {};
            command.impl_->originalRenderPassBorrowed = false;
            break;
        }
        case K::BufferBarrier: {
            ResourceBarrierDesc desc;
            if (!std::get<ResourceDependencyArguments>(*inputs->descriptorAt(op.commandIndex))
                    .write(K::BufferBarrier, desc)
                || !command.recordBufferBarrier(*payload(op, 0u), desc, diagnostic))
                return false;
            break;
        }
        case K::TextureBarrier: {
            const auto index = usage.references()[op.firstReference].sourceIndex;
            const auto& parent = std::get<std::shared_ptr<const OriginalCommandTextureLease>>(
                usage.originalSources()->sources()[index]);
            ResourceBarrierDesc desc;
            if (!std::get<ResourceDependencyArguments>(*inputs->descriptorAt(op.commandIndex))
                    .write(K::TextureBarrier, desc)
                || !command.recordValidatedOriginalImageBarrier(
                    *vulkanRhiNativePayload(*parent->originalObject()), desc, diagnostic))
                return false;
            break;
        }
        case K::ClearSnapshotFault: {
            if (op.referenceCount != 1u)
                return fail("RHI-VULKAN-ROOT-COMMAND-FAULT-CLEAR-ROOT");
            const auto source = usage.references()[op.firstReference].sourceIndex;
            const auto* selected = roots_.select(closure_->inventory_, source);
            if (!selected)
                return fail("RHI-VULKAN-ROOT-COMMAND-FAULT-CLEAR-ROOT");
            const auto& latch = selected->originalRoot()->originalSnapshot()->originalBufferSource(
                BindlessSnapshot::OriginalBufferRole::FaultLatch);
            const auto native = vulkanRhiNativePayload(*latch->originalObject());
            auto fill = reinterpret_cast<PFN_vkCmdFillBuffer>(
                closure_->runtime_->getDeviceProcAddr("vkCmdFillBuffer"));
            // Exact four-byte clear at its existing /4 stream ordinal, with
            // explicit CopyDst barrier. No legacy preamble/lease/state mutation.
            fill(command.impl_->commandBuffer,
                native->backendVulkanBufferHandle(),
                0u,
                sizeof(std::uint32_t),
                0u);
            break;
        }
        case K::BindPreparedComputeBinding: {
            const auto sourceIndex = usage.references()[op.firstReference].sourceIndex;
            const auto* selected = roots_.select(closure_->inventory_, sourceIndex);
            if (!selected) {
                diagnostic = "RHI-VULKAN-ROOT-COMMAND-UNRETAINED-ROOT";
                return false;
            }
            if (!command.recordComputePipelineBind(*selected->pipeline_, diagnostic)
                || !command.recordDescriptorSetBind(*selected->descriptors_,
                    selected->root_->authorization()->package().artifact().set,
                    nullptr,
                    0u,
                    diagnostic))
                return false;
            for (const auto& domain : selected->ordinaryDescriptors_)
                if (!command.recordDescriptorSetBind(
                        *domain.payload, domain.set, nullptr, 0u, diagnostic))
                    return false;
            break;
        }
        case K::Dispatch: {
            const auto* scalar = inputs->originalScalars()
                                     ->originalArguments()
                                     ->records()[op.commandIndex]
                                     .scalar.get<CommandScalarArguments::Dispatch>();
            if (!command.recordDispatch(scalar->x, scalar->y, scalar->z, diagnostic))
                return false;
            break;
        }
        case K::BufferCopy: {
            BufferCopyDesc desc;
            if (!std::get<TransferCopyArguments>(*inputs->descriptorAt(op.commandIndex)).write(desc)
                || !command.recordBufferCopy(*payload(op, 0u), *payload(op, 1u), desc, diagnostic))
                return false;
            break;
        }
        case K::Finish:
            if (!command.end(diagnostic))
                return false;
            break;
        default:
            break; // Already admitted structural pass boundaries only.
        }
    }
    if (const auto* id = advance(Life::Event::RecordingValidatedAndDrained))
        return fail(id);
    return true;
}

bool VulkanOriginalBindlessCommand::beforeSubmit(
    const VulkanRhiNativeCommandPayload& command, core::pmr::String& diagnostic) const noexcept
{
    const auto& seal = reservation_->originalSeal();
    const char* id = command_ == &command ? nullptr : "RHI-VULKAN-ROOT-FENCE-COMMAND-IDENTITY";
    if (!id)
        id = reservation_->validateRetainedOwnership();
    if (!id)
        id = validatePending();
    if (!id)
        id = Life::inspectTransition(phase_, Life::Event::ReserveSubmission).diagnostic;
    if (id) {
        diagnostic = id;
        return false;
    }
    return true;
}

void VulkanOriginalBindlessCommand::submissionUnproven(
    const VulkanRhiNativeCommandPayload& command) noexcept
{
    if (command_ != &command)
        return;
    advance(Life::Event::CompletionUnproven);
    reservation_->originalSeal()->invalidateOriginalOwnership();
}

void VulkanOriginalBindlessCommand::fenceCompleted(
    const VulkanRhiNativeCommandPayload& command) noexcept
{
    const auto& seal = reservation_->originalSeal();
    if (command_ != &command || command.impl_->device.syntheticRuntime()
        || !command.impl_->submitted || !command.impl_->submitFenceCompleted)
        return;
    if (phase_ == Life::Phase::QuarantinedAfterSubmit) {
        // An authentic fence can prove safe terminal retirement even when the
        // invocation result was uncertain. Invalid journal/result never revive.
        advance(Life::Event::SubmittedQueueAndCallbacksDrained);
        additionalFaults_.release();
        fault_.release();
        return;
    }
    if (phase_ != Life::Phase::SubmitPending)
        return;
    core::pmr::String diagnostic;
    if (validatePending()) {
        submissionUnproven(command);
        return;
    }
    // Every result was reserved cold and names the actual copy destination.
    // A late map failure can leave private bytes, but publishes no member of
    // this set. The same fence and original journal cover all of them.
    for (const auto& binding : readbacks_.bindings()) {
        const auto& source = binding->originalReadbackSource();
        const auto native = vulkanRhiNativePayload(*source->originalObject());
        const auto& request = binding->originalRequest();
        const auto& result = binding->originalResult();
        const auto* bytes =
            native ? static_cast<const std::uint8_t*>(native->backendMappedData()) : nullptr;
        if (!bytes
            || !native->backendInvalidateMappedRead(
                request->offsetBytes(), request->byteCapacity(), diagnostic)) {
            submissionUnproven(command);
            return;
        }
        std::memcpy(result->bytes_.data(), bytes + request->offsetBytes(), result->bytes_.size());
    }
    if (seal->commitOriginalRootSubmission() || advance(Life::Event::CompletionProven)) {
        submissionUnproven(command);
        return;
    }
    for (const auto& binding : readbacks_.bindings())
        binding->originalResult()->published_ = true;
    additionalFaults_.release();
    fault_.release();
}
} // namespace arp::rhi_vulkan

// Vulkan original bindless compute execution
namespace arp::rhi_vulkan {
using namespace rhi;

// A public view of the original command/custody and result. The existing queue
// pool alone retains an in-flight command after callers drop this view.
class VulkanOriginalBindlessComputeExecutionView final : public OriginalBindlessRootExecution {
    friend class VulkanBindlessCrossExtension;

    class ConstructionKey {
        friend class VulkanBindlessCrossExtension;
        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };

public:
    VulkanOriginalBindlessComputeExecutionView(
        ConstructionKey, std::size_t diagnostics, std::uint32_t version)
        : executionVersion_(version)
    {
        diagnostic_.reserve(diagnostics);
    }

    static auto share(core::UniquePtr<VulkanOriginalBindlessComputeExecutionView> view)
    {
        return shareOriginal(std::move(view));
    }

    const char* cancelExecution() const noexcept override
    {
        if (!command_)
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-CANCELLED";
        if (command_->impl_->submitted || command_->impl_->originalSubmissionUnproven)
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-CANCEL-IN-FLIGHT";
        command_.reset();
        return nullptr;
    }

    bool recordingProven() const noexcept override { return command_ && command_->impl_->ended; }

    bool submissionCompleted() const noexcept override
    {
        return command_ && command_->impl_->submitFenceCompleted && !executionDiagnostic();
    }

    bool pollCompletion() const noexcept override
    {
        if (!command_)
            return false;
        const bool done = command_->submittedFenceCompleted();
        if (done)
            retireCompletedVulkanRhiSubmittedCommands(*command_->runtime());
        return done;
    }

    const char* executionDiagnostic() const noexcept override
    {
        if (!command_)
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-CANCELLED";
        return command_->impl_->submitFenceCompleted && transaction_ && result_
                && transaction_->status() == OriginalCommandStateTransaction::Status::Committed
                && result_->publishedBytes()
            ? nullptr
            : "RHI-BINDLESS-ROOT-FENCE-EXECUTION-COMPLETION-UNPROVEN";
    }

    std::uint32_t pendingRecords() const noexcept override
    {
        return command_
                && (command_->impl_->submitted || command_->impl_->originalSubmissionUnproven)
                && !command_->impl_->submitFenceCompleted
            ? 1u
            : 0u;
    }

protected:
    const char* recordExecution(const Request& request) const noexcept override
    {
        if (request.contractVersion != executionVersion_)
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-VERSION";
        if (!command_)
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-CANCELLED";
        auto custody = std::dynamic_pointer_cast<VulkanOriginalBindlessCommand>(
            command_->impl_->originalBindlessCustody);
        if (!custody || custody->command_ != command_.get()
            || custody->phase_ != OriginalCommandNativeLifecycleContract::Phase::Claimed)
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-RECORD-PHASE";
        try {
            core::CpuMemoryQuotaScope scope(originalMetadataQuota());
            if (custody->record(*command_, diagnostic_))
                return nullptr;
        } catch (const std::bad_alloc&) {
            command_.reset();
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-DIAGNOSTIC-CAPACITY";
        }
        command_.reset();
        return diagnostic_.c_str();
    }

    const char* submitExecution(const Request& request) const noexcept override
    {
        if (request.contractVersion != executionVersion_)
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-VERSION";
        if (!command_)
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-CANCELLED";
        if (!command_->impl_->ended || command_->impl_->submitted
            || command_->impl_->originalSubmissionUnproven)
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-SUBMIT-PHASE";
        try {
            core::CpuMemoryQuotaScope scope(originalMetadataQuota());
            return command_->submit(diagnostic_) ? nullptr : diagnostic_.c_str();
        } catch (const std::bad_alloc&) {
            return "RHI-BINDLESS-ROOT-FENCE-EXECUTION-DIAGNOSTIC-CAPACITY";
        }
    }

private:
    const std::uint32_t executionVersion_;
    mutable std::shared_ptr<VulkanRhiNativeCommandPayload> command_;
    std::shared_ptr<const OriginalCommandStateTransaction> transaction_;
    std::shared_ptr<const OriginalCommandBufferReadbackResultSnapshot> result_;
    mutable core::pmr::String diagnostic_{&core::defaultCpuMemoryResource()};
};

std::shared_ptr<const OriginalBindlessRootExecution>
VulkanBindlessCrossExtension::prepareOriginalRootExecutionPayload(GpuDevice& device,
    const OriginalBindlessRootFenceExecutionInputs& inputs,
    const OriginalBindlessRootFenceExecutionBudget& budget,
    core::pmr::String& diagnostic) const
{
    const auto callerQuota = core::currentCpuMemoryQuota();
    const auto fail = [&](const char* id) -> std::shared_ptr<const OriginalBindlessRootExecution> {
        core::CpuMemoryQuotaScope callerScope(callerQuota);
        diagnostic = id;
        return {};
    };
    const char* id = nullptr;
    try {
        core::CpuMemoryQuotaScope scope(inputs.viewQuota);
        auto view = VulkanOriginalBindlessComputeExecutionView::share(
            core::makeUnique<VulkanOriginalBindlessComputeExecutionView>(
                VulkanOriginalBindlessComputeExecutionView::ConstructionKey{},
                budget.maxDiagnosticBytes,
                budget.intent.contractVersion));
        const auto prepareClosure = [&](const auto& root, const char*& failure) {
            core::CpuMemoryQuotaScope nativeScope(inputs.closureQuota);
            const auto& limits = inputs.roots.closureBudget(root, budget.closure);
            const auto selected = inputs.roots.initializedSources(
                root, {nullptr, 0u, inputs.initializedShader, inputs.initializedShaderCount});
            core::pmr::Vector<std::shared_ptr<const VulkanOriginalGeometryContent>> geometry{
                &core::defaultCpuMemoryResource()};
            core::pmr::Vector<std::shared_ptr<const VulkanOriginalGeometryContent>> shader{
                &core::defaultCpuMemoryResource()};
            if ((failure = OriginalBindlessInitializedSourcesContract::project(
                     limits, selected, geometry, shader)))
                return std::shared_ptr<const VulkanBindlessRootNativeClosure>{};
            return VulkanBindlessRootNativeClosure::prepareOriginal(root,
                inputs.inventory,
                device,
                limits,
                inputs.closureQuota,
                failure,
                {geometry.data(), geometry.size(), shader.data(), shader.size()});
        };
        using Sequence = OriginalBindlessRootNativeSequence<VulkanBindlessRootNativeClosure>;
        std::array<Sequence::Owner, 3u> historical;
        if ((id = Sequence::prepareHistoricalInput(
                 {inputs.root, inputs.nextRoot, inputs.finalRoot}, historical, prepareClosure)))
            return fail(id);
        const auto& closure = historical[0u];
        const auto& nextClosure = historical[1u];
        const auto& finalClosure = historical[2u];
        core::pmr::Vector<Sequence::Owner> closures{&core::defaultCpuMemoryResource()};
        {
            core::CpuMemoryQuotaScope nativeScope(inputs.closureQuota);
            if ((id = Sequence::preparePublicInput(inputs.roots,
                     {closure, nextClosure, finalClosure},
                     inputs.inventory,
                     inputs.readback->originalProgram(),
                     closures,
                     prepareClosure)))
                return fail(id);
        }
        const auto nativeRoots = inputs.roots.empty()
            ? Sequence::Input{}
            : Sequence::Input{closures.data(), closures.size(), inputs.roots.budget};
        const auto& dispatchLimits = runtime_->descriptorIndexing().limits.maxComputeWorkGroupCount;
        if ((id = inputs.producedGeometry.inspectNative(closures.data(),
                 closures.size(),
                 inputs.transaction->originalGraph(),
                 inputs.readback->originalProgram(),
                 inputs.readback,
                 inputs.readbacks,
                 std::min(dispatchLimits[0u], dispatchLimits[1u]),
                 capabilities().indirectFirstInstance)))
            return fail(id);
        if (inputs.transaction->hasOriginalBindlessProducedGeometryProfile()) {
            const auto program = rhi::OriginalBindlessProducedProgramContract::inspectNative<
                VulkanBindlessRootNativeClosure>(inputs.readback->originalProgram(),
                nativeRoots,
                inputs.readback,
                inputs.readbacks,
                inputs.producedGeometry.commands);
            if ((id = program.diagnostic))
                return fail(id);
        }
        core::pmr::Vector<std::shared_ptr<const VulkanOriginalBindlessGraphicsPass>> passes{
            &core::defaultCpuMemoryResource()};
        {
            core::CpuMemoryQuotaScope nativeScope(inputs.producedPasses.quota);
            if ((id = OriginalBindlessGraphicsPassSequenceContract::prepare(closures.data(),
                     closures.size(),
                     inputs.readback->originalProgram(),
                     inputs.producedPasses,
                     passes,
                     [&](const auto& selected, const auto& passBudget, const char*& failure) {
                         return VulkanOriginalBindlessGraphicsPass::prepareOriginal(selected,
                             inputs.transaction,
                             inputs.readback->originalProgram(),
                             device,
                             passBudget,
                             inputs.producedPasses.capacity,
                             inputs.producedPasses.quota,
                             failure);
                     })))
                return fail(id);
        }
        auto seal = OriginalCommandRecordingSeal::prepareOriginal(
            inputs.transaction, device, budget.lifecycle, inputs.submissionQuota, {}, id);
        if (!seal)
            return fail(id);
        auto reservation =
            OriginalCommandLifecycleReservation::prepareOriginal(seal, budget.capacity, id);
        if (!reservation)
            return fail(id);
        view->command_ = VulkanOriginalBindlessCommand::prepareOriginal(closure,
            reservation,
            inputs.readback,
            device,
            view->diagnostic_,
            {},
            {},
            true,
            nextClosure,
            inputs.attachmentCapacity,
            finalClosure,
            inputs.readbacks,
            nativeRoots,
            {passes.data(), passes.size()},
            inputs.producedGeometry);
        if (!view->command_)
            return fail(view->diagnostic_.c_str());
        view->transaction_ = inputs.transaction;
        view->result_ = inputs.readback->originalResult();
        diagnostic.clear();
        return view;
    } catch (const std::bad_alloc&) {
        return fail("RHI-BINDLESS-ROOT-FENCE-EXECUTION-VIEW-CAPACITY");
    }
}
} // namespace arp::rhi_vulkan

// Vulkan original geometry content
namespace arp::rhi_vulkan {
using namespace rhi;

std::shared_ptr<const OriginalInitializedGeometrySource>
VulkanBindlessCrossExtension::prepareOriginalInitializedBufferPayload(GpuDevice& device,
    const OriginalInitializedBufferRequest& request,
    const char*& diagnostic) const
{
    return VulkanOriginalGeometryContent::prepareOriginal(device,
        request.desc,
        request.bytes,
        request.byteCount,
        request.budget,
        request.quotas,
        diagnostic);
}

VulkanOriginalGeometryContent::VulkanOriginalGeometryContent(ConstructionKey,
    std::shared_ptr<const Lease> lease,
    std::shared_ptr<VulkanRhiNativeResourcePayload> payload,
    std::shared_ptr<VulkanRhiRuntime> runtime,
    core::pmr::Vector<std::uint8_t> bytes,
    Budget budget,
    Quotas quotas,
    GpuBuffer::CommittedStateObservation state)
    : lease_(std::move(lease)), payload_(std::move(payload)), runtime_(std::move(runtime)),
      bytes_(std::move(bytes)), budget_(budget), quotas_(std::move(quotas)),
      state_(std::move(state)), device_(payload_->backendVulkanDeviceHandle()),
      buffer_(payload_->backendVulkanBufferHandle())
{}

std::uint64_t VulkanOriginalGeometryContent::queryOriginalAllocationBytes(
    GpuDevice& device, const BufferDesc& desc, const char*& diagnostic)
{
    const auto lower = Contract::lowering(device.backend());
    diagnostic = lower.diagnostic;
    if (!lower.initializationAvailable || diagnostic)
        return 0u;
    auto* extension = dynamic_cast<VulkanBindlessCrossExtension*>(
        static_cast<BindlessCrossExtension*>(device.queryInterface(kExtensionBindlessCross)));
    diagnostic = "RHI-VULKAN-GEOMETRY-CONTENT-DEVICE";
    if (!extension || !extension->runtime_ || !extension->nativeResources_)
        return 0u;
    return extension->nativeResources_->queryBufferAllocationBytes(desc, diagnostic);
}

std::shared_ptr<const VulkanOriginalGeometryContent> VulkanOriginalGeometryContent::prepareOriginal(
    GpuDevice& device,
    const BufferDesc& desc,
    const void* data,
    std::size_t bytes,
    const Budget& budget,
    const Quotas& quotas,
    const char*& diagnostic)
{
    const auto reject =
        [&](const char* id) -> std::shared_ptr<const VulkanOriginalGeometryContent> {
        diagnostic = id;
        return {};
    };
    if (const auto* id = Contract::validateDeclaration(desc, bytes, budget))
        return reject(id);
    if (!data)
        return reject("RHI-HOST-GEOMETRY-CONTENT-PAYLOAD");
    const auto lower = Contract::lowering(device.backend(), budget.contractVersion);
    if (!lower.initializationAvailable || lower.diagnostic)
        return reject(lower.diagnostic);
    if (const auto* id = Contract::validateQuotas(device, budget, quotas))
        return reject(id);
    auto* extension = dynamic_cast<VulkanBindlessCrossExtension*>(
        static_cast<BindlessCrossExtension*>(device.queryInterface(kExtensionBindlessCross)));
    if (!extension || !extension->runtime_ || !extension->nativeResources_)
        return reject("RHI-VULKAN-GEOMETRY-CONTENT-DEVICE");
    auto runtime = extension->nativeResources_->runtime();
    if (!runtime || runtime.get() != extension->runtime_ || !runtime->valid()
        || runtime->syntheticRuntime())
        return reject("RHI-VULKAN-GEOMETRY-CONTENT-AUTHENTIC-RUNTIME");
    const auto nativeBytes =
        extension->nativeResources_->queryBufferAllocationBytes(desc, diagnostic);
    if (diagnostic || !nativeBytes)
        return {};
    if (nativeBytes > budget.maxRetainedBufferBytes)
        return reject("RHI-HOST-GEOMETRY-CONTENT-BYTE-CAPACITY");
    try {
        core::pmr::Vector<std::uint8_t> frozen;
        {
            core::CpuMemoryQuotaScope scope(quotas.payload);
            const auto* source = static_cast<const std::uint8_t*>(data);
            frozen.assign(source, source + bytes);
        }
        core::UniquePtr<GpuBuffer> object;
        {
            core::CpuMemoryQuotaScope scope(quotas.resource);
            auto bufferCreation0 = device.createBuffer(desc);
            object = (bufferCreation0 ? std::move(bufferCreation0).takeValue()
                                      : decltype(std::move(bufferCreation0).takeValue()){});
        }
        if (!object)
            return reject("RHI-VULKAN-GEOMETRY-CONTENT-CREATE");
        if (const auto* id = device.validateOriginalResourceRegistration(*object))
            return reject(id);
        if (!object->allocation().estimatedSizeBytes
            || object->allocation().estimatedSizeBytes > budget.maxRetainedBufferBytes)
            return reject("RHI-HOST-GEOMETRY-CONTENT-BYTE-CAPACITY");
        const auto state = object->observeOriginalCommittedState();
        if (!state || state->state() != ResourceState::ShaderRead)
            return reject("RHI-VULKAN-GEOMETRY-CONTENT-STATE");
        auto payload = vulkanRhiNativePayload(*object);
        if (!payload || !payload->backendMappedData() || !payload->backendVulkanBufferHandle()
            || payload->backendVulkanDeviceHandle() != runtime->logicalDevice())
            return reject("RHI-VULKAN-GEOMETRY-CONTENT-NATIVE-BUFFER");
        // writeBuffer performs the actual write and Vulkan flush. The adopted
        // object is still private here, so failed admission publishes nothing.
        const auto written = device.writeBuffer(*object, frozen.data(), frozen.size());
        if (!written.ok())
            return reject("RHI-VULKAN-GEOMETRY-CONTENT-WRITE-FLUSH");
        object->sealWrites();
        auto lease = Lease::prepareOriginal(object,
            {1u, true, Lease::retainedOwnerCount, budget.maxCpuLeaseBytes},
            quotas.lease,
            diagnostic);
        if (!lease)
            return {};
        core::CpuMemoryQuotaScope scope(quotas.metadata);
        auto result =
            shareOriginal(core::makeUnique<VulkanOriginalGeometryContent>(ConstructionKey{},
                std::move(lease),
                std::move(payload),
                std::move(runtime),
                std::move(frozen),
                budget,
                quotas,
                *state));
        diagnostic = result ? result->validate() : "RHI-VULKAN-GEOMETRY-CONTENT-ALLOCATION";
        if (diagnostic)
            return {};
        result->payload_->originalGeometryContent_ = result;
        return result;
    } catch (const std::bad_alloc&) {
        return reject("RHI-VULKAN-GEOMETRY-CONTENT-ALLOCATION");
    }
}

std::shared_ptr<const VulkanOriginalGeometryContent> VulkanOriginalGeometryContent::forPayload(
    const std::shared_ptr<VulkanRhiNativeResourcePayload>& payload) noexcept
{
    if (!payload)
        return {};
    return payload->originalGeometryContent_.lock();
}

const char* VulkanOriginalGeometryContent::validateOriginal(
    const std::shared_ptr<const VulkanOriginalGeometryContent>& self) noexcept
{
    return !self || !self->hasQuotaBoundSharedOwner(self) ? "RHI-VULKAN-GEOMETRY-CONTENT-OWNER"
                                                          : self->validate();
}

const char* VulkanOriginalGeometryContent::validate() const noexcept
{
    if (const auto* id = validateIdentity())
        return id;
    // Immutable bytes survive read-only journal epochs. This current capture
    // is not borrowed by Pending: each native closure freezes its exact cold
    // observation and the original seal authenticates that capture separately.
    const auto current = lease_->originalObject()->observeOriginalCommittedState();
    if (!current || current->resourceGeneration() != state_.resourceGeneration()
        || current->state() != ResourceState::ShaderRead)
        return "RHI-VULKAN-GEOMETRY-CONTENT-STATE";
    return lease_->originalObject()->validateOriginalCommittedState(*current);
}

const char* VulkanOriginalGeometryContent::validateOriginalPending(
    const std::shared_ptr<const VulkanOriginalGeometryContent>& self,
    const std::shared_ptr<const OriginalCommandRecordingSeal>& seal,
    const GpuBuffer::CommittedStateObservation& captured) noexcept
{
    if (!self || !self->hasQuotaBoundSharedOwner(self))
        return "RHI-VULKAN-GEOMETRY-CONTENT-OWNER";
    if (!seal || !seal->hasQuotaBoundSharedOwner(seal))
        return "RHI-VULKAN-GEOMETRY-CONTENT-PENDING-SEAL";
    if (const auto* id = self->validateIdentity())
        return id;
    if (captured.resourceGeneration() != self->state_.resourceGeneration())
        return "RHI-VULKAN-GEOMETRY-CONTENT-PENDING-GENERATION";
    return seal->validateInitializedBufferPending(*self->lease_->originalObject(),
        captured,
        self->budget_.contractVersion == 2u
            ? OriginalInitializedBufferPendingUse::ImmutableBindlessShaderRead6
            : OriginalInitializedBufferPendingUse::ImmutableBindlessGeometryRead5,
        self->budget_.contractVersion == 2u ? 6u : 5u);
}

const char* VulkanOriginalGeometryContent::validateIdentity() const noexcept
{
    if (const auto* id = Lease::validateOriginal(lease_))
        return id;
    const auto* object = lease_->originalObject();
    if (const auto* id = Contract::validateDeclaration(object->desc(), bytes_.size(), budget_))
        return id;
    if (!originalMetadataQuota()
        || !core::SharedOwnerProjection::sameOwner(originalMetadataQuota(), quotas_.metadata)
        || !core::SharedOwnerProjection::sameOwner(lease_->originalMetadataQuota(), quotas_.lease))
        return "RHI-HOST-GEOMETRY-CONTENT-QUOTA";
    if (!runtime_ || !runtime_->valid() || runtime_->syntheticRuntime()
        || device_ != runtime_->logicalDevice() || !payload_
        || !core::SharedOwnerProjection::sameOwner(payload_, vulkanRhiNativePayload(*object))
        || payload_->backendVulkanDeviceHandle() != device_ || !buffer_
        || payload_->backendVulkanBufferHandle() != buffer_)
        return "RHI-VULKAN-GEOMETRY-CONTENT-NATIVE-IDENTITY";
    if (!object->hostWritesSealed() || !object->gpuWritesSealed()
        || !object->gpuTransferWritesSealed())
        return "RHI-VULKAN-GEOMETRY-CONTENT-WRITES-UNSEALED";
    if (!object->allocation().estimatedSizeBytes
        || object->allocation().estimatedSizeBytes > budget_.maxRetainedBufferBytes)
        return "RHI-HOST-GEOMETRY-CONTENT-BYTE-CAPACITY";
    return nullptr;
}

const char* VulkanOriginalGeometryContent::validateLease(
    const std::shared_ptr<const VulkanOriginalGeometryContent>& self,
    const std::shared_ptr<const Lease>& lease) noexcept
{
    if (const auto* id = validateOriginal(self))
        return id;
    if (const auto* id = Lease::validateOriginal(lease))
        return id;
    return core::SharedOwnerProjection::sameOwner(lease, self->lease_)
        ? nullptr
        : "RHI-VULKAN-GEOMETRY-CONTENT-LEASE-JOIN";
}

const char* VulkanOriginalGeometryContent::analyzeInitializedIndices(
    const std::shared_ptr<const VulkanOriginalGeometryContent>& self,
    const std::shared_ptr<const Lease>& lease,
    IndexFormat format,
    std::uint64_t offset,
    std::uint64_t first,
    std::uint64_t count,
    std::int32_t base,
    IndexInputConsumptionContract::DrawRange& output) noexcept
{
    output = {};
    if (const auto* id = validateLease(self, lease))
        return id;
    return Contract::analyzeIndexBytes(self->budget_.definition,
        self->bytes_.data(),
        self->bytes_.size(),
        format,
        offset,
        first,
        count,
        base,
        output);
}

const char* VulkanOriginalGeometryContent::validateInitializedVertices(
    const std::shared_ptr<const VulkanOriginalGeometryContent>& self,
    const std::shared_ptr<const Lease>& lease,
    const VertexInputConsumptionContract::Stream& stream,
    std::uint64_t offset,
    std::uint64_t vertices,
    std::uint64_t firstVertex,
    std::uint64_t instances,
    std::uint64_t firstInstance) noexcept
{
    if (const auto* id = validateLease(self, lease))
        return id;
    return Contract::validateVertexBytes(self->budget_.definition,
        self->bytes_.size(),
        stream,
        offset,
        vertices,
        firstVertex,
        instances,
        firstInstance);
}
} // namespace arp::rhi_vulkan
