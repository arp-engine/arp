#include "rhi/backends/vulkan/vulkan_native_commands.h"

#include "core/diagnostics/cpu_trace.h"
#include "core/memory/cpu_allocator.h"
#include "rhi/backends/vulkan/vulkan_attachment_operations.h"
#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/backends/vulkan/vulkan_command_domain.h"
#include "rhi/backends/vulkan/vulkan_native_commands_impl.h"
#include "rhi/backends/vulkan/vulkan_original_bindless_command.h"
#include "rhi/backends/vulkan/vulkan_original_graphics_pipeline.h"
#include "rhi/backends/vulkan/vulkan_query_pool.h"
#include "rhi/backends/vulkan/vulkan_render_pass_storage.h"
#include "rhi/backends/vulkan/vulkan_queue_call_timing.h"
#include "rhi/backends/vulkan/vulkan_runtime.h"
#include "rhi/backends/vulkan/vulkan_texture_descriptor.h"
#include "rhi/frontend/command/command_attachment_validation.h"
#include "rhi/frontend/command/command_state.h"
#include "rhi/frontend/transfer/transfer_readback_borrowed_retirement.h"
#include "rhi/gpu_diagnostics.h"
#include "rhi/semantics/command_retention_validation.h"
#include "rhi/semantics/native_command_lowering.h"
#include "rhi/semantics/query_lowering.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

// Vulkan native commands
namespace arp::rhi_vulkan {

namespace {

template <typename Fn> Fn vulkanNativeCommandsFunctionFrom(PFN_vkVoidFunction value)
{
    Fn result = nullptr;
    static_assert(sizeof(result) == sizeof(value), "unexpected Vulkan function pointer size");
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

std::pmr::string vulkanNativeCommandsVkFailure(const char* operation, VkResult result)
{
    std::ostringstream message;
    message << operation << " failed: " << static_cast<int>(result);
    return arp::core::toPmrString(message.str());
}

VkImageLayout layoutFor(rhi::ResourceState state)
{
    switch (state) {
    case rhi::ResourceState::Undefined:
        return VK_IMAGE_LAYOUT_UNDEFINED;
    case rhi::ResourceState::CopySrc:
        return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case rhi::ResourceState::CopyDst:
        return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    case rhi::ResourceState::ShaderRead:
        return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case rhi::ResourceState::ShaderWrite:
        return VK_IMAGE_LAYOUT_GENERAL;
    case rhi::ResourceState::ColorAttachment:
        return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case rhi::ResourceState::DepthAttachment:
        return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    case rhi::ResourceState::Present:
        return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    }
    return VK_IMAGE_LAYOUT_UNDEFINED;
}

std::uint32_t bytesPerPixelForVulkanCopy(VkFormat format)
{
    switch (format) {
    case VK_FORMAT_R8_UNORM:
        return 1u;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
        return 4u;
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R32_SFLOAT:
        return 4u;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        return 8u;
    case VK_FORMAT_D32_SFLOAT:
        return 4u;
    case VK_FORMAT_D24_UNORM_S8_UINT:
        return 4u;
    default:
        break;
    }
    return 0u;
}

/// True for Vulkan block-compressed formats (BC1/BC3/BC7). These require
/// block-aware upload math: bufferRowLength is in texels (a multiple of the
/// 4x4 block extent), and bytesPerRow is a byte pitch over block rows.
bool isVulkanBlockCompressed(VkFormat format) noexcept
{
    switch (format) {
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
    case VK_FORMAT_BC3_UNORM_BLOCK:
    case VK_FORMAT_BC3_SRGB_BLOCK:
    case VK_FORMAT_BC7_UNORM_BLOCK:
    case VK_FORMAT_BC7_SRGB_BLOCK:
        return true;
    default:
        return false;
    }
}

/// Bytes per 4x4 block for a Vulkan BC format (BC1=8, BC3/BC7=16). Returns 0
/// for non-block-compressed formats.
std::uint32_t vulkanBytesPerBlock(VkFormat format) noexcept
{
    switch (format) {
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
        return 8u;
    case VK_FORMAT_BC3_UNORM_BLOCK:
    case VK_FORMAT_BC3_SRGB_BLOCK:
    case VK_FORMAT_BC7_UNORM_BLOCK:
    case VK_FORMAT_BC7_SRGB_BLOCK:
        return 16u;
    default:
        return 0u;
    }
}

/// Texel row length for a VkBufferImageCopy of a block-compressed format.
/// Vulkan requires bufferRowLength in texels and a multiple of the block
/// extent (4). Given a byte row pitch (bytesPerRow), this computes
/// (bytesPerRow / bytesPerBlock) * blockExtent = blocksPerRow * 4.
std::uint32_t vulkanBlockRowLengthTexels(std::uint32_t bytesPerRow, VkFormat format) noexcept
{
    const auto bp = vulkanBytesPerBlock(format);
    if (bp == 0u || bytesPerRow % bp != 0u)
        return 0u;
    return (bytesPerRow / bp) * 4u;
}

VkExtent3D vulkanImageCopyExtent(
    const rhi::Extent3D& extent, const rhi::TextureSubresourceRange& subresources) noexcept
{
    // The RHI copy extent uses depth for the number of contiguous slices. In
    // Vulkan, 2D-array/cube slices are represented by layerCount and the
    // image extent depth must remain one. A true 3D texture has one array
    // layer and keeps its physical depth here.
    return {
        extent.width,
        extent.height,
        subresources.arrayLayerCount > 1u ? 1u : extent.depth,
    };
}

VkPipelineStageFlags stageFor(rhi::ResourceState state)
{
    switch (state) {
    case rhi::ResourceState::CopySrc:
    case rhi::ResourceState::CopyDst:
        return VK_PIPELINE_STAGE_TRANSFER_BIT;
    case rhi::ResourceState::ShaderRead:
        return VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
            | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    case rhi::ResourceState::ShaderWrite:
        return VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    case rhi::ResourceState::ColorAttachment:
        return VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    case rhi::ResourceState::DepthAttachment:
        return VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
            | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    case rhi::ResourceState::Present:
        return VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    case rhi::ResourceState::Undefined:
        return VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    }
    return VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
}

VkAccessFlags accessFor(rhi::ResourceState state)
{
    switch (state) {
    case rhi::ResourceState::CopySrc:
        return VK_ACCESS_TRANSFER_READ_BIT;
    case rhi::ResourceState::CopyDst:
        return VK_ACCESS_TRANSFER_WRITE_BIT;
    case rhi::ResourceState::ShaderRead:
        return VK_ACCESS_SHADER_READ_BIT;
    case rhi::ResourceState::ShaderWrite:
        return VK_ACCESS_SHADER_WRITE_BIT;
    case rhi::ResourceState::ColorAttachment:
        return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    case rhi::ResourceState::DepthAttachment:
        return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
            | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    case rhi::ResourceState::Undefined:
    case rhi::ResourceState::Present:
        return 0;
    }
    return 0;
}

VkPipelineStageFlags stageMaskFor(rhi::PipelineStage stages)
{
    VkPipelineStageFlags result = 0;
    const auto has = [&](rhi::PipelineStage stage) {
        return static_cast<std::uint32_t>(stages & stage) != 0;
    };
    if (has(rhi::PipelineStage::TopOfPipe))
        result |= VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    if (has(rhi::PipelineStage::Transfer))
        result |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (has(rhi::PipelineStage::VertexShader))
        result |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
    if (has(rhi::PipelineStage::FragmentShader))
        result |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    if (has(rhi::PipelineStage::ComputeShader))
        result |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    if (has(rhi::PipelineStage::ColorAttachmentOutput))
        result |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (has(rhi::PipelineStage::DepthStencil)) {
        result |=
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    }
    if (has(rhi::PipelineStage::Present))
        result |= VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    if (has(rhi::PipelineStage::DrawIndirect))
        result |= VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
    if (has(rhi::PipelineStage::VertexInput))
        result |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    return result;
}

VkAccessFlags accessMaskFor(rhi::ResourceAccess accesses)
{
    VkAccessFlags result = 0;
    const auto has = [&](rhi::ResourceAccess access) {
        return static_cast<std::uint32_t>(accesses & access) != 0;
    };
    if (has(rhi::ResourceAccess::TransferRead))
        result |= VK_ACCESS_TRANSFER_READ_BIT;
    if (has(rhi::ResourceAccess::TransferWrite))
        result |= VK_ACCESS_TRANSFER_WRITE_BIT;
    if (has(rhi::ResourceAccess::ShaderRead))
        result |= VK_ACCESS_SHADER_READ_BIT;
    if (has(rhi::ResourceAccess::ShaderWrite))
        result |= VK_ACCESS_SHADER_WRITE_BIT;
    if (has(rhi::ResourceAccess::ColorAttachmentRead))
        result |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
    if (has(rhi::ResourceAccess::ColorAttachmentWrite))
        result |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    if (has(rhi::ResourceAccess::DepthStencilRead))
        result |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    if (has(rhi::ResourceAccess::DepthStencilWrite))
        result |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    if (has(rhi::ResourceAccess::PresentRead))
        result |= VK_ACCESS_MEMORY_READ_BIT;
    if (has(rhi::ResourceAccess::IndirectCommandRead))
        result |= VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    if (has(rhi::ResourceAccess::VertexAttributeRead))
        result |= VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
    if (has(rhi::ResourceAccess::IndexRead))
        result |= VK_ACCESS_INDEX_READ_BIT;
    return result;
}

VkImageAspectFlags aspectFor(rhi::TextureAspect aspect)
{
    switch (aspect) {
    case rhi::TextureAspect::Color:
        return VK_IMAGE_ASPECT_COLOR_BIT;
    case rhi::TextureAspect::Depth:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case rhi::TextureAspect::Stencil:
        return VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    return VK_IMAGE_ASPECT_COLOR_BIT;
}

using ReusableCommandResources = VulkanRhiCommandDomain::ReusableCommandResources;

bool graphicsSectionStorageReuseEnabled()
{
    static const bool enabled = std::getenv("ARP_VULKAN_DISABLE_SECTION_STORAGE_REUSE") == nullptr;
    return enabled;
}

void destroyReusableCommandResources(
    const VulkanRhiRuntime& runtime, ReusableCommandResources resources)
{
    const auto destroy = vulkanNativeCommandsFunctionFrom<PFN_vkDestroyCommandPool>(
        runtime.getDeviceProcAddr("vkDestroyCommandPool"));
    if (destroy && resources.commandPool)
        destroy(runtime.logicalDevice(), resources.commandPool, nullptr);
}

bool acquireReusableFence(const std::shared_ptr<VulkanRhiRuntime>& runtime,
    VkFence& fence,
    core::pmr::String& diagnostics)
{
    ARP_CPU_TRACE("vk.fence.recycle");
    diagnostics.clear();
    if (!runtime)
        return false;
    if (const auto* id = runtime->commandDomain().ownerDiagnostic()) {
        diagnostics = id;
        return false;
    }
    for (auto& cached : runtime->commandDomain().reusableFences) {
        if (!cached)
            continue;
        const auto reset = vulkanNativeCommandsFunctionFrom<PFN_vkResetFences>(
            runtime->getDeviceProcAddr("vkResetFences"));
        if (!reset) {
            diagnostics = "RHI-VULKAN-REUSE-FENCE-RESET-ENTRYPOINT";
            return false;
        }
        if (reset(runtime->logicalDevice(), 1u, &cached) != VK_SUCCESS) {
            diagnostics = "RHI-VULKAN-REUSE-FENCE-RESET-FAILED";
            return false;
        }
        fence = std::exchange(cached, VK_NULL_HANDLE);
        return true;
    }
    return false;
}

void releaseReusableFence(const std::shared_ptr<VulkanRhiRuntime>& runtime, VkFence fence)
{
    if (!runtime || !fence)
        return;
    if (!runtime->commandDomain().ownerDiagnostic())
        for (auto& slot : runtime->commandDomain().reusableFences)
            if (!slot) {
                slot = fence;
                return;
            }
    const auto destroy = vulkanNativeCommandsFunctionFrom<PFN_vkDestroyFence>(
        runtime->getDeviceProcAddr("vkDestroyFence"));
    if (destroy)
        destroy(runtime->logicalDevice(), fence, nullptr);
}

void clearReusableFences(const VulkanRhiRuntime& runtime)
{
    const auto destroy = vulkanNativeCommandsFunctionFrom<PFN_vkDestroyFence>(
        runtime.getDeviceProcAddr("vkDestroyFence"));
    if (!destroy)
        return;
    for (auto& fence : runtime.commandDomain().reusableFences)
        if (fence)
            destroy(runtime.logicalDevice(), std::exchange(fence, VK_NULL_HANDLE), nullptr);
}

bool acquireReusableCommandResources(const std::shared_ptr<VulkanRhiRuntime>& runtime,
    std::uint32_t family,
    VkCommandPool& pool,
    VkCommandBuffer& buffer,
    core::pmr::String& diagnostics,
    bool graphicsSection = false)
{
    ARP_CPU_TRACE("vk.encoder.recycle");
    diagnostics.clear();
    if (!runtime)
        return false;
    if (const auto* id = runtime->commandDomain().ownerDiagnostic()) {
        diagnostics = id;
        return false;
    }
    auto& slots = graphicsSection ? runtime->commandDomain().reusableGraphicsSections
                                  : runtime->commandDomain().reusableCommands;
    for (auto& cached : slots) {
        if (!cached.commandPool || cached.queueFamilyIndex != family)
            continue;
        const auto reset = vulkanNativeCommandsFunctionFrom<PFN_vkResetCommandPool>(
            runtime->getDeviceProcAddr("vkResetCommandPool"));
        if (!reset) {
            diagnostics = "RHI-VULKAN-REUSE-COMMAND-RESET-ENTRYPOINT";
            return false;
        }
        if (reset(runtime->logicalDevice(), cached.commandPool, 0u) != VK_SUCCESS) {
            diagnostics = "RHI-VULKAN-REUSE-COMMAND-RESET-FAILED";
            return false;
        }
        pool = cached.commandPool;
        buffer = cached.commandBuffer;
        cached = {};
        return true;
    }
    return false;
}

void releaseReusableCommandResources(const std::shared_ptr<VulkanRhiRuntime>& runtime,
    std::uint32_t family,
    VkCommandPool pool,
    VkCommandBuffer buffer,
    bool graphicsSection = false)
{
    if (!runtime || !pool)
        return;
    auto& slots = graphicsSection ? runtime->commandDomain().reusableGraphicsSections
                                  : runtime->commandDomain().reusableCommands;
    if (buffer && !runtime->commandDomain().ownerDiagnostic() && !runtime->deviceLost())
        for (auto& slot : slots)
            if (!slot.commandPool) {
                slot = {pool, buffer, family};
                return;
            }
    destroyReusableCommandResources(*runtime, {pool, buffer, family});
}

void clearReusableCommandResources(const VulkanRhiRuntime& runtime)
{
    for (auto& cached : runtime.commandDomain().reusableCommands) {
        destroyReusableCommandResources(runtime, cached);
        cached = {};
    }
    for (auto& cached : runtime.commandDomain().reusableGraphicsSections) {
        destroyReusableCommandResources(runtime, cached);
        cached = {};
    }
}

// One existing fixed cache, one bounded publication attempt. Atomics avoid
// reader data races; the sequence prevents a mixed frame/count/scope snapshot.
// Completion owners serialize their work; a concurrent publisher fails closed
// instead of spinning or blocking the recording/completion path.
bool publishCompletedTiming(
    const VulkanRhiRuntime& runtime, const rhi::GpuTimingSample& sample) noexcept
{
    auto& result = runtime.commandDomain().timing;
    auto sequence = result.sequence.load(std::memory_order_acquire);
    if (sample.scopeCount > rhi::GpuTimingSample::kMaxScopes || (sequence & 1u)
        || sequence > UINT64_MAX - 2u
        || !result.sequence.compare_exchange_strong(
            sequence, sequence + 1u, std::memory_order_acq_rel, std::memory_order_acquire))
        return false;
    // Pair with the reader's acquire fence through any newly observed payload
    // atomic. Seeing new fields then requires observing at least the odd
    // sequence, including on weakly ordered hosts.
    std::atomic_thread_fence(std::memory_order_release);
    result.frameSerial.store(sample.completedFrameSerial, std::memory_order_relaxed);
    result.availability.store(sample.availability, std::memory_order_relaxed);
    result.diagnostic.store(sample.diagnostic, std::memory_order_relaxed);
    for (std::uint32_t i = 0u; i < sample.scopeCount; ++i) {
        result.scopeIds[i].store(sample.scopes[i].scopeId, std::memory_order_relaxed);
        result.scopeMilliseconds[i].store(sample.scopes[i].elapsedMs, std::memory_order_relaxed);
    }
    result.scopeCount.store(sample.scopeCount, std::memory_order_relaxed);
    result.sequence.store(sequence + 2u, std::memory_order_release);
    return true;
}

void publishCompletedTimingPool(const VulkanRhiRuntime& runtime,
    const VulkanRhiQueryPoolPayload& pool,
    const std::uint64_t frameSerial,
    const std::uint64_t* fullFrameNanoseconds)
{
    auto sample = pool.completedTimingSample(runtime, frameSerial);
    if (sample.availability != rhi::GpuTimingAvailability::Available)
        return;
    // Include this command's actual full-frame result when space permits.
    // A previous command's result cannot supply this scope. All 32 names fit.
    if (fullFrameNanoseconds && sample.scopeCount < rhi::GpuTimingSample::kMaxScopes) {
        for (auto i = sample.scopeCount; i > 0u; --i)
            sample.scopes[i] = sample.scopes[i - 1u];
        sample.scopes[0] = {0u, static_cast<float>(*fullFrameNanoseconds) / 1000000.0f};
        ++sample.scopeCount;
    }
    sample.diagnostic = "Vulkan timestamp query";
    (void)publishCompletedTiming(runtime, sample);
}

void retireCompletedSubmittedCommands(const VulkanRhiRuntime& runtime)
{
    ARP_CPU_TRACE("vk.retire_commands");
    if (runtime.commandDomain().ownerDiagnostic())
        return;
    auto& commands = runtime.commandDomain().submitted;
    for (auto& command : commands) {
        if (!command || !command->submittedFenceCompleted())
            continue;
        runtime.commandDomain().completedFrameSerial =
            std::max(runtime.commandDomain().completedFrameSerial, command->observedFrameSerial());
        command.reset();
    }
}

std::shared_ptr<VulkanRhiNativeCommandPayload>* retainSubmittedCommandForAsyncRetirement(
    const VulkanRhiRuntime& runtime,
    std::shared_ptr<VulkanRhiNativeCommandPayload> command,
    std::pmr::string& diagnostics)
{
    auto& commands = runtime.commandDomain().submitted;
    auto slot = std::find(commands.begin(), commands.end(), nullptr);
    // Admission already polled the owner domain. Poll again only if intervening
    // work used the last free slot before the native submission boundary.
    if (slot == commands.end()) {
        retireCompletedSubmittedCommands(runtime);
        slot = std::find(commands.begin(), commands.end(), nullptr);
    }
    if (slot == commands.end()) {
        diagnostics = "RHI-VULKAN-SUBMISSION-RETIREMENT-CAPACITY";
        return nullptr;
    }
    *slot = std::move(command);
    return &*slot;
}

bool asyncSubmittedCommandRetirementHasCapacity(
    const VulkanRhiRuntime& runtime, std::pmr::string& diagnostics)
{
    retireCompletedSubmittedCommands(runtime);
    auto& commands = runtime.commandDomain().submitted;
    if (std::find(commands.begin(), commands.end(), nullptr) == commands.end()) {
        diagnostics = "RHI-VULKAN-SUBMISSION-RETIREMENT-CAPACITY";
        return false;
    }
    // Physical slots already exist; acceptance and retention never allocate.
    return true;
}

} // namespace

void VulkanRhiNativeCommandPayload::Impl::prepareGraphicsSectionStorage(
    std::uint32_t maxOwners, std::uint32_t maxObservations)
{
    maxResourceOwners = maxOwners;
    maxSectionIndexObservations = maxObservations;
    // A scoped quota must account for its own recording allocations. Cache only
    // globally charged storage so device idle memory cannot retain a caller's quota.
    sectionStorageCacheable = graphicsSectionStorageReuseEnabled()
        && !device.commandDomain().ownerDiagnostic() && !core::currentCpuMemoryQuota();
    if (sectionStorageCacheable) {
        for (auto& cached : device.commandDomain().reusableSectionStorage) {
            if (cached.ownerLimit != maxOwners || cached.observationLimit != maxObservations)
                continue;
            ARP_CPU_TRACE("vk.sections.reuse_cpu_storage");
            retainedResources.swap(cached.owners);
            resourceOwnerIndex.swap(cached.ownerIndex);
            sectionIndexContents.swap(cached.indexObservations);
            resourceOwnerCapacity = std::exchange(cached.ownerLimit, 0u);
            cached.observationLimit = 0u;
            return;
        }
    }
    ARP_CPU_TRACE("vk.sections.allocate_cpu_storage");
    reserveResourceOwners(maxOwners);
    sectionIndexContents.reserve(maxObservations);
}

void VulkanRhiNativeCommandPayload::Impl::recycleGraphicsSectionStorage() noexcept
{
    if (!sectionStorageCacheable || !resourceOwnerCapacity
        || device.commandDomain().ownerDiagnostic() || device.deviceLost()
        || (sectionConsumed && !sectionRetired))
        return;
    auto budget = VulkanRhiCommandDomain::GraphicsSectionStorage::maxCachedBytes;
    const auto charge = [&budget](const auto& values) {
        constexpr auto elementSize = sizeof(*values.data());
        if (values.capacity() > budget / elementSize)
            return false;
        budget -= values.capacity() * elementSize;
        return true;
    };
    if (!charge(retainedResources) || !charge(resourceOwnerIndex) || !charge(sectionIndexContents))
        return;
    for (auto& cached : device.commandDomain().reusableSectionStorage) {
        if (cached.ownerLimit)
            continue;
        // Remove hash entries in reverse insertion order. Each entry's original
        // probe chain still contains all owners that preceded it.
        for (auto remaining = retainedResources.size(); remaining > 0u; --remaining) {
            const auto index = remaining - 1u;
            auto bucket = resourceOwnerBucket(retainedResources[index].get());
            while (resourceOwnerIndex[bucket] != index)
                bucket = (bucket + 1u) % resourceOwnerIndex.size();
            resourceOwnerIndex[bucket] = noResourceOwner;
        }
        retainedResources.clear();
        sectionIndexContents.clear();
        cached.owners.swap(retainedResources);
        cached.ownerIndex.swap(resourceOwnerIndex);
        cached.indexObservations.swap(sectionIndexContents);
        cached.ownerLimit = resourceOwnerCapacity;
        cached.observationLimit = maxSectionIndexObservations;
        return;
    }
}

VulkanRhiNativeCommandPayload::VulkanRhiNativeCommandPayload(core::UniquePtr<Impl> impl)
    : impl_(std::move(impl))
{}

VulkanRhiNativeCommandPayload::~VulkanRhiNativeCommandPayload()
{
    if (!impl_) {
        return;
    }
    if (impl_->graphicsSection) {
        impl_->recycleGraphicsSectionStorage();
        releaseReusableCommandResources(impl_->deviceOwner,
            impl_->device.graphicsQueueFamilyIndex(),
            impl_->commandPool,
            impl_->commandBuffer,
            true);
        return;
    }
    auto* waitForFences = vulkanNativeCommandsFunctionFrom<PFN_vkWaitForFences>(
        impl_->device.getDeviceProcAddr("vkWaitForFences"));
    auto* destroyFence = vulkanNativeCommandsFunctionFrom<PFN_vkDestroyFence>(
        impl_->device.getDeviceProcAddr("vkDestroyFence"));
    bool commandResourcesSafeToRecycle = !impl_->submitted;
    if (impl_->submitFence) {
        bool fenceWaited = impl_->submitFenceCompleted;
        if (!impl_->submitFenceCompleted && impl_->submitted && waitForFences) {
            const auto result = waitForFences(impl_->device.logicalDevice(),
                1,
                &impl_->submitFence,
                VK_TRUE,
                VulkanRhiFrameWaitPolicy::frameFenceTimeoutNanoseconds);
            impl_->device.captureOriginalDeviceLoss(result);
            fenceWaited = result == VK_SUCCESS;
        }
        commandResourcesSafeToRecycle = fenceWaited || !impl_->submitted;
        if (fenceWaited && impl_->submitted)
            resolveSubmittedCompletion();
        if (fenceWaited) {
            for (const auto& query : impl_->recordedTimestampQueries) {
                if (query.recorded && query.pool) {
                    query.pool->markCompleted(impl_->device, query.queryIndex);
                }
            }
        } else if (!impl_->submitted) {
            for (const auto& query : impl_->recordedTimestampQueries) {
                if (query.recorded && query.pool && !query.originalSlot) {
                    query.pool->rollbackRecorded(query.queryIndex);
                }
            }
        }
        if (fenceWaited) {
            const auto reusableFence = impl_->submitFence;
            impl_->submitFence = VK_NULL_HANDLE;
            releaseReusableFence(impl_->deviceOwner, reusableFence);
        }
        if (destroyFence && impl_->submitFence) {
            destroyFence(impl_->device.logicalDevice(), impl_->submitFence, nullptr);
        }
    } else if (!impl_->submitted) {
        for (const auto& query : impl_->recordedTimestampQueries) {
            if (query.recorded && query.pool && !query.originalSlot) {
                query.pool->rollbackRecorded(query.queryIndex);
            }
        }
    }
    if (!impl_->submitted)
        for (auto& fault : impl_->pendingBindlessFaults)
            fault.result->abandon();
    if (!impl_->submitted && impl_->retainedResourceStates)
        impl_->retainedResourceStates->rollback();
    if (impl_->timestampQueryPool) {
        if (auto* destroyQueryPool = vulkanNativeCommandsFunctionFrom<PFN_vkDestroyQueryPool>(
                impl_->device.getDeviceProcAddr("vkDestroyQueryPool"))) {
            destroyQueryPool(impl_->device.logicalDevice(), impl_->timestampQueryPool, nullptr);
        }
    }
    if (!impl_->submitted)
        for (const auto& section : impl_->graphicsSections)
            if (section)
                section->impl_->sectionRetired = true;
    impl_->graphicsSections.fill({});
    if (!impl_->originalRenderPassBorrowed)
        destroyVulkanRhiNativeRenderPassResources(impl_->device, impl_->activeRenderPass);
    for (std::uint32_t index = 0; index < impl_->retainedRenderPassCount; ++index) {
        destroyVulkanRhiNativeRenderPassResources(
            impl_->device, impl_->retainedRenderPasses[index]);
    }
    // Private cold passes reference the retained images. Destroy native pass
    // handles before cancellation drops their admitted image owners.
    if (!impl_->submitted && impl_->recordingRetention)
        (void)impl_->recordingRetention->abandonUnsubmitted();
    if (commandResourcesSafeToRecycle) {
        if (impl_->bindlessFaultPreamble) {
            if (auto* freeCommandBuffers =
                    vulkanNativeCommandsFunctionFrom<PFN_vkFreeCommandBuffers>(
                        impl_->device.getDeviceProcAddr("vkFreeCommandBuffers"))) {
                freeCommandBuffers(impl_->device.logicalDevice(),
                    impl_->commandPool,
                    1u,
                    &impl_->bindlessFaultPreamble);
            }
            impl_->bindlessFaultPreamble = VK_NULL_HANDLE;
        }
        releaseReusableCommandResources(impl_->deviceOwner,
            impl_->device.graphicsQueueFamilyIndex(),
            impl_->commandPool,
            impl_->commandBuffer);
    } else {
        destroyReusableCommandResources(impl_->device,
            {
                impl_->commandPool,
                impl_->commandBuffer,
                impl_->device.graphicsQueueFamilyIndex(),
            });
    }
}

const std::shared_ptr<VulkanRhiRuntime>& VulkanRhiNativeCommandPayload::runtime() const noexcept
{
    return impl_->deviceOwner;
}

rhi::GpuCompletionKind VulkanRhiNativeCommandPayload::kind() const noexcept
{
    return impl_ && impl_->device.syntheticRuntime() ? rhi::GpuCompletionKind::Validator
                                                     : rhi::GpuCompletionKind::Native;
}

rhi::GpuCompletionObservation VulkanRhiNativeCommandPayload::poll() const noexcept
{
    if (impl_ && impl_->device.commandDomain().ownerDiagnostic()) {
        const auto state = impl_->publishedCompletion.load(std::memory_order_acquire);
        return {state,
            state == rhi::GpuCompletionState::Failed
                ? rhi::Status::failure("RHI-VULKAN-COMPLETION-UNPROVEN")
                : rhi::Status::success()};
    }
    auto* self = const_cast<VulkanRhiNativeCommandPayload*>(this);
    if (self->submittedFenceCompleted()) {
        retireCompletedVulkanRhiSubmittedCommands(impl_->device);
        // Physical completion permits retirement, not a successful publication
        // or proof that an uncertain queue invocation executed.
        const auto* id = impl_->originalSubmissionUnproven ? "RHI-VULKAN-COMPLETION-UNPROVEN"
                                                           : impl_->recordingStorageFailure;
        if (id)
            return {rhi::GpuCompletionState::Failed, rhi::Status::failure(id)};
        return {rhi::GpuCompletionState::Completed, rhi::Status::success()};
    }
    const auto* id = !impl_ || !impl_->submitted ? "RHI-VULKAN-COMPLETION-NOT-SUBMITTED"
        : impl_->device.deviceLost()             ? "RHI-DEVICE-LOST"
        : impl_->originalSubmissionUnproven      ? "RHI-VULKAN-COMPLETION-UNPROVEN"
                                                 : nullptr;
    if (id)
        return {rhi::GpuCompletionState::Failed, rhi::Status::failure(id)};
    return {};
}

rhi::Status VulkanRhiNativeCommandPayload::wait() const
{
    core::pmr::String diagnostic;
    auto* self = const_cast<VulkanRhiNativeCommandPayload*>(this);
    if (!self->waitSubmittedFence(diagnostic))
        return rhi::Status::failure(diagnostic);
    return poll().status;
}

bool VulkanRhiNativeCommandPayload::submittedFenceCompleted()
{
    if (ordinaryTextureUploadThreadDiagnostic())
        return false;
    if (!impl_ || !impl_->submitted)
        return false;
    if (impl_->device.commandDomain().ownerDiagnostic())
        return false;
    if (impl_->submitFenceCompleted)
        return true;
    // A failed query submission has no usable fence provenance. Only this
    // device's explicit idle-retirement path may release its quarantine.
    if (impl_->originalSubmissionUnproven
        && (impl_->ordinaryJournalAliased || impl_->hasRecordedTimestampQueries()
            || impl_->internalProfiling))
        return false;
    if (impl_->device.syntheticRuntime()) {
        // Explicit validator runtime only. This never authorizes Native work.
        resolveSubmittedCompletion();
        return true;
    }
    if (!impl_->submitFence)
        return false;
    const auto getFenceStatus = vulkanNativeCommandsFunctionFrom<PFN_vkGetFenceStatus>(
        impl_->device.getDeviceProcAddr("vkGetFenceStatus"));
    if (!getFenceStatus)
        return false;
    const auto status = getFenceStatus(impl_->device.logicalDevice(), impl_->submitFence);
    impl_->device.captureOriginalDeviceLoss(status);
    if (status == VK_SUCCESS) {
        resolveSubmittedCompletion();
        return true;
    }
    if (status != VK_NOT_READY && impl_->originalBindlessCustody) {
        impl_->originalSubmissionUnproven = true;
        impl_->originalBindlessCustody->submissionUnproven(*this);
    }
    return false;
}

bool VulkanRhiNativeCommandPayload::waitSubmittedFence(std::pmr::string& diagnostics)
{
    return waitSubmittedFenceUntil(std::chrono::steady_clock::now()
            + std::chrono::nanoseconds(VulkanRhiFrameWaitPolicy::frameFenceTimeoutNanoseconds),
        diagnostics);
}

bool VulkanRhiNativeCommandPayload::waitSubmittedFenceUntil(
    std::chrono::steady_clock::time_point deadline, std::pmr::string& diagnostics)
{
    if (const auto* id = ordinaryTextureUploadThreadDiagnostic()) {
        diagnostics = id;
        return false;
    }
    const auto now = std::chrono::steady_clock::now();
    if (const auto* id = impl_->device.commandDomain().ownerDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (deadline == std::chrono::steady_clock::time_point{}) {
        diagnostics = "RHI-VULKAN-COMPLETION-DEADLINE-INVALID";
        return false;
    }
    if (deadline <= now) {
        diagnostics = "RHI-VULKAN-COMPLETION-DEADLINE-EXPIRED";
        return false;
    }
    if (!impl_ || !impl_->submitted) {
        diagnostics = "RHI-VULKAN-COMPLETION-NOT-SUBMITTED";
        return false;
    }
    if (submittedFenceCompleted()) {
        diagnostics.clear();
        return true;
    }
    if (impl_->originalSubmissionUnproven
        && (impl_->ordinaryJournalAliased || impl_->hasRecordedTimestampQueries()
            || impl_->internalProfiling)) {
        diagnostics = impl_->recordingStorage && impl_->recordingStorage->originalProgram
            ? "RHI-VULKAN-ORIGINAL-STREAM-QUEUE-QUARANTINED"
            : "RHI-VULKAN-QUERY-QUEUE-QUARANTINED";
        return false;
    }
    if (!impl_->submitFence) {
        diagnostics = "RHI-VULKAN-COMPLETION-FENCE-MISSING";
        return false;
    }
    const auto waitForFences = vulkanNativeCommandsFunctionFrom<PFN_vkWaitForFences>(
        impl_->device.getDeviceProcAddr("vkWaitForFences"));
    if (!waitForFences) {
        diagnostics = "RHI-VULKAN-COMPLETION-WAIT-UNAVAILABLE";
        return false;
    }
    const auto beforeWait = std::chrono::steady_clock::now();
    if (deadline <= beforeWait) {
        diagnostics = "RHI-VULKAN-COMPLETION-DEADLINE-EXPIRED";
        return false;
    }
    const auto remaining =
        std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - beforeWait).count();
    const auto waited = [&] {
        ARP_CPU_TRACE("vk.call.vkWaitForFences");
        return waitForFences(impl_->device.logicalDevice(),
            1,
            &impl_->submitFence,
            VK_TRUE,
            static_cast<std::uint64_t>(remaining));
    }();
    impl_->device.captureOriginalDeviceLoss(waited);
    if (waited != VK_SUCCESS) {
        if (waited != VK_TIMEOUT && impl_->originalBindlessCustody) {
            impl_->originalSubmissionUnproven = true;
            impl_->originalBindlessCustody->submissionUnproven(*this);
        }
        diagnostics = waited == VK_TIMEOUT && impl_->originalSubmissionUnproven
            ? "RHI-VULKAN-ROOT-FENCE-QUEUE-QUARANTINED"
            : waited == VK_TIMEOUT           ? "RHI-VULKAN-COMPLETION-DEADLINE-EXPIRED"
            : waited == VK_ERROR_DEVICE_LOST ? "RHI-VULKAN-COMPLETION-DEVICE-LOST"
                                             : "RHI-VULKAN-COMPLETION-WAIT-FAILED";
        return false;
    }
    resolveSubmittedCompletion();
    diagnostics.clear();
    return true;
}

void VulkanRhiNativeCommandPayload::resolveSubmittedCompletion()
{
    if (ordinaryTextureUploadThreadDiagnostic())
        return;
    if (impl_->device.commandDomain().ownerDiagnostic())
        return;
    if (impl_->submitFenceCompleted)
        return;
    if ((!impl_->ordinaryTextureUploads.empty() || hasOrdinaryAttachments())
        && !impl_->originalSubmissionUnproven) {
        const char* failure = validateOrdinaryAttachmentsPending();
        for (const auto& upload : impl_->ordinaryTextureUploads) {
            if (failure)
                break;
            if (upload.publication && (failure = upload.publication->publicationThreadDiagnostic()))
                break;
            const auto& object =
                *upload.packing->originalSource()->originalDestinationLease()->originalObject();
            failure = upload.pending
                ? rhi::OriginalCommandStateTransaction::validateOrdinaryWholeUploadPending(
                      object, *impl_->retainedResourceStates, *upload.pending)
                : "RHI-ORDINARY-TEXTURE-UPLOAD-CONTENT-PENDING";
            if (failure)
                break;
        }
        if (!failure)
            for (const auto& upload : impl_->ordinaryTextureUploads) {
                const auto& object =
                    *upload.packing->originalSource()->originalDestinationLease()->originalObject();
                failure = rhi::OriginalCommandStateTransaction::completeOrdinaryWholeUpload(
                    object, *impl_->retainedResourceStates, *upload.pending);
                if (failure)
                    break;
            }
        if (!failure)
            failure = completeOrdinaryAttachments();
        if (failure) {
            rejectRecordingStorage(failure);
            (void)impl_->retainedResourceStates->invalidate();
        } else {
            impl_->retainedResourceStates->commit();
            for (const auto& upload : impl_->ordinaryTextureUploads)
                if (upload.publication)
                    upload.publication->publish();
        }
    }
    // The private bounded transfer domain retains its buffers only here.
    // Retire them before publishing completion; preserve the existing guard
    // against reentrant retirement while other native owners are released.
    // Finished ordinary wrappers alias this exact journal through the native
    // payload owner. Keep its empty object alive for that owner's full lifetime.
    if (!impl_->ordinaryJournalAliased)
        impl_->retainedResourceStates.reset();
    // Both retained commands and private ordinary cold preparation use this
    // same native owner array. Actual completion retires its objects before
    // any original source ownership can be released.
    for (const auto& section : impl_->graphicsSections)
        if (section)
            section->impl_->sectionRetired = true;
    impl_->graphicsSections.fill({});
    for (std::uint32_t i = 0u; i < impl_->retainedRenderPassCount; ++i)
        destroyVulkanRhiNativeRenderPassResources(impl_->device, impl_->retainedRenderPasses[i]);
    impl_->retainedRenderPassCount = 0u;
    if (impl_->recordingRetention) {
        (void)impl_->recordingRetention->retireAfterCompletion(true);
        impl_->recordingRetention.reset();
    }
    impl_->submitFenceCompleted = true;
    // ScopedPresentRetirement/1: only this frame's actual native completion
    // persists after command retirement. Validator and unproven work cannot
    // authorize native frame-slot recycling.
    if (!impl_->device.syntheticRuntime() && !impl_->originalSubmissionUnproven && impl_->submitted
        && impl_->swapchainFrameSyncState) {
        impl_->swapchainFrameSyncState->graphicsCompleted_ = true;
    }
    if (impl_->originalBindlessCustody) {
        impl_->originalBindlessCustody->fenceCompleted(*this);
        impl_->originalBindlessCustody.reset();
    }
    resolveBindlessFaultReadbacks();
    // An uncertain queue invocation may never have executed the query reset
    // or either timestamp write. Real device-idle proves safe retirement,
    // not query initialization or publishable timing results.
    std::uint64_t fullFrameNanoseconds = 0u;
    bool fullFrameAvailable = false;
    if (!impl_->originalSubmissionUnproven && !impl_->timestampResolved && impl_->timestampQueryPool
        && impl_->timestampPeriodNs > 0.0f) {
        if (auto* getResults = vulkanNativeCommandsFunctionFrom<PFN_vkGetQueryPoolResults>(
                impl_->device.getDeviceProcAddr("vkGetQueryPoolResults"))) {
            std::uint64_t timestamps[2] = {};
            const auto result = getResults(impl_->device.logicalDevice(),
                impl_->timestampQueryPool,
                0u,
                2u,
                sizeof(timestamps),
                timestamps,
                sizeof(std::uint64_t),
                VK_QUERY_RESULT_64_BIT);
            impl_->device.captureOriginalDeviceLoss(result);
            const auto duration = rhi::semantics::QueryLowering::timestampDuration(
                timestamps[0], timestamps[1], impl_->timestampPeriodNs);
            if (result == VK_SUCCESS && !duration.diagnostic) {
                fullFrameNanoseconds = duration.nanoseconds;
                fullFrameAvailable = true;
                if (!impl_->internalProfiling) {
                    rhi::GpuTimingSample sample;
                    sample.availability = rhi::GpuTimingAvailability::Available;
                    sample.completedFrameSerial = impl_->frameSerial;
                    sample.scopeCount = 1u;
                    sample.scopes[0] = {0u, static_cast<float>(fullFrameNanoseconds) / 1000000.0f};
                    sample.diagnostic = "Vulkan timestamp query";
                    (void)publishCompletedTiming(impl_->device, sample);
                }
            }
        }
        impl_->timestampResolved = true;
    }
    for (const auto& query : impl_->recordedTimestampQueries) {
        if (query.recorded && query.pool) {
            if (impl_->originalSubmissionUnproven)
                query.pool->markDiagnosticFailure(
                    query.queryIndex, "RHI-VULKAN-TIMESTAMP-RESULT-SUBMISSION-UNPROVEN");
            else
                query.pool->markCompleted(impl_->device, query.queryIndex);
        }
    }
    if (impl_->internalProfiling && !impl_->originalSubmissionUnproven) {
        rhi::GpuTimingSample sample;
        sample.completedFrameSerial = impl_->frameSerial;
        sample.availability = rhi::GpuTimingAvailability::Available;
        sample.diagnostic = "Vulkan budgeted command timestamps";
        if (fullFrameAvailable) {
            sample.scopes[0] = {rhi::CommandProfilingContract::wholeCommandScopeId,
                static_cast<float>(fullFrameNanoseconds) / 1000000.0f};
            sample.scopeCount = 1u;
        } else {
            impl_->internalTimingFailure = "RHI-COMMAND-PROFILING-RESULT-UNAVAILABLE";
        }
        const auto limit =
            impl_->recordingStorage->originalQueries->profilingBudget->maxPublishedScopes;
        for (const auto& pool : impl_->retainedTimingPools) {
            if (!pool || impl_->internalTimingFailure)
                break;
            const auto named = pool->completedTimingSample(impl_->device, impl_->frameSerial);
            if (named.availability != rhi::GpuTimingAvailability::Available
                || named.scopeCount > limit - sample.scopeCount) {
                impl_->internalTimingFailure = "RHI-COMMAND-PROFILING-NAMED-RESULT-UNAVAILABLE";
                break;
            }
            for (std::uint32_t i = 0u; i < named.scopeCount; ++i)
                sample.scopes[sample.scopeCount++] = named.scopes[i];
        }
        if (impl_->internalTimingFailure) {
            sample.availability = rhi::GpuTimingAvailability::DiagnosticFailure;
            sample.scopeCount = 0u;
            sample.diagnostic = impl_->internalTimingFailure;
        }
        if (!publishCompletedTiming(impl_->device, sample))
            impl_->internalTimingFailure = "RHI-COMMAND-PROFILING-PUBLICATION-CONTENTION";
    } else if (!impl_->originalSubmissionUnproven && impl_->recordingStorage
        && impl_->recordingStorage->originalProgram && impl_->recordingStorage->originalQueries) {
        // Aggregate the complete authored set once. A per-pool publication
        // would overwrite earlier pools and silently truncate the Program.
        rhi::GpuTimingSample sample;
        sample.completedFrameSerial = impl_->frameSerial;
        sample.availability = rhi::GpuTimingAvailability::Available;
        sample.diagnostic = "Vulkan mixed pass timestamps";
        const auto limit = impl_->recordingStorage->originalProgram->originalInputs()
                               ->originalBudget()
                               .passTiming->maxPublishedScopes;
        for (const auto& pool : impl_->retainedTimingPools) {
            const auto named = pool->completedTimingSample(impl_->device, impl_->frameSerial);
            if (named.availability != rhi::GpuTimingAvailability::Available
                || named.scopeCount > limit - sample.scopeCount) {
                impl_->internalTimingFailure = "RHI-MIXED-PASS-TIMING-RESULT-UNAVAILABLE";
                break;
            }
            for (std::uint32_t i = 0u; i < named.scopeCount; ++i)
                sample.scopes[sample.scopeCount++] = named.scopes[i];
        }
        if (impl_->internalTimingFailure) {
            sample.availability = rhi::GpuTimingAvailability::DiagnosticFailure;
            sample.scopeCount = 0u;
            sample.diagnostic = impl_->internalTimingFailure;
        }
        if (!publishCompletedTiming(impl_->device, sample))
            impl_->internalTimingFailure = "RHI-MIXED-PASS-TIMING-PUBLICATION-CONTENTION";
    } else if (!impl_->originalSubmissionUnproven) {
        for (const auto& pool : impl_->retainedTimingPools) {
            if (pool)
                publishCompletedTimingPool(impl_->device,
                    *pool,
                    impl_->frameSerial,
                    fullFrameAvailable ? &fullFrameNanoseconds : nullptr);
        }
    }
    impl_->retainedTimingPools.clear();
    if (impl_->stagingUploads)
        (void)impl_->stagingUploads->retireCompleted();
    impl_->retainedResources.clear();
    std::fill(
        impl_->resourceOwnerIndex.begin(), impl_->resourceOwnerIndex.end(), Impl::noResourceOwner);
    impl_->retainedResourceReferenceCount = 0u;
    impl_->preparedBindings.clear();
    impl_->indexedPipelines.clear();
    impl_->indexedSnapshots.clear();
    impl_->indexedFaultLatches.clear();
    impl_->submittedTimeline = {};
    impl_->publishedCompletion.store(
        impl_->originalSubmissionUnproven || impl_->recordingStorageFailure
            ? rhi::GpuCompletionState::Failed
            : rhi::GpuCompletionState::Completed,
        std::memory_order_release);
}

void VulkanRhiNativeCommandPayload::resolveBindlessFaultReadbacks()
{
    for (auto& pending : impl_->pendingBindlessFaults) {
        pending.lease.markFaultReadbackCompleted();
        core::pmr::String diagnostic;
        if (!pending.destination->backendMappedData()
            || !pending.destination->backendInvalidateMappedRead(
                0, sizeof(std::uint32_t), diagnostic)) {
            pending.result->fail();
            continue;
        }
        std::uint32_t bits = 0;
        std::memcpy(&bits, pending.destination->backendMappedData(), sizeof(bits));
        pending.result->complete(bits);
    }
    impl_->pendingBindlessFaults.clear();
}

bool VulkanRhiNativeCommandPayload::retainIndexedPipeline(
    const std::shared_ptr<const void>& object, core::pmr::String& diagnostic)
{
    if (!impl_ || !impl_->recording || impl_->ended || impl_->submitted) {
        diagnostic = "RHI-VULKAN-BINDLESS-RETENTION-NOT-RECORDING";
        return false;
    }
    if (!object) {
        diagnostic = "RHI-VULKAN-BINDLESS-RETENTION-PAYLOAD-MISSING";
        return false;
    }
    if (!impl_->indexedPipelines.retain(object)) {
        diagnostic = "RHI-BINDLESS-COMMAND-PIPELINE-BUDGET";
        return false;
    }
    diagnostic.clear();
    return true;
}

bool VulkanRhiNativeCommandPayload::canRetainPreparedBinding(
    const std::shared_ptr<const rhi::BindlessPreparedBinding>& binding) const noexcept
{
    return impl_ && impl_->recording && !impl_->ended && !impl_->submitted && binding
        && binding->originalFactoryOwnerMatches(binding)
        && impl_->preparedBindings.canRetain(binding);
}

bool VulkanRhiNativeCommandPayload::retainPreparedBinding(
    const std::shared_ptr<const rhi::BindlessPreparedBinding>& binding,
    core::pmr::String& diagnostic)
{
    if (!canRetainPreparedBinding(binding) || !impl_->preparedBindings.retain(binding)) {
        diagnostic = "RHI-VULKAN-BINDLESS-PREPARED-RETENTION-REJECTED";
        return false;
    }
    diagnostic.clear();
    return true;
}

bool VulkanRhiNativeCommandPayload::retainIndexedSnapshot(
    const std::shared_ptr<const void>& object, core::pmr::String& diagnostic)
{
    if (!impl_ || !impl_->recording || impl_->ended || impl_->submitted) {
        diagnostic = "RHI-VULKAN-BINDLESS-RETENTION-NOT-RECORDING";
        return false;
    }
    if (!object) {
        diagnostic = "RHI-VULKAN-BINDLESS-RETENTION-PAYLOAD-MISSING";
        return false;
    }
    if (!impl_->indexedSnapshots.retain(object)) {
        diagnostic = "RHI-BINDLESS-COMMAND-SNAPSHOT-BUDGET";
        return false;
    }
    diagnostic.clear();
    return true;
}

const char* VulkanRhiNativeCommandPayload::retainIndexContent(
    const rhi::GpuBuffer::InitializedIndexContent& content) noexcept
{
    if (impl_ && impl_->graphicsSection) {
        if (const auto* id = content.diagnostic())
            return id;
        auto& saved = impl_->sectionIndexContents;
        if (saved.size() >= impl_->maxSectionIndexObservations)
            return "RHI-VULKAN-GRAPHICS-SECTION-INDEX-CAPACITY";
        saved.push_back(content);
        return nullptr;
    }
    if (!impl_ || !impl_->recordingRetention)
        return "RHI-INDEX-CONTENT-RETENTION-MISSING";
    return impl_->recordingRetention->retainIndexContent(content);
}

namespace {
template <class Object>
const char* originalCommandResourceIdentity(
    const rhi::OriginalCommandInputs* inputs, const Object& object, std::uint32_t command) noexcept
{
    constexpr auto invalid = "RHI-VULKAN-TRANSFER-RESOURCE-IDENTITY";
    if (!inputs || !inputs->originalScalars())
        return invalid;
    const auto& usage = *inputs->originalScalars()->originalUsage();
    if (const auto* id = usage.validate())
        return id;
    if (command >= usage.commands().size())
        return invalid;
    const auto& operation = usage.commands()[command];
    for (std::size_t i = 0u; i < operation.referenceCount; ++i)
        if (!usage.compareOriginalReference(operation.firstReference + i, object))
            return nullptr;
    return invalid;
}
} // namespace

const char* VulkanRhiNativeCommandPayload::originalResourceIdentityDiagnostic(
    const rhi::GpuBuffer& object, std::uint32_t command) const noexcept
{
    const auto* storage = impl_ && impl_->recordingStorage ? &*impl_->recordingStorage : nullptr;
    const auto* inputs = !storage  ? nullptr
        : storage->originalProgram ? storage->originalProgram->originalInputs().get()
        : storage->originalQueries ? storage->originalQueries->inputs.get()
                                   : nullptr;
    const auto native = vulkanRhiNativePayload(object);
    if (!native || !runtime() || native->backendVulkanDeviceHandle() != runtime()->logicalDevice())
        return "RHI-VULKAN-TRANSFER-RESOURCE-IDENTITY";
    return originalCommandResourceIdentity(inputs, object, command);
}

const char* VulkanRhiNativeCommandPayload::originalResourceIdentityDiagnostic(
    const rhi::GpuTexture& object, std::uint32_t command) const noexcept
{
    const auto* storage = impl_ && impl_->recordingStorage ? &*impl_->recordingStorage : nullptr;
    const auto* inputs = !storage  ? nullptr
        : storage->originalProgram ? storage->originalProgram->originalInputs().get()
        : storage->originalQueries ? storage->originalQueries->inputs.get()
                                   : nullptr;
    const auto native = vulkanRhiNativePayload(object);
    if (!native || !runtime() || native->backendVulkanDeviceHandle() != runtime()->logicalDevice())
        return "RHI-VULKAN-TRANSFER-RESOURCE-IDENTITY";
    return originalCommandResourceIdentity(inputs, object, command);
}

const char* VulkanRhiNativeCommandPayload::retainResource(
    const std::shared_ptr<VulkanRhiNativeResourcePayload>& payload)
{
    return retainResources(&payload, 1u);
}

const char* VulkanRhiNativeCommandPayload::recordingStorageDiagnostic() const noexcept
{
    if (const auto* id = ordinaryTextureUploadThreadDiagnostic())
        return id;
    if (impl_ && impl_->recordingStorageFailure)
        return impl_->recordingStorageFailure;
    return originalQuerySlotDiagnostic();
}

const char* VulkanRhiNativeCommandPayload::originalQuerySlotDiagnostic() const noexcept
{
    if (!impl_ || !impl_->recordingStorage || !impl_->recordingStorage->originalQueries)
        return nullptr;
    for (const auto& query : impl_->recordedTimestampQueries) {
        if (query.recorded)
            continue;
        if (!query.pool || !query.originalSlot)
            return "RHI-VULKAN-COLD-QUERY-SLOT-MISSING";
        if (const auto* id = query.pool->preflightRecord(*query.originalSlot))
            return id;
    }
    return nullptr;
}

bool VulkanRhiNativeCommandPayload::recordingStorageBound() const noexcept
{
    return impl_ && impl_->recordingStorage.has_value();
}

void VulkanRhiNativeCommandPayload::abandonOrdinaryRecording() noexcept
{
    if (!impl_ || !impl_->ordinaryJournalAliased || impl_->submitted)
        return;
    if (impl_->retainedResourceStates)
        impl_->retainedResourceStates->rollback();
    if (impl_->stagingUploads)
        (void)impl_->stagingUploads->rollback();
    rejectRecordingStorage("RHI-VULKAN-ORIGINAL-RECORDING-CANCELLED");
    impl_->ended = false;
}

const char* VulkanRhiNativeCommandPayload::internalTimingDiagnostic() const noexcept
{
    if (impl_ && impl_->internalTimingFailure)
        return impl_->internalTimingFailure;
    if (impl_ && impl_->internalProfiling)
        return impl_->timestampQueryPool ? nullptr : "RHI-COMMAND-PROFILING-POOL-MISSING";
    if (impl_ && impl_->recordingStorage && impl_->recordingStorage->originalQueries)
        return "RHI-VULKAN-COLD-INTERNAL-PROFILING-DISABLED";
    return impl_ && impl_->timestampQueryPool ? nullptr : "RHI-VULKAN-INTERNAL-TIMING-UNAVAILABLE";
}

const rhi::common::CommandRetentionStorage*
VulkanRhiNativeCommandPayload::queryRecordingStorage() const noexcept
{
    return impl_ && impl_->recordingStorage && impl_->recordingStorage->originalQueries
        ? impl_->recordingRetention.get()
        : nullptr;
}

void VulkanRhiNativeCommandPayload::rejectRecordingStorage(const char* diagnostic) noexcept
{
    if (impl_ && !impl_->recordingStorageFailure) {
        impl_->recordingStorageFailure = diagnostic;
        impl_->recording = false;
    }
}

const char* VulkanRhiNativeCommandPayload::resourceRetentionStorageDiagnostic(
    std::size_t count) const noexcept
{
    if (const auto* id = recordingStorageDiagnostic())
        return id;
    if (impl_ && impl_->recordingStorage
        && count
            > impl_->recordingStorage->resourceReferences - impl_->retainedResourceReferenceCount)
        return "RHI-VULKAN-COLD-RESOURCE-REFERENCE-CAPACITY";
    return nullptr;
}

const char* VulkanRhiNativeCommandPayload::recordingBarrierStorageDiagnostic(
    rhi::CommandUsageKind kind) const noexcept
{
    if (const auto* id = recordingStorageDiagnostic())
        return id;
    if (!impl_)
        return nullptr;
    if (!impl_->recordingStorage) {
        if (impl_->maxRecordedCommands
            && impl_->recordedBufferBarriers + impl_->recordedImageBarriers
                    + impl_->recordedMemoryBarriers
                >= *impl_->maxRecordedCommands)
            return "RHI-RECORDING-BARRIER-METADATA-CAPACITY";
        return nullptr;
    }
    using K = rhi::CommandUsageKind;
    const auto& storage = *impl_->recordingStorage;
    switch (kind) {
    case K::BufferBarrier:
    case K::BufferMemoryBarrier:
        return impl_->recordedBufferBarriers < storage.bufferBarriers
            ? nullptr
            : "RHI-VULKAN-COLD-BUFFER-BARRIER-CAPACITY";
    case K::TextureBarrier:
        return impl_->recordedImageBarriers < storage.imageBarriers
            ? nullptr
            : "RHI-VULKAN-COLD-IMAGE-BARRIER-CAPACITY";
    case K::TextureMemoryBarrier:
    case K::AliasBarrier:
        return impl_->recordedMemoryBarriers < storage.memoryBarriers
            ? nullptr
            : "RHI-VULKAN-COLD-MEMORY-BARRIER-CAPACITY";
    default:
        return "RHI-VULKAN-COLD-BARRIER-STORAGE-KIND";
    }
}

const char* VulkanRhiNativeCommandPayload::retainResources(
    const std::shared_ptr<VulkanRhiNativeResourcePayload>* payloads, std::size_t count)
{
    if (!impl_)
        return "RHI-VULKAN-COLD-RESOURCE-PAYLOAD-MISSING";
    // Finished/accepted commands have a frozen owner set. A refused late
    // dependency must not poison their already valid completion tracking.
    if (!impl_->recording) {
        if (const auto* id = recordingStorageDiagnostic())
            return id;
        return "RHI-COMMAND-RETENTION-RECORDING-CLOSED";
    }
    if (const auto* id = resourceRetentionStorageDiagnostic(count)) {
        rejectRecordingStorage(id);
        return id;
    }
    if (count && !payloads) {
        rejectRecordingStorage("RHI-VULKAN-COLD-RESOURCE-PAYLOAD-MISSING");
        return "RHI-VULKAN-COLD-RESOURCE-PAYLOAD-MISSING";
    }
    for (std::size_t i = 0u; i < count; ++i) {
        if (!payloads[i]) {
            rejectRecordingStorage("RHI-VULKAN-COLD-RESOURCE-PAYLOAD-MISSING");
            return "RHI-VULKAN-COLD-RESOURCE-PAYLOAD-MISSING";
        }
    }
    const auto same = [](const auto& lhs, const auto& rhs) noexcept {
        return lhs.get() == rhs.get() && !lhs.owner_before(rhs) && !rhs.owner_before(lhs);
    };
    auto& retained = impl_->retainedResources;
    if (count == 1u && impl_->lastRetainedResourceIndex < retained.size()
        && same(retained[impl_->lastRetainedResourceIndex], payloads[0])) {
        ++impl_->retainedResourceReferenceCount;
        return nullptr;
    }
    if (count == 1u) {
        const auto index = impl_->findResourceOwner(payloads[0]);
        if (index != Impl::noResourceOwner) {
            impl_->lastRetainedResourceIndex = index;
            ++impl_->retainedResourceReferenceCount;
            return nullptr;
        }
    }
    try {
        // Preflight all owners before publishing any part of the batch. The
        // uncommon multi-owner input duplicate scan owns no temporary storage.
        std::size_t additional = 0u;
        for (std::size_t i = 0u; i < count; ++i) {
            if (impl_->findResourceOwner(payloads[i]) != Impl::noResourceOwner)
                continue;
            const auto duplicate = std::any_of(payloads, payloads + i, [&](const auto& prior) {
                return same(prior, payloads[i]);
            });
            additional += !duplicate;
        }
        if (additional > retained.max_size() - retained.size())
            throw std::length_error("Vulkan command resource owner capacity");
        if (impl_->maxResourceOwners && additional > *impl_->maxResourceOwners - retained.size()) {
            rejectRecordingStorage("RHI-RECORDING-RESOURCE-OWNER-CAPACITY");
            return "RHI-RECORDING-RESOURCE-OWNER-CAPACITY";
        }
        if (retained.size() + additional > impl_->resourceOwnerCapacity) {
            // Legacy/synthetic profiles keep their existing allocator admission;
            // explicit owner/reference ceilings are fully reserved cold.
            const auto needed = retained.size() + additional;
            const auto growth = impl_->resourceOwnerCapacity <= retained.max_size() / 2u
                ? impl_->resourceOwnerCapacity * 2u
                : needed;
            impl_->reserveResourceOwners(std::max(needed, growth));
        }
        // All allocations succeeded before this nonthrowing ownership commit.
        for (std::size_t i = 0u; i < count; ++i) {
            auto index = impl_->findResourceOwner(payloads[i]);
            if (index == Impl::noResourceOwner) {
                index = retained.size();
                retained.push_back(payloads[i]);
                impl_->indexResourceOwner(index);
            }
            impl_->lastRetainedResourceIndex = index;
        }
        impl_->retainedResourceReferenceCount += count;
    } catch (const std::bad_alloc&) {
        rejectRecordingStorage("RHI-RECORDING-CPU-ALLOCATION");
        return "RHI-RECORDING-CPU-ALLOCATION";
    } catch (const std::length_error&) {
        rejectRecordingStorage("RHI-RECORDING-CPU-ALLOCATION");
        return "RHI-RECORDING-CPU-ALLOCATION";
    }
    return nullptr;
}

const core::MutationJournal* VulkanRhiNativeCommandPayload::recordingJournal() const noexcept
{
    if (!impl_)
        return nullptr;
    return impl_->graphicsSection ? impl_->sectionJournal : impl_->retainedResourceStates.get();
}

void VulkanRhiNativeCommandPayload::observeFrameSerial(std::uint64_t frameSerial)
{
    if (impl_) {
        impl_->frameSerial = std::max(impl_->frameSerial, frameSerial);
    }
}

std::uint64_t VulkanRhiNativeCommandPayload::observedFrameSerial() const
{
    return impl_ ? impl_->frameSerial : 0;
}

void retireCompletedVulkanRhiSubmittedCommands(const VulkanRhiRuntime& runtime)
{
    if (const auto* id = runtime.commandDomain().ownerDiagnostic())
        throw core::DiagnosticError(id);
    retireCompletedSubmittedCommands(runtime);
}

const char* waitIdleAndRetireVulkanRhiSubmittedCommands(
    const std::shared_ptr<VulkanRhiRuntime>& runtime)
{
    if (!runtime || runtime->syntheticRuntime() || !runtime->logicalDevice())
        return "RHI-VULKAN-IDLE-COMPLETION-NATIVE-RUNTIME";
    if (const auto* id = runtime->commandDomain().ownerDiagnostic())
        return id;
    const auto lowering =
        rhi::semantics::OriginalCommandNativeLifecycleLowering::deviceIdleLowering(
            rhi::Backend::Vulkan, 6u);
    if (!lowering.completionAvailable || lowering.diagnostic)
        return lowering.diagnostic ? lowering.diagnostic : "RHI-VULKAN-IDLE-COMPLETION-LOWERING";
    const auto wait = vulkanNativeCommandsFunctionFrom<PFN_vkDeviceWaitIdle>(
        runtime->getDeviceProcAddr("vkDeviceWaitIdle"));
    if (!wait)
        return "RHI-VULKAN-IDLE-COMPLETION-ENTRYPOINT";
    const auto result = wait(runtime->logicalDevice());
    runtime->captureOriginalDeviceLoss(result);
    if (result != VK_SUCCESS)
        return result == VK_ERROR_DEVICE_LOST ? "RHI-VULKAN-IDLE-COMPLETION-DEVICE-LOST"
                                              : "RHI-VULKAN-IDLE-COMPLETION-FAILED";
    // This observation is owned by the native call above. Do not probe or
    // retire another runtime's fences, and never reuse a global idle flag.
    for (auto& command : runtime->commandDomain().submitted) {
        if (!command || !command->impl_->submitted
            || !core::SharedOwnerProjection::sameOwner(command->impl_->deviceOwner, runtime))
            continue;
        if (command->impl_->originalBindlessCustody
            && !rhi::semantics::OriginalCommandNativeLifecycleLowering::deviceIdleLowering(
                rhi::Backend::Vulkan, command->impl_->originalBindlessCustody->lifecycleVersion())
                .completionAvailable)
            continue;
        command->resolveSubmittedCompletion();
        runtime->commandDomain().completedFrameSerial =
            std::max(runtime->commandDomain().completedFrameSerial, command->observedFrameSerial());
        command.reset();
    }
    return nullptr;
}

void VulkanRhiNativeCommandPayload::retainTimingQueryPool(
    std::shared_ptr<VulkanRhiQueryPoolPayload> payload)
{
    if (recordingStorageBound()) {
        rejectRecordingStorage("RHI-VULKAN-COLD-QUERY-STORAGE-UNAVAILABLE");
        return;
    }
    if (!impl_ || !payload)
        return;
    const auto existing = std::find_if(impl_->retainedTimingPools.begin(),
        impl_->retainedTimingPools.end(),
        [&](const std::shared_ptr<VulkanRhiQueryPoolPayload>& candidate) {
            return candidate.get() == payload.get();
        });
    if (existing == impl_->retainedTimingPools.end()) {
        impl_->retainedTimingPools.push_back(std::move(payload));
    }
}

void waitForVulkanRhiSubmittedCommandsForResourcePressure(const VulkanRhiRuntime& runtime)
{
    if (const auto* id = runtime.commandDomain().ownerDiagnostic())
        throw core::DiagnosticError(id);
    for (const auto& command : runtime.commandDomain().submitted) {
        if (!command) {
            continue;
        }
        std::pmr::string diagnostics;
        command->waitSubmittedFence(diagnostics);
    }
    retireCompletedSubmittedCommands(runtime);
}

bool drainVulkanRhiSubmittedCommandsUntil(const VulkanRhiRuntime& runtime,
    std::chrono::steady_clock::time_point deadline,
    std::pmr::string& diagnostics)
{
    if (const auto* id = runtime.commandDomain().ownerDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (deadline == std::chrono::steady_clock::time_point{}) {
        diagnostics = "RHI-VULKAN-COMPLETION-DEADLINE-INVALID";
        return false;
    }
    if (deadline <= std::chrono::steady_clock::now()) {
        diagnostics = "RHI-VULKAN-COMPLETION-DEADLINE-EXPIRED";
        return false;
    }
    retireCompletedSubmittedCommands(runtime);
    for (const auto& command : runtime.commandDomain().submitted) {
        if (command && !command->waitSubmittedFenceUntil(deadline, diagnostics)) {
            retireCompletedSubmittedCommands(runtime);
            return false;
        }
    }
    retireCompletedSubmittedCommands(runtime);
    if (std::any_of(runtime.commandDomain().submitted.begin(),
            runtime.commandDomain().submitted.end(),
            [](const auto& command) {
                return bool(command);
            })) {
        diagnostics = "RHI-VULKAN-SHUTDOWN-DRAIN-INCOMPLETE";
        return false;
    }
    diagnostics.clear();
    return true;
}

void drainVulkanRhiSubmittedCommandsForShutdown(const VulkanRhiRuntime& runtime)
{
    if (runtime.commandDomain().ownerDiagnostic())
        return;
    retireCompletedSubmittedCommands(runtime);
    // Device-wrapper destruction is not completion for any submitted stream.
    // Retain every remaining native closure and charge until its real issuer
    // proves retirement; the independent deadline API reports unresolved work.
    for (const auto& command : runtime.commandDomain().submitted)
        if (command)
            return;
    clearReusableFences(runtime);
    clearReusableCommandResources(runtime);
    runtime.commandDomain().framebufferCache.clearIdle([&](auto& resources) {
        destroyVulkanRhiNativeRenderPassResources(runtime, resources);
    });
    runtime.commandDomain().renderPassCache.clearIdle(runtime.logicalDevice(),
        vulkanNativeCommandsFunctionFrom<PFN_vkDestroyRenderPass>(
            runtime.getDeviceProcAddr("vkDestroyRenderPass")));
}

std::uint64_t completedVulkanRhiSubmittedFrameSerial(const VulkanRhiRuntime& runtime)
{
    retireCompletedVulkanRhiSubmittedCommands(runtime);
    return runtime.commandDomain().completedFrameSerial;
}

bool VulkanRhiNativeCommandPayload::record(std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer is not recording";
        return false;
    }
    // `record()` is the semantic-command accounting hook. Resource ordering
    // is emitted by the explicit transition/alias-barrier paths; recording a
    // TOP_OF_PIPE -> BOTTOM_OF_PIPE empty pipeline barrier for every command
    // only serialized the queue and inflated the DDGI CPU record/submit path.
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::retainRecordedStagingUploads(
    core::UniquePtr<rhi::RecordedStagingUploadJournal>& journal, std::pmr::string& diagnostics)
{
    if (!impl_ || impl_->submitted || impl_->stagingUploads || !journal) {
        diagnostics = "RHI-VULKAN-STAGING-RECORDING-OWNERSHIP";
        return false;
    }
    impl_->stagingUploads = std::move(journal);
    return true;
}

bool VulkanRhiNativeCommandPayload::flushPendingBarriers(std::pmr::string& diagnostics)
{
    if (const auto* id = recordingStorageDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer is not recording";
        return false;
    }
    if (impl_->pendingImageBarriers.empty() && impl_->pendingBufferBarriers.empty()
        && impl_->pendingMemoryBarriers.empty()) {
        return true;
    }
    if (impl_->device.syntheticRuntime()) {
        impl_->pendingImageBarriers.clear();
        impl_->pendingBufferBarriers.clear();
        impl_->pendingMemoryBarriers.clear();
        impl_->pendingSourceStages = 0;
        impl_->pendingDestinationStages = 0;
        return true;
    }
    auto* cmdPipelineBarrier = impl_->device.commandDispatch().pipelineBarrier;
    if (!cmdPipelineBarrier) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdPipelineBarrier";
        return false;
    }
    cmdPipelineBarrier(impl_->commandBuffer,
        impl_->pendingSourceStages,
        impl_->pendingDestinationStages,
        0,
        static_cast<std::uint32_t>(impl_->pendingMemoryBarriers.size()),
        impl_->pendingMemoryBarriers.empty() ? nullptr : impl_->pendingMemoryBarriers.data(),
        static_cast<std::uint32_t>(impl_->pendingBufferBarriers.size()),
        impl_->pendingBufferBarriers.empty() ? nullptr : impl_->pendingBufferBarriers.data(),
        static_cast<std::uint32_t>(impl_->pendingImageBarriers.size()),
        impl_->pendingImageBarriers.empty() ? nullptr : impl_->pendingImageBarriers.data());
    impl_->pendingImageBarriers.clear();
    impl_->pendingBufferBarriers.clear();
    impl_->pendingMemoryBarriers.clear();
    impl_->pendingSourceStages = 0;
    impl_->pendingDestinationStages = 0;
    return true;
}

bool VulkanRhiNativeCommandPayload::recordBufferBarrier(
    const VulkanRhiNativeResourcePayload& buffer,
    const rhi::ResourceBarrierDesc& desc,
    std::pmr::string& diagnostics)
{
    if (const auto* id = recordingBarrierStorageDiagnostic(rhi::CommandUsageKind::BufferBarrier)) {
        rejectRecordingStorage(id);
        diagnostics = id;
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer is not recording";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeBufferBarrierRecordCount;
        }
        return true;
    }
    const auto handle = buffer.backendVulkanBufferHandle();
    if (!handle) {
        diagnostics = "Vulkan RHI native buffer barrier requires a native buffer payload";
        return false;
    }
    const auto sourceStages = desc.sourceStages == rhi::PipelineStage::None
        ? stageFor(desc.before)
        : stageMaskFor(desc.sourceStages);
    const auto destinationStages = desc.destinationStages == rhi::PipelineStage::None
        ? stageFor(desc.after)
        : stageMaskFor(desc.destinationStages);
    const auto sourceAccess = desc.sourceAccess == rhi::ResourceAccess::None
        ? accessFor(desc.before)
        : accessMaskFor(desc.sourceAccess);
    const auto destinationAccess = desc.destinationAccess == rhi::ResourceAccess::None
        ? accessFor(desc.after)
        : accessMaskFor(desc.destinationAccess);
    if (sourceStages == 0 || destinationStages == 0) {
        diagnostics = "Vulkan RHI buffer barrier requires non-empty stage masks";
        return false;
    }
    VkBufferMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    barrier.srcAccessMask = sourceAccess;
    barrier.dstAccessMask = destinationAccess;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = handle;
    barrier.offset = 0;
    barrier.size = VK_WHOLE_SIZE;
    impl_->pendingSourceStages |= sourceStages;
    impl_->pendingDestinationStages |= destinationStages;
    impl_->pendingBufferBarriers.push_back(barrier);
    ++impl_->recordedBufferBarriers;
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeBufferBarrierRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordAliasingBarrier(
    const rhi::AliasingBarrierDesc& desc, std::pmr::string& diagnostics)
{
    if (const auto* id = recordingBarrierStorageDiagnostic(rhi::CommandUsageKind::AliasBarrier)) {
        rejectRecordingStorage(id);
        diagnostics = id;
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer is not recording";
        return false;
    }
    if (desc.aliasGroup == 0 || desc.ownershipHandoff
        || desc.sourceQueueRole != desc.destinationQueueRole) {
        diagnostics = "RHI-ALIAS-BARRIER-DESC-INVALID";
        return false;
    }
    const auto sourceStages = stageMaskFor(desc.sourceStages);
    const auto destinationStages = stageMaskFor(desc.destinationStages);
    if (sourceStages == 0 || destinationStages == 0) {
        diagnostics = "RHI-ALIAS-BARRIER-STAGE-MASK-INVALID";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats)
            ++impl_->stats->nativeCommandBufferRecordCount;
        return true;
    }
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = accessMaskFor(desc.sourceAccess);
    barrier.dstAccessMask = accessMaskFor(desc.destinationAccess);
    impl_->pendingSourceStages |= sourceStages;
    impl_->pendingDestinationStages |= destinationStages;
    impl_->pendingMemoryBarriers.push_back(barrier);
    ++impl_->recordedMemoryBarriers;
    if (impl_->stats)
        ++impl_->stats->nativeCommandBufferRecordCount;
    return true;
}

bool VulkanRhiNativeCommandPayload::recordResourceMemoryBarrier(
    const rhi::ResourceMemoryBarrierDesc& desc, std::pmr::string& diagnostics)
{
    if (const auto* id =
            recordingBarrierStorageDiagnostic(rhi::CommandUsageKind::TextureMemoryBarrier)) {
        rejectRecordingStorage(id);
        diagnostics = id;
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer is not recording";
        return false;
    }
    const auto sourceStages = stageMaskFor(desc.sourceStages);
    const auto destinationStages = stageMaskFor(desc.destinationStages);
    if (sourceStages == 0 || destinationStages == 0) {
        diagnostics = "RHI-RESOURCE-MEMORY-BARRIER-STAGE-MASK-INVALID";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats)
            ++impl_->stats->nativeCommandBufferRecordCount;
        return true;
    }
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = accessMaskFor(desc.sourceAccess);
    barrier.dstAccessMask = accessMaskFor(desc.destinationAccess);
    impl_->pendingSourceStages |= sourceStages;
    impl_->pendingDestinationStages |= destinationStages;
    impl_->pendingMemoryBarriers.push_back(barrier);
    ++impl_->recordedMemoryBarriers;
    if (impl_->stats)
        ++impl_->stats->nativeCommandBufferRecordCount;
    return true;
}

bool VulkanRhiNativeCommandPayload::bindSwapchainFrameSync(
    const VulkanRhiNativeResourcePayload& image,
    rhi::ResourceState firstUseState,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !image.backendVulkanSwapchainFrameSyncAvailable()) {
        return true;
    }

    const auto waitSemaphore = image.backendVulkanAcquireSemaphore();
    const auto signalSemaphore = image.backendVulkanRenderFinishedSemaphore();
    const auto frameSerial = image.backendVulkanSwapchainFrameSerial();
    const auto syncState = image.backendVulkanSwapchainFrameSyncState();
    if (!syncState || frameSerial == 0
        || (!impl_->device.syntheticRuntime() && (!waitSemaphore || !signalSemaphore))) {
        diagnostics = "RHI-VULKAN-SWAPCHAIN-SYNC-CONTRACT-INCOMPLETE";
        return false;
    }
    if (!syncState->belongsTo(impl_->deviceOwner)) {
        diagnostics = "RHI-VULKAN-SWAPCHAIN-SYNC-OWNER-MISMATCH";
        return false;
    }
    if (syncState->renderSubmitted()) {
        diagnostics = "RHI-VULKAN-SWAPCHAIN-SYNC-ALREADY-SUBMITTED";
        return false;
    }
    if (impl_->hasSwapchainFrameSync) {
        if (impl_->waitSemaphore != waitSemaphore || impl_->signalSemaphore != signalSemaphore
            || impl_->swapchainFrameSyncState.get() != syncState.get()) {
            diagnostics = "RHI-VULKAN-SWAPCHAIN-SYNC-MULTIPLE-FRAMES";
            return false;
        }
        return true;
    }

    impl_->hasSwapchainFrameSync = true;
    impl_->waitSemaphore = waitSemaphore;
    impl_->signalSemaphore = signalSemaphore;
    impl_->waitStageMask = syncState->deferredAcquire()
        ? VkPipelineStageFlags{VK_PIPELINE_STAGE_ALL_COMMANDS_BIT}
        : stageFor(firstUseState);
    impl_->swapchainFrameSyncState = std::move(syncState);
    impl_->frameSerial = std::max(impl_->frameSerial, frameSerial);
    return true;
}

bool VulkanRhiNativeCommandPayload::recordImageBarrier(const VulkanRhiNativeResourcePayload& image,
    const rhi::TextureSubresourceRange& range,
    rhi::ResourceState before,
    rhi::ResourceState after,
    std::pmr::string& diagnostics)
{
    if (image.backendVulkanOriginalContentExclusive()) {
        diagnostics = "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE";
        return false;
    }
    return recordImageBarrier(image,
        rhi::ResourceBarrierDesc{
            {},
            range,
            before,
            after,
        },
        diagnostics);
}

bool VulkanRhiNativeCommandPayload::recordImageBarrier(const VulkanRhiNativeResourcePayload& image,
    const rhi::ResourceBarrierDesc& desc,
    std::pmr::string& diagnostics)

{
    if (image.backendVulkanOriginalContentExclusive()) {
        diagnostics = "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE";
        return false;
    }
    return recordValidatedOriginalImageBarrier(image, desc, diagnostics);
}

bool VulkanRhiNativeCommandPayload::recordValidatedOriginalImageBarrier(
    const VulkanRhiNativeResourcePayload& image,
    const rhi::ResourceBarrierDesc& desc,
    core::pmr::String& diagnostics)
{
    if (const auto* id = recordingBarrierStorageDiagnostic(rhi::CommandUsageKind::TextureBarrier)) {
        rejectRecordingStorage(id);
        diagnostics = id;
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer is not recording";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeImageBarrierRecordCount;
        }
        return true;
    }
    const auto handle = image.backendVulkanImageHandle();
    if (!handle) {
        diagnostics = "Vulkan RHI native image barrier requires a native image payload";
        return false;
    }
    auto sourceStages = desc.sourceStages == rhi::PipelineStage::None
        ? stageFor(desc.before)
        : stageMaskFor(desc.sourceStages);
    const auto destinationStages = desc.destinationStages == rhi::PipelineStage::None
        ? stageFor(desc.after)
        : stageMaskFor(desc.destinationStages);
    if (!sourceStages || !destinationStages) {
        diagnostics = "RHI-VULKAN-IMAGE-BARRIER-STAGE-MASK-INVALID";
        return false;
    }
    // The initial layout transition must follow the acquire semaphore even
    // when the previous layout is Undefined and there are no prior accesses.
    if (desc.before == rhi::ResourceState::Undefined && impl_->swapchainFrameSyncState
        && impl_->swapchainFrameSyncState->deferredAcquire()
        && image.backendVulkanSwapchainFrameSyncAvailable())
        sourceStages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const auto& range = desc.textureSubresources;
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = desc.sourceStages == rhi::PipelineStage::None
        ? accessFor(desc.before)
        : accessMaskFor(desc.sourceAccess);
    barrier.dstAccessMask = desc.destinationStages == rhi::PipelineStage::None
        ? accessFor(desc.after)
        : accessMaskFor(desc.destinationAccess);
    barrier.oldLayout = layoutFor(desc.before);
    barrier.newLayout = layoutFor(desc.after);
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = handle;
    barrier.subresourceRange.aspectMask = aspectFor(range.aspect);
    barrier.subresourceRange.baseMipLevel = range.baseMipLevel;
    barrier.subresourceRange.levelCount = range.mipLevelCount;
    barrier.subresourceRange.baseArrayLayer = range.baseArrayLayer;
    barrier.subresourceRange.layerCount = range.arrayLayerCount;
    impl_->pendingSourceStages |= sourceStages;
    impl_->pendingDestinationStages |= destinationStages;
    impl_->pendingImageBarriers.push_back(barrier);
    ++impl_->recordedImageBarriers;
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeImageBarrierRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordBufferCopy(const VulkanRhiNativeResourcePayload& source,
    const VulkanRhiNativeResourcePayload& destination,
    const rhi::BufferCopyDesc& desc,
    std::pmr::string& diagnostics)
{
    if (impl_ && impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeBufferCopyRecordCount;
        }
        return true;
    }
    const auto sourceHandle = source.backendVulkanBufferHandle();
    const auto destinationHandle = destination.backendVulkanBufferHandle();
    if (!sourceHandle || !destinationHandle) {
        diagnostics = "Vulkan RHI native buffer copy requires native buffer payloads";
        return false;
    }
    auto* cmdCopyBuffer = vulkanNativeCommandsFunctionFrom<PFN_vkCmdCopyBuffer>(
        impl_->device.getDeviceProcAddr("vkCmdCopyBuffer"));
    if (!cmdCopyBuffer) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdCopyBuffer";
        return false;
    }
    VkBufferCopy region{};
    region.srcOffset = desc.sourceOffsetBytes;
    region.dstOffset = desc.destinationOffsetBytes;
    region.size = desc.sizeBytes;
    cmdCopyBuffer(impl_->commandBuffer, sourceHandle, destinationHandle, 1, &region);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeBufferCopyRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordBindlessFaultLatchClear(
    const rhi::GpuBuffer& latch, rhi::ResourceState before, std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || impl_->ended || impl_->submitted
        || impl_->device.syntheticRuntime() || impl_->activeRenderPass.renderPass) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-NOT-RECORDING";
        return false;
    }
    if (before != rhi::ResourceState::Undefined && before != rhi::ResourceState::CopySrc) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-PRIOR-STATE";
        return false;
    }
    const auto requiredUsage = rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopySrc
        | rhi::ResourceUsage::CopyDst;
    if (latch.desc().sizeBytes != sizeof(std::uint32_t)
        || (latch.desc().usage & requiredUsage) != requiredUsage) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-BUFFER-INVALID";
        return false;
    }
    auto source = vulkanRhiNativePayload(latch);
    if (!source || !source->backendVulkanBufferHandle()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-PAYLOAD-MISSING";
        return false;
    }
    if (source->backendVulkanDeviceHandle() != impl_->device.logicalDevice()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-DEVICE-MISMATCH";
        return false;
    }
    if (impl_->indexedFaultLatches.contains(source)) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-ALREADY-RECORDED";
        return false;
    }
    if (!recordBindlessFaultLatchClearPreamble(source, before, diagnostics))
        return false;
    diagnostics.clear();
    return true;
}

std::shared_ptr<VulkanRhiBindlessFaultReadback>
VulkanRhiNativeCommandPayload::scheduleBindlessFaultReadback(
    const rhi::GpuBuffer& latch, const rhi::GpuBuffer& destination, std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || impl_->ended || impl_->submitted
        || impl_->device.syntheticRuntime() || impl_->activeRenderPass.renderPass) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-READBACK-NOT-RECORDING";
        return {};
    }
    if (impl_->pendingBindlessFaults.size() == impl_->pendingBindlessFaults.capacity()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-READBACK-CAPACITY";
        return {};
    }
    if (latch.desc().sizeBytes < sizeof(std::uint32_t)
        || (latch.desc().usage & (rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopySrc))
            != (rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopySrc)
        || destination.desc().sizeBytes < sizeof(std::uint32_t)
        || (destination.desc().usage & rhi::ResourceUsage::CopyDst) != rhi::ResourceUsage::CopyDst
        || destination.desc().memory != rhi::MemoryUsage::GpuToCpu) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-READBACK-BUFFER-INVALID";
        return {};
    }
    auto source = vulkanRhiNativePayload(latch);
    auto target = vulkanRhiNativePayload(destination);
    if (!source || !source->backendVulkanBufferHandle() || !target
        || !target->backendVulkanBufferHandle() || !target->backendMappedData()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-READBACK-PAYLOAD-MISSING";
        return {};
    }
    if (source->backendVulkanDeviceHandle() != impl_->device.logicalDevice()
        || target->backendVulkanDeviceHandle() != impl_->device.logicalDevice()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-READBACK-DEVICE-MISMATCH";
        return {};
    }
    for (const auto& pending : impl_->pendingBindlessFaults) {
        if (pending.latch == source) {
            diagnostics = "RHI-VULKAN-BINDLESS-FAULT-READBACK-DUPLICATE";
            return {};
        }
    }
    rhi::ResourceBarrierDesc barrier;
    barrier.resource = latch.id();
    barrier.before = rhi::ResourceState::ShaderWrite;
    barrier.after = rhi::ResourceState::CopySrc;
    barrier.sourceStages = rhi::PipelineStage::ComputeShader | rhi::PipelineStage::FragmentShader;
    barrier.destinationStages = rhi::PipelineStage::Transfer;
    barrier.sourceAccess = rhi::ResourceAccess::ShaderWrite;
    barrier.destinationAccess = rhi::ResourceAccess::TransferRead;
    if (!recordBufferBarrier(*source, barrier, diagnostics) || !flushPendingBarriers(diagnostics)
        || !recordBufferCopy(*source,
            *target,
            {latch.id(), destination.id(), 0, 0, sizeof(std::uint32_t)},
            diagnostics))
        return {};
    auto result = core::makeShared<VulkanRhiBindlessFaultReadback>();
    impl_->pendingBindlessFaults.push_back({std::move(source), std::move(target), result, {}, {}});
    diagnostics.clear();
    return result;
}

bool VulkanRhiNativeCommandPayload::recordBindlessFaultLatchClear(
    std::shared_ptr<const rhi::BindlessSnapshot> snapshot,
    rhi::ResourceState before,
    std::pmr::string& diagnostics)
{
    if (!impl_
        || impl_->leasedBindlessFaultLatches.size()
            == impl_->leasedBindlessFaultLatches.capacity()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-LEASE-CAPACITY";
        return false;
    }
    auto lease = rhi::BindlessFaultSubmissionLease::acquire(snapshot, diagnostics);
    if (!lease.valid())
        return false;
    const auto* latch = lease.faultLatchBuffer();
    auto native = latch ? vulkanRhiNativePayload(*latch) : nullptr;
    if (!native || !native->backendVulkanBufferHandle()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-LEASE-PAYLOAD-MISSING";
        return false;
    }
    if (!recordBindlessFaultLatchClearPreamble(native, before, diagnostics))
        return false;
    impl_->leasedBindlessFaultLatches.push_back(
        {std::move(snapshot), std::move(lease), std::move(native)});
    diagnostics.clear();
    return true;
}

bool VulkanRhiNativeCommandPayload::recordBindlessFaultLatchClearPreamble(
    const std::shared_ptr<VulkanRhiNativeResourcePayload>& latch,
    rhi::ResourceState before,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || impl_->ended || impl_->submitted
        || impl_->device.syntheticRuntime()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-NOT-RECORDING";
        return false;
    }
    if (before != rhi::ResourceState::Undefined && before != rhi::ResourceState::CopySrc) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-PRIOR-STATE";
        return false;
    }
    if (!latch || latch->backendVulkanDeviceHandle() != impl_->device.logicalDevice()
        || !latch->backendVulkanBufferHandle()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-DEVICE-MISMATCH";
        return false;
    }
    if (impl_->indexedFaultLatches.contains(latch)) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-ALREADY-RECORDED";
        return false;
    }
    auto* allocateCommandBuffers = vulkanNativeCommandsFunctionFrom<PFN_vkAllocateCommandBuffers>(
        impl_->device.getDeviceProcAddr("vkAllocateCommandBuffers"));
    auto* beginCommandBuffer = vulkanNativeCommandsFunctionFrom<PFN_vkBeginCommandBuffer>(
        impl_->device.getDeviceProcAddr("vkBeginCommandBuffer"));
    auto* cmdPipelineBarrier = impl_->device.commandDispatch().pipelineBarrier;
    auto* fillBuffer = vulkanNativeCommandsFunctionFrom<PFN_vkCmdFillBuffer>(
        impl_->device.getDeviceProcAddr("vkCmdFillBuffer"));
    auto* freeCommandBuffers = vulkanNativeCommandsFunctionFrom<PFN_vkFreeCommandBuffers>(
        impl_->device.getDeviceProcAddr("vkFreeCommandBuffers"));
    if (!allocateCommandBuffers || !beginCommandBuffer || !cmdPipelineBarrier || !fillBuffer
        || !freeCommandBuffers) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-PREAMBLE-ENTRYPOINT-MISSING";
        return false;
    }
    const bool createdPreamble = !impl_->bindlessFaultPreamble;
    if (createdPreamble) {
        VkCommandBufferAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocation.commandPool = impl_->commandPool;
        allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocation.commandBufferCount = 1u;
        const auto allocated = allocateCommandBuffers(
            impl_->device.logicalDevice(), &allocation, &impl_->bindlessFaultPreamble);
        if (allocated != VK_SUCCESS) {
            impl_->bindlessFaultPreamble = VK_NULL_HANDLE;
            diagnostics = vulkanNativeCommandsVkFailure(
                "vkAllocateCommandBuffers(bindless fault preamble)", allocated);
            return false;
        }
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        const auto began = beginCommandBuffer(impl_->bindlessFaultPreamble, &begin);
        if (began != VK_SUCCESS) {
            freeCommandBuffers(impl_->device.logicalDevice(),
                impl_->commandPool,
                1u,
                &impl_->bindlessFaultPreamble);
            impl_->bindlessFaultPreamble = VK_NULL_HANDLE;
            diagnostics = vulkanNativeCommandsVkFailure(
                "vkBeginCommandBuffer(bindless fault preamble)", began);
            return false;
        }
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferAllocateCount;
            ++impl_->stats->nativeCommandBufferBeginCount;
        }
    }
    if (!impl_->indexedFaultLatches.retain(latch)) {
        if (createdPreamble) {
            freeCommandBuffers(impl_->device.logicalDevice(),
                impl_->commandPool,
                1u,
                &impl_->bindlessFaultPreamble);
            impl_->bindlessFaultPreamble = VK_NULL_HANDLE;
        }
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-CLEAR-RETENTION-CAPACITY";
        return false;
    }
    VkBufferMemoryBarrier toTransfer{};
    toTransfer.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    toTransfer.srcAccessMask =
        before == rhi::ResourceState::CopySrc ? VK_ACCESS_TRANSFER_READ_BIT : 0u;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.buffer = latch->backendVulkanBufferHandle();
    toTransfer.offset = 0u;
    toTransfer.size = sizeof(std::uint32_t);
    cmdPipelineBarrier(impl_->bindlessFaultPreamble,
        before == rhi::ResourceState::CopySrc ? VK_PIPELINE_STAGE_TRANSFER_BIT
                                              : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0u,
        0u,
        nullptr,
        1u,
        &toTransfer,
        0u,
        nullptr);
    fillBuffer(impl_->bindlessFaultPreamble,
        latch->backendVulkanBufferHandle(),
        0u,
        sizeof(std::uint32_t),
        0u);
    VkBufferMemoryBarrier toShader{};
    toShader.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    toShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toShader.buffer = latch->backendVulkanBufferHandle();
    toShader.offset = 0u;
    toShader.size = sizeof(std::uint32_t);
    cmdPipelineBarrier(impl_->bindlessFaultPreamble,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        0u,
        0u,
        nullptr,
        1u,
        &toShader,
        0u,
        nullptr);
    if (impl_->stats)
        impl_->stats->nativeCommandBufferRecordCount += 3u;
    diagnostics.clear();
    return true;
}

std::shared_ptr<VulkanRhiBindlessFaultReadback>
VulkanRhiNativeCommandPayload::scheduleBindlessFaultReadback(
    std::shared_ptr<const rhi::BindlessSnapshot> snapshot,
    const rhi::GpuBuffer& destination,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !snapshot) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-LEASE-SNAPSHOT-MISSING";
        return {};
    }
    auto leased = std::find_if(impl_->leasedBindlessFaultLatches.begin(),
        impl_->leasedBindlessFaultLatches.end(),
        [&](const auto& pending) {
            return pending.snapshot.get() == snapshot.get();
        });
    if (leased == impl_->leasedBindlessFaultLatches.end()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-LEASE-NOT-CLEARED";
        return {};
    }
    if (impl_->bindlessFaultOutcomes.size() == impl_->bindlessFaultOutcomes.capacity()) {
        diagnostics = "RHI-BINDLESS-COMMAND-SNAPSHOT-BUDGET";
        return {};
    }
    for (const auto& outcome : impl_->bindlessFaultOutcomes) {
        if (outcome.snapshotGeneration == snapshot->generation()) {
            diagnostics = "RHI-BINDLESS-COMMAND-SNAPSHOT-DUPLICATE";
            return {};
        }
    }
    const auto* latch = leased->lease.faultLatchBuffer();
    if (!latch) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-LEASE-PAYLOAD-MISSING";
        return {};
    }
    auto result = scheduleBindlessFaultReadback(*latch, destination, diagnostics);
    if (!result)
        return {};
    auto& pending = impl_->pendingBindlessFaults.back();
    pending.snapshot = std::move(leased->snapshot);
    pending.lease = std::move(leased->lease);
    impl_->bindlessFaultOutcomes.push_back({pending.snapshot->generation(), pending.result});
    impl_->leasedBindlessFaultLatches.erase(leased);
    return result;
}

std::shared_ptr<VulkanRhiBindlessFaultReadback>
VulkanRhiNativeCommandPayload::scheduleBindlessFaultReadback(
    std::shared_ptr<const rhi::BindlessSnapshot> snapshot, std::pmr::string& diagnostics)
{
    if (!snapshot) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-LEASE-SNAPSHOT-MISSING";
        return {};
    }
    const auto* destination = snapshot->faultReadbackBuffer();
    if (!destination) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-READBACK-PAYLOAD-MISSING";
        return {};
    }
    return scheduleBindlessFaultReadback(std::move(snapshot), *destination, diagnostics);
}

rhi::BindlessFaultReport VulkanRhiNativeCommandPayload::bindlessFaultReport(
    std::uint64_t snapshotGeneration) const noexcept
{
    if (!snapshotGeneration || !impl_) {
        return {snapshotGeneration, rhi::BindlessFaultValidationStatus::Unavailable, 0u};
    }
    for (const auto& outcome : impl_->bindlessFaultOutcomes) {
        if (outcome.snapshotGeneration == snapshotGeneration && outcome.result) {
            return {snapshotGeneration, outcome.result->status(), outcome.result->faultBits()};
        }
    }
    return {snapshotGeneration, rhi::BindlessFaultValidationStatus::Unavailable, 0u};
}

bool VulkanRhiNativeCommandPayload::recordUploadStagingBufferCopy(VkBuffer stagingBuffer,
    std::uint64_t stagingOffsetBytes,
    const VulkanRhiNativeResourcePayload& destination,
    std::uint64_t sizeBytes,
    std::pmr::string& diagnostics)
{
    if (recordingStorageBound()) {
        rejectRecordingStorage(VulkanRhiRecordingStorageLimits::unsupportedStagingPoolDiagnostic());
        diagnostics.clear();
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer is not recording";
        return false;
    }
    if (sizeBytes == 0) {
        diagnostics = "Vulkan RHI native upload copy requires non-zero bytes";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeBufferCopyRecordCount;
        }
        return true;
    }
    const auto destinationHandle = destination.backendVulkanBufferHandle();
    if (!stagingBuffer || !destinationHandle) {
        diagnostics = "Vulkan RHI native upload copy requires staging and destination buffers";
        return false;
    }
    auto* cmdCopyBuffer = vulkanNativeCommandsFunctionFrom<PFN_vkCmdCopyBuffer>(
        impl_->device.getDeviceProcAddr("vkCmdCopyBuffer"));
    if (!cmdCopyBuffer) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdCopyBuffer";
        return false;
    }
    VkBufferCopy region{};
    region.srcOffset = stagingOffsetBytes;
    region.dstOffset = 0;
    region.size = sizeBytes;
    cmdCopyBuffer(impl_->commandBuffer, stagingBuffer, destinationHandle, 1, &region);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeBufferCopyRecordCount;
    }
    return true;
}

namespace {
rhi::UploadTextureDesc ordinaryPackedMip(
    const rhi::semantics::TextureUploadPackedMip& mip, rhi::TextureFormat format)
{
    rhi::UploadTextureDesc result;
    result.format = format;
    result.extent = mip.extent;
    result.destinationOffset = mip.origin;
    result.subresources = mip.range;
    result.bytesPerRow = mip.packedBytesPerRow;
    result.rowsPerImage = mip.rowCount;
    result.pixelDataSize = mip.packedSize;
    return result;
}
} // namespace

bool VulkanRhiNativeCommandPayload::acceptOrdinaryRecordedOwnership() const noexcept
{
    if (!impl_ || !impl_->retainedResourceStates)
        return false;
    if (!impl_->ordinaryTextureUploads.empty() || hasOrdinaryAttachments())
        return impl_->submitted && !impl_->originalSubmissionUnproven;
    impl_->retainedResourceStates->commit();
    return true;
}

const char* VulkanRhiNativeCommandPayload::presentationStateDiagnostic(
    const rhi::common::RecordedTextureStateControl& state) const noexcept
{
    // Ordinary attachment/content claims stay pending until true completion.
    // The exact accepted command can observe its own final state without
    // committing that journal or blocking the presentation path.
    return state.presentationDiagnostic(
        impl_ && impl_->submitted && !impl_->originalSubmissionUnproven
            ? impl_->retainedResourceStates.get()
            : nullptr);
}

bool VulkanRhiNativeCommandPayload::hasOrdinaryTextureUploads() const noexcept
{
    return impl_ && !impl_->ordinaryTextureUploads.empty();
}

const char* VulkanRhiNativeCommandPayload::ordinaryTextureUploadThreadDiagnostic() const noexcept
{
    if (impl_)
        for (const auto& upload : impl_->ordinaryTextureUploads)
            if (upload.publication)
                if (const auto* id = upload.publication->publicationThreadDiagnostic())
                    return id;
    return nullptr;
}

bool VulkanRhiNativeCommandPayload::prepareOrdinaryTextureUploads(rhi::GpuDevice& device,
    VulkanRhiStagingUploadPool& pool,
    rhi::RecordedStagingUploadJournal& journal,
    const rhi::OriginalOrdinaryTextureUploadContract::Budget& budget,
    const rhi::OriginalOrdinaryTextureUploadContract::Binding* bindings,
    std::size_t count,
    core::pmr::String& diagnostic,
    const rhi::OriginalTextureUploadPreparationRequest* publicRequest,
    const std::shared_ptr<core::CpuMemoryQuota>& publicationQuota,
    core::pmr::Vector<std::shared_ptr<const rhi::OriginalTextureUploadPublication>>* publications)
{
    const auto reject = [&](const char* id) {
        diagnostic = id;
        return false;
    };
    if (!impl_ || !impl_->recording || !impl_->recordingStorage
        || !impl_->recordingStorage->originalProgram || !impl_->ordinaryJournalAliased
        || !impl_->retainedResourceStates || !impl_->retainedResourceStates->empty()
        || !impl_->ordinaryTextureUploads.empty())
        return reject("RHI-ORDINARY-TEXTURE-UPLOAD-COLD-OWNER");
    const auto& program = impl_->recordingStorage->originalProgram;
    if (const auto* id =
            rhi::OriginalOrdinaryTextureUploadContract::inspect(program, budget, bindings, count))
        return reject(id);
    impl_->ordinaryTextureUploads.reserve(count);
    for (std::size_t i = 0u; i < count; ++i) {
        const auto& binding = bindings[i];
        const auto& object =
            *binding.packing->originalSource()->originalDestinationLease()->originalObject();
        const auto content = object.observeOriginalContent();
        const auto state = object.observeOriginalCommittedState(
            rhi::defaultTextureSubresourceRange(object.desc()));
        if (!content || !state || state->state() != rhi::ResourceState::Undefined)
            return reject("RHI-ORDINARY-TEXTURE-UPLOAD-FRESH-DESTINATION");
        if (const auto* id = rhi::OriginalCommandStateTransaction::preflightOrdinaryWholeUpload(
                object, *content, *impl_->retainedResourceStates))
            return reject(id);
        impl_->ordinaryTextureUploads.push_back(
            {binding.commandIndex, binding.packing, *content, *state, {}, {}, {}});
        if (publicRequest) {
            core::CpuMemoryQuotaScope publicationScope(publicationQuota);
            impl_->ordinaryTextureUploads.back().publication =
                rhi::OriginalTextureUploadPublication::issue(program, binding);
        }
    }
    const rhi::OriginalTexturePoolInitializationBudget initialization{
        2u, true, budget.maxPackedBytes, budget.maxMipMappings};
    for (auto& upload : impl_->ordinaryTextureUploads) {
        upload.slice = pool.initializeOriginalTexture(program->originalInputs(),
            program->originalBudget(),
            upload.commandIndex,
            upload.packing,
            initialization,
            journal,
            &device);
        if (!upload.slice.success)
            return reject(upload.slice.storageDiagnostic
                    ? upload.slice.storageDiagnostic
                    : "RHI-ORDINARY-TEXTURE-UPLOAD-POOL-INITIALIZATION");
        const auto& object =
            *upload.packing->originalSource()->originalDestinationLease()->originalObject();
        const auto native = vulkanRhiNativePayload(object);
        if (!native)
            return reject("RHI-ORDINARY-TEXTURE-UPLOAD-DESTINATION-PAYLOAD");
        for (const auto& mip : upload.packing->packing()->mipLayouts()) {
            const auto desc = ordinaryPackedMip(mip, object.desc().format);
            if (!recordValidatedOriginalTextureCopy(upload.slice.buffer,
                    upload.slice.offsetBytes + mip.packedOffset,
                    *native,
                    desc,
                    diagnostic,
                    true,
                    false))
                return reject(recordingStorageDiagnostic());
        }
    }
    if (publications)
        for (const auto& upload : impl_->ordinaryTextureUploads)
            publications->push_back(upload.publication);
    return true;
}

const char* VulkanRhiNativeCommandPayload::preflightOrdinaryTextureTransition(
    const rhi::GpuTexture& object,
    const rhi::ResourceBarrierDesc& desc,
    std::uint32_t commandIndex) const noexcept
{
    if (hasOrdinaryAttachments())
        return preflightOrdinaryAttachmentTransition(object, desc, commandIndex);
    if (!hasOrdinaryTextureUploads())
        return nullptr;
    if (!object.originalContentExclusive())
        return nullptr;
    if (desc.textureSubresources != rhi::defaultTextureSubresourceRange(object.desc()))
        return "RHI-ORDINARY-TEXTURE-UPLOAD-TRANSITION-RANGE";
    if (!impl_->retainedResourceStates
        || !vulkanRhiTextureCanTransition(object, *impl_->retainedResourceStates)
        || object.state() != desc.before)
        return "RHI-ORDINARY-TEXTURE-UPLOAD-TRANSITION-STATE";
    const auto* input =
        impl_->recordingStorage->originalProgram->originalInputs()->descriptorAt(commandIndex);
    const auto* expected = input ? std::get_if<rhi::ResourceDependencyArguments>(input) : nullptr;
    if (!expected || !expected->matches(rhi::CommandUsageKind::TextureBarrier, desc))
        return "RHI-ORDINARY-TEXTURE-UPLOAD-TRANSITION-JOIN";
    for (const auto& upload : impl_->ordinaryTextureUploads) {
        if (upload.packing->originalSource()->originalDestinationLease()->originalObject()
            != &object)
            continue;
        if (upload.pending)
            return rhi::OriginalCommandStateTransaction::validateOrdinaryWholeUploadPending(
                object, *impl_->retainedResourceStates, *upload.pending);
        if (const auto* id = object.validateOriginalCommittedState(upload.initialState))
            return id;
        if (!(desc.before == rhi::ResourceState::Undefined
                && desc.after == rhi::ResourceState::CopyDst
                && desc.textureSubresources == rhi::defaultTextureSubresourceRange(object.desc())))
            return "RHI-ORDINARY-TEXTURE-UPLOAD-INITIAL-TRANSITION";
        return rhi::OriginalCommandStateTransaction::preflightOrdinaryWholeUpload(
            object, upload.initial, *impl_->retainedResourceStates);
    }
    return "RHI-ORDINARY-TEXTURE-UPLOAD-TRANSITION-DESTINATION";
}

bool VulkanRhiNativeCommandPayload::authorizesOrdinaryTextureTransition(
    const rhi::GpuTexture& object,
    const rhi::ResourceBarrierDesc& desc,
    const core::MutationJournal* journal) const noexcept
{
    if (hasOrdinaryAttachments())
        return journal && journal == impl_->retainedResourceStates.get()
            && impl_->ordinaryAttachmentClaimed && !validateOrdinaryAttachmentsPending()
            && !preflightOrdinaryAttachmentTransition(object,
                desc,
                static_cast<std::uint32_t>(impl_->ordinaryAttachmentMeter->commandCount()));
    if (!hasOrdinaryTextureUploads() || !impl_->recording || !journal
        || journal != impl_->retainedResourceStates.get()
        || desc.textureSubresources != rhi::defaultTextureSubresourceRange(object.desc()))
        return false;
    for (const auto& upload : impl_->ordinaryTextureUploads) {
        if (upload.packing->originalSource()->originalDestinationLease()->originalObject()
            != &object)
            continue;
        if (upload.pending)
            return !rhi::OriginalCommandStateTransaction::validateOrdinaryWholeUploadPending(
                object, *impl_->retainedResourceStates, *upload.pending);
        return !object.validateOriginalCommittedState(upload.initialState)
            && desc.before == rhi::ResourceState::Undefined
            && desc.after == rhi::ResourceState::CopyDst;
    }
    return false;
}

const char* VulkanRhiNativeCommandPayload::recordOrdinaryTextureUpload(
    std::uint32_t commandIndex, const rhi::UploadTextureDesc& desc) noexcept
{
    if (!hasOrdinaryTextureUploads() || !impl_->recording || !impl_->retainedResourceStates)
        return "RHI-ORDINARY-TEXTURE-UPLOAD-RECORDING-OWNER";
    for (auto& upload : impl_->ordinaryTextureUploads) {
        if (upload.commandIndex != commandIndex)
            continue;
        const auto& object =
            *upload.packing->originalSource()->originalDestinationLease()->originalObject();
        if (upload.pending || desc.destinationTexture != object.id()
            || !upload.packing->originalInput()->matches(desc))
            return "RHI-ORDINARY-TEXTURE-UPLOAD-INPUT-JOIN";
        if (vulkanRhiTextureStateCommitted(object)
            || !vulkanRhiTextureStateAvailable(
                object, desc.subresources, impl_->retainedResourceStates.get())
            || object.state() != rhi::ResourceState::CopyDst)
            return "RHI-ORDINARY-TEXTURE-UPLOAD-DESTINATION-STATE";
        if (const auto* id = rhi::OriginalCommandStateTransaction::preflightOrdinaryWholeUpload(
                object, upload.initial, *impl_->retainedResourceStates))
            return id;
        const auto native = vulkanRhiNativePayload(object);
        core::pmr::String diagnostic;
        if (!native)
            return "RHI-ORDINARY-TEXTURE-UPLOAD-DESTINATION-PAYLOAD";
        for (const auto& mip : upload.packing->packing()->mipLayouts()) {
            const auto packed = ordinaryPackedMip(mip, object.desc().format);
            if (!recordValidatedOriginalTextureCopy(upload.slice.buffer,
                    upload.slice.offsetBytes + mip.packedOffset,
                    *native,
                    packed,
                    diagnostic,
                    true,
                    false))
                return "RHI-ORDINARY-TEXTURE-UPLOAD-NATIVE-PREFLIGHT";
        }
        if (const auto* id = retainResource(native))
            return id;
        if (const auto* id = rhi::OriginalCommandStateTransaction::proposeOrdinaryWholeUpload(
                object, upload.initial, *impl_->retainedResourceStates, upload.pending))
            return id;
        for (const auto& mip : upload.packing->packing()->mipLayouts()) {
            const auto packed = ordinaryPackedMip(mip, object.desc().format);
            if (!recordValidatedOriginalTextureCopy(upload.slice.buffer,
                    upload.slice.offsetBytes + mip.packedOffset,
                    *native,
                    packed,
                    diagnostic,
                    false,
                    true))
                return "RHI-ORDINARY-TEXTURE-UPLOAD-NATIVE-EMISSION";
        }
        return nullptr;
    }
    return "RHI-ORDINARY-TEXTURE-UPLOAD-ORDINAL";
}

bool VulkanRhiNativeCommandPayload::recordUploadStagingTextureCopy(VkBuffer stagingBuffer,
    std::uint64_t stagingOffsetBytes,
    const VulkanRhiNativeResourcePayload& destination,
    const rhi::UploadTextureDesc& desc,
    std::pmr::string& diagnostics)
{
    if (recordingStorageBound()) {
        rejectRecordingStorage(VulkanRhiRecordingStorageLimits::unsupportedStagingPoolDiagnostic());
        diagnostics.clear();
        return false;
    }
    if (destination.backendVulkanOriginalContentExclusive()) {
        diagnostics = "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE";
        return false;
    }
    return recordValidatedOriginalTextureCopy(
        stagingBuffer, stagingOffsetBytes, destination, desc, diagnostics);
}

bool VulkanRhiNativeCommandPayload::recordValidatedOriginalTextureCopy(VkBuffer stagingBuffer,
    std::uint64_t stagingOffsetBytes,
    const VulkanRhiNativeResourcePayload& destination,
    const rhi::UploadTextureDesc& desc,
    core::pmr::String& diagnostics,
    bool coldPreflight,
    bool coldEmission)
{
    const auto rejectCopy = [&](const char* text) {
        if (coldPreflight || coldEmission) {
            rejectRecordingStorage("RHI-ORDINARY-TEXTURE-UPLOAD-NATIVE-COPY");
            diagnostics.clear();
        } else {
            diagnostics = text;
        }
        return false;
    };
    if (recordingStorageBound() && !coldPreflight && !coldEmission) {
        rejectRecordingStorage(VulkanRhiRecordingStorageLimits::unsupportedStagingPoolDiagnostic());
        diagnostics.clear();
        return false;
    }
    if (!impl_ || !impl_->recording) {
        return rejectCopy("Vulkan RHI native command buffer is not recording");
    }
    if (desc.pixelDataSize == 0 || desc.extent.width == 0 || desc.extent.height == 0
        || desc.extent.depth == 0) {
        return rejectCopy("Vulkan RHI native texture upload requires non-zero data and extent");
    }
    if (desc.bytesPerRow == 0 || desc.rowsPerImage == 0) {
        return rejectCopy("Vulkan RHI native texture upload requires explicit row/slice pitch");
    }
    if ((desc.bytesPerRow % 256u) != 0u) {
        return rejectCopy("Vulkan RHI native texture upload row pitch must be 256-byte aligned");
    }
    if (impl_->device.syntheticRuntime()) {
        if (coldPreflight || coldEmission)
            return rejectCopy("Original upload requires a genuine native runtime");
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeBufferToImageCopyRecordCount;
        }
        return true;
    }
    const auto destinationHandle = destination.backendVulkanImageHandle();
    if (!stagingBuffer || !destinationHandle) {
        return rejectCopy(
            "Vulkan RHI native texture upload requires staging buffer and destination texture");
    }
    const auto vkFormat = destination.backendVulkanImageFormat();
    // Block-compressed formats (BC1/BC3/BC7) require block-aware copy math:
    // bufferRowLength must be in texels (a multiple of the 4x4 block extent),
    // not bytes/texelBytes. The uncompressed path divides the byte row pitch
    // by per-texel bytes; the BC path divides by per-block bytes then
    // multiplies by the block extent.
    const bool blockCompressed = isVulkanBlockCompressed(vkFormat);
    std::uint32_t rowLengthTexels = 0u;
    if (blockCompressed) {
        rowLengthTexels = vulkanBlockRowLengthTexels(desc.bytesPerRow, vkFormat);
        if (rowLengthTexels == 0u) {
            return rejectCopy(
                "Vulkan RHI native BC texture upload requires bytesPerRow aligned to block size");
        }
    } else {
        const auto texelBytes = bytesPerPixelForVulkanCopy(vkFormat);
        if (texelBytes == 0u) {
            return rejectCopy("Vulkan RHI native texture upload requires known texture format");
        }
        if (desc.bytesPerRow % texelBytes != 0u) {
            return rejectCopy(
                "Vulkan RHI native texture upload requires bytesPerRow aligned to texel size");
        }
        rowLengthTexels = desc.bytesPerRow / texelBytes;
    }
    auto* cmdCopyBufferToImage = vulkanNativeCommandsFunctionFrom<PFN_vkCmdCopyBufferToImage>(
        impl_->device.getDeviceProcAddr("vkCmdCopyBufferToImage"));
    if (!cmdCopyBufferToImage) {
        return rejectCopy("Vulkan RHI native command buffer missing vkCmdCopyBufferToImage");
    }
    VkBufferImageCopy region{};
    region.bufferOffset = stagingOffsetBytes;
    region.bufferRowLength = rowLengthTexels;
    region.bufferImageHeight = desc.rowsPerImage;
    region.imageSubresource.aspectMask = aspectFor(desc.subresources.aspect);
    region.imageSubresource.mipLevel =
        desc.mipLevel != 0 ? desc.mipLevel : desc.subresources.baseMipLevel;
    region.imageSubresource.baseArrayLayer =
        desc.arrayLayer != 0 ? desc.arrayLayer : desc.subresources.baseArrayLayer;
    region.imageSubresource.layerCount = desc.subresources.arrayLayerCount;
    if (region.imageSubresource.layerCount == 0) {
        region.imageSubresource.layerCount = 1;
    }
    // L2 destinationOffset lowers to the VkOffset3D origin of the
    // buffer-to-image copy. Without this, every sub-rect upload (e.g. dynamic
    // glyph cache updates) overwrites the texture's top-left corner instead of
    // landing in the glyph's atlas slot.
    region.imageOffset = {
        static_cast<std::int32_t>(desc.destinationOffset.width),
        static_cast<std::int32_t>(desc.destinationOffset.height),
        static_cast<std::int32_t>(desc.destinationOffset.depth),
    };
    region.imageExtent = vulkanImageCopyExtent(desc.extent, desc.subresources);
    if (coldPreflight)
        return true;
    cmdCopyBufferToImage(impl_->commandBuffer,
        stagingBuffer,
        destinationHandle,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &region);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeBufferToImageCopyRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordBufferToImageCopy(
    const VulkanRhiNativeResourcePayload& source,
    const VulkanRhiNativeResourcePayload& destination,
    const rhi::BufferToTextureCopyDesc& desc,
    std::pmr::string& diagnostics)
{
    if (destination.backendVulkanOriginalContentExclusive()) {
        diagnostics = "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE";
        return false;
    }
    if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.depth == 0) {
        diagnostics = "Vulkan RHI native buffer-to-image copy requires non-zero extent";
        return false;
    }
    if (desc.bytesPerRow == 0 || desc.rowsPerImage == 0) {
        diagnostics = "Vulkan RHI native texture upload requires explicit row and slice pitch";
        return false;
    }
    if ((desc.bytesPerRow % 256u) != 0u) {
        diagnostics = "Vulkan RHI native texture upload row pitch must be 256-byte aligned";
        return false;
    }
    if (impl_ && impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeBufferToImageCopyRecordCount;
        }
        return true;
    }
    const auto sourceHandle = source.backendVulkanBufferHandle();
    const auto destinationHandle = destination.backendVulkanImageHandle();
    if (!sourceHandle || !destinationHandle) {
        diagnostics = "Vulkan RHI native buffer-to-image copy requires native payloads";
        return false;
    }
    const auto vkFormat = destination.backendVulkanImageFormat();
    // Block-aware row-length math mirrors recordUploadStagingTextureCopy: BC
    // formats need texel-row-length as a multiple of the 4x4 block extent.
    const bool blockCompressed = isVulkanBlockCompressed(vkFormat);
    std::uint32_t rowLengthTexels = 0u;
    if (blockCompressed) {
        rowLengthTexels = vulkanBlockRowLengthTexels(desc.bytesPerRow, vkFormat);
        if (rowLengthTexels == 0u) {
            diagnostics = "Vulkan RHI native BC buffer-to-image copy requires bytesPerRow aligned "
                          "to block size";
            return false;
        }
    } else {
        const auto texelBytes = bytesPerPixelForVulkanCopy(vkFormat);
        if (texelBytes == 0u || desc.bytesPerRow == 0u || desc.bytesPerRow % texelBytes != 0u) {
            diagnostics = "Vulkan RHI native buffer-to-image copy requires bytesPerRow aligned to "
                          "texture texel size";
            return false;
        }
        rowLengthTexels = desc.bytesPerRow / texelBytes;
    }
    auto* cmdCopyBufferToImage = vulkanNativeCommandsFunctionFrom<PFN_vkCmdCopyBufferToImage>(
        impl_->device.getDeviceProcAddr("vkCmdCopyBufferToImage"));
    if (!cmdCopyBufferToImage) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdCopyBufferToImage";
        return false;
    }
    VkBufferImageCopy region{};
    region.bufferOffset = desc.bufferOffsetBytes;
    region.bufferRowLength = rowLengthTexels;
    region.bufferImageHeight = desc.rowsPerImage;
    region.imageSubresource.aspectMask = aspectFor(desc.textureSubresources.aspect);
    region.imageSubresource.mipLevel = desc.textureSubresources.baseMipLevel;
    region.imageSubresource.baseArrayLayer = desc.textureSubresources.baseArrayLayer;
    region.imageSubresource.layerCount = desc.textureSubresources.arrayLayerCount;
    region.imageExtent = vulkanImageCopyExtent(desc.extent, desc.textureSubresources);
    cmdCopyBufferToImage(impl_->commandBuffer,
        sourceHandle,
        destinationHandle,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &region);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeBufferToImageCopyRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordImageToBufferCopy(
    const VulkanRhiNativeResourcePayload& source,
    const VulkanRhiNativeResourcePayload& destination,
    const rhi::TextureToBufferCopyDesc& desc,
    std::pmr::string& diagnostics)
{
    return recordImageToBufferCopyImpl(source, destination, desc, diagnostics, false);
}

bool VulkanRhiNativeCommandPayload::recordImageToBufferCopyImpl(
    const VulkanRhiNativeResourcePayload& source,
    const VulkanRhiNativeResourcePayload& destination,
    const rhi::TextureToBufferCopyDesc& desc,
    core::pmr::String& diagnostics,
    bool validatedOriginal)
{
    if (source.backendVulkanOriginalContentExclusive() && !validatedOriginal) {
        diagnostics = "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE";
        return false;
    }
    if (impl_ && impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeImageToBufferCopyRecordCount;
        }
        return true;
    }
    const auto sourceHandle = source.backendVulkanImageHandle();
    const auto destinationHandle = destination.backendVulkanBufferHandle();
    if (!sourceHandle || !destinationHandle) {
        diagnostics = "Vulkan RHI native image-to-buffer copy requires native payloads";
        return false;
    }
    const auto vkFormat = source.backendVulkanImageFormat();
    // Block-aware row-length math mirrors recordUploadStagingTextureCopy: BC
    // formats need texel-row-length as a multiple of the 4x4 block extent.
    const bool blockCompressed = isVulkanBlockCompressed(vkFormat);
    std::uint32_t rowLengthTexels = 0u;
    if (blockCompressed) {
        rowLengthTexels = vulkanBlockRowLengthTexels(desc.bytesPerRow, vkFormat);
        if (rowLengthTexels == 0u) {
            diagnostics = "Vulkan RHI native BC image-to-buffer copy requires bytesPerRow aligned "
                          "to block size";
            return false;
        }
    } else {
        const auto texelBytes = bytesPerPixelForVulkanCopy(vkFormat);
        if (texelBytes == 0u || desc.bytesPerRow == 0u || desc.bytesPerRow % texelBytes != 0u) {
            diagnostics = "Vulkan RHI native image-to-buffer copy requires bytesPerRow aligned to "
                          "texture texel size";
            return false;
        }
        rowLengthTexels = desc.bytesPerRow / texelBytes;
    }
    auto* cmdCopyImageToBuffer = vulkanNativeCommandsFunctionFrom<PFN_vkCmdCopyImageToBuffer>(
        impl_->device.getDeviceProcAddr("vkCmdCopyImageToBuffer"));
    if (!cmdCopyImageToBuffer) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdCopyImageToBuffer";
        return false;
    }
    VkBufferImageCopy region{};
    region.bufferOffset = desc.bufferOffsetBytes;
    region.bufferRowLength = rowLengthTexels;
    region.bufferImageHeight = desc.rowsPerImage;
    region.imageSubresource.aspectMask = aspectFor(desc.textureSubresources.aspect);
    region.imageSubresource.mipLevel = desc.textureSubresources.baseMipLevel;
    region.imageSubresource.baseArrayLayer = desc.textureSubresources.baseArrayLayer;
    region.imageSubresource.layerCount = desc.textureSubresources.arrayLayerCount;
    region.imageExtent = vulkanImageCopyExtent(desc.extent, desc.textureSubresources);
    cmdCopyImageToBuffer(impl_->commandBuffer,
        sourceHandle,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destinationHandle,
        1,
        &region);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeImageToBufferCopyRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::scheduleTextureReadback(
    const VulkanRhiNativeResourcePayload& source,
    std::shared_ptr<VulkanRhiNativeResourcePayload> destination,
    std::shared_ptr<void> allocationToken,
    void* mappedData,
    std::shared_ptr<VulkanRhiMappedBufferReadback> readback,
    const rhi::TextureDesc& textureDesc,
    std::string_view label,
    std::pmr::string& diagnostics)
{
    (void)source;
    (void)destination;
    (void)allocationToken;
    (void)mappedData;
    (void)readback;
    (void)textureDesc;
    (void)label;
    diagnostics =
        rhi::BorrowedTextureReadbackRetirementContract::lowering(rhi::Backend::Vulkan).diagnostic;
    return false;
}

bool VulkanRhiNativeCommandPayload::recordImageToImageCopy(
    const VulkanRhiNativeResourcePayload& source,
    const VulkanRhiNativeResourcePayload& destination,
    const rhi::TextureToTextureCopyDesc& desc,
    std::pmr::string& diagnostics)
{
    if (source.backendVulkanOriginalContentExclusive()
        || destination.backendVulkanOriginalContentExclusive()) {
        diagnostics = "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE";
        return false;
    }
    if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.depth == 0) {
        diagnostics = "Vulkan RHI native image-to-image copy requires non-zero extent";
        return false;
    }
    if (impl_ && impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeImageToImageCopyRecordCount;
        }
        return true;
    }
    const auto sourceHandle = source.backendVulkanImageHandle();
    const auto destinationHandle = destination.backendVulkanImageHandle();
    if (!sourceHandle || !destinationHandle) {
        diagnostics = "Vulkan RHI native image-to-image copy requires native payloads";
        return false;
    }
    // vkCmdCopyImage requires matching formats when copying the depth aspect
    // (VUID-vkCmdCopyImage-srcImage-01552). Both textures are expected to be
    // the same format (D32Float->D32Float for depth, Rgba16Float->Rgba16Float
    // for color) - the caller ensures this by creating the copy target with
    // the source's format.
    auto* cmdCopyImage = vulkanNativeCommandsFunctionFrom<PFN_vkCmdCopyImage>(
        impl_->device.getDeviceProcAddr("vkCmdCopyImage"));
    if (!cmdCopyImage) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdCopyImage";
        return false;
    }
    VkImageCopy region{};
    region.srcSubresource.aspectMask = aspectFor(desc.sourceSubresources.aspect);
    region.srcSubresource.mipLevel = desc.sourceSubresources.baseMipLevel;
    region.srcSubresource.baseArrayLayer = desc.sourceSubresources.baseArrayLayer;
    region.srcSubresource.layerCount = desc.sourceSubresources.arrayLayerCount;
    region.dstSubresource.aspectMask = aspectFor(desc.destinationSubresources.aspect);
    region.dstSubresource.mipLevel = desc.destinationSubresources.baseMipLevel;
    region.dstSubresource.baseArrayLayer = desc.destinationSubresources.baseArrayLayer;
    region.dstSubresource.layerCount = desc.destinationSubresources.arrayLayerCount;
    const auto copyExtent = vulkanImageCopyExtent(desc.extent,
        desc.sourceSubresources.arrayLayerCount > 1u ? desc.sourceSubresources
                                                     : desc.destinationSubresources);
    region.extent = copyExtent;
    cmdCopyImage(impl_->commandBuffer,
        sourceHandle,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destinationHandle,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &region);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeImageToImageCopyRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordComputePipelineBind(
    const VulkanRhiNativeResourcePayload& pipeline, std::pmr::string& diagnostics)
{
    if (impl_ && impl_->device.syntheticRuntime()) {
        impl_->boundComputePipelineLayout = syntheticHandle<VkPipelineLayout>(1u);
        impl_->boundComputePushConstantStages = pipeline.backendVulkanPushConstantStageFlags();
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeComputePipelineBindRecordCount;
        }
        return true;
    }
    const auto handle = pipeline.backendVulkanComputePipelineHandle();
    if (!impl_ || pipeline.backendVulkanDeviceHandle() != impl_->device.logicalDevice()) {
        diagnostics = "RHI-VULKAN-NATIVE-PIPELINE-DEVICE-MISMATCH";
        return false;
    }
    if (!handle) {
        diagnostics = "Vulkan RHI native compute bind requires a native pipeline payload";
        return false;
    }
    auto* cmdBindPipeline = impl_->device.commandDispatch().bindPipeline;
    if (!cmdBindPipeline) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdBindPipeline";
        return false;
    }
    cmdBindPipeline(impl_->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, handle);
    impl_->boundComputePipelineLayout = pipeline.backendVulkanComputePipelineLayoutHandle();
    impl_->boundComputePushConstantStages = pipeline.backendVulkanPushConstantStageFlags();
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeComputePipelineBindRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordComputePushConstants(std::uint32_t offsetBytes,
    std::uint32_t sizeBytes,
    const void* data,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native compute push constants require a recording command buffer";
        return false;
    }
    if (sizeBytes == 0u || !data) {
        diagnostics = "Vulkan RHI native compute push constants require explicit data";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
        }
        return true;
    }
    if (!impl_->boundComputePipelineLayout) {
        diagnostics =
            "Vulkan RHI native compute push constants require a bound compute pipeline layout";
        return false;
    }
    auto* cmdPushConstants = impl_->device.commandDispatch().pushConstants;
    if (!cmdPushConstants) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdPushConstants";
        return false;
    }
    const auto stageFlags = impl_->boundComputePushConstantStages != 0
        ? impl_->boundComputePushConstantStages
        : VK_SHADER_STAGE_COMPUTE_BIT;
    cmdPushConstants(impl_->commandBuffer,
        impl_->boundComputePipelineLayout,
        stageFlags,
        offsetBytes,
        sizeBytes,
        data);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordDescriptorSetBind(
    const VulkanRhiNativeResourcePayload& descriptorSet,
    std::uint32_t setIndex,
    const std::uint32_t* dynamicOffsets,
    std::uint32_t dynamicOffsetCount,
    std::pmr::string& diagnostics)
{
    if (dynamicOffsetCount > 0u && dynamicOffsets == nullptr) {
        diagnostics = "Vulkan RHI native descriptor bind has null dynamic offsets";
        return false;
    }
    if (impl_ && impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeDescriptorBindRecordCount;
        }
        return true;
    }
    const auto handle = descriptorSet.backendVulkanDescriptorSetHandle();
    if (!impl_ || descriptorSet.backendVulkanDeviceHandle() != impl_->device.logicalDevice()) {
        diagnostics = "RHI-VULKAN-NATIVE-DESCRIPTOR-DEVICE-MISMATCH";
        return false;
    }
    const bool graphicsBind = impl_->activeRenderPass.renderPass != VK_NULL_HANDLE;
    const auto layout =
        graphicsBind ? impl_->boundGraphicsPipelineLayout : impl_->boundComputePipelineLayout;
    if (!handle || !layout) {
        diagnostics = graphicsBind
            ? "Vulkan RHI native descriptor bind requires a descriptor set and graphics layout"
            : "Vulkan RHI native descriptor bind requires a descriptor set and compute layout";
        return false;
    }
    auto* cmdBindDescriptorSets = impl_->device.commandDispatch().bindDescriptorSets;
    if (!cmdBindDescriptorSets) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdBindDescriptorSets";
        return false;
    }
    cmdBindDescriptorSets(impl_->commandBuffer,
        graphicsBind ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE,
        layout,
        setIndex,
        1,
        &handle,
        dynamicOffsetCount,
        dynamicOffsets);
    if (impl_->device.descriptorTracingEnabled() && graphicsBind && setIndex == 1u) {
        std::cerr << "[vulkan-descriptor-bind-trace] set="
                  << descriptorSet.backendVulkanDescriptorSetHandle() << " setIndex=" << setIndex
                  << " pipelineLayout=" << layout << " descriptorPayload=" << &descriptorSet
                  << '\n';
    }
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeDescriptorBindRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordDispatch(std::uint32_t groupCountX,
    std::uint32_t groupCountY,
    std::uint32_t groupCountZ,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer is not recording";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->backendDispatchRecordCount;
            ++impl_->stats->nativeExecutableDispatchRecordCount;
        }
        return true;
    }
    auto* cmdDispatch = impl_->device.commandDispatch().dispatch;
    if (!cmdDispatch) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdDispatch";
        return false;
    }
    cmdDispatch(impl_->commandBuffer, groupCountX, groupCountY, groupCountZ);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->backendDispatchRecordCount;
        ++impl_->stats->nativeExecutableDispatchRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordDispatchIndirect(
    const VulkanRhiNativeResourcePayload& indirectBuffer,
    const std::uint64_t indirectOffset,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer is not recording";
        return false;
    }
    if ((indirectOffset & 3u) != 0u) {
        diagnostics = "Vulkan RHI indirect dispatch offset must be 4-byte aligned";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->backendDispatchRecordCount;
            ++impl_->stats->nativeExecutableDispatchRecordCount;
        }
        return true;
    }
    const auto handle = indirectBuffer.backendVulkanBufferHandle();
    if (!handle) {
        diagnostics = "Vulkan RHI native indirect dispatch requires a native args buffer";
        return false;
    }
    auto* cmdDispatchIndirect = impl_->device.commandDispatch().dispatchIndirect;
    if (!cmdDispatchIndirect) {
        diagnostics =
            "Vulkan RHI native indirect dispatch missing vkCmdDispatchIndirect entrypoint";
        return false;
    }
    cmdDispatchIndirect(impl_->commandBuffer, handle, indirectOffset);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->backendDispatchRecordCount;
        ++impl_->stats->nativeExecutableDispatchRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordPushDebugGroup(
    std::string_view label, std::pmr::string& diagnostics)
{
    if (recordingStorageBound()) {
        rejectRecordingStorage(VulkanRhiRecordingStorageLimits::unsupportedDebugLabelDiagnostic());
        diagnostics.clear();
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer not recording";
        return false;
    }
    auto* fn = vulkanNativeCommandsFunctionFrom<PFN_vkCmdBeginDebugUtilsLabelEXT>(
        impl_->device.getDeviceProcAddr("vkCmdBeginDebugUtilsLabelEXT"));
    if (!fn)
        return true; // extension not available, silently skip

    VkDebugUtilsLabelEXT labelInfo{};
    labelInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
    labelInfo.pLabelName = label.data();
    fn(impl_->commandBuffer, &labelInfo);
    return true;
}

bool VulkanRhiNativeCommandPayload::recordPopDebugGroup(std::pmr::string& diagnostics)
{
    if (recordingStorageBound()) {
        rejectRecordingStorage(VulkanRhiRecordingStorageLimits::unsupportedDebugLabelDiagnostic());
        diagnostics.clear();
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer not recording";
        return false;
    }
    auto* fn = vulkanNativeCommandsFunctionFrom<PFN_vkCmdEndDebugUtilsLabelEXT>(
        impl_->device.getDeviceProcAddr("vkCmdEndDebugUtilsLabelEXT"));
    if (!fn)
        return true;

    fn(impl_->commandBuffer);
    return true;
}

bool VulkanRhiNativeCommandPayload::recordInsertDebugMarker(
    std::string_view label, std::pmr::string& diagnostics)
{
    if (recordingStorageBound()) {
        rejectRecordingStorage(VulkanRhiRecordingStorageLimits::unsupportedDebugLabelDiagnostic());
        diagnostics.clear();
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer not recording";
        return false;
    }
    auto* fn = vulkanNativeCommandsFunctionFrom<PFN_vkCmdInsertDebugUtilsLabelEXT>(
        impl_->device.getDeviceProcAddr("vkCmdInsertDebugUtilsLabelEXT"));
    if (!fn)
        return true;

    VkDebugUtilsLabelEXT labelInfo{};
    labelInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
    labelInfo.pLabelName = label.data();
    fn(impl_->commandBuffer, &labelInfo);
    return true;
}

bool VulkanRhiNativeCommandPayload::adoptRecordingJournal(
    core::UniquePtr<core::MutationJournal>& journal,
    core::pmr::String& diagnostic,
    std::uint64_t identity)
{
    if (!impl_
        || (impl_->recordingStorage
            && (!impl_->recordingStorage->originalProgram
                || (impl_->recordingStorage->originalQueries
                    && impl_->recordingStorage->originalQueries->recordingContractVersion != 2u)))
        || !journal || !journal->empty() || impl_->retainedResourceStates
        || impl_->ordinaryJournalAliased) {
        diagnostic = "RHI-VULKAN-ORIGINAL-STREAM-JOURNAL";
        return false;
    }
    if (impl_->recordingStorage) {
        if (const auto* id = impl_->recordingStorage->diagnostic()) {
            diagnostic = id;
            return false;
        }
        if (!prepareOriginalSubmissionFence(diagnostic))
            return false;
    }
    if (impl_->recordingStorage && impl_->recordingStorage->originalQueries) {
        const auto* id = identity ? impl_->device.timestampQueryDiagnostic()
                                  : "RHI-MIXED-PASS-TIMING-RECORDING-IDENTITY";
        if (id) {
            diagnostic = id;
            return false;
        }
        impl_->originalQueryRecordingIdentity = identity;
        impl_->originalQueryFallback = rhi::FallbackMode::Native;
    }
    impl_->retainedResourceStates = std::move(journal);
    impl_->ordinaryJournalAliased = true;
    return true;
}

bool VulkanRhiNativeCommandPayload::adoptOriginalQueryJournal(
    core::UniquePtr<core::MutationJournal>& journal,
    std::uint64_t identity,
    const rhi::semantics::NativeCommandLoweringDecision& approved,
    core::pmr::String& diagnostic)
{
    if (!impl_ || !impl_->recordingStorage || !impl_->recordingStorage->originalQueries || !identity
        || !journal || !journal->empty() || impl_->retainedResourceStates
        || impl_->originalQueryRecordingIdentity) {
        diagnostic = "RHI-VULKAN-ORIGINAL-QUERY-JOURNAL";
        return false;
    }
    const auto& query = *impl_->recordingStorage->originalQueries;
    const auto use = rhi::semantics::validateNativeCommandLoweringUse(approved,
        rhi::semantics::NativeCommandSemantic::VulkanTimestampQuery,
        rhi::FallbackMode::Native,
        "original query journal");
    if (!use.success) {
        diagnostic = use.diagnostics;
        return false;
    }
    const auto lowering = rhi::semantics::QueryLowering::originalRecording(
        rhi::Backend::Vulkan, query.recordingContractVersion, query.recordingOptIn);
    if (!lowering.privateRecordingAvailable || lowering.diagnostic) {
        diagnostic = lowering.diagnostic;
        return false;
    }
    const char* id = nullptr;
    auto meter = rhi::CommandRecordingMeter::prepare(query.commandBudget, id);
    if (!meter) {
        diagnostic = id;
        return false;
    }
    if (const auto* error = originalQuerySlotDiagnostic()) {
        diagnostic = error;
        return false;
    }
    if (!prepareOriginalSubmissionFence(diagnostic))
        return false;
    impl_->originalQueryMeter = std::move(meter);
    impl_->retainedResourceStates = std::move(journal);
    impl_->ordinaryJournalAliased = true;
    impl_->originalQueryRecordingIdentity = identity;
    impl_->originalQueryFallback = approved.fallbackMode;
    return true;
}

const char* VulkanRhiNativeCommandPayload::recordOriginalTimestamp(const rhi::QueryPool& pool,
    std::uint32_t index,
    std::uint32_t ordinal,
    std::uint64_t identity) noexcept
{
    if (impl_ && !impl_->originalQueryRecordingIdentity && recordingStorageBound())
        return "RHI-VULKAN-COLD-QUERY-STORAGE-UNAVAILABLE";
    if (!impl_ || !impl_->recording || !identity
        || identity != impl_->originalQueryRecordingIdentity || !impl_->retainedResourceStates
        || !impl_->recordingRetention || (!impl_->originalQueryMeter && !hasOrdinaryMixedPasses())
        || impl_->originalQueryFallback != rhi::FallbackMode::Native)
        return "RHI-VULKAN-ORIGINAL-QUERY-JOURNAL";
    if (const auto* id = recordingStorageDiagnostic())
        return id;
    if (ordinal == UINT32_MAX)
        return "RHI-VULKAN-ORIGINAL-QUERY-ORDINAL";
    const auto& config = *impl_->recordingStorage->originalQueries;
    if (const auto* id = rhi::OriginalCommandInputs::validateOriginal(config.inputs))
        return id;
    if (impl_->recordingRetention->quota()->limitBytes() != config.budget.maxCpuMetadataBytes)
        return "RHI-COMMAND-RETENTION-CPU-QUOTA-MISMATCH";
    const auto* descriptor = config.inputs->descriptorAt(ordinal);
    const auto* binding =
        descriptor ? std::get_if<rhi::OriginalCommandQueryBinding>(descriptor) : nullptr;
    if (!binding || binding->kind() != rhi::CommandUsageKind::Timestamp
        || binding->original.scalar().get<rhi::CommandScalarArguments::Query>()->index != index)
        return "RHI-VULKAN-ORIGINAL-QUERY-ORDINAL";
    const auto& sources =
        config.inputs->originalScalars()->originalUsage()->originalSources()->sources();
    const auto& source = std::get<std::shared_ptr<const rhi::OriginalCommandQueryPoolSource>>(
        sources[binding->sourceIndex]);
    const auto* nativePool = asVulkanRhiQueryPool(pool);
    if (source->originalObject() != &pool || !nativePool || !nativePool->payload()
        || !nativePool->payload()->belongsTo(impl_->device))
        return "RHI-VULKAN-ORIGINAL-QUERY-POOL";
    if (const auto* id = nativePool->validateOriginalInput(binding->original))
        return id;
    auto* prepared = static_cast<Impl::RecordedTimestampQuery*>(nullptr);
    for (auto& query : impl_->recordedTimestampQueries)
        if (query.commandOrdinal == ordinal) {
            prepared = &query;
            break;
        }
    if (!prepared || prepared->recorded || !prepared->originalSlot
        || prepared->pool != nativePool->payload() || prepared->queryIndex != index)
        return "RHI-VULKAN-ORIGINAL-QUERY-RECORD";
    rhi::CommandRecordingUsage increment;
    increment.append(rhi::CommandUsageKind::Timestamp);
    increment.resourceReferences = 1u;
    const bool mixed = bool(impl_->recordingStorage->originalProgram);
    if (mixed) {
        if (!impl_->ordinaryMixedPasses
            || (!impl_->ordinaryComputeActive && !impl_->activeRenderPass.renderPass)
            || impl_->ordinaryTransferActive)
            return "RHI-MIXED-PASS-TIMING-PASS-STATE";
        if (const auto* id =
                preflightOrdinaryAttachmentOperation(rhi::CommandUsageKind::Timestamp, ordinal))
            return id;
        if (const auto* id = validateOrdinaryAttachmentsPending())
            return id;
    } else if (const auto* id = impl_->originalQueryMeter->preflight(increment))
        return id;
    const rhi::common::CommandRetainedQueryRecord record{prepared->pool, index};
    if (const auto* id = impl_->recordingRetention->preflightTimestamp(record))
        return id;
    bool retained = false;
    for (const auto& owner : impl_->retainedTimingPools)
        retained = retained || owner == prepared->pool;
    if (!retained && impl_->retainedTimingPools.size() == impl_->retainedTimingPools.capacity())
        return "RHI-VULKAN-COLD-QUERY-POOL-CAPACITY";
    if (const auto* id = impl_->device.timestampQueryDiagnostic())
        return id;
    const auto write = vulkanNativeCommandsFunctionFrom<PFN_vkCmdWriteTimestamp>(
        impl_->device.getDeviceProcAddr("vkCmdWriteTimestamp"));
    if (!write)
        return "RHI-VULKAN-TIMESTAMP-ENTRYPOINTS";
    // The slot rechecks its original epoch under its lock before the first
    // mutation. The common/native arrays are private to this serialized owner;
    // their successfully preflighted commits cannot allocate or change mapping.
    if (const auto* id = prepared->pool->declareRecorded(
            *prepared->originalSlot, *impl_->retainedResourceStates))
        return id;
    (void)impl_->recordingRetention->admitTimestamp(record);
    if (mixed)
        consumeOrdinaryAttachmentOperation();
    else
        (void)impl_->originalQueryMeter->consume(increment);
    if (!retained)
        impl_->retainedTimingPools.push_back(prepared->pool);
    prepared->recorded = true;
    write(impl_->commandBuffer,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        nativePool->nativeHandle(),
        index);
    if (impl_->stats)
        ++impl_->stats->nativeCommandBufferRecordCount;
    return nullptr;
}

const char* VulkanRhiNativeCommandPayload::sealOriginalQueries(std::uint32_t commandCount) noexcept
{
    if (!impl_ || !impl_->originalQueryRecordingIdentity)
        return nullptr;
    const auto& inputs = *impl_->recordingStorage->originalQueries->inputs;
    if (commandCount == UINT32_MAX
        || inputs.originalScalars()->originalUsage()->commands().size() != commandCount + 1u)
        return "RHI-VULKAN-ORIGINAL-QUERY-FINISH-ORDINAL";
    for (const auto& query : impl_->recordedTimestampQueries)
        if (!query.recorded)
            return "RHI-VULKAN-ORIGINAL-QUERY-INCOMPLETE";
    return impl_->recordingRetention->sealForSubmission()
        ? nullptr
        : "RHI-COMMAND-RETENTION-RECORDING-CLOSED";
}

bool VulkanRhiNativeCommandPayload::recordTimestamp(
    const rhi::QueryPool& queryPool, const std::uint32_t queryIndex, std::pmr::string& diagnostics)
{
    if (recordingStorageBound()) {
        rejectRecordingStorage("RHI-VULKAN-COLD-QUERY-STORAGE-UNAVAILABLE");
        diagnostics = recordingStorageDiagnostic();
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan timestamp write requires an active native command buffer";
        return false;
    }
    const auto* nativePool = asVulkanRhiQueryPool(queryPool);
    if (!nativePool || queryIndex >= nativePool->count() || !nativePool->payload()
        || !nativePool->payload()->belongsTo(impl_->device)
        || nativePool->nativeHandle() == VK_NULL_HANDLE) {
        diagnostics = "Vulkan timestamp write received an incompatible query pool or index";
        return false;
    }
    if (const auto* id = impl_->device.timestampQueryDiagnostic()) {
        diagnostics = id;
        return false;
    }
    const auto write = vulkanNativeCommandsFunctionFrom<PFN_vkCmdWriteTimestamp>(
        impl_->device.getDeviceProcAddr("vkCmdWriteTimestamp"));
    if (!write) {
        diagnostics = "Vulkan timestamp write entrypoint is unavailable";
        return false;
    }
    // Ordinary metadata is still unbounded. Reserve before changing query
    // state; a failed allocation must not leave a Recorded slot without work.
    try {
        impl_->retainedTimingPools.reserve(impl_->retainedTimingPools.size() + 1u);
        impl_->recordedTimestampQueries.reserve(impl_->recordedTimestampQueries.size() + 1u);
    } catch (const std::bad_alloc&) {
        diagnostics = "RHI-VULKAN-TIMESTAMP-RECORD-ALLOCATION-FAILED";
        return false;
    } catch (const std::length_error&) {
        diagnostics = "RHI-VULKAN-TIMESTAMP-RECORD-LENGTH-INVALID";
        return false;
    }
    if (!nativePool->payload()->markRecorded(queryIndex, diagnostics)) {
        return false;
    }
    const auto nativeHandle = nativePool->nativeHandle();
    retainTimingQueryPool(nativePool->payload());
    impl_->recordedTimestampQueries.push_back({nativePool->payload(), queryIndex, {}, true});
    write(impl_->commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, nativeHandle, queryIndex);
    return true;
}

bool VulkanRhiNativeCommandPayload::end(std::pmr::string& diagnostics)
{
    ARP_CPU_TRACE("vk.encoder.end");
    const auto refuseProfiling = [&](const char* id) {
        if (impl_ && impl_->internalProfiling) {
            impl_->internalTimingFailure = id;
            rejectRecordingStorage(id);
        } else {
            diagnostics = id;
        }
        return false;
    };
    if (const auto* id = recordingStorageDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (!impl_) {
        diagnostics = "Vulkan RHI native command buffer payload is missing";
        return false;
    }
    if (impl_->ended) {
        return true;
    }
    if (hasOrdinaryAttachments() && !impl_->ordinaryAttachmentSealed) {
        rejectRecordingStorage("RHI-ORDINARY-ATTACHMENT-RECORDING-INCOMPLETE");
        return false;
    }
    for (const auto& upload : impl_->ordinaryTextureUploads) {
        if (!upload.pending) {
            rejectRecordingStorage("RHI-ORDINARY-TEXTURE-UPLOAD-INCOMPLETE");
            diagnostics.clear();
            return false;
        }
    }
    if (!impl_->leasedBindlessFaultLatches.empty()) {
        diagnostics = "RHI-VULKAN-BINDLESS-FAULT-LEASE-READBACK-MISSING";
        return false;
    }
    if (!flushPendingBarriers(diagnostics)) {
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        impl_->recording = false;
        impl_->ended = true;
        if (impl_->recordingRetention && impl_->recordingRetention->indexContentOnly())
            (void)impl_->recordingRetention->sealForSubmission();
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferEndCount;
        }
        return true;
    }
    auto* endCommandBuffer = vulkanNativeCommandsFunctionFrom<PFN_vkEndCommandBuffer>(
        impl_->device.getDeviceProcAddr("vkEndCommandBuffer"));
    if (!endCommandBuffer) {
        if (impl_->internalProfiling)
            return refuseProfiling("RHI-VULKAN-COMMAND-END-ENTRYPOINT");
        diagnostics = "Vulkan RHI native command buffer missing vkEndCommandBuffer";
        return false;
    }
    if (impl_->timestampQueryPool) {
        if (impl_->internalProfiling) {
            if (const auto* id = impl_->device.timestampQueryDiagnostic()) {
                return refuseProfiling(id);
            }
        }
        if (auto* writeTimestamp = vulkanNativeCommandsFunctionFrom<PFN_vkCmdWriteTimestamp>(
                impl_->device.getDeviceProcAddr("vkCmdWriteTimestamp"))) {
            writeTimestamp(impl_->commandBuffer,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                impl_->timestampQueryPool,
                1u);
        } else if (impl_->internalProfiling) {
            return refuseProfiling("RHI-VULKAN-TIMESTAMP-ENTRYPOINTS");
        }
    }
    if (impl_->bindlessFaultPreamble) {
        const auto preambleEnded = endCommandBuffer(impl_->bindlessFaultPreamble);
        if (preambleEnded != VK_SUCCESS) {
            diagnostics = vulkanNativeCommandsVkFailure(
                "vkEndCommandBuffer(bindless fault preamble)", preambleEnded);
            return false;
        }
        if (impl_->stats)
            ++impl_->stats->nativeCommandBufferEndCount;
    }
    const auto ended = [&] {
        ARP_CPU_TRACE("vk.call.vkEndCommandBuffer");
        return endCommandBuffer(impl_->commandBuffer);
    }();
    if (ended != VK_SUCCESS) {
        if (impl_->internalProfiling) {
            impl_->device.captureOriginalDeviceLoss(ended);
            return refuseProfiling(ended == VK_ERROR_DEVICE_LOST
                    ? "RHI-COMMAND-PROFILING-END-DEVICE-LOST"
                    : "RHI-COMMAND-PROFILING-END-FAILED");
        }
        diagnostics = vulkanNativeCommandsVkFailure("vkEndCommandBuffer", ended);
        return false;
    }
    impl_->recording = false;
    impl_->ended = true;
    if (impl_->recordingRetention && impl_->recordingRetention->indexContentOnly())
        (void)impl_->recordingRetention->sealForSubmission();
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferEndCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::submit(std::pmr::string& diagnostics)
{
    return submit({}, diagnostics);
}

bool VulkanRhiNativeCommandPayload::prepareOriginalSubmissionFence(core::pmr::String& diagnostic)
{
    if (!impl_ || impl_->device.syntheticRuntime() || impl_->submitted || impl_->submitFence) {
        diagnostic = "RHI-VULKAN-ROOT-FENCE-COLD-FENCE-STATUS";
        return false;
    }
    if (acquireReusableFence(impl_->deviceOwner, impl_->submitFence, diagnostic))
        return true;
    if (!diagnostic.empty())
        return false;
    const auto createFence = vulkanNativeCommandsFunctionFrom<PFN_vkCreateFence>(
        impl_->device.getDeviceProcAddr("vkCreateFence"));
    if (!createFence) {
        diagnostic = "RHI-VULKAN-ROOT-FENCE-CREATE-UNAVAILABLE";
        return false;
    }
    VkFenceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    const auto status =
        createFence(impl_->device.logicalDevice(), &info, nullptr, &impl_->submitFence);
    if (status != VK_SUCCESS) {
        diagnostic = vulkanNativeCommandsVkFailure("vkCreateFence", status);
        return false;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::submit(const VulkanRhiTimelineSubmitInfo& timeline,
    std::pmr::string& diagnostics,
    bool* acceptedThisAttempt)
{
    ARP_CPU_TRACE("vk.submit");
    if (const auto* id = ordinaryTextureUploadThreadDiagnostic()) {
        if (acceptedThisAttempt)
            *acceptedThisAttempt = false;
        diagnostics = id;
        return false;
    }

    if (acceptedThisAttempt)
        *acceptedThisAttempt = false;
    if (!impl_ || !impl_->ended) {
        diagnostics = "Vulkan RHI native command buffer must be ended before submit";
        return false;
    }
    if (impl_->submitted) {
        diagnostics = "Vulkan RHI native command buffer was already submitted";
        return false;
    }
    if ((impl_->internalProfiling
            || (impl_->recordingStorage && impl_->recordingStorage->originalQueries
                && impl_->recordingStorage->originalQueries->recordingContractVersion == 2u))
        && !impl_->frameSerial) {
        diagnostics = "RHI-COMMAND-PROFILING-FRAME-SERIAL";
        return false;
    }
    if (impl_->recordingRetention) {
        const auto& storage = *impl_->recordingRetention;
        if (storage.quota()->limitBytes() != storage.budget().maxCpuMetadataBytes) {
            diagnostics = "RHI-COMMAND-RETENTION-CPU-QUOTA-MISMATCH";
            return false;
        }
        if (storage.state() != rhi::common::CommandRetentionStorage::State::Sealed) {
            diagnostics = "RHI-COMMAND-RETENTION-RECORDING-CLOSED";
            return false;
        }
        if (!storage.indexContentOnly()
            && (!impl_->retainedResourceStates
                || !impl_->retainedResourceStates->canInvalidate())) {
            diagnostics = "RHI-VULKAN-RETENTION-STATE-INVALIDATION-MISSING";
            return false;
        }
    }
    if (impl_->ordinaryJournalAliased
        && (!impl_->retainedResourceStates || !impl_->retainedResourceStates->canInvalidate())) {
        diagnostics = "RHI-VULKAN-RETENTION-STATE-INVALIDATION-MISSING";
        return false;
    }
    if (const auto* id = validateOrdinaryAttachmentsPending()) {
        diagnostics = id;
        return false;
    }
    for (const auto& upload : impl_->ordinaryTextureUploads) {
        const auto& object =
            *upload.packing->originalSource()->originalDestinationLease()->originalObject();
        const auto* id = upload.pending
            ? rhi::OriginalCommandStateTransaction::validateOrdinaryWholeUploadPending(
                  object, *impl_->retainedResourceStates, *upload.pending)
            : "RHI-ORDINARY-TEXTURE-UPLOAD-CONTENT-PENDING";
        if (id) {
            diagnostics = id;
            return false;
        }
    }
    if ((timeline.waitSemaphore && !timeline.waitSemaphore->nativeHandle())
        || (timeline.signalSemaphore && !timeline.signalSemaphore->nativeHandle())) {
        diagnostics = "RHI-VULKAN-TIMELINE-SYNC-PAYLOAD-MISSING";
        return false;
    }
    if ((timeline.waitSemaphore && !timeline.waitSemaphore->belongsTo(impl_->device))
        || (timeline.signalSemaphore && !timeline.signalSemaphore->belongsTo(impl_->device))) {
        diagnostics = "RHI-VULKAN-TIMELINE-SYNC-OWNER-MISMATCH";
        return false;
    }
    if (impl_->hasSwapchainFrameSync && impl_->swapchainFrameSyncState
        && impl_->swapchainFrameSyncState->renderSubmitted()) {
        diagnostics = "RHI-VULKAN-SWAPCHAIN-SYNC-ALREADY-SUBMITTED";
        return false;
    }
    if (const auto* id = impl_->device.commandDomain().ownerDiagnostic()) {
        diagnostics = id;
        return false;
    }
    if (!asyncSubmittedCommandRetirementHasCapacity(impl_->device, diagnostics)) {
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        for (const auto& query : impl_->recordedTimestampQueries) {
            if (!query.recorded)
                continue;
            if (!query.pool
                || !query.pool->markSubmitted(query.queryIndex,
                    diagnostics,
                    query.originalSlot ? impl_->retainedResourceStates.get() : nullptr)) {
                return false;
            }
        }
        impl_->submitted = true;
        if (acceptedThisAttempt)
            *acceptedThisAttempt = true;
        if (impl_->hasSwapchainFrameSync && impl_->swapchainFrameSyncState) {
            impl_->swapchainFrameSyncState->renderSubmitted_ = true;
            impl_->swapchainFrameSyncState->submittedCommand_ = shared_from_this();
        }
        if (!retainSubmittedCommandForAsyncRetirement(
                impl_->device, shared_from_this(), diagnostics)) {
            return false;
        }
        if (impl_->stats) {
            ++impl_->stats->nativeQueueSubmitCount;
        }
        return true;
    }
    auto* createFence = vulkanNativeCommandsFunctionFrom<PFN_vkCreateFence>(
        impl_->device.getDeviceProcAddr("vkCreateFence"));
    auto* queueSubmit = vulkanNativeCommandsFunctionFrom<PFN_vkQueueSubmit>(
        impl_->device.getDeviceProcAddr("vkQueueSubmit"));
    if (!createFence || !queueSubmit) {
        diagnostics = "Vulkan RHI native queue submit missing Vulkan entrypoints";
        return false;
    }
    const bool hasTimelineWait = bool(timeline.waitSemaphore);
    const bool hasTimelineSignal = bool(timeline.signalSemaphore);

    if (!impl_->submitFence
        && !acquireReusableFence(impl_->deviceOwner, impl_->submitFence, diagnostics)) {
        if (!diagnostics.empty())
            return false;
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        const auto fenceCreated =
            createFence(impl_->device.logicalDevice(), &fenceInfo, nullptr, &impl_->submitFence);
        if (fenceCreated != VK_SUCCESS) {
            diagnostics = vulkanNativeCommandsVkFailure("vkCreateFence", fenceCreated);
            return false;
        }
    }

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    std::array<VkCommandBuffer, 2> commandBuffers{};
    std::uint32_t commandBufferCount = 0u;
    if (impl_->bindlessFaultPreamble) {
        commandBuffers[commandBufferCount++] = impl_->bindlessFaultPreamble;
    }
    commandBuffers[commandBufferCount++] = impl_->commandBuffer;
    submitInfo.commandBufferCount = commandBufferCount;
    submitInfo.pCommandBuffers = commandBuffers.data();
    std::array<VkSemaphore, 2> waitSemaphores{};
    std::array<VkPipelineStageFlags, 2> waitStages{};
    std::array<VkSemaphore, 2> signalSemaphores{};
    std::array<std::uint64_t, 2> waitValues{};
    std::array<std::uint64_t, 2> signalValues{};
    std::uint32_t waitCount = 0u;
    std::uint32_t signalCount = 0u;
    if (hasTimelineWait) {
        waitSemaphores[waitCount] = timeline.waitSemaphore->nativeHandle();
        waitStages[waitCount] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        waitValues[waitCount++] = timeline.waitValue;
    }
    if (impl_->hasSwapchainFrameSync) {
        waitSemaphores[waitCount] = impl_->waitSemaphore;
        waitStages[waitCount++] = impl_->waitStageMask;
    }
    if (hasTimelineSignal) {
        signalSemaphores[signalCount] = timeline.signalSemaphore->nativeHandle();
        signalValues[signalCount++] = timeline.signalValue;
    }
    if (impl_->hasSwapchainFrameSync) {
        signalSemaphores[signalCount++] = impl_->signalSemaphore;
    }
    submitInfo.waitSemaphoreCount = waitCount;
    submitInfo.pWaitSemaphores = waitCount ? waitSemaphores.data() : nullptr;
    submitInfo.pWaitDstStageMask = waitCount ? waitStages.data() : nullptr;
    submitInfo.signalSemaphoreCount = signalCount;
    submitInfo.pSignalSemaphores = signalCount ? signalSemaphores.data() : nullptr;
    VkTimelineSemaphoreSubmitInfo timelineInfo{};
    if (hasTimelineWait || hasTimelineSignal) {
        timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        timelineInfo.waitSemaphoreValueCount = waitCount;
        timelineInfo.pWaitSemaphoreValues = waitValues.data();
        timelineInfo.signalSemaphoreValueCount = signalCount;
        timelineInfo.pSignalSemaphoreValues = signalValues.data();
        submitInfo.pNext = &timelineInfo;
    }
    std::size_t submittedQueryCount = 0u;
    const auto cancelUninvokedQueries = [&]() {
        std::size_t remaining = submittedQueryCount;
        for (const auto& query : impl_->recordedTimestampQueries) {
            if (!query.recorded)
                continue;
            if (!remaining)
                break;
            --remaining;
            if (query.pool)
                (void)query.pool->rollbackSubmitted(query.queryIndex,
                    diagnostics,
                    query.originalSlot ? impl_->retainedResourceStates.get() : nullptr);
        }
    };
    for (const auto& query : impl_->recordedTimestampQueries) {
        if (!query.recorded)
            continue;
        if (!query.pool
            || !query.pool->markSubmitted(query.queryIndex,
                diagnostics,
                query.originalSlot ? impl_->retainedResourceStates.get() : nullptr)) {
            cancelUninvokedQueries();
            return false;
        }
        ++submittedQueryCount;
    }
    if (impl_->originalBindlessCustody
        && !impl_->originalBindlessCustody->beforeSubmit(*this, diagnostics)) {
        cancelUninvokedQueries();
        return false;
    }
    // Every native command needs its existing physical retirement slot before
    // invocation. Ordinary resource owners have the same lifetime obligation
    // as explicit custody, queries and timelines, including an unknown result.
    auto* retirementSlot =
        retainSubmittedCommandForAsyncRetirement(impl_->device, shared_from_this(), diagnostics);
    if (!retirementSlot) {
        cancelUninvokedQueries();
        return false;
    }
    if (impl_->originalBindlessCustody) {
        if (const auto* id = impl_->originalBindlessCustody->maySubmit()) {
            diagnostics = id;
            retirementSlot->reset();
            cancelUninvokedQueries();
            return false;
        }
    }
    if (impl_->recordingRetention)
        if (const auto* id = impl_->recordingRetention->prepareIndexContentSubmission()) {
            diagnostics = id;
            retirementSlot->reset();
            cancelUninvokedQueries();
            return false;
        }
    impl_->submittedTimeline = timeline;
    if (impl_->recordingRetention)
        (void)impl_->recordingRetention->markSubmitted();
    const auto submitted = timeVulkanQueueCall("submit", impl_->frameSerial, [&] {
        ARP_CPU_TRACE("vk.call.vkQueueSubmit");
        return queueSubmit(impl_->device.graphicsQueue(), 1, &submitInfo, impl_->submitFence);
    });
    impl_->device.captureOriginalDeviceLoss(submitted);
    if (submitted != VK_SUCCESS) {
        impl_->submitted = true;
        impl_->originalSubmissionUnproven = true;
        if (impl_->originalBindlessCustody)
            impl_->originalBindlessCustody->submissionUnproven(*this);
        if (impl_->internalProfiling)
            impl_->internalTimingFailure = "RHI-COMMAND-PROFILING-SUBMISSION-UNPROVEN";
        for (const auto& query : impl_->recordedTimestampQueries) {
            if (query.recorded && query.pool) {
                if (query.originalSlot)
                    (void)query.pool->markSubmissionUnproven(
                        query.queryIndex, impl_->retainedResourceStates.get());
                else
                    (void)query.pool->markSubmissionUnproven(query.queryIndex);
            }
        }
        if (impl_->retainedResourceStates)
            (void)impl_->retainedResourceStates->invalidate();
        if (impl_->originalBindlessCustody)
            diagnostics = submitted == VK_ERROR_DEVICE_LOST
                ? "RHI-VULKAN-ROOT-FENCE-SUBMIT-DEVICE-LOST"
                : "RHI-VULKAN-ROOT-FENCE-SUBMIT-UNPROVEN";
        else if (impl_->recordingRetention)
            diagnostics = submitted == VK_ERROR_DEVICE_LOST
                ? "RHI-VULKAN-RETENTION-SUBMIT-DEVICE-LOST"
                : "RHI-VULKAN-RETENTION-SUBMIT-UNPROVEN";
        else if (impl_->recordingStorage && impl_->recordingStorage->originalProgram)
            diagnostics = submitted == VK_ERROR_DEVICE_LOST
                ? "RHI-VULKAN-ORIGINAL-STREAM-SUBMIT-DEVICE-LOST"
                : "RHI-VULKAN-ORIGINAL-STREAM-SUBMIT-UNPROVEN";
        else if (hasTimelineWait || hasTimelineSignal)
            diagnostics = submitted == VK_ERROR_DEVICE_LOST
                ? "RHI-VULKAN-TIMELINE-SUBMIT-DEVICE-LOST"
                : "RHI-VULKAN-TIMELINE-SUBMIT-UNPROVEN";
        else if (impl_->hasRecordedTimestampQueries())
            diagnostics = submitted == VK_ERROR_DEVICE_LOST ? "RHI-VULKAN-QUERY-SUBMIT-DEVICE-LOST"
                                                            : "RHI-VULKAN-QUERY-SUBMIT-UNPROVEN";
        else
            diagnostics = vulkanNativeCommandsVkFailure("vkQueueSubmit", submitted);
        return false;
    }
    impl_->submitted = true;
    if (impl_->retainedResourceStates && impl_->ordinaryTextureUploads.empty()
        && !hasOrdinaryAttachments())
        impl_->retainedResourceStates->commit();
    if (acceptedThisAttempt)
        *acceptedThisAttempt = true;
    if (impl_->hasSwapchainFrameSync && impl_->swapchainFrameSyncState) {
        impl_->swapchainFrameSyncState->renderSubmitted_ = true;
        impl_->swapchainFrameSyncState->submittedCommand_ = shared_from_this();
    }
    if (impl_->stats) {
        ++impl_->stats->nativeQueueSubmitCount;
        if (impl_->hasSwapchainFrameSync) {
            ++impl_->stats->nativeSwapchainSubmitWaitCount;
            ++impl_->stats->nativeSwapchainSubmitSignalCount;
        }
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::prepareInternalProfiling(core::pmr::String& diagnostic)
{
    if (!impl_ || !impl_->recordingStorage || !impl_->recordingStorage->originalQueries
        || !impl_->recordingStorage->originalQueries->internalProfilingRequested)
        return true;
    const auto& budget = *impl_->recordingStorage->originalQueries->profilingBudget;
    const auto facts = impl_->device.originalQueryCreationFacts();
    const auto decision = rhi::CommandProfilingContract::lower(
        rhi::Backend::Vulkan, budget, facts.vulkanTimestamp, facts.vulkanRuntimeDiagnostic);
    if (!decision.executable()) {
        diagnostic = decision.diagnostic;
        return false;
    }
    impl_->internalProfiling = decision;
    // Publication storage was constructed with this runtime before preparation.
    const auto create = vulkanNativeCommandsFunctionFrom<PFN_vkCreateQueryPool>(
        impl_->device.getDeviceProcAddr("vkCreateQueryPool"));
    if (!create) {
        diagnostic = "RHI-VULKAN-TIMESTAMP-ENTRYPOINTS";
        return false;
    }
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = rhi::CommandProfilingContract::timestampWrites;
    const auto result =
        create(impl_->device.logicalDevice(), &info, nullptr, &impl_->timestampQueryPool);
    impl_->device.captureOriginalDeviceLoss(result);
    if (result != VK_SUCCESS || !impl_->timestampQueryPool) {
        diagnostic = result == VK_ERROR_DEVICE_LOST ? "RHI-COMMAND-PROFILING-CREATE-DEVICE-LOST"
                                                    : "RHI-COMMAND-PROFILING-CREATE-FAILED";
        return false;
    }
    if (const auto* id = impl_->device.timestampQueryDiagnostic()) {
        diagnostic = id;
        return false;
    }
    const auto reset = vulkanNativeCommandsFunctionFrom<PFN_vkResetQueryPool>(
        impl_->device.getDeviceProcAddr("vkResetQueryPool"));
    if (!reset) {
        diagnostic = "RHI-VULKAN-TIMESTAMP-ENTRYPOINTS";
        return false;
    }
    reset(impl_->device.logicalDevice(),
        impl_->timestampQueryPool,
        0u,
        rhi::CommandProfilingContract::timestampWrites);
    impl_->timestampPeriodNs = static_cast<float>(decision.timestampPeriodNanoseconds);
    return true;
}

std::shared_ptr<VulkanRhiNativeCommandPayload> createVulkanRhiNativeCommandPayload(
    const VulkanRhiNativeResourceAllocator& nativeResources,
    std::pmr::string& diagnostics,
    const rhi::CommandEncoderDesc& retention,
    const VulkanRhiRecordingStorageLimits* storage)
{
    ARP_CPU_TRACE("vk.encoder.create");
    if (storage) {
        if (const auto* id = storage->diagnostic()) {
            diagnostics = id;
            return {};
        }
    }
    if ((retention.maxResourceOwners || retention.maxDescriptorStorageBytes) && storage) {
        diagnostics = retention.maxResourceOwners ? "RHI-RECORDING-RESOURCE-OWNER-PROFILE"
                                                  : "RHI-RECORDING-DESCRIPTOR-STORAGE-PROFILE";
        return {};
    }
    if (const auto* id =
            rhi::semantics::CommandRetentionBudgetLowering::ordinaryReservationDiagnostic(
                retention, rhi::Backend::Vulkan)) {
        diagnostics = id;
        return {};
    }
    if (retention.retentionBudget) {
        const auto decision = rhi::semantics::CommandRetentionBudgetLowering::plan(
            *retention.retentionBudget, rhi::CommandRetentionCapabilities{});
        if (!decision.success) {
            diagnostics = decision.diagnosticId;
            return {};
        }
    }
    if (!nativeResources.connected() || !nativeResources.runtime()) {
        diagnostics = "Vulkan RHI native command buffer requires a native device";
        return {};
    }
    auto runtime = nativeResources.runtime();
    const auto& device = *runtime;
    if (const auto* id = runtime->commandDomain().bindOwner()) {
        diagnostics = id;
        return {};
    }
    if (retention.maxResourceOwners && device.syntheticRuntime()) {
        diagnostics = "RHI-VULKAN-RESOURCE-OWNER-NATIVE-RUNTIME";
        return {};
    }
    if (storage && device.syntheticRuntime()) {
        diagnostics = "RHI-VULKAN-COLD-RECORDING-SYNTHETIC-RUNTIME";
        return {};
    }
    // Reserve indexed ownership before creating any Vulkan object. Allocation
    // failure cannot leak a pool and can never trigger a recording-time growth.
    std::shared_ptr<VulkanRhiNativeCommandPayload> payload;
    std::optional<core::CpuMemoryQuotaScope> queryScope;
    try {
        ARP_CPU_TRACE("vk.encoder.reserve_metadata");
        core::UniquePtr<rhi::common::CommandRetentionStorage> queryRetention;
        if (retention.maxIndexContentObservations || retention.maxIndexContentMetadataBytes) {
            if (storage) {
                diagnostics = "RHI-INDEX-CONTENT-RETENTION-PROFILE";
                return {};
            }
            const char* id = nullptr;
            queryRetention =
                rhi::common::CommandRetentionStorage::prepareIndexContents(retention, id);
            if (!queryRetention) {
                diagnostics = id;
                return {};
            }
        }
        if (storage && storage->originalQueries) {
            const auto lowering =
                rhi::OriginalQueryRecordingStorageContract::lowering(rhi::Backend::Vulkan);
            if (!lowering.nativeStorageImplemented) {
                diagnostics = lowering.diagnostic;
                return {};
            }
            const auto& query = *storage->originalQueries;
            // Revalidate genuine native owners before the first reservation or
            // command-pool creation. A Source cannot substitute an equal pool.
            const auto& sources =
                query.inputs->originalScalars()->originalUsage()->originalSources()->sources();
            for (const auto& source : sources) {
                const auto* original =
                    std::get_if<std::shared_ptr<const rhi::OriginalCommandQueryPoolSource>>(
                        &source);
                if (!original)
                    continue;
                const auto pool = std::dynamic_pointer_cast<const VulkanRhiQueryPool>(
                    (*original)->originalPool());
                if (const auto* id = VulkanRhiQueryPool::validateOriginal(pool, device)) {
                    diagnostics = id;
                    return {};
                }
            }
            queryScope.emplace(query.recordingQuota);
            const char* id = nullptr;
            queryRetention = rhi::common::CommandRetentionStorage::prepare(
                query.budget, query.recordingQuota, id);
            if (!queryRetention) {
                diagnostics = id;
                return {};
            }
        }
        payload = core::makeShared<VulkanRhiNativeCommandPayload>(
            core::makeUnique<VulkanRhiNativeCommandPayload::Impl>(runtime,
                nativeResources.allocator(),
                nativeResources.sharedStats(),
                VK_NULL_HANDLE,
                VK_NULL_HANDLE,
                retention,
                storage));
        payload->impl_->recordingRetention = std::move(queryRetention);
        if (storage && storage->originalQueries) {
            const auto& inputs = *storage->originalQueries->inputs;
            const auto& sources =
                inputs.originalScalars()->originalUsage()->originalSources()->sources();
            for (const auto& descriptor : inputs.descriptors()) {
                const auto* binding =
                    std::get_if<rhi::OriginalCommandQueryBinding>(&descriptor.arguments);
                if (!binding)
                    continue;
                const auto& source =
                    std::get<std::shared_ptr<const rhi::OriginalCommandQueryPoolSource>>(
                        sources[binding->sourceIndex]);
                const auto* pool = asVulkanRhiQueryPool(*source->originalPool());
                const auto index =
                    binding->original.scalar().get<rhi::CommandScalarArguments::Query>()->index;
                const auto observation = pool->payload()->observeSlot(index);
                if (!observation) {
                    diagnostics = "RHI-VULKAN-QUERY-SLOT-OBSERVATION";
                    return {};
                }
                if (const auto* id = pool->payload()->preflightRecord(*observation)) {
                    diagnostics = id;
                    return {};
                }
                // Existing cold-reserved record storage; no second owner graph
                // or command stream. This observation has recorded no GPU work.
                payload->impl_->recordedTimestampQueries.push_back(
                    {pool->payload(), index, *observation, false, descriptor.commandIndex});
            }
            if (const auto* id = payload->originalQuerySlotDiagnostic()) {
                diagnostics = id;
                return {};
            }
        }
    } catch (const std::bad_alloc&) {
        diagnostics = storage ? "RHI-VULKAN-COLD-RECORDING-STORAGE-ALLOCATION"
                              : "RHI-VULKAN-BINDLESS-RETENTION-ALLOCATION-FAILED";
        return {};
    } catch (const std::length_error&) {
        diagnostics = storage ? "RHI-VULKAN-COLD-RECORDING-STORAGE-ALLOCATION"
                              : "RHI-VULKAN-BINDLESS-RETENTION-ALLOCATION-FAILED";
        return {};
    }
    auto* impl = payload->impl_.get();
    if (device.syntheticRuntime()) {
        if (auto stats = nativeResources.sharedStats()) {
            ++stats->nativeCommandPoolCreateCount;
            ++stats->nativeCommandBufferAllocateCount;
            ++stats->nativeCommandBufferBeginCount;
        }
        impl->recording = true;
        return payload;
    }
    if (!payload->prepareInternalProfiling(diagnostics))
        return {};
    auto* createCommandPool = vulkanNativeCommandsFunctionFrom<PFN_vkCreateCommandPool>(
        device.getDeviceProcAddr("vkCreateCommandPool"));
    auto* destroyCommandPool = vulkanNativeCommandsFunctionFrom<PFN_vkDestroyCommandPool>(
        device.getDeviceProcAddr("vkDestroyCommandPool"));
    auto* allocateCommandBuffers = vulkanNativeCommandsFunctionFrom<PFN_vkAllocateCommandBuffers>(
        device.getDeviceProcAddr("vkAllocateCommandBuffers"));
    auto* beginCommandBuffer = vulkanNativeCommandsFunctionFrom<PFN_vkBeginCommandBuffer>(
        device.getDeviceProcAddr("vkBeginCommandBuffer"));
    if (!createCommandPool || !destroyCommandPool || !allocateCommandBuffers
        || !beginCommandBuffer) {
        diagnostics = "Vulkan RHI native command buffer missing Vulkan entrypoints";
        return {};
    }

    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    const bool reused = acquireReusableCommandResources(
        runtime, device.graphicsQueueFamilyIndex(), commandPool, commandBuffer, diagnostics);
    if (!reused && !diagnostics.empty())
        return {};
    if (!reused) {
        ARP_CPU_TRACE("vk.encoder.allocate");
        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = device.graphicsQueueFamilyIndex();
        const auto poolCreated =
            createCommandPool(device.logicalDevice(), &poolInfo, nullptr, &commandPool);
        if (poolCreated != VK_SUCCESS) {
            diagnostics = vulkanNativeCommandsVkFailure("vkCreateCommandPool", poolCreated);
            return {};
        }
        if (auto stats = nativeResources.sharedStats()) {
            ++stats->nativeCommandPoolCreateCount;
        }

        VkCommandBufferAllocateInfo allocateInfo{};
        allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocateInfo.commandPool = commandPool;
        allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocateInfo.commandBufferCount = 1;
        const auto allocated =
            allocateCommandBuffers(device.logicalDevice(), &allocateInfo, &commandBuffer);
        if (allocated != VK_SUCCESS) {
            destroyCommandPool(device.logicalDevice(), commandPool, nullptr);
            diagnostics = vulkanNativeCommandsVkFailure("vkAllocateCommandBuffers", allocated);
            return {};
        }
        if (auto stats = nativeResources.sharedStats()) {
            ++stats->nativeCommandBufferAllocateCount;
        }
    }

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    const auto began = [&] {
        ARP_CPU_TRACE("vk.call.vkBeginCommandBuffer");
        return beginCommandBuffer(commandBuffer, &beginInfo);
    }();
    if (began != VK_SUCCESS) {
        destroyReusableCommandResources(device,
            {
                commandPool,
                commandBuffer,
                device.graphicsQueueFamilyIndex(),
            });
        diagnostics = vulkanNativeCommandsVkFailure("vkBeginCommandBuffer", began);
        return {};
    }
    if (auto stats = nativeResources.sharedStats()) {
        ++stats->nativeCommandBufferBeginCount;
    }

    impl->commandPool = commandPool;
    impl->commandBuffer = commandBuffer;
    impl->recording = true;
    if (impl->internalProfiling) {
        if (const auto* id = device.timestampQueryDiagnostic()) {
            diagnostics = id;
            return {};
        }
        const auto write = vulkanNativeCommandsFunctionFrom<PFN_vkCmdWriteTimestamp>(
            device.getDeviceProcAddr("vkCmdWriteTimestamp"));
        if (!write) {
            diagnostics = "RHI-VULKAN-TIMESTAMP-ENTRYPOINTS";
            return {};
        }
        write(commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, impl->timestampQueryPool, 0u);
    }
    auto* createQueryPool = vulkanNativeCommandsFunctionFrom<PFN_vkCreateQueryPool>(
        device.getDeviceProcAddr("vkCreateQueryPool"));
    auto* resetQueryPool = vulkanNativeCommandsFunctionFrom<PFN_vkCmdResetQueryPool>(
        device.getDeviceProcAddr("vkCmdResetQueryPool"));
    auto* writeTimestamp = vulkanNativeCommandsFunctionFrom<PFN_vkCmdWriteTimestamp>(
        device.getDeviceProcAddr("vkCmdWriteTimestamp"));
    // Explicit recording-storage admission never inherits legacy profiling.
    // prepareInternalProfiling is its sole budgeted creation path; original
    // Program storage must not add an unbudgeted two-timestamp interval.
    if (!storage && createQueryPool && resetQueryPool && writeTimestamp) {
        VkQueryPoolCreateInfo queryInfo{};
        queryInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
        queryInfo.queryCount = 2u;
        if (createQueryPool(device.logicalDevice(), &queryInfo, nullptr, &impl->timestampQueryPool)
            == VK_SUCCESS) {
            impl->timestampPeriodNs = device.nativeLimits().timestampPeriod;
            resetQueryPool(commandBuffer, impl->timestampQueryPool, 0u, 2u);
            writeTimestamp(
                commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, impl->timestampQueryPool, 0u);
        }
    }
    return payload;
}

bool recordVulkanRhiNativeCommand(
    const std::shared_ptr<VulkanRhiNativeCommandPayload>& nativePayload,
    std::pmr::string& diagnostics)
{
    if (!nativePayload) {
        diagnostics = "RHI-VULKAN-NATIVE-COMMAND-PAYLOAD-MISSING";
        return false;
    }
    return nativePayload->record(diagnostics);
}

rhi::GpuTimingSample latestVulkanRhiGpuTimingSample(const VulkanRhiRuntime& runtime)
{
    rhi::GpuTimingSample result;
    auto& timing = runtime.commandDomain().timing;
    const auto sequence = timing.sequence.load(std::memory_order_acquire);
    if (!(sequence & 1u)) {
        result.completedFrameSerial = timing.frameSerial.load(std::memory_order_relaxed);
        result.availability = timing.availability.load(std::memory_order_relaxed);
        result.diagnostic = timing.diagnostic.load(std::memory_order_relaxed);
        result.scopeCount = timing.scopeCount.load(std::memory_order_relaxed);
        if (result.scopeCount <= rhi::GpuTimingSample::kMaxScopes) {
            for (std::uint32_t i = 0u; i < result.scopeCount; ++i) {
                result.scopes[i].scopeId = timing.scopeIds[i].load(std::memory_order_relaxed);
                result.scopes[i].elapsedMs =
                    timing.scopeMilliseconds[i].load(std::memory_order_relaxed);
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            if (sequence == timing.sequence.load(std::memory_order_relaxed)
                && result.completedFrameSerial)
                return result;
        }
    }
    result = {};
    result.availability = rhi::GpuTimingAvailability::Pending;
    result.diagnostic = "RHI-VULKAN-TIMING-PUBLICATION-PENDING";
    return result;
}

} // namespace arp::rhi_vulkan

// Vulkan native graphics commands
namespace arp::rhi_vulkan {

namespace {

template <typename Fn> Fn vulkanNativeGraphicsCommandsFunctionFrom(PFN_vkVoidFunction value)
{
    Fn result = nullptr;
    static_assert(sizeof(result) == sizeof(value), "unexpected Vulkan function pointer size");
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

std::pmr::string vulkanNativeGraphicsCommandsVkFailure(const char* operation, VkResult result)
{
    std::ostringstream message;
    message << operation << " failed: " << static_cast<int>(result);
    return arp::core::toPmrString(message.str());
}

VkShaderStageFlags shaderStagesFor(rhi::ShaderStage stages)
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

VkIndexType indexTypeFor(rhi::IndexFormat format)
{
    switch (format) {
    case rhi::IndexFormat::Uint16:
        return VK_INDEX_TYPE_UINT16;
    case rhi::IndexFormat::Uint32:
        return VK_INDEX_TYPE_UINT32;
    }
    return VK_INDEX_TYPE_UINT32;
}

VkImageAspectFlags depthStencilAspectMaskFor(VkFormat format)
{
    if (format == VK_FORMAT_D24_UNORM_S8_UINT) {
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    return VK_IMAGE_ASPECT_DEPTH_BIT;
}

bool adoptSwapchainFrameSync(VulkanRhiNativeCommandPayload::Impl& impl,
    const VulkanRhiNativeResourcePayload& colorTarget,
    std::pmr::string& diagnostics)
{
    if (!colorTarget.backendVulkanSwapchainFrameSyncAvailable()) {
        return true;
    }

    const auto waitSemaphore = colorTarget.backendVulkanAcquireSemaphore();
    const auto signalSemaphore = colorTarget.backendVulkanRenderFinishedSemaphore();
    if (!waitSemaphore || !signalSemaphore) {
        diagnostics =
            "Vulkan RHI swapchain frame sync requires acquire and render-finished semaphores";
        return false;
    }
    if (impl.hasSwapchainFrameSync
        && (impl.waitSemaphore != waitSemaphore || impl.signalSemaphore != signalSemaphore)) {
        diagnostics = "Vulkan RHI command buffer cannot mix multiple swapchain frame sync payloads";
        return false;
    }

    impl.hasSwapchainFrameSync = true;
    impl.waitSemaphore = waitSemaphore;
    impl.signalSemaphore = signalSemaphore;
    impl.swapchainFrameSyncState = colorTarget.backendVulkanSwapchainFrameSyncState();
    if (impl.swapchainFrameSyncState && impl.swapchainFrameSyncState->deferredAcquire())
        impl.waitStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    impl.frameSerial = std::max(impl.frameSerial, colorTarget.backendVulkanSwapchainFrameSerial());
    return true;
}

bool framebufferKey(const VulkanRhiNativeCommandPayload::Impl& impl,
    const std::pmr::vector<std::shared_ptr<VulkanRhiNativeResourcePayload>>& colors,
    const VulkanRhiNativeResourcePayload* depth,
    rhi::Extent3D extent,
    VulkanRhiFramebufferKey& key)
{
    key.count = static_cast<std::uint32_t>(colors.size()) + (depth ? 1u : 0u);
    key.width = extent.width;
    key.height = extent.height;
    if (key.count > key.attachments.size())
        return false;
    const auto project = [](const auto& owner, auto& output, bool depthAttachment) {
        if (!owner)
            return false;
        output.owner = owner->backendVulkanImageStorageIdentity();
        const std::weak_ptr<void> empty;
        if (!output.owner.owner_before(empty) && !empty.owner_before(output.owner)) {
            output.owner = owner;
            output.object = owner.get();
        }
        if (output.owner.expired())
            return false;
        output.image = owner->backendVulkanImageHandle();
        output.format = owner->backendVulkanImageFormat();
        output.range = {
            depthAttachment ? depthStencilAspectMaskFor(output.format) : VK_IMAGE_ASPECT_COLOR_BIT,
            0u,
            1u,
            0u,
            1u};
        return true;
    };
    for (std::size_t i = 0u; i < colors.size(); ++i)
        if (!project(colors[i], key.attachments[i], false))
            return false;
    if (depth) {
        // The existing raw depth borrow is authenticated by its already
        // retained owner. Ambiguous ownership stays on the uncached path.
        const auto found = impl.findUniqueResourceOwner(depth);
        if (found == VulkanRhiNativeCommandPayload::Impl::noResourceOwner
            || !project(impl.retainedResources[found], key.attachments[colors.size()], true))
            return false;
    }
    return true;
}

bool reuseFramebuffer(VulkanRhiNativeCommandPayload::Impl& impl,
    const VulkanRhiFramebufferKey& key,
    VulkanRhiNativeRenderPassResources& resources)
{
    VulkanRhiNativeRenderPassResources reused;
    if (!impl.device.commandDomain().framebufferCache.acquire(key, resources.renderPass, reused))
        return false;
    // The bundle owns its pass lease. Release this lookup's additional lease.
    destroyVulkanRhiNativeRenderPassResources(impl.device, resources);
    resources = std::move(reused);
    return true;
}

} // namespace

void destroyVulkanRhiNativeRenderPassResources(
    const VulkanRhiRuntime& device, VulkanRhiNativeRenderPassResources& resources)
{
    auto* destroyFramebuffer = vulkanNativeGraphicsCommandsFunctionFrom<PFN_vkDestroyFramebuffer>(
        device.getDeviceProcAddr("vkDestroyFramebuffer"));
    auto* destroyImageView = vulkanNativeGraphicsCommandsFunctionFrom<PFN_vkDestroyImageView>(
        device.getDeviceProcAddr("vkDestroyImageView"));
    auto* destroyRenderPass = vulkanNativeGraphicsCommandsFunctionFrom<PFN_vkDestroyRenderPass>(
        device.getDeviceProcAddr("vkDestroyRenderPass"));
    if (resources.framebufferCacheSlot != VulkanRhiRenderPassCache::uncached) {
        if (!device.commandDomain().framebufferCache.release(
                resources.framebufferCacheSlot, resources.framebuffer, [&](auto& retired) {
                    (void)destroyVulkanRhiUncachedRenderPassResources(device.logicalDevice(),
                        destroyFramebuffer,
                        destroyImageView,
                        destroyRenderPass,
                        device.commandDomain().renderPassCache,
                        retired);
                }))
            rhi::fatalInvariant("RHI-VULKAN-FRAMEBUFFER-CACHE-LEASE");
        resources = {};
        return;
    }
    if (!destroyVulkanRhiUncachedRenderPassResources(device.logicalDevice(),
            destroyFramebuffer,
            destroyImageView,
            destroyRenderPass,
            device.commandDomain().renderPassCache,
            resources))
        rhi::fatalInvariant("RHI-VULKAN-RENDER-PASS-CACHE-LEASE");
}

bool VulkanRhiNativeCommandPayload::recordRenderPassBegin(const rhi::RenderPassDesc& desc,
    const std::pmr::vector<std::shared_ptr<VulkanRhiNativeResourcePayload>>& colorTargets,
    const VulkanRhiNativeResourcePayload* depthTarget,
    std::pmr::string& diagnostics,
    bool secondaryContents)
{
    const auto operations = rhi::semantics::validateRenderPassAttachmentOperations(desc);
    if (!operations.success) {
        diagnostics = operations.diagnostics;
        return false;
    }
    if (!impl_ || !impl_->recording) {
        diagnostics = "Vulkan RHI native command buffer is not recording";
        return false;
    }
    if (impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native render pass is already active";
        return false;
    }
    if (secondaryContents
        && (!desc.subpasses.empty() || desc.layeredRendering || impl_->device.syntheticRuntime()
            || impl_->recordingStorage || impl_->sectionEpoch == UINT64_MAX)) {
        diagnostics = "RHI-VULKAN-GRAPHICS-SECTIONS-PASS-UNSUPPORTED";
        return false;
    }
    impl_->secondaryContents = secondaryContents;
    if (secondaryContents)
        ++impl_->sectionEpoch;
    const bool depthOnlyRenderPass =
        desc.colorAttachments.empty() && desc.hasDepthStencilAttachment;
    if (desc.colorAttachments.empty() && !depthOnlyRenderPass) {
        diagnostics = "Vulkan RHI native render pass requires color or depth attachment";
        return false;
    }
    if (!depthOnlyRenderPass && colorTargets.size() != desc.colorAttachments.size()) {
        diagnostics = "Vulkan RHI native render pass requires a tracked color target";
        return false;
    }
    if (depthOnlyRenderPass && !depthTarget) {
        diagnostics = "Vulkan RHI native depth-only render pass requires a tracked depth target";
        return false;
    }
    for (const auto& colorTarget : colorTargets) {
        if (colorTarget && colorTarget->backendVulkanOriginalContentExclusive()) {
            diagnostics = "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE";
            return false;
        }
        if (colorTarget && !adoptSwapchainFrameSync(*impl_, *colorTarget, diagnostics))
            return false;
    }
    if (depthTarget && depthTarget->backendVulkanOriginalContentExclusive()) {
        diagnostics = "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        impl_->activeRenderPass.renderPass = syntheticHandle<VkRenderPass>(1u);
        impl_->activeRenderPass.framebuffer = syntheticHandle<VkFramebuffer>(1u);
        impl_->activeRenderPass.imageViews[0] = syntheticHandle<VkImageView>(1u);
        if (!depthOnlyRenderPass && desc.hasDepthStencilAttachment) {
            impl_->activeRenderPass.imageViews[1] = syntheticHandle<VkImageView>(2u);
        }
        impl_->activeRenderPass.imageViewCount =
            depthOnlyRenderPass ? 1u : (desc.hasDepthStencilAttachment ? 2u : 1u);
        impl_->activeRenderPass.subpassCount =
            desc.subpasses.empty() ? 1u : static_cast<std::uint32_t>(desc.subpasses.size());
        impl_->activeRenderPass.currentSubpassIndex = 0;
        if (impl_->stats) {
            ++impl_->stats->nativeRenderPassCreateCount;
            impl_->stats->nativeRenderAttachmentViewCreateCount +=
                impl_->activeRenderPass.imageViewCount;
            ++impl_->stats->nativeFramebufferCreateCount;
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeRenderPassBeginRecordCount;
        }
        return true;
    }
    const auto* colorTarget = colorTargets.empty() ? nullptr : colorTargets.front().get();
    const auto image = colorTarget ? colorTarget->backendVulkanImageHandle() : VK_NULL_HANDLE;
    const auto format = colorTarget ? colorTarget->backendVulkanImageFormat() : VK_FORMAT_UNDEFINED;
    const auto colorExtent =
        colorTarget ? colorTarget->backendVulkanImageExtent() : rhi::Extent3D{};
    if (!depthOnlyRenderPass
        && (!image || format == VK_FORMAT_UNDEFINED || colorExtent.width == 0
            || colorExtent.height == 0)) {
        diagnostics = "Vulkan RHI native render pass requires a native color image";
        return false;
    }
    if (desc.hasDepthStencilAttachment && !depthTarget) {
        diagnostics = "Vulkan RHI native render pass requires a tracked depth target";
        return false;
    }
    const auto depthImage = depthTarget ? depthTarget->backendVulkanImageHandle() : VK_NULL_HANDLE;
    const auto depthFormat =
        depthTarget ? depthTarget->backendVulkanImageFormat() : VK_FORMAT_UNDEFINED;
    const auto depthExtent =
        depthTarget ? depthTarget->backendVulkanImageExtent() : rhi::Extent3D{};
    const auto extent = depthOnlyRenderPass ? depthExtent : colorExtent;
    if (desc.hasDepthStencilAttachment
        && (!depthImage || depthFormat == VK_FORMAT_UNDEFINED
            || (!depthOnlyRenderPass
                && (depthExtent.width != extent.width || depthExtent.height != extent.height)))) {
        diagnostics =
            "Vulkan RHI native render pass depth target is incompatible with color target";
        return false;
    }

    auto* createRenderPass = vulkanNativeGraphicsCommandsFunctionFrom<PFN_vkCreateRenderPass>(
        impl_->device.getDeviceProcAddr("vkCreateRenderPass"));
    auto* createImageView = vulkanNativeGraphicsCommandsFunctionFrom<PFN_vkCreateImageView>(
        impl_->device.getDeviceProcAddr("vkCreateImageView"));
    auto* createFramebuffer = vulkanNativeGraphicsCommandsFunctionFrom<PFN_vkCreateFramebuffer>(
        impl_->device.getDeviceProcAddr("vkCreateFramebuffer"));
    auto* cmdBeginRenderPass = impl_->device.commandDispatch().beginRenderPass;
    if (!createRenderPass || !createImageView || !createFramebuffer || !cmdBeginRenderPass) {
        diagnostics = "Vulkan RHI native render pass missing Vulkan entrypoints";
        return false;
    }

    // --- Multi-subpass path ---
    // When desc.subpasses is non-empty, build a VkRenderPass with one
    // VkSubpassDescription per entry, input attachment references, and
    // VkSubpassDependency entries (BY_REGION). This is the native lowering
    // target for FrameGraph SubpassGraph groups. The single-subpass path
    // below handles the legacy empty-subpasses case.
    if (!desc.subpasses.empty()) {
        // Attachment layout: color attachments first (indices 0..C-1), then
        // depth at index C (when present). This matches RenderPassDesc's
        // colorAttachments + depthStencilAttachment ordering and the
        // SubpassDesc index semantics (indices into colorAttachments; depth
        // is addressed via useDepthStencilAttachment / readDepthInputAttachment).
        const auto colorCount = static_cast<std::uint32_t>(desc.colorAttachments.size());
        const bool hasDepth = desc.hasDepthStencilAttachment;
        const std::uint32_t depthAttachmentIndex = colorCount; // depth slot
        const std::uint32_t totalAttachments = hasDepth ? colorCount + 1 : colorCount;
        const auto subpassCount = static_cast<std::uint32_t>(desc.subpasses.size());
        if (totalAttachments > VulkanRhiNativeRenderPassResources::kMaxImageViews) {
            diagnostics = "Vulkan RHI native multi-subpass render pass exceeds max attachments";
            return false;
        }
        if (colorCount == 0 && !hasDepth) {
            diagnostics = "Vulkan RHI native multi-subpass render pass requires attachments";
            return false;
        }
        // The per-subpass reference/description arrays below are sized
        // kMaxImageViews and indexed by subpass index. Subpass count is
        // independent of attachment count (a SubpassGraph can have many
        // subpasses over few attachments), so it must be bounds-checked
        // separately. AGENTS.md: deterministic diagnostic failure instead
        // of a silent out-of-bounds write.
        if (subpassCount > VulkanRhiNativeRenderPassResources::kMaxImageViews) {
            diagnostics = "Vulkan RHI native multi-subpass render pass exceeds max subpasses";
            return false;
        }
        std::array<VkAttachmentDescription, VulkanRhiNativeRenderPassResources::kMaxImageViews>
            attachments{};
        for (std::uint32_t i = 0; i < colorCount; ++i) {
            const auto& target = colorTargets[i];
            const auto targetFormat =
                target ? target->backendVulkanImageFormat() : VK_FORMAT_UNDEFINED;
            const auto targetExtent = target ? target->backendVulkanImageExtent() : rhi::Extent3D{};
            if (!target || !target->backendVulkanImageHandle()
                || targetFormat == VK_FORMAT_UNDEFINED || targetExtent.width != colorExtent.width
                || targetExtent.height != colorExtent.height) {
                diagnostics = "Vulkan RHI native MRT color targets are incompatible";
                return false;
            }
            attachments[i].format = targetFormat;
            attachments[i].samples = VK_SAMPLE_COUNT_1_BIT;
            attachments[i].loadOp = vulkanRhiAttachmentLoadOp(desc.colorAttachments[i].loadOp);
            attachments[i].storeOp = vulkanRhiAttachmentStoreOp(desc.colorAttachments[i].storeOp);
            attachments[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            // Render-pass attachment layouts lower the L2 ColorAttachment
            // state only.  Present is a separate, explicit FrameGraph exit
            // transition (ColorAttachment -> Present), shared by all RHI
            // backends; inferring it from a swapchain-native payload breaks
            // multi-pass composition on Vulkan.
            attachments[i].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            attachments[i].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        if (hasDepth) {
            attachments[depthAttachmentIndex].format = depthFormat;
            attachments[depthAttachmentIndex].samples = VK_SAMPLE_COUNT_1_BIT;
            attachments[depthAttachmentIndex].loadOp =
                vulkanRhiAttachmentLoadOp(desc.depthStencilAttachment.depthLoadOp);
            attachments[depthAttachmentIndex].storeOp =
                vulkanRhiAttachmentStoreOp(desc.depthStencilAttachment.depthStoreOp);
            attachments[depthAttachmentIndex].stencilLoadOp =
                vulkanRhiAttachmentLoadOp(desc.depthStencilAttachment.stencilLoadOp);
            attachments[depthAttachmentIndex].stencilStoreOp =
                vulkanRhiAttachmentStoreOp(desc.depthStencilAttachment.stencilStoreOp);
            attachments[depthAttachmentIndex].initialLayout =
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            attachments[depthAttachmentIndex].finalLayout =
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        }

        // Build per-subpass VkSubpassDescription with color, input, and depth
        // references. The reference vectors must outlive the
        // VkSubpassDescription array, so they are stored in persistent vectors.
        std::array<core::pmr::Vector<VkAttachmentReference>,
            VulkanRhiNativeRenderPassResources::kMaxImageViews>
            subpassColorRefs;
        std::array<core::pmr::Vector<VkAttachmentReference>,
            VulkanRhiNativeRenderPassResources::kMaxImageViews>
            subpassInputRefs;
        std::array<VkAttachmentReference, VulkanRhiNativeRenderPassResources::kMaxImageViews>
            subpassDepthRefs;
        std::array<VkSubpassDescription, VulkanRhiNativeRenderPassResources::kMaxImageViews>
            subpassesArr{};

        for (std::uint32_t sp = 0; sp < subpassCount; ++sp) {
            const auto& sd = desc.subpasses[sp];
            auto& colorRefs = subpassColorRefs[sp];
            auto& inputRefs = subpassInputRefs[sp];
            for (const auto ci : sd.colorAttachmentIndices) {
                if (ci >= colorCount) {
                    diagnostics =
                        "Vulkan RHI native multi-subpass color attachment index out of range";
                    return false;
                }
                VkAttachmentReference ref{};
                ref.attachment = ci;
                ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                colorRefs.push_back(ref);
            }
            for (const auto ii : sd.inputAttachmentIndices) {
                if (ii >= colorCount) {
                    diagnostics =
                        "Vulkan RHI native multi-subpass input attachment index out of range";
                    return false;
                }
                VkAttachmentReference ref{};
                ref.attachment = ii;
                // Input attachment read of a color attachment. Use
                // SHADER_READ_ONLY_OPTIMAL so the tile-local write from an
                // earlier subpass is visible as a read-only input.
                ref.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                inputRefs.push_back(ref);
            }
            subpassesArr[sp].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpassesArr[sp].colorAttachmentCount = static_cast<std::uint32_t>(colorRefs.size());
            subpassesArr[sp].pColorAttachments = colorRefs.empty() ? nullptr : colorRefs.data();
            subpassesArr[sp].inputAttachmentCount = static_cast<std::uint32_t>(inputRefs.size());
            subpassesArr[sp].pInputAttachments = inputRefs.empty() ? nullptr : inputRefs.data();
            if (sd.useDepthStencilAttachment && hasDepth) {
                subpassDepthRefs[sp].attachment = depthAttachmentIndex;
                subpassDepthRefs[sp].layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                subpassesArr[sp].pDepthStencilAttachment = &subpassDepthRefs[sp];
            }
            // Depth framebuffer fetch (readDepthInputAttachment) requires an
            // input attachment ref with DEPTH_STENCIL_READ_ONLY_OPTIMAL. This
            // is not yet implemented. AGENTS.md: deterministic diagnostic
            // failure instead of silently dropping the read (which would
            // produce a render pass that ignores the depth input, causing
            // silent mis-rendering). Prototype TODO: implement depth input
            // attachment ref + layout transition.
            if (sd.readDepthInputAttachment) {
                diagnostics = "Vulkan RHI native multi-subpass does not yet support depth input "
                              "attachment reads";
                return false;
            }
        }

        // Subpass dependencies from desc.subpassDependencies, with BY_REGION
        // flag and appropriate stage/access masks for tile-local data flow.
        core::pmr::Vector<VkSubpassDependency> deps;
        deps.reserve(desc.subpassDependencies.size());
        for (const auto& d : desc.subpassDependencies) {
            VkSubpassDependency dep{};
            dep.srcSubpass = d.srcSubpass;
            dep.dstSubpass = d.dstSubpass;
            dep.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
            // Conservative masks: src produces (color/depth write + early
            // fragment tests), dst consumes (fragment shader reads input
            // attachment / color/depth read-write).
            dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            dep.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
            dep.srcAccessMask =
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            dep.dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT
                | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            deps.push_back(dep);
        }

        VkRenderPassCreateInfo renderPassInfo{};
        renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        renderPassInfo.attachmentCount = totalAttachments;
        renderPassInfo.pAttachments = attachments.data();
        renderPassInfo.subpassCount = subpassCount;
        renderPassInfo.pSubpasses = subpassesArr.data();
        renderPassInfo.dependencyCount = static_cast<std::uint32_t>(deps.size());
        renderPassInfo.pDependencies = deps.empty() ? nullptr : deps.data();

        VulkanRhiNativeRenderPassResources resources;
        resources.subpassCount = subpassCount;
        resources.currentSubpassIndex = 0;
        const auto destroyRenderPass =
            vulkanNativeGraphicsCommandsFunctionFrom<PFN_vkDestroyRenderPass>(
                impl_->device.getDeviceProcAddr("vkDestroyRenderPass"));
        bool renderPassNew = false;
        const auto renderPassCreated =
            impl_->device.commandDomain().renderPassCache.acquire(impl_->device.logicalDevice(),
                createRenderPass,
                destroyRenderPass,
                renderPassInfo,
                resources.renderPass,
                resources.renderPassCacheSlot,
                renderPassNew);
        if (renderPassCreated != VK_SUCCESS) {
            diagnostics =
                vulkanNativeGraphicsCommandsVkFailure("vkCreateRenderPass", renderPassCreated);
            return false;
        }
        if (impl_->stats && renderPassNew)
            ++impl_->stats->nativeRenderPassCreateCount;

        VulkanRhiFramebufferKey cacheKey;
        const bool cacheable = framebufferKey(
            *impl_, colorTargets, hasDepth ? depthTarget : nullptr, extent, cacheKey);
        if (!cacheable || !reuseFramebuffer(*impl_, cacheKey, resources)) {
            // Create image views for all color attachments + depth.
            for (std::uint32_t i = 0; i < colorCount; ++i) {
                VkImageViewCreateInfo viewInfo{};
                viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                viewInfo.image = colorTargets[i]->backendVulkanImageHandle();
                viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
                viewInfo.format = colorTargets[i]->backendVulkanImageFormat();
                viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                viewInfo.subresourceRange.levelCount = 1;
                viewInfo.subresourceRange.layerCount = 1;
                VkImageView imageView = VK_NULL_HANDLE;
                const auto viewCreated =
                    createImageView(impl_->device.logicalDevice(), &viewInfo, nullptr, &imageView);
                if (viewCreated != VK_SUCCESS) {
                    destroyVulkanRhiNativeRenderPassResources(impl_->device, resources);
                    diagnostics =
                        vulkanNativeGraphicsCommandsVkFailure("vkCreateImageView", viewCreated);
                    return false;
                }
                resources.imageViews[resources.imageViewCount] = imageView;
                ++resources.imageViewCount;
            }
            if (hasDepth) {
                VkImageViewCreateInfo depthViewInfo{};
                depthViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                depthViewInfo.image = depthImage;
                depthViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
                depthViewInfo.format = depthFormat;
                depthViewInfo.subresourceRange.aspectMask = depthStencilAspectMaskFor(depthFormat);
                depthViewInfo.subresourceRange.levelCount = 1;
                depthViewInfo.subresourceRange.layerCount = 1;
                VkImageView depthImageView = VK_NULL_HANDLE;
                const auto depthViewCreated = createImageView(
                    impl_->device.logicalDevice(), &depthViewInfo, nullptr, &depthImageView);
                if (depthViewCreated != VK_SUCCESS) {
                    destroyVulkanRhiNativeRenderPassResources(impl_->device, resources);
                    diagnostics = vulkanNativeGraphicsCommandsVkFailure(
                        "vkCreateImageView", depthViewCreated);
                    return false;
                }
                resources.imageViews[resources.imageViewCount] = depthImageView;
                ++resources.imageViewCount;
            }

            VkFramebufferCreateInfo framebufferInfo{};
            framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            framebufferInfo.renderPass = resources.renderPass;
            framebufferInfo.attachmentCount = totalAttachments;
            framebufferInfo.pAttachments = resources.imageViews.data();
            framebufferInfo.width = extent.width;
            framebufferInfo.height = extent.height;
            framebufferInfo.layers = 1;
            const auto framebufferCreated = createFramebuffer(
                impl_->device.logicalDevice(), &framebufferInfo, nullptr, &resources.framebuffer);
            if (framebufferCreated != VK_SUCCESS) {
                destroyVulkanRhiNativeRenderPassResources(impl_->device, resources);
                diagnostics = vulkanNativeGraphicsCommandsVkFailure(
                    "vkCreateFramebuffer", framebufferCreated);
                return false;
            }

            if (impl_->stats) {
                impl_->stats->nativeRenderAttachmentViewCreateCount += totalAttachments;
                ++impl_->stats->nativeFramebufferCreateCount;
            }
            if (cacheable)
                impl_->device.commandDomain().framebufferCache.admit(
                    cacheKey, resources, [&](auto& retired) {
                        destroyVulkanRhiNativeRenderPassResources(impl_->device, retired);
                    });
        }

        // Clear values: one per attachment, copied from complete L2 intent.
        std::array<VkClearValue, VulkanRhiNativeRenderPassResources::kMaxImageViews> clearValues{};
        for (std::uint32_t i = 0; i < colorCount; ++i) {
            clearValues[i].color = {{
                desc.colorAttachments[i].clearColor.r,
                desc.colorAttachments[i].clearColor.g,
                desc.colorAttachments[i].clearColor.b,
                desc.colorAttachments[i].clearColor.a,
            }};
        }
        if (hasDepth) {
            clearValues[depthAttachmentIndex].depthStencil = {
                desc.depthStencilAttachment.depthClearValue,
                desc.depthStencilAttachment.stencilClearValue};
        }
        VkRenderPassBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        beginInfo.renderPass = resources.renderPass;
        beginInfo.framebuffer = resources.framebuffer;
        beginInfo.renderArea.extent = {extent.width, extent.height};
        beginInfo.clearValueCount = totalAttachments;
        beginInfo.pClearValues = clearValues.data();
        cmdBeginRenderPass(impl_->commandBuffer,
            &beginInfo,
            secondaryContents ? VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS
                              : VK_SUBPASS_CONTENTS_INLINE);

        impl_->activeRenderPass = std::move(resources);
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeRenderPassBeginRecordCount;
        }
        return true;
    }

    const auto colorCount = static_cast<std::uint32_t>(desc.colorAttachments.size());
    const auto attachmentCount = colorCount + (desc.hasDepthStencilAttachment ? 1u : 0u);
    std::array<VkAttachmentDescription, VulkanRhiNativeRenderPassResources::kMaxImageViews>
        attachments{};
    std::array<VkAttachmentReference, VulkanRhiNativeRenderPassResources::kMaxImageViews>
        colorAttachmentRefs{};
    for (std::uint32_t index = 0; index < colorCount; ++index) {
        const auto& target = colorTargets[index];
        attachments[index].format = target->backendVulkanImageFormat();
        attachments[index].samples = VK_SAMPLE_COUNT_1_BIT;
        attachments[index].loadOp = vulkanRhiAttachmentLoadOp(desc.colorAttachments[index].loadOp);
        attachments[index].storeOp =
            vulkanRhiAttachmentStoreOp(desc.colorAttachments[index].storeOp);
        attachments[index].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[index].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        // Keep render-pass lowering at ColorAttachment. The graph's explicit
        // frame-end Present transition performs the native present layout
        // lowering after the final writer, rather than guessing per pass.
        attachments[index].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachments[index].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorAttachmentRefs[index] = {index, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    }

    VkAttachmentReference depthAttachmentRef{};
    if (desc.hasDepthStencilAttachment) {
        const auto depthAttachmentIndex = colorCount;
        const auto& depthAttachment = desc.depthStencilAttachment;
        attachments[depthAttachmentIndex].format = depthFormat;
        attachments[depthAttachmentIndex].samples = VK_SAMPLE_COUNT_1_BIT;
        attachments[depthAttachmentIndex].loadOp =
            vulkanRhiAttachmentLoadOp(depthAttachment.depthLoadOp);
        attachments[depthAttachmentIndex].storeOp =
            vulkanRhiAttachmentStoreOp(depthAttachment.depthStoreOp);
        attachments[depthAttachmentIndex].stencilLoadOp =
            vulkanRhiAttachmentLoadOp(depthAttachment.stencilLoadOp);
        attachments[depthAttachmentIndex].stencilStoreOp =
            vulkanRhiAttachmentStoreOp(depthAttachment.stencilStoreOp);
        attachments[depthAttachmentIndex].initialLayout =
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        attachments[depthAttachmentIndex].finalLayout =
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthAttachmentRef.attachment = depthAttachmentIndex;
        depthAttachmentRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = colorCount;
    subpass.pColorAttachments = depthOnlyRenderPass ? nullptr : colorAttachmentRefs.data();
    if (desc.hasDepthStencilAttachment) {
        subpass.pDepthStencilAttachment = &depthAttachmentRef;
    }

    VkRenderPassCreateInfo renderPassInfo{};
    renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    renderPassInfo.attachmentCount = attachmentCount;
    renderPassInfo.pAttachments = attachments.data();
    renderPassInfo.subpassCount = 1;
    renderPassInfo.pSubpasses = &subpass;

    VulkanRhiNativeRenderPassResources resources;
    const auto destroyRenderPass =
        vulkanNativeGraphicsCommandsFunctionFrom<PFN_vkDestroyRenderPass>(
            impl_->device.getDeviceProcAddr("vkDestroyRenderPass"));
    bool renderPassNew = false;
    const auto renderPassCreated =
        impl_->device.commandDomain().renderPassCache.acquire(impl_->device.logicalDevice(),
            createRenderPass,
            destroyRenderPass,
            renderPassInfo,
            resources.renderPass,
            resources.renderPassCacheSlot,
            renderPassNew);
    if (renderPassCreated != VK_SUCCESS) {
        diagnostics =
            vulkanNativeGraphicsCommandsVkFailure("vkCreateRenderPass", renderPassCreated);
        return false;
    }
    if (impl_->stats && renderPassNew)
        ++impl_->stats->nativeRenderPassCreateCount;

    VulkanRhiFramebufferKey cacheKey;
    const bool cacheable = framebufferKey(*impl_,
        colorTargets,
        desc.hasDepthStencilAttachment ? depthTarget : nullptr,
        extent,
        cacheKey);
    if (!cacheable || !reuseFramebuffer(*impl_, cacheKey, resources)) {
        for (std::uint32_t index = 0; index < colorCount; ++index) {
            VkImageViewCreateInfo viewInfo{};
            viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            viewInfo.image = colorTargets[index]->backendVulkanImageHandle();
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = colorTargets[index]->backendVulkanImageFormat();
            viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            viewInfo.subresourceRange.levelCount = 1;
            viewInfo.subresourceRange.layerCount = 1;
            VkImageView imageView = VK_NULL_HANDLE;
            const auto viewCreated =
                createImageView(impl_->device.logicalDevice(), &viewInfo, nullptr, &imageView);
            if (viewCreated != VK_SUCCESS) {
                destroyVulkanRhiNativeRenderPassResources(impl_->device, resources);
                diagnostics =
                    vulkanNativeGraphicsCommandsVkFailure("vkCreateImageView", viewCreated);
                return false;
            }
            resources.imageViews[resources.imageViewCount++] = imageView;
        }

        if (desc.hasDepthStencilAttachment) {
            VkImageViewCreateInfo depthViewInfo{};
            depthViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            depthViewInfo.image = depthImage;
            depthViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            depthViewInfo.format = depthFormat;
            depthViewInfo.subresourceRange.aspectMask = depthStencilAspectMaskFor(depthFormat);
            depthViewInfo.subresourceRange.levelCount = 1;
            depthViewInfo.subresourceRange.layerCount = 1;
            VkImageView depthImageView = VK_NULL_HANDLE;
            const auto depthViewCreated = createImageView(
                impl_->device.logicalDevice(), &depthViewInfo, nullptr, &depthImageView);
            if (depthViewCreated != VK_SUCCESS) {
                destroyVulkanRhiNativeRenderPassResources(impl_->device, resources);
                diagnostics =
                    vulkanNativeGraphicsCommandsVkFailure("vkCreateImageView", depthViewCreated);
                return false;
            }
            resources.imageViews[resources.imageViewCount] = depthImageView;
            ++resources.imageViewCount;
        }

        VkFramebufferCreateInfo framebufferInfo{};
        framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebufferInfo.renderPass = resources.renderPass;
        framebufferInfo.attachmentCount = attachmentCount;
        framebufferInfo.pAttachments = resources.imageViews.data();
        framebufferInfo.width = extent.width;
        framebufferInfo.height = extent.height;
        framebufferInfo.layers = 1;
        const auto framebufferCreated = createFramebuffer(
            impl_->device.logicalDevice(), &framebufferInfo, nullptr, &resources.framebuffer);
        if (framebufferCreated != VK_SUCCESS) {
            destroyVulkanRhiNativeRenderPassResources(impl_->device, resources);
            diagnostics =
                vulkanNativeGraphicsCommandsVkFailure("vkCreateFramebuffer", framebufferCreated);
            return false;
        }

        if (impl_->stats) {
            impl_->stats->nativeRenderAttachmentViewCreateCount += attachmentCount;
            ++impl_->stats->nativeFramebufferCreateCount;
        }
        if (cacheable)
            impl_->device.commandDomain().framebufferCache.admit(
                cacheKey, resources, [&](auto& retired) {
                    destroyVulkanRhiNativeRenderPassResources(impl_->device, retired);
                });
    }

    std::array<VkClearValue, VulkanRhiNativeRenderPassResources::kMaxImageViews> clearValues{};
    for (std::uint32_t index = 0; index < colorCount; ++index) {
        clearValues[index].color = {
            {
                desc.colorAttachments[index].clearColor.r,
                desc.colorAttachments[index].clearColor.g,
                desc.colorAttachments[index].clearColor.b,
                desc.colorAttachments[index].clearColor.a,
            },
        };
    }
    if (desc.hasDepthStencilAttachment)
        clearValues[colorCount].depthStencil = {desc.depthStencilAttachment.depthClearValue,
            desc.depthStencilAttachment.stencilClearValue};
    VkRenderPassBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    beginInfo.renderPass = resources.renderPass;
    beginInfo.framebuffer = resources.framebuffer;
    beginInfo.renderArea.extent = {extent.width, extent.height};
    beginInfo.clearValueCount = attachmentCount;
    beginInfo.pClearValues = clearValues.data();
    cmdBeginRenderPass(impl_->commandBuffer,
        &beginInfo,
        secondaryContents ? VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS
                          : VK_SUBPASS_CONTENTS_INLINE);

    impl_->activeRenderPass = std::move(resources);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeRenderPassBeginRecordCount;
    }
    return true;
}

std::shared_ptr<VulkanRhiNativeCommandPayload> VulkanRhiNativeCommandPayload::createGraphicsSection(
    std::uint32_t maxOwners,
    std::uint32_t maxIndexObservations,
    const core::MutationJournal* passJournal,
    std::pmr::string& diagnostics)
{
    ARP_CPU_TRACE("vk.sections.create");
    if (!impl_ || !impl_->recording || !impl_->secondaryContents || impl_->graphicsSection
        || !impl_->activeRenderPass.renderPass) {
        diagnostics = "RHI-VULKAN-GRAPHICS-SECTION-ADMISSION";
        return {};
    }
    if (!maxOwners || !impl_->maxResourceOwners || maxOwners > *impl_->maxResourceOwners) {
        diagnostics = "RHI-VULKAN-GRAPHICS-SECTION-OWNER-CAPACITY";
        return {};
    }
    if (impl_->issuedGraphicsSectionCount == maxGraphicsSections) {
        diagnostics = "RHI-VULKAN-GRAPHICS-SECTION-COMMAND-POOL-CAPACITY";
        return {};
    }
    if (maxIndexObservations > impl_->maxSectionIndexObservations) {
        diagnostics = "RHI-VULKAN-GRAPHICS-SECTION-INDEX-CAPACITY";
        return {};
    }
    auto& device = impl_->device;
    const auto pool = vulkanNativeCommandsFunctionFrom<PFN_vkCreateCommandPool>(
        device.getDeviceProcAddr("vkCreateCommandPool"));
    const auto allocate = vulkanNativeCommandsFunctionFrom<PFN_vkAllocateCommandBuffers>(
        device.getDeviceProcAddr("vkAllocateCommandBuffers"));
    const auto begin = vulkanNativeCommandsFunctionFrom<PFN_vkBeginCommandBuffer>(
        device.getDeviceProcAddr("vkBeginCommandBuffer"));
    if (!pool || !allocate || !begin || !device.getDeviceProcAddr("vkDestroyCommandPool")) {
        diagnostics = "RHI-VULKAN-GRAPHICS-SECTION-ENTRYPOINTS";
        return {};
    }
    std::shared_ptr<VulkanRhiNativeCommandPayload> section;
    try {
        rhi::CommandEncoderDesc reservation;
        auto state = core::makeUnique<Impl>(impl_->deviceOwner,
            nullptr,
            nullptr,
            VK_NULL_HANDLE,
            VK_NULL_HANDLE,
            reservation,
            nullptr);
        state->graphicsSection = true;
        state->sectionParent = weak_from_this();
        state->sectionJournal = passJournal;
        state->sectionEpoch = impl_->sectionEpoch;
        state->activeRenderPass.renderPass = impl_->activeRenderPass.renderPass;
        state->activeRenderPass.framebuffer = impl_->activeRenderPass.framebuffer;
        state->activeRenderPass.subpassCount = 1u;
        state->prepareGraphicsSectionStorage(maxOwners, maxIndexObservations);
        section = core::makeShared<VulkanRhiNativeCommandPayload>(std::move(state));
    } catch (const std::bad_alloc&) {
        diagnostics = "RHI-VULKAN-GRAPHICS-SECTION-ALLOCATE";
        return {};
    } catch (const std::length_error&) {
        diagnostics = "RHI-VULKAN-GRAPHICS-SECTION-ALLOCATE";
        return {};
    }
    auto& child = *section->impl_;
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    poolInfo.queueFamilyIndex = device.graphicsQueueFamilyIndex();
    const auto report = [&](VkResult status, const char* id) {
        device.captureOriginalDeviceLoss(status);
        diagnostics = id;
    };
    if (!acquireReusableCommandResources(impl_->deviceOwner,
            poolInfo.queueFamilyIndex,
            child.commandPool,
            child.commandBuffer,
            diagnostics,
            true)) {
        if (!diagnostics.empty())
            return {};
        auto result = pool(device.logicalDevice(), &poolInfo, nullptr, &child.commandPool);
        if (result != VK_SUCCESS) {
            report(result, "RHI-VULKAN-GRAPHICS-SECTION-POOL");
            return {};
        }
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = child.commandPool;
        info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
        info.commandBufferCount = 1u;
        result = allocate(device.logicalDevice(), &info, &child.commandBuffer);
        if (result != VK_SUCCESS) {
            report(result, "RHI-VULKAN-GRAPHICS-SECTION-COMMAND-BUFFER");
            return {};
        }
    }
    VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    inheritance.renderPass = child.activeRenderPass.renderPass;
    inheritance.framebuffer = child.activeRenderPass.framebuffer;
    VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
        | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
    beginInfo.pInheritanceInfo = &inheritance;
    const auto result = begin(child.commandBuffer, &beginInfo);
    if (result != VK_SUCCESS) {
        report(result, "RHI-VULKAN-GRAPHICS-SECTION-BEGIN");
        return {};
    }
    child.recording = true;
    ++impl_->issuedGraphicsSectionCount;
    return section;
}

bool VulkanRhiNativeCommandPayload::sealGraphicsSection(std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->graphicsSection || !impl_->recording || recordingStorageDiagnostic()) {
        diagnostics = "RHI-VULKAN-GRAPHICS-SECTION-SEAL-STATE";
        return false;
    }
    const auto end = vulkanNativeCommandsFunctionFrom<PFN_vkEndCommandBuffer>(
        impl_->device.getDeviceProcAddr("vkEndCommandBuffer"));
    impl_->recording = false;
    impl_->sectionJournal = nullptr;
    const auto result = end ? end(impl_->commandBuffer) : VK_ERROR_INITIALIZATION_FAILED;
    impl_->device.captureOriginalDeviceLoss(result);
    if (result != VK_SUCCESS) {
        diagnostics = "RHI-VULKAN-GRAPHICS-SECTION-END";
        return false;
    }
    impl_->ended = true;
    return true;
}

bool VulkanRhiNativeCommandPayload::executeGraphicsSections(
    const std::shared_ptr<VulkanRhiNativeCommandPayload>* sections,
    std::size_t count,
    std::pmr::string& diagnostics)
{
    ARP_CPU_TRACE("vk.sections.execute");
    const auto refuse = [&](const char* id) {
        diagnostics = id;
        rejectRecordingStorage(id);
        return false;
    };
    if (!impl_ || !impl_->recording || !impl_->secondaryContents || impl_->graphicsSection
        || !impl_->activeRenderPass.renderPass || !sections || !count
        || count > maxGraphicsSections - impl_->retainedGraphicsSectionCount)
        return refuse("RHI-VULKAN-GRAPHICS-SECTIONS-EXECUTE-CAPACITY");
    const auto execute = vulkanNativeCommandsFunctionFrom<PFN_vkCmdExecuteCommands>(
        impl_->device.getDeviceProcAddr("vkCmdExecuteCommands"));
    if (!execute)
        return refuse("RHI-VULKAN-GRAPHICS-SECTION-ENTRYPOINTS");
    std::array<VkCommandBuffer, maxGraphicsSections> handles{};
    for (std::size_t i = 0; i < count; ++i) {
        const auto* child = sections[i] ? sections[i]->impl_.get() : nullptr;
        if (!child || !child->graphicsSection || !child->ended || child->sectionConsumed
            || child->sectionEpoch != impl_->sectionEpoch
            || child->sectionParent.lock().get() != this
            || std::find(handles.begin(), handles.begin() + i, child->commandBuffer)
                != handles.begin() + i)
            return refuse("RHI-VULKAN-GRAPHICS-SECTION-CONSUMPTION");
        handles[i] = child->commandBuffer;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto& child = *sections[i]->impl_;
        ARP_CPU_TRACE("vk.sections.retain");
        if (const auto* id =
                retainResources(child.retainedResources.data(), child.retainedResources.size()))
            return refuse(id);
        for (const auto& content : child.sectionIndexContents)
            if (const auto* id = retainIndexContent(content))
                return refuse(id);
    }
    for (std::size_t i = 0; i < count; ++i) {
        sections[i]->impl_->sectionConsumed = true;
        impl_->graphicsSections[impl_->retainedGraphicsSectionCount++] = sections[i];
    }
    execute(impl_->commandBuffer, static_cast<std::uint32_t>(count), handles.data());
    return true;
}

const char* VulkanRhiNativeCommandPayload::graphicsPipelineBindingDiagnostic(
    const VulkanRhiNativeResourcePayload& pipeline) const noexcept
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass)
        return "Vulkan RHI native graphics bind requires an active render pass";
    if (impl_->device.syntheticRuntime())
        return nullptr; // Explicit Null-like metadata fixture, never native evidence.
    if (pipeline.backendVulkanDeviceHandle() != impl_->device.logicalDevice())
        return "RHI-VULKAN-NATIVE-PIPELINE-DEVICE-MISMATCH";
    if (!pipeline.backendVulkanRenderPipelineHandle())
        return "Vulkan RHI native graphics bind requires a native pipeline payload";
    if (!impl_->device.commandDispatch().bindPipeline)
        return "Vulkan RHI native command buffer missing vkCmdBindPipeline";
    return nullptr;
}

bool VulkanRhiNativeCommandPayload::recordGraphicsPipelineBind(
    const VulkanRhiNativeResourcePayload& pipeline, std::pmr::string& diagnostics)
{
    if (const auto* id = graphicsPipelineBindingDiagnostic(pipeline)) {
        diagnostics = id;
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeGraphicsPipelineBindRecordCount;
        }
        return true;
    }
    const auto handle = pipeline.backendVulkanRenderPipelineHandle();
    auto* cmdBindPipeline = impl_->device.commandDispatch().bindPipeline;
    cmdBindPipeline(impl_->commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, handle);
    impl_->boundGraphicsPipelineLayout = pipeline.backendVulkanRenderPipelineLayoutHandle();
    impl_->boundGraphicsPushConstantStages = pipeline.backendVulkanPushConstantStageFlags();
    if (impl_->device.descriptorTracingEnabled()) {
        std::cerr << "[vulkan-graphics-pipeline-trace] pipeline=" << handle
                  << " layout=" << impl_->boundGraphicsPipelineLayout << '\n';
    }
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeGraphicsPipelineBindRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordSetViewport(
    const rhi::ViewportState& viewport, std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native setViewport requires an active render pass";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
        }
        return true;
    }
    auto* cmdSetViewport = impl_->device.commandDispatch().setViewport;
    if (!cmdSetViewport) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdSetViewport";
        return false;
    }
    VkViewport nativeViewport{};
    nativeViewport.x = viewport.x;
    nativeViewport.y = viewport.y;
    nativeViewport.width = viewport.width;
    nativeViewport.height = viewport.height;
    nativeViewport.minDepth = viewport.minDepth;
    nativeViewport.maxDepth = viewport.maxDepth;
    cmdSetViewport(impl_->commandBuffer, 0u, 1u, &nativeViewport);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordSetScissor(
    const rhi::ScissorState& scissor, std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native setScissor requires an active render pass";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
        }
        return true;
    }
    auto* cmdSetScissor = impl_->device.commandDispatch().setScissor;
    if (!cmdSetScissor) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdSetScissor";
        return false;
    }
    VkRect2D nativeScissor{};
    nativeScissor.offset.x = scissor.x;
    nativeScissor.offset.y = scissor.y;
    nativeScissor.extent.width = scissor.width;
    nativeScissor.extent.height = scissor.height;
    cmdSetScissor(impl_->commandBuffer, 0u, 1u, &nativeScissor);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordVertexBufferBind(std::uint32_t slot,
    const VulkanRhiNativeResourcePayload& buffer,
    std::uint64_t offsetBytes,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native vertex buffer bind requires an active render pass";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
        }
        return true;
    }
    const auto handle = buffer.backendVulkanBufferHandle();
    if (!handle) {
        diagnostics = "Vulkan RHI native vertex buffer bind requires a native buffer payload";
        return false;
    }
    auto* cmdBindVertexBuffers = impl_->device.commandDispatch().bindVertexBuffers;
    if (!cmdBindVertexBuffers) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdBindVertexBuffers";
        return false;
    }
    const VkDeviceSize offset = offsetBytes;
    cmdBindVertexBuffers(impl_->commandBuffer, slot, 1, &handle, &offset);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordIndexBufferBind(
    const VulkanRhiNativeResourcePayload& buffer,
    rhi::IndexFormat format,
    std::uint64_t offsetBytes,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native index buffer bind requires an active render pass";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        impl_->indexBufferBound = true;
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
        }
        return true;
    }
    const auto handle = buffer.backendVulkanBufferHandle();
    if (!handle) {
        diagnostics = "Vulkan RHI native index buffer bind requires a native buffer payload";
        return false;
    }
    auto* cmdBindIndexBuffer = impl_->device.commandDispatch().bindIndexBuffer;
    if (!cmdBindIndexBuffer) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdBindIndexBuffer";
        return false;
    }
    cmdBindIndexBuffer(impl_->commandBuffer, handle, offsetBytes, indexTypeFor(format));
    impl_->indexBufferBound = true;
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordPushConstants(rhi::ShaderStage stages,
    std::uint32_t offsetBytes,
    std::uint32_t sizeBytes,
    const void* data,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native push constants require an active render pass";
        return false;
    }
    if (sizeBytes == 0u || !data) {
        diagnostics = "Vulkan RHI native push constants require explicit data";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
        }
        return true;
    }
    if (!impl_->boundGraphicsPipelineLayout) {
        diagnostics = "Vulkan RHI native push constants require a bound graphics pipeline layout";
        return false;
    }
    auto* cmdPushConstants = impl_->device.commandDispatch().pushConstants;
    if (!cmdPushConstants) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdPushConstants";
        return false;
    }
    // Vulkan requires stageFlags to contain every stage in an overlapping
    // VkPushConstantRange.  The L2 graphics encoder intentionally permits a
    // consuming-stage-only request (for example Fragment); use the bound
    // pipeline's complete range mask for the native command while preserving
    // the stricter encoder validation above.
    const auto nativeStages = impl_->boundGraphicsPushConstantStages != 0
        ? impl_->boundGraphicsPushConstantStages
        : shaderStagesFor(stages);
    cmdPushConstants(impl_->commandBuffer,
        impl_->boundGraphicsPipelineLayout,
        nativeStages,
        offsetBytes,
        sizeBytes,
        data);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordDrawIndexed(std::uint32_t indexCount,
    std::uint32_t instanceCount,
    std::uint32_t firstIndex,
    std::int32_t vertexOffset,
    std::uint32_t firstInstance,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native indexed draw requires an active render pass";
        return false;
    }
    if (!impl_->indexBufferBound) {
        diagnostics = "RHI-VULKAN-DRAW-INDEXED-REQUIRES-INDEX-BUFFER";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeIndexedDrawRecordCount;
        }
        return true;
    }
    auto* cmdDrawIndexed = impl_->device.commandDispatch().drawIndexed;
    if (!cmdDrawIndexed) {
        diagnostics = "Vulkan RHI native indexed draw missing Vulkan entrypoints";
        return false;
    }
    cmdDrawIndexed(
        impl_->commandBuffer, indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeIndexedDrawRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordDrawIndexedIndirect(
    const VulkanRhiNativeResourcePayload& argsBuffer,
    std::uint64_t argsOffset,
    std::uint32_t drawCount,
    std::uint32_t stride,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native indirect draw requires an active render pass";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeIndexedDrawRecordCount;
        }
        return true;
    }
    if (const auto* id = rhi::semantics::vulkanIndirectDrawDiagnostic(
            impl_->device.indirectDrawFacts(), drawCount, false)) {
        diagnostics = id;
        return false;
    }
    const auto argsHandle = argsBuffer.backendVulkanBufferHandle();
    if (!argsHandle) {
        diagnostics = "Vulkan RHI native indirect draw requires a native args buffer";
        return false;
    }
    if (!impl_->indexBufferBound) {
        diagnostics = "Vulkan RHI native indirect draw requires a bound index buffer";
        return false;
    }
    auto* cmdDrawIndexedIndirect = impl_->device.commandDispatch().drawIndexedIndirect;
    // The immutable dispatch entrypoint is part of indirectDrawFacts().
    cmdDrawIndexedIndirect(impl_->commandBuffer, argsHandle, argsOffset, drawCount, stride);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeIndexedDrawRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordDrawIndexedIndirectCount(
    const VulkanRhiNativeResourcePayload& argsBuffer,
    std::uint64_t argsOffset,
    const VulkanRhiNativeResourcePayload& countBuffer,
    std::uint64_t countOffset,
    std::uint32_t maxDrawCount,
    std::uint32_t stride,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native indirect draw count requires an active render pass";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeIndexedDrawRecordCount;
        }
        return true;
    }
    if (const auto* id = rhi::semantics::vulkanIndirectDrawDiagnostic(
            impl_->device.indirectDrawFacts(), maxDrawCount, true)) {
        diagnostics = id;
        return false;
    }
    const auto argsHandle = argsBuffer.backendVulkanBufferHandle();
    const auto countHandle = countBuffer.backendVulkanBufferHandle();
    if (!argsHandle || !countHandle) {
        diagnostics = "Vulkan RHI native indirect draw count requires native args + count buffers";
        return false;
    }
    if (!impl_->indexBufferBound) {
        diagnostics = "Vulkan RHI native indirect draw count requires a bound index buffer";
        return false;
    }
    auto* cmdDrawIndexedIndirectCount = impl_->device.commandDispatch().drawIndexedIndirectCount;
    cmdDrawIndexedIndirectCount(impl_->commandBuffer,
        argsHandle,
        argsOffset,
        countHandle,
        countOffset,
        maxDrawCount,
        stride);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeIndexedDrawRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordDraw(std::uint32_t vertexCount,
    std::uint32_t instanceCount,
    std::uint32_t firstVertex,
    std::uint32_t firstInstance,
    std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native draw requires an active render pass";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeDrawRecordCount;
        }
        return true;
    }
    auto* cmdDraw = impl_->device.commandDispatch().draw;
    if (!cmdDraw) {
        diagnostics = "Vulkan RHI native draw missing vkCmdDraw entrypoint";
        return false;
    }
    cmdDraw(impl_->commandBuffer, vertexCount, instanceCount, firstVertex, firstInstance);
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeDrawRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordRenderPassEnd(std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native render pass end requires an active render pass";
        return false;
    }
    if (!impl_->originalRenderPassBorrowed
        && impl_->retainedRenderPassCount >= impl_->retainedRenderPasses.size()) {
        diagnostics = "Vulkan RHI native command buffer exceeded retained render-pass capacity";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        impl_->activeRenderPass = {};
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeRenderPassEndRecordCount;
        }
        return true;
    }
    auto* cmdEndRenderPass = impl_->device.commandDispatch().endRenderPass;
    if (!cmdEndRenderPass) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdEndRenderPass";
        return false;
    }
    cmdEndRenderPass(impl_->commandBuffer);
    if (!impl_->originalRenderPassBorrowed)
        impl_->retainedRenderPasses[impl_->retainedRenderPassCount++] =
            std::move(impl_->activeRenderPass);
    impl_->activeRenderPass = {};
    impl_->originalRenderPassBorrowed = false;
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
        ++impl_->stats->nativeRenderPassEndRecordCount;
    }
    return true;
}

bool VulkanRhiNativeCommandPayload::recordNextSubpass(std::pmr::string& diagnostics)
{
    if (!impl_ || !impl_->recording || !impl_->activeRenderPass.renderPass) {
        diagnostics = "Vulkan RHI native next subpass requires an active render pass";
        return false;
    }
    auto& rp = impl_->activeRenderPass;
    // No-op for single-subpass render passes (contract per header comment).
    // This keeps the legacy single-subpass path backward compatible when the
    // executor unconditionally calls nextSubpass between subpass recordings.
    if (rp.subpassCount <= 1) {
        return true;
    }
    // Bounds check: do not advance past the last subpass.
    if (rp.currentSubpassIndex + 1 >= rp.subpassCount) {
        diagnostics = "Vulkan RHI native nextSubpass exceeds subpass count";
        return false;
    }
    if (impl_->device.syntheticRuntime()) {
        ++rp.currentSubpassIndex;
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
        }
        return true;
    }
    auto* cmdNextSubpass = impl_->device.commandDispatch().nextSubpass;
    if (!cmdNextSubpass) {
        diagnostics = "Vulkan RHI native command buffer missing vkCmdNextSubpass";
        return false;
    }
    cmdNextSubpass(impl_->commandBuffer, VK_SUBPASS_CONTENTS_INLINE);
    ++rp.currentSubpassIndex;
    if (impl_->stats) {
        ++impl_->stats->nativeCommandBufferRecordCount;
    }
    return true;
}

} // namespace arp::rhi_vulkan

// Vulkan render pass storage
namespace arp::rhi_vulkan {

namespace {
template <class Visitor>
const char* visitOrdinaryImmutableBuffers(
    VulkanRhiNativeCommandPayload::Impl& impl, Visitor&& visitor) noexcept
{
    if (!impl.ordinaryReadOnlyGraphics && !impl.ordinaryMixedPasses)
        return nullptr;
    const auto& sources = impl.recordingStorage->originalProgram->originalInputs()
                              ->originalScalars()
                              ->originalUsage()
                              ->originalSources()
                              ->sources();
    for (const auto& source : sources)
        if (const auto* buffer =
                std::get_if<std::shared_ptr<const rhi::OriginalCommandBufferLease>>(&source))
            if (const auto* id = visitor(*(*buffer)->originalObject()))
                return id;
    return nullptr;
}

rhi::CommandRecordingUsage ordinaryIncrement(
    const rhi::OriginalCommandStreamProgram& program, std::size_t command) noexcept
{
    const auto& operation = program.operations()[command];
    const auto& scalars = *program.originalInputs()->originalScalars();
    const auto& args = *scalars.originalArguments();
    const auto& record = args.records()[command];
    rhi::CommandRecordingUsage increment;
    (void)increment.appendArguments({record.scalar,
        args.text(command),
        args.offsets(command),
        static_cast<std::uint32_t>(record.offsetCount),
        args.bytes(command),
        static_cast<std::uint32_t>(record.byteCount)});
    increment.resourceReferences = operation.referenceCount;
    if (operation.kind == rhi::CommandUsageKind::BindRenderDescriptor
        || operation.kind == rhi::CommandUsageKind::BindComputeDescriptor)
        if (const auto* set =
                rhi::OriginalReadOnlyGraphicsPassProjection::descriptor(program, command))
            increment.descriptorElements = set->frozenElements().size();
    return increment;
}

// Stack-only projection of one literal original pass. Its Program owns the
// canonical views; this scratch is neither an owner graph nor an executor.
struct PassInputs {
    std::array<VulkanRhiNativeClearStorePassFactory::Attachment,
        VulkanRhiNativeRenderPassResources::kMaxImageViews>
        attachments{};
    rhi::Extent3D extent{};
};

const char* projectPass(const rhi::OriginalCommandStreamProgram& program,
    const rhi::OriginalCommandStreamProgram::Operation& operation,
    const rhi::RenderPassDesc& descriptor,
    const VulkanRhiRuntime& runtime,
    PassInputs& output) noexcept
{
    using Contract = rhi::OriginalRenderPassPreparationContract;
    if (const auto* id = Contract::inspectDescriptor(descriptor))
        return id;
    const auto& limits = runtime.nativeLimits();
    if (operation.referenceCount > output.attachments.size()
        || descriptor.colorAttachments.size() > limits.maxColorAttachments
        || !limits.maxFramebufferLayers)
        return "RHI-VULKAN-COLD-RENDER-PASS-LIMIT";
    const auto getFormat = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        runtime.getInstanceProcAddr("vkGetPhysicalDeviceFormatProperties"));
    if (!getFormat)
        return "RHI-VULKAN-COLD-RENDER-PASS-FORMAT-ENTRYPOINT";
    const auto& usage = *program.originalInputs()->originalScalars()->originalUsage();
    return rhi::RenderPassReferenceSequenceContract::visit(
        descriptor,
        operation.referenceCount,
        [&](std::size_t operand,
            rhi::GpuResourceId,
            rhi::TextureFormat,
            rhi::RenderPassReferenceSequenceContract::Role role,
            std::size_t) noexcept -> const char* {
            const auto sourceIndex =
                usage.references()[operation.firstReference + operand].sourceIndex;
            const auto& source =
                std::get<std::shared_ptr<const rhi::OriginalCommandTextureViewSource>>(
                    usage.originalSources()->sources()[sourceIndex]);
            const auto& parent = source->originalParentLease()->originalObject()->desc();
            const auto& view = source->originalObject()->desc();
            if (const auto* id = Contract::inspectView(parent, view))
                return id;
            const bool depth = role == rhi::RenderPassReferenceSequenceContract::Role::DepthStencil;
            if (view.aspect != (depth ? rhi::TextureAspect::Depth : rhi::TextureAspect::Color))
                return "RHI-VULKAN-COLD-RENDER-PASS-ASPECT";
            const auto native =
                vulkanRhiNativePayload(*source->originalParentLease()->originalObject());
            auto& input = output.attachments[operand];
            input = {native->backendVulkanImageHandle(),
                native->backendVulkanImageFormat(),
                {depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                    view.baseMipLevel,
                    1u,
                    view.baseArrayLayer,
                    1u}};
            VkFormatProperties properties{};
            getFormat(runtime.physicalDevice(), input.format, &properties);
            const VkFormatFeatureFlags required = depth
                ? VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT
                : VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
            if ((properties.optimalTilingFeatures & required) != required)
                return "RHI-VULKAN-COLD-RENDER-PASS-FORMAT";
            const rhi::Extent3D extent{rhi::semantics::TextureTransferValidation::mipExtent(
                                           parent.extent.width, view.baseMipLevel),
                rhi::semantics::TextureTransferValidation::mipExtent(
                    parent.extent.height, view.baseMipLevel),
                1u};
            if (!operand)
                output.extent = extent;
            if (extent != output.extent || extent.width > limits.maxFramebufferWidth
                || extent.height > limits.maxFramebufferHeight)
                return "RHI-VULKAN-COLD-RENDER-PASS-EXTENT";
            for (std::size_t previous = 0u; previous < operand; ++previous)
                if (output.attachments[previous].image == input.image)
                    return "RHI-VULKAN-COLD-RENDER-PASS-ATTACHMENT-ALIAS";
            return nullptr;
        },
        "RHI-VULKAN-COLD-RENDER-PASS-OPERANDS");
}

template <class Visitor>
const char* visitOrdinaryAttachmentClaims(
    VulkanRhiNativeCommandPayload::Impl& impl, Visitor&& visitor) noexcept
{
    const auto& program = *impl.recordingStorage->originalProgram;
    const auto& usage = *program.originalInputs()->originalScalars()->originalUsage();
    for (std::size_t i = 0u; i < impl.retainedRenderPassCount; ++i) {
        auto& pass = *impl.retainedRenderPasses[i].originalContent;
        const auto& operation = program.operations()[pass.commandIndex];
        for (std::size_t operand = 0u; operand < operation.referenceCount; ++operand) {
            auto& claim = *pass.attachments[operand];
            if (!claim.claimOwner)
                continue;
            const auto index = usage.references()[operation.firstReference + operand].sourceIndex;
            const auto& source =
                std::get<std::shared_ptr<const rhi::OriginalCommandTextureViewSource>>(
                    usage.originalSources()->sources()[index]);
            if (const auto* id = visitor(*source->originalParentLease()->originalObject(), claim))
                return id;
        }
    }
    return nullptr;
}
} // namespace

VulkanRhiRenderPassStorageProjection::Result
VulkanRhiRenderPassStorageProjection::inspectRegistered(
    const std::shared_ptr<const rhi::OriginalCommandStreamProgram>& program,
    const rhi::OriginalRenderPassStorageContract::Budget& budget,
    std::uint64_t maxNativeObjects,
    const rhi::GpuDevice& device,
    const VulkanRhiRuntime& runtime) noexcept
{
    auto result = inspect(program, budget, maxNativeObjects);
    if (result.diagnostic)
        return result;
    if (device.backend() != rhi::Backend::Vulkan || !runtime.valid() || runtime.syntheticRuntime())
        return {"RHI-VULKAN-COLD-RENDER-PASS-DEVICE"};
    const auto& sources =
        program->originalInputs()->originalScalars()->originalUsage()->originalSources();
    if (const auto* id =
            rhi::OriginalCommandResourceSources::validateRegisteredLifetime(sources, device))
        return {id};
    const auto checked = rhi::OriginalRenderPassStorageContract::visitAttachments(program,
        budget,
        [&](const auto&,
            const auto&,
            std::size_t,
            auto,
            std::size_t,
            const std::shared_ptr<const rhi::OriginalCommandTextureViewSource>& source) noexcept
            -> const char* {
            const auto* viewObject = source->originalObject();
            const auto* textureObject = source->originalParentLease()->originalObject();
            const auto view = vulkanRhiNativePayload(*viewObject);
            const auto texture = vulkanRhiNativePayload(*textureObject);
            const auto parent = view ? view->backendVulkanTextureViewParentPayload() : nullptr;
            if (!view || !texture || parent != texture
                || !core::SharedOwnerProjection::sameOwner(parent, texture)
                || view->backendVulkanDeviceHandle() != runtime.logicalDevice()
                || texture->backendVulkanDeviceHandle() != runtime.logicalDevice()
                || !texture->backendVulkanImageHandle()
                || view->backendVulkanImageHandle() != texture->backendVulkanImageHandle())
                return "RHI-VULKAN-COLD-RENDER-PASS-VIEW-PARENT-PAYLOAD";
            const auto* nativeView = view->backendVulkanOriginalTextureViewDesc();
            const auto& shape = source->originalViewLease()->layout();
            const auto& parentShape = source->originalParentLease()->layout();
            if (!nativeView || !shape.matches(*nativeView)
                || texture->backendVulkanImageFormat()
                    != VulkanTextureDescriptor::format(parentShape.format)
                || texture->backendVulkanImageExtent() != parentShape.extent)
                return "RHI-VULKAN-COLD-RENDER-PASS-VIEW-PARENT-LAYOUT";
            return nullptr;
        });
    return checked.diagnostic ? Result{checked.diagnostic} : result;
}

VulkanRhiRenderPassStorageProjection::Result
VulkanRhiRenderPassStorageProjection::inspectPreparation(
    const std::shared_ptr<const rhi::OriginalCommandStreamProgram>& program,
    const rhi::OriginalRenderPassPreparationRequest& request,
    const rhi::GpuDevice& device,
    const VulkanRhiRuntime& runtime) noexcept
{
    const auto decision =
        rhi::OriginalRenderPassPreparationContract::lowering(device.backend(), request);
    if (!decision.privatePreparationAvailable || decision.diagnostic)
        return {decision.diagnostic};
    auto result =
        inspectRegistered(program, request.storage, request.maxNativeObjects, device, runtime);
    if (result.diagnostic)
        return result;
    if (const auto* id = rhi::OriginalRenderPassPreparationContract::inspectWrapperCapacity(
            request, result.renderPasses))
        return {id};
    if (request.content) {
        const auto content = rhi::OriginalRenderPassContentContract::inspect(
            program, request.storage, *request.content);
        if (content.diagnostic)
            return {content.diagnostic};
    }
    if (rhi::OriginalRenderPassPreparationContract::hasPassTiming(request)) {
        if (const auto* id = rhi::OriginalQueryRecordingStorageContract::inspectPassTiming(
                program->originalInputs(),
                *request.passTimingRetention,
                request.passTimingRecordingQuota)
                .diagnostic)
            return {id};
        if (const auto* id = runtime.timestampQueryDiagnostic())
            return {id};
        if (!runtime.getDeviceProcAddr("vkCmdWriteTimestamp"))
            return {"RHI-VULKAN-TIMESTAMP-ENTRYPOINTS"};
    }
    if (request.recording) {
        const rhi::OriginalComputeDispatchRecordingInput admission{device, request.dispatchDomain};
        const auto recording = rhi::OriginalRenderPassRecordingContract::inspect(program,
            request.storage,
            *request.content,
            *request.recording,
            request.dispatchDomain ? &admission : nullptr);
        if (recording.diagnostic)
            return {recording.diagnostic};
        for (const auto* name :
            {"vkCmdBeginRenderPass", "vkCmdEndRenderPass", "vkCmdPipelineBarrier"})
            if (!runtime.getDeviceProcAddr(name))
                return {"RHI-ORDINARY-ATTACHMENT-RECORDING-ENTRYPOINT"};
        if (request.contractVersion >= 5u) {
            for (const auto* name : {"vkCmdBindPipeline",
                     "vkCmdBindDescriptorSets",
                     "vkCmdSetViewport",
                     "vkCmdSetScissor",
                     "vkCmdDraw"})
                if (!runtime.getDeviceProcAddr(name))
                    return {"RHI-ORDINARY-GRAPHICS-RECORDING-ENTRYPOINT"};
            if (rhi::OriginalRenderPassPreparationContract::hasMixedPasses(request)) {
                for (const auto* name : {"vkCmdDispatch", "vkCmdCopyImageToBuffer"})
                    if (!runtime.getDeviceProcAddr(name))
                        return {"RHI-ORDINARY-MIXED-RECORDING-ENTRYPOINT"};
                if (!runtime.coreQueueCapabilities().compute)
                    return {"RHI-ORDINARY-MIXED-COMPUTE-QUEUE"};
                for (const auto& operation : program->operations())
                    if (operation.kind == rhi::CommandUsageKind::Dispatch) {
                        const auto& scalar = program->originalInputs()
                                                 ->originalScalars()
                                                 ->originalArguments()
                                                 ->records()[operation.commandIndex]
                                                 .scalar;
                        const auto& d = *scalar.get<rhi::CommandScalarArguments::Dispatch>();
                        const auto& limits = runtime.nativeLimits();
                        if (d.x > limits.maxComputeWorkGroupCount[0]
                            || d.y > limits.maxComputeWorkGroupCount[1]
                            || d.z > limits.maxComputeWorkGroupCount[2])
                            return {"RHI-ORDINARY-MIXED-DISPATCH-LIMIT"};
                    }
            }
            const auto& inventory = program->originalInputs()
                                        ->originalScalars()
                                        ->originalUsage()
                                        ->originalSources()
                                        ->sources();
            for (const auto& source : inventory) {
                if (const auto* buffer =
                        std::get_if<std::shared_ptr<const rhi::OriginalCommandBufferLease>>(
                            &source)) {
                    const auto& object = *(*buffer)->originalObject();
                    const auto native = vulkanRhiNativePayload(object);
                    if (!native || native->backendVulkanDeviceHandle() != runtime.logicalDevice()
                        || (rhi::OriginalRenderPassPreparationContract::hasMixedPasses(request)
                                ? !native->originalHostDefinedBytesMatch(object)
                                : (!native->originalHostInitializationMatches(object)
                                      || object.state() != rhi::ResourceState::ShaderRead)))
                        return {"RHI-ORDINARY-GRAPHICS-IMMUTABLE-BUFFER-INITIALIZATION"};
                }
                if (const auto* pipeline = std::get_if<
                        std::shared_ptr<const rhi::OriginalCommandGraphicsPipelineSource>>(
                        &source)) {
                    const auto native = vulkanRhiNativePayload(*(*pipeline)->originalObject());
                    if (!native || native->backendVulkanDeviceHandle() != runtime.logicalDevice()
                        || !native->backendVulkanRenderPipelineHandle())
                        return {"RHI-ORDINARY-GRAPHICS-PIPELINE-NATIVE"};
                }
                if (const auto* pipeline = std::get_if<
                        std::shared_ptr<const rhi::OriginalCommandComputePipelineSource>>(
                        &source)) {
                    const auto native = vulkanRhiNativePayload(*(*pipeline)->originalObject());
                    if (!rhi::OriginalRenderPassPreparationContract::hasMixedPasses(request)
                        || !native || native->backendVulkanDeviceHandle() != runtime.logicalDevice()
                        || !native->backendVulkanComputePipelineHandle())
                        return {"RHI-ORDINARY-MIXED-COMPUTE-NATIVE"};
                }
                if (const auto* set =
                        std::get_if<std::shared_ptr<const rhi::OriginalCommandDescriptorSetSource>>(
                            &source)) {
                    const auto native =
                        rhi::OriginalRenderPassPreparationContract::hasMixedPasses(request)
                        ? vulkanOriginalSynchronousDescriptorPayload(*set)
                        : vulkanOriginalGraphicsDescriptorPayload(*set);
                    if (!native || native->backendVulkanDeviceHandle() != runtime.logicalDevice()
                        || !native->backendVulkanDescriptorSetHandle())
                        return {"RHI-ORDINARY-GRAPHICS-DESCRIPTOR-NATIVE"};
                }
            }
        }
    }
    if (!runtime.coreQueueCapabilities().graphics || !runtime.physicalDevice()
        || !runtime.getInstanceProcAddr())
        return {"RHI-VULKAN-COLD-RENDER-PASS-QUEUE"};
    if (result.renderPasses
        > std::tuple_size_v<decltype(VulkanRhiNativeCommandPayload::Impl::retainedRenderPasses)>)
        return {"RHI-VULKAN-COLD-RENDER-PASS-NATIVE-CAPACITY"};
    for (const auto* name : {"vkCreateRenderPass",
             "vkCreateImageView",
             "vkCreateFramebuffer",
             "vkDestroyRenderPass",
             "vkDestroyImageView",
             "vkDestroyFramebuffer"})
        if (!runtime.getDeviceProcAddr(name))
            return {"RHI-VULKAN-COLD-RENDER-PASS-PREPARATION-ENTRYPOINT"};
    const auto checked = rhi::OriginalRenderPassStorageContract::visit(program,
        request.storage,
        [&](const auto& operation, const auto& arguments) noexcept -> const char* {
            PassInputs scratch;
            return projectPass(*program, operation, arguments->desc(), runtime, scratch);
        });
    return checked.diagnostic ? Result{checked.diagnostic} : result;
}

bool VulkanRhiNativeCommandPayload::prepareOrdinaryRenderPasses(const rhi::GpuDevice& device,
    const rhi::OriginalRenderPassPreparationRequest& request,
    core::pmr::String& diagnostic)
{
    const auto reject = [&](const char* id) {
        diagnostic = id;
        return false;
    };
    if (!impl_ || !impl_->recordingStorage || !impl_->recordingStorage->originalProgram
        || !impl_->ordinaryJournalAliased || !impl_->retainedResourceStates
        || !impl_->retainedResourceStates->empty() || !impl_->recording || impl_->ended
        || impl_->submitted || impl_->retainedRenderPassCount || impl_->activeRenderPass.renderPass)
        return reject("RHI-VULKAN-COLD-RENDER-PASS-PREPARATION-STATE");
    const auto& program = impl_->recordingStorage->originalProgram;
    const auto result = VulkanRhiRenderPassStorageProjection::inspectPreparation(
        program, request, device, impl_->device);
    if (result.diagnostic)
        return reject(result.diagnostic);
    if (result.renderPasses > impl_->retainedRenderPasses.size())
        return reject("RHI-VULKAN-COLD-RENDER-PASS-NATIVE-CAPACITY");
    if (request.content) {
        // This direct cold traversal may propagate allocation exceptions to the
        // ordinary factory. The subsequent noexcept projection only emplaces
        // fixed-size observations into those same per-pass native objects.
        std::size_t index = 0u;
        for (const auto& operation : program->operations())
            if (operation.kind == rhi::CommandUsageKind::BeginRenderPass)
                impl_->retainedRenderPasses[index++].originalContent =
                    core::makeShared<VulkanRhiOrdinaryRenderPassContent>(operation.commandIndex);
        const auto content = rhi::OriginalRenderPassContentContract::visit(program,
            request.storage,
            *request.content,
            [&](std::size_t command,
                std::size_t operand,
                const auto& initialContent,
                const auto& initialState,
                bool stored) noexcept -> const char* {
                for (std::size_t i = 0u; i < index; ++i) {
                    auto& pass = *impl_->retainedRenderPasses[i].originalContent;
                    if (pass.commandIndex != command)
                        continue;
                    if (operand >= pass.attachments.size() || pass.attachments[operand])
                        return "RHI-VULKAN-COLD-RENDER-PASS-CONTENT-POSITION";
                    pass.attachments[operand].emplace(
                        VulkanRhiOrdinaryRenderPassContent::Attachment{
                            initialContent, initialState, stored});
                    return nullptr;
                }
                return "RHI-VULKAN-COLD-RENDER-PASS-CONTENT-POSITION";
            });
        if (content.diagnostic)
            return reject(content.diagnostic);
    }
    const auto created = rhi::OriginalRenderPassStorageContract::visit(program,
        request.storage,
        [&](const auto& operation, const auto& arguments) noexcept -> const char* {
            PassInputs inputs;
            if (const auto* id =
                    projectPass(*program, operation, arguments->desc(), impl_->device, inputs))
                return id;
            // Include the active prefix in cleanup even when native creation
            // stops halfway through the current pass.
            auto& native = impl_->retainedRenderPasses[impl_->retainedRenderPassCount++];
            if (native.originalContent)
                native.originalContent->extent = inputs.extent;
            const bool success = VulkanRhiNativeClearStorePassFactory::create(
                impl_->device, inputs.attachments.data(), arguments->desc(), inputs.extent, native);
            if (impl_->stats) {
                impl_->stats->nativeRenderPassCreateCount += native.renderPass ? 1u : 0u;
                impl_->stats->nativeFramebufferCreateCount += native.framebuffer ? 1u : 0u;
                impl_->stats->nativeRenderAttachmentViewCreateCount += native.imageViewCount;
            }
            return success ? nullptr : "RHI-VULKAN-COLD-RENDER-PASS-NATIVE-CREATION";
        });
    if (created.diagnostic) {
        for (std::uint32_t i = 0u; i < impl_->retainedRenderPassCount; ++i)
            destroyVulkanRhiNativeRenderPassResources(
                impl_->device, impl_->retainedRenderPasses[i]);
        impl_->retainedRenderPassCount = 0u;
        return reject(created.diagnostic);
    }
    if (request.recording) {
        impl_->ordinaryReadOnlyGraphics = request.contractVersion >= 5u;
        impl_->ordinaryMixedPasses =
            rhi::OriginalRenderPassPreparationContract::hasMixedPasses(request);
        const char* id = nullptr;
        impl_->ordinaryAttachmentMeter =
            rhi::CommandRecordingMeter::prepare(*program->recordingBudget(), id);
        if (id)
            return reject(id);
        // Mark the first literal observation of each parent. The approved
        // profile has exactly one cell per parent; repeated passes reuse it.
        const auto& usage = *program->originalInputs()->originalScalars()->originalUsage();
        for (std::size_t i = 0u; i < impl_->retainedRenderPassCount; ++i) {
            auto& pass = *impl_->retainedRenderPasses[i].originalContent;
            const auto& op = program->operations()[pass.commandIndex];
            for (std::size_t a = 0u; a < op.referenceCount; ++a) {
                const auto source = usage.references()[op.firstReference + a].sourceIndex;
                const auto& object =
                    *std::get<std::shared_ptr<const rhi::OriginalCommandTextureViewSource>>(
                        usage.originalSources()->sources()[source])
                         ->originalParentLease()
                         ->originalObject();
                bool earlier = false;
                for (std::size_t p = 0u; p < i; ++p) {
                    const auto& previous = *impl_->retainedRenderPasses[p].originalContent;
                    const auto& previousOp = program->operations()[previous.commandIndex];
                    for (std::size_t b = 0u; b < previousOp.referenceCount; ++b) {
                        const auto index =
                            usage.references()[previousOp.firstReference + b].sourceIndex;
                        earlier |=
                            std::get<std::shared_ptr<const rhi::OriginalCommandTextureViewSource>>(
                                usage.originalSources()->sources()[index])
                                ->originalParentLease()
                                ->originalObject()
                            == &object;
                    }
                }
                pass.attachments[a]->claimOwner = !earlier;
            }
        }
    }
    diagnostic.clear();
    return true;
}

const char*
VulkanRhiNativeCommandPayload::preparedOrdinaryRenderPassContentDiagnostic() const noexcept
{
    if (!impl_ || !impl_->recordingStorage || !impl_->recordingStorage->originalProgram)
        return "RHI-VULKAN-COLD-RENDER-PASS-CONTENT-OWNER";
    const auto& program = *impl_->recordingStorage->originalProgram;
    if (impl_->retainedRenderPassCount != program.counts().renderPasses)
        return "RHI-VULKAN-COLD-RENDER-PASS-CONTENT-UNPREPARED";
    const auto& usage = *program.originalInputs()->originalScalars()->originalUsage();
    for (std::size_t i = 0u; i < impl_->retainedRenderPassCount; ++i) {
        const auto& metadata = impl_->retainedRenderPasses[i].originalContent;
        if (!metadata)
            return "RHI-VULKAN-COLD-RENDER-PASS-CONTENT-UNPREPARED";
        if (metadata->commandIndex >= program.operations().size())
            return "RHI-VULKAN-COLD-RENDER-PASS-CONTENT-POSITION";
        const auto& operation = program.operations()[metadata->commandIndex];
        if (operation.kind != rhi::CommandUsageKind::BeginRenderPass
            || operation.referenceCount > metadata->attachments.size())
            return "RHI-VULKAN-COLD-RENDER-PASS-CONTENT-POSITION";
        for (std::size_t operand = 0u; operand < operation.referenceCount; ++operand) {
            const auto& observation = metadata->attachments[operand];
            if (!observation)
                return "RHI-VULKAN-COLD-RENDER-PASS-CONTENT-POSITION";
            const auto sourceIndex =
                usage.references()[operation.firstReference + operand].sourceIndex;
            const auto& source =
                std::get<std::shared_ptr<const rhi::OriginalCommandTextureViewSource>>(
                    usage.originalSources()->sources()[sourceIndex]);
            const auto& object = *source->originalParentLease()->originalObject();
            if (const auto* id = object.validateOriginalCommittedState(observation->initialState))
                return id;
            if (const auto* id = object.validateOriginalContent(observation->initialContent))
                return id;
        }
    }
    return nullptr;
}

bool VulkanRhiNativeCommandPayload::hasOrdinaryAttachments() const noexcept
{
    return impl_ && bool(impl_->ordinaryAttachmentMeter);
}

const char* VulkanRhiNativeCommandPayload::preflightOrdinaryAttachmentOperation(
    rhi::CommandUsageKind kind, std::uint32_t command) const noexcept
{
    if (!hasOrdinaryAttachments())
        return nullptr;
    if (const auto* id = recordingStorageDiagnostic())
        return id;
    const auto& program = *impl_->recordingStorage->originalProgram;
    if (!impl_->recording || impl_->ordinaryAttachmentSealed
        || command != impl_->ordinaryAttachmentMeter->commandCount()
        || command >= program.operations().size() || program.operations()[command].kind != kind)
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-ORDINAL";
    const auto increment = ordinaryIncrement(program, command);
    return impl_->ordinaryAttachmentMeter->preflight(increment);
}

void VulkanRhiNativeCommandPayload::consumeOrdinaryAttachmentOperation() noexcept
{
    const auto increment = ordinaryIncrement(*impl_->recordingStorage->originalProgram,
        static_cast<std::size_t>(impl_->ordinaryAttachmentMeter->commandCount()));
    (void)impl_->ordinaryAttachmentMeter->consume(increment);
}

const char* VulkanRhiNativeCommandPayload::claimOrdinaryAttachments() noexcept
{
    if (!hasOrdinaryAttachments() || impl_->ordinaryAttachmentClaimed)
        return nullptr;
    // Prevalidate every observation before proposing the first parent. All
    // claims use the existing adopted journal; rollback is owned by its command.
    if (const auto* id = preparedOrdinaryRenderPassContentDiagnostic())
        return id;
    if (const auto* id =
            visitOrdinaryImmutableBuffers(*impl_, [&](const auto& object) noexcept -> const char* {
                const auto native = vulkanRhiNativePayload(object);
                if (!native
                    || (impl_->ordinaryMixedPasses
                            ? !native->originalHostDefinedBytesMatch(object)
                            : !native->originalHostInitializationMatches(object)))
                    return "RHI-ORDINARY-GRAPHICS-IMMUTABLE-BUFFER-INITIALIZATION";
                return impl_->ordinaryMixedPasses
                    ? rhi::OriginalCommandStateTransaction::preflightOrdinaryInitializedBuffer(
                          object, *impl_->retainedResourceStates)
                    : rhi::OriginalCommandStateTransaction::preflightOrdinaryImmutableBuffer(
                          object, *impl_->retainedResourceStates);
            }))
        return id;
    if (const auto *id = visitOrdinaryAttachmentClaims(
            *impl_, [&](const auto& object, const auto& claim) noexcept {
                return rhi::OriginalCommandStateTransaction::preflightOrdinaryAttachment(
                    object, claim.initialContent, *impl_->retainedResourceStates);
            }))
        return id;
    if (const auto* id = visitOrdinaryImmutableBuffers(*impl_, [&](const auto& object) noexcept {
            return impl_->ordinaryMixedPasses
                ? rhi::OriginalCommandStateTransaction::claimOrdinaryInitializedBuffer(
                      object, *impl_->retainedResourceStates)
                : rhi::OriginalCommandStateTransaction::claimOrdinaryImmutableBuffer(
                      object, *impl_->retainedResourceStates);
        }))
        return id;
    if (const auto *id =
            visitOrdinaryAttachmentClaims(*impl_, [&](const auto& object, auto& claim) noexcept {
                return rhi::OriginalCommandStateTransaction::proposeOrdinaryAttachment(object,
                    claim.initialContent,
                    claim.finalStored,
                    *impl_->retainedResourceStates,
                    claim.proposed,
                    claim.pending);
            }))
        return id;
    impl_->ordinaryAttachmentClaimed = true;
    return nullptr;
}

const char* VulkanRhiNativeCommandPayload::validateOrdinaryAttachmentsPending() const noexcept
{
    if (!hasOrdinaryAttachments())
        return nullptr;
    if (!impl_->ordinaryAttachmentClaimed)
        return "RHI-ORDINARY-ATTACHMENT-CONTENT-UNCLAIMED";
    if (const auto* id =
            visitOrdinaryImmutableBuffers(*impl_, [&](const auto& object) noexcept -> const char* {
                const bool pending = impl_->ordinaryMixedPasses
                    ? rhi::OriginalCommandStateTransaction::ordinaryInitializedBufferPending(
                          object, *impl_->retainedResourceStates)
                    : rhi::OriginalCommandStateTransaction::ordinaryImmutableBufferPending(
                          object, *impl_->retainedResourceStates);
                return pending ? nullptr : "RHI-ORDINARY-GRAPHICS-IMMUTABLE-BUFFER-PENDING";
            }))
        return id;
    return visitOrdinaryAttachmentClaims(
        *impl_, [&](const auto& object, const auto& claim) noexcept -> const char* {
            return claim.pending
                ? rhi::OriginalCommandStateTransaction::validateOrdinaryAttachmentPending(object,
                      claim.initialContent,
                      *impl_->retainedResourceStates,
                      claim.proposed,
                      *claim.pending)
                : "RHI-ORDINARY-ATTACHMENT-CONTENT-PENDING";
        });
}

const char* VulkanRhiNativeCommandPayload::completeOrdinaryAttachments() noexcept
{
    if (!hasOrdinaryAttachments())
        return nullptr;
    if (!impl_->ordinaryAttachmentSealed)
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-INCOMPLETE";
    if (const auto* id = validateOrdinaryAttachmentsPending())
        return id;
    return visitOrdinaryAttachmentClaims(
        *impl_, [&](const auto& object, const auto& claim) noexcept {
            return rhi::OriginalCommandStateTransaction::completeOrdinaryAttachment(object,
                claim.initialContent,
                *impl_->retainedResourceStates,
                claim.proposed,
                *claim.pending);
        });
}

const char* VulkanRhiNativeCommandPayload::preflightOrdinaryAttachmentTransition(
    const rhi::GpuTexture& object,
    const rhi::ResourceBarrierDesc& descriptor,
    std::uint32_t command) const noexcept
{
    if (const auto* id =
            preflightOrdinaryAttachmentOperation(rhi::CommandUsageKind::TextureBarrier, command))
        return id;
    if (impl_->activeRenderPass.renderPass)
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-BARRIER-IN-PASS";
    const auto& program = *impl_->recordingStorage->originalProgram;
    const auto& operation = program.operations()[command];
    const auto* input = program.originalInputs()->descriptorAt(command);
    const auto* expected = input ? std::get_if<rhi::ResourceDependencyArguments>(input) : nullptr;
    if (!expected || !expected->matches(rhi::CommandUsageKind::TextureBarrier, descriptor)
        || operation.referenceCount != 1u)
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-BARRIER-JOIN";
    const auto& usage = *program.originalInputs()->originalScalars()->originalUsage();
    const auto index = usage.references()[operation.firstReference].sourceIndex;
    const auto* lease = std::get_if<std::shared_ptr<const rhi::OriginalCommandTextureLease>>(
        &usage.originalSources()->sources()[index]);
    if (!lease || (*lease)->originalObject() != &object)
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-BARRIER-SOURCE";
    return rhi::OriginalCommandStateTransaction::ordinaryAttachmentState(object,
               descriptor.textureSubresources,
               descriptor.before,
               *impl_->retainedResourceStates)
        ? nullptr
        : "RHI-ORDINARY-ATTACHMENT-RECORDING-STATE";
}

const char* VulkanRhiNativeCommandPayload::recordOrdinaryRenderPassBegin(
    std::uint32_t command, const rhi::RenderPassDesc& descriptor) noexcept
{
    if (!hasOrdinaryAttachments())
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-OPT-IN";
    if (const auto* id =
            preflightOrdinaryAttachmentOperation(rhi::CommandUsageKind::BeginRenderPass, command))
        return id;
    const auto& program = *impl_->recordingStorage->originalProgram;
    const auto& arguments = std::get<std::shared_ptr<const rhi::RenderPassArguments>>(
        *program.originalInputs()->descriptorAt(command));
    if (!arguments->matches(descriptor) || impl_->activeRenderPass.renderPass)
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-PASS-JOIN";
    if (const auto* id = claimOrdinaryAttachments())
        return id;
    if (const auto* id = validateOrdinaryAttachmentsPending())
        return id;
    for (std::size_t i = 0u; i < impl_->retainedRenderPassCount; ++i) {
        auto& native = impl_->retainedRenderPasses[i];
        auto& pass = *native.originalContent;
        if (pass.commandIndex != command)
            continue;
        if (pass.began || !native.renderPass || !native.framebuffer)
            return "RHI-ORDINARY-ATTACHMENT-RECORDING-NATIVE-PASS";
        const auto& operation = program.operations()[command];
        const auto& usage = *program.originalInputs()->originalScalars()->originalUsage();
        for (std::size_t a = 0u; a < operation.referenceCount; ++a) {
            const auto index = usage.references()[operation.firstReference + a].sourceIndex;
            const auto& source =
                std::get<std::shared_ptr<const rhi::OriginalCommandTextureViewSource>>(
                    usage.originalSources()->sources()[index]);
            const auto required = a < descriptor.colorAttachments.size()
                ? rhi::ResourceState::ColorAttachment
                : rhi::ResourceState::DepthAttachment;
            if (!rhi::OriginalCommandStateTransaction::ordinaryAttachmentState(
                    *source->originalParentLease()->originalObject(),
                    pass.attachments[a]->initialContent.range(),
                    required,
                    *impl_->retainedResourceStates))
                return "RHI-ORDINARY-ATTACHMENT-RECORDING-PASS-STATE";
        }
        const auto begin = reinterpret_cast<PFN_vkCmdBeginRenderPass>(
            impl_->device.getDeviceProcAddr("vkCmdBeginRenderPass"));
        if (!begin)
            return "RHI-ORDINARY-ATTACHMENT-RECORDING-ENTRYPOINT";
        core::pmr::String diagnostic;
        if (!flushPendingBarriers(diagnostic))
            return "RHI-ORDINARY-ATTACHMENT-RECORDING-BARRIER-FLUSH";
        std::array<VkClearValue, VulkanRhiNativeRenderPassResources::kMaxImageViews> clears{};
        for (std::size_t a = 0u; a < descriptor.colorAttachments.size(); ++a) {
            const auto& c = descriptor.colorAttachments[a].clearColor;
            clears[a].color = {{c.r, c.g, c.b, c.a}};
        }
        if (descriptor.hasDepthStencilAttachment)
            clears[descriptor.colorAttachments.size()].depthStencil = {
                descriptor.depthStencilAttachment.depthClearValue,
                descriptor.depthStencilAttachment.stencilClearValue};
        VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        info.renderPass = native.renderPass;
        info.framebuffer = native.framebuffer;
        info.renderArea.extent = {pass.extent.width, pass.extent.height};
        info.clearValueCount = static_cast<std::uint32_t>(operation.referenceCount);
        info.pClearValues = clears.data();
        begin(impl_->commandBuffer, &info, VK_SUBPASS_CONTENTS_INLINE);
        impl_->activeRenderPass = native;
        impl_->originalRenderPassBorrowed = true;
        impl_->ordinaryGraphicsPipeline = nullptr;
        impl_->ordinaryGraphicsDescriptor = nullptr;
        impl_->ordinaryGraphicsViewport = impl_->ordinaryGraphicsScissor = false;
        pass.began = true;
        consumeOrdinaryAttachmentOperation();
        if (impl_->stats) {
            ++impl_->stats->nativeCommandBufferRecordCount;
            ++impl_->stats->nativeRenderPassBeginRecordCount;
        }
        return nullptr;
    }
    return "RHI-ORDINARY-ATTACHMENT-RECORDING-NATIVE-PASS";
}

const char* VulkanRhiNativeCommandPayload::recordOrdinaryRenderPassEnd(
    std::uint32_t command) noexcept
{
    if (!hasOrdinaryAttachments())
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-OPT-IN";
    if (const auto* id =
            preflightOrdinaryAttachmentOperation(rhi::CommandUsageKind::EndRenderPass, command))
        return id;
    auto& active = impl_->activeRenderPass;
    if (!impl_->originalRenderPassBorrowed || !active.originalContent
        || !active.originalContent->began || active.originalContent->ended)
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-PASS-ORDER";
    core::pmr::String diagnostic;
    const auto metadata = active.originalContent;
    if (!recordRenderPassEnd(diagnostic))
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-NATIVE-END";
    metadata->ended = true;
    consumeOrdinaryAttachmentOperation();
    return nullptr;
}

const char* VulkanRhiNativeCommandPayload::recordOrdinaryGraphicsCommand(std::uint32_t command,
    const rhi::CommandScalarArguments& scalar,
    const rhi::RenderPipeline* incomingPipeline,
    const rhi::DescriptorSet* incomingSet) noexcept
{
    using K = rhi::CommandUsageKind;
    if (hasOrdinaryAttachments() && !impl_->ordinaryReadOnlyGraphics)
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-COMMAND-PROFILE";
    if (!hasOrdinaryAttachments())
        return "RHI-ORDINARY-GRAPHICS-RECORDING-OPT-IN";
    if (const auto* id = preflightOrdinaryAttachmentOperation(scalar.kind(), command))
        return id;
    if (!impl_->originalRenderPassBorrowed || !impl_->activeRenderPass.renderPass)
        return "RHI-ORDINARY-GRAPHICS-PASS-ORDER";
    const auto& program = *impl_->recordingStorage->originalProgram;
    const auto& scalars = *program.originalInputs()->originalScalars();
    const auto& expected = scalars.originalArguments()->records()[command];
    if (!expected.scalar.matches(scalar) || expected.offsetCount || expected.byteCount)
        return "RHI-ORDINARY-GRAPHICS-ORIGINAL-ARGUMENTS";
    if (const auto* id = validateOrdinaryAttachmentsPending())
        return id;
    core::pmr::String diagnostic;
    switch (scalar.kind()) {
    case K::BindGraphicsPipeline: {
        const auto& binding = std::get<rhi::OriginalCommandPipelineBinding>(
            *program.originalInputs()->descriptorAt(command));
        const auto& source =
            std::get<std::shared_ptr<const rhi::OriginalCommandGraphicsPipelineSource>>(
                scalars.originalUsage()->originalSources()->sources()[binding.sourceIndex]);
        if (source->originalObject() != incomingPipeline
            || rhi::OriginalCommandGraphicsPipelineSource::validateOriginal(source))
            return "RHI-ORDINARY-GRAPHICS-ORIGINAL-PIPELINE";
        const auto native = vulkanRhiNativePayload(*incomingPipeline);
        if (!native || !recordGraphicsPipelineBind(*native, diagnostic))
            return "RHI-ORDINARY-GRAPHICS-NATIVE-PIPELINE";
        impl_->ordinaryGraphicsPipeline = incomingPipeline;
        impl_->ordinaryGraphicsDescriptor = nullptr;
        impl_->ordinaryGraphicsViewport = impl_->ordinaryGraphicsScissor = false;
        break;
    }
    case K::BindRenderDescriptor: {
        const auto& binding = std::get<rhi::OriginalCommandDescriptorBinding>(
            *program.originalInputs()->descriptorAt(command));
        const auto& sources = scalars.originalUsage()->originalSources()->sources();
        const auto& pipeline =
            std::get<std::shared_ptr<const rhi::OriginalCommandGraphicsPipelineSource>>(
                sources[binding.pipelineSourceIndex]);
        const auto& source =
            std::get<std::shared_ptr<const rhi::OriginalCommandDescriptorSetSource>>(
                sources[binding.sourceIndex]);
        if (source->originalObject() != incomingSet
            || pipeline->originalObject() != impl_->ordinaryGraphicsPipeline)
            return "RHI-ORDINARY-GRAPHICS-ORIGINAL-DESCRIPTOR";
        const auto native = vulkanOriginalGraphicsDescriptorPayload(source);
        if (!native
            || !recordDescriptorSetBind(
                *native, source->frozenLogicalSet(), nullptr, 0u, diagnostic))
            return "RHI-ORDINARY-GRAPHICS-NATIVE-DESCRIPTOR";
        impl_->ordinaryGraphicsDescriptor = incomingSet;
        break;
    }
    case K::SetViewport:
        if (!impl_->ordinaryGraphicsPipeline
            || !recordSetViewport(*scalar.get<rhi::ViewportState>(), diagnostic))
            return "RHI-ORDINARY-GRAPHICS-NATIVE-VIEWPORT";
        impl_->ordinaryGraphicsViewport = true;
        break;
    case K::SetScissor:
        if (!impl_->ordinaryGraphicsPipeline
            || !recordSetScissor(*scalar.get<rhi::ScissorState>(), diagnostic))
            return "RHI-ORDINARY-GRAPHICS-NATIVE-SCISSOR";
        impl_->ordinaryGraphicsScissor = true;
        break;
    case K::Draw: {
        const auto& draw = *scalar.get<rhi::CommandScalarArguments::Draw>();
        if (!impl_->ordinaryGraphicsPipeline || !impl_->ordinaryGraphicsDescriptor
            || !impl_->ordinaryGraphicsViewport || !impl_->ordinaryGraphicsScissor)
            return "RHI-ORDINARY-GRAPHICS-DRAW-STATE";
        if (!recordDraw(
                draw.vertices, draw.instances, draw.firstVertex, draw.firstInstance, diagnostic))
            return "RHI-ORDINARY-GRAPHICS-NATIVE-DRAW";
        break;
    }
    default:
        return "RHI-ORDINARY-GRAPHICS-COMMAND-PROFILE";
    }
    consumeOrdinaryAttachmentOperation();
    return nullptr;
}

const char* VulkanRhiNativeCommandPayload::sealOrdinaryAttachments(std::uint32_t command) noexcept
{
    if (!hasOrdinaryAttachments())
        return nullptr;
    if (const auto* id =
            preflightOrdinaryAttachmentOperation(rhi::CommandUsageKind::Finish, command))
        return id;
    if (impl_->activeRenderPass.renderPass || impl_->ordinaryComputeActive
        || impl_->ordinaryTransferActive
        || command + 1u != impl_->recordingStorage->originalProgram->operations().size())
        return "RHI-ORDINARY-ATTACHMENT-RECORDING-INCOMPLETE";
    for (std::size_t i = 0u; i < impl_->retainedRenderPassCount; ++i)
        if (!impl_->retainedRenderPasses[i].originalContent->ended)
            return "RHI-ORDINARY-ATTACHMENT-RECORDING-INCOMPLETE";
    if (const auto* id = validateOrdinaryAttachmentsPending())
        return id;
    consumeOrdinaryAttachmentOperation();
    impl_->ordinaryAttachmentMeter->seal();
    impl_->ordinaryAttachmentSealed = true;
    return nullptr;
}

bool VulkanRhiNativeCommandPayload::hasOrdinaryMixedPasses() const noexcept
{
    return hasOrdinaryAttachments() && impl_->ordinaryMixedPasses;
}

const char* VulkanRhiNativeCommandPayload::preflightOrdinaryBufferTransition(
    const rhi::GpuBuffer& object,
    const rhi::ResourceBarrierDesc& descriptor,
    std::uint32_t command) const noexcept
{
    using K = rhi::CommandUsageKind;
    if (!hasOrdinaryMixedPasses())
        return "RHI-ORDINARY-MIXED-RECORDING-OPT-IN";
    if (const auto* id = preflightOrdinaryAttachmentOperation(K::BufferBarrier, command))
        return id;
    if (impl_->activeRenderPass.renderPass || impl_->ordinaryComputeActive
        || impl_->ordinaryTransferActive)
        return "RHI-ORDINARY-MIXED-BARRIER-IN-PASS";
    const auto& program = *impl_->recordingStorage->originalProgram;
    const auto& operation = program.operations()[command];
    const auto* input = program.originalInputs()->descriptorAt(command);
    const auto* expected = input ? std::get_if<rhi::ResourceDependencyArguments>(input) : nullptr;
    if (!expected || !expected->matches(K::BufferBarrier, descriptor)
        || operation.referenceCount != 1u)
        return "RHI-ORDINARY-MIXED-BUFFER-BARRIER-JOIN";
    const auto& usage = *program.originalInputs()->originalScalars()->originalUsage();
    const auto index = usage.references()[operation.firstReference].sourceIndex;
    const auto* lease = std::get_if<std::shared_ptr<const rhi::OriginalCommandBufferLease>>(
        &usage.originalSources()->sources()[index]);
    return lease && (*lease)->originalObject() == &object
        ? nullptr
        : "RHI-ORDINARY-MIXED-BUFFER-BARRIER-SOURCE";
}

const char* VulkanRhiNativeCommandPayload::recordOrdinaryMixedCommand(std::uint32_t command,
    const rhi::CommandScalarArguments& scalar,
    const rhi::ComputePipeline* incomingPipeline,
    const rhi::DescriptorSet* incomingSet,
    const rhi::TextureToBufferCopyDesc* incomingCopy) noexcept
{
    using K = rhi::CommandUsageKind;
    if (!hasOrdinaryMixedPasses())
        return "RHI-ORDINARY-MIXED-RECORDING-OPT-IN";
    if (const auto* id = preflightOrdinaryAttachmentOperation(scalar.kind(), command))
        return id;
    if (impl_->activeRenderPass.renderPass)
        return "RHI-ORDINARY-MIXED-PASS-ORDER";
    const auto& program = *impl_->recordingStorage->originalProgram;
    const auto& scalars = *program.originalInputs()->originalScalars();
    const auto& expected = scalars.originalArguments()->records()[command];
    if (!expected.scalar.matches(scalar) || expected.offsetCount || expected.byteCount)
        return "RHI-ORDINARY-MIXED-ORIGINAL-ARGUMENTS";
    if (const auto* id = claimOrdinaryAttachments())
        return id;
    if (const auto* id = validateOrdinaryAttachmentsPending())
        return id;
    core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
    const auto& sources = scalars.originalUsage()->originalSources()->sources();
    switch (scalar.kind()) {
    case K::BeginComputePass:
    case K::BeginTransferPass:
        if (impl_->ordinaryComputeActive || impl_->ordinaryTransferActive)
            return "RHI-ORDINARY-MIXED-PASS-ORDER";
        if (!flushPendingBarriers(diagnostic))
            return "RHI-ORDINARY-MIXED-BARRIER-FLUSH";
        impl_->ordinaryComputeActive = scalar.kind() == K::BeginComputePass;
        impl_->ordinaryTransferActive = scalar.kind() == K::BeginTransferPass;
        impl_->ordinaryComputePipeline = nullptr;
        impl_->ordinaryComputeDescriptor = nullptr;
        break;
    case K::EndComputePass:
        if (!impl_->ordinaryComputeActive)
            return "RHI-ORDINARY-MIXED-PASS-ORDER";
        impl_->ordinaryComputeActive = false;
        impl_->ordinaryComputePipeline = nullptr;
        impl_->ordinaryComputeDescriptor = nullptr;
        break;
    case K::EndTransferPass:
        if (!impl_->ordinaryTransferActive)
            return "RHI-ORDINARY-MIXED-PASS-ORDER";
        impl_->ordinaryTransferActive = false;
        break;
    case K::BindComputePipeline: {
        const auto& binding = std::get<rhi::OriginalCommandPipelineBinding>(
            *program.originalInputs()->descriptorAt(command));
        const auto& source =
            std::get<std::shared_ptr<const rhi::OriginalCommandComputePipelineSource>>(
                sources[binding.sourceIndex]);
        if (!impl_->ordinaryComputeActive || source->originalObject() != incomingPipeline
            || rhi::OriginalCommandComputePipelineSource::validateOriginal(source))
            return "RHI-ORDINARY-MIXED-ORIGINAL-PIPELINE";
        const auto native = vulkanRhiNativePayload(*incomingPipeline);
        if (!native || !recordComputePipelineBind(*native, diagnostic))
            return "RHI-ORDINARY-MIXED-NATIVE-PIPELINE";
        impl_->ordinaryComputePipeline = incomingPipeline;
        impl_->ordinaryComputeDescriptor = nullptr;
        break;
    }
    case K::BindComputeDescriptor: {
        const auto& binding = std::get<rhi::OriginalCommandDescriptorBinding>(
            *program.originalInputs()->descriptorAt(command));
        const auto& pipeline =
            std::get<std::shared_ptr<const rhi::OriginalCommandComputePipelineSource>>(
                sources[binding.pipelineSourceIndex]);
        const auto& source =
            std::get<std::shared_ptr<const rhi::OriginalCommandDescriptorSetSource>>(
                sources[binding.sourceIndex]);
        if (!impl_->ordinaryComputeActive || source->sourceContractVersion() != 7u
            || source->originalObject() != incomingSet
            || pipeline->originalObject() != impl_->ordinaryComputePipeline)
            return "RHI-ORDINARY-MIXED-ORIGINAL-DESCRIPTOR";
        const auto native = vulkanOriginalSynchronousDescriptorPayload(source);
        if (!native
            || !recordDescriptorSetBind(
                *native, source->frozenLogicalSet(), nullptr, 0u, diagnostic))
            return "RHI-ORDINARY-MIXED-NATIVE-DESCRIPTOR";
        impl_->ordinaryComputeDescriptor = incomingSet;
        break;
    }
    case K::Dispatch: {
        if (!impl_->ordinaryComputeActive || !impl_->ordinaryComputePipeline
            || !impl_->ordinaryComputeDescriptor)
            return "RHI-ORDINARY-MIXED-DISPATCH-STATE";
        const auto& dispatch = *scalar.get<rhi::CommandScalarArguments::Dispatch>();
        if (!recordDispatch(dispatch.x, dispatch.y, dispatch.z, diagnostic))
            return "RHI-ORDINARY-MIXED-NATIVE-DISPATCH";
        break;
    }
    case K::TextureToBufferCopy: {
        const auto* copy = std::get_if<rhi::TransferCopyArguments>(
            program.originalInputs()->descriptorAt(command));
        if (!impl_->ordinaryTransferActive || !copy || !incomingCopy
            || !copy->matches(*incomingCopy))
            return "RHI-ORDINARY-MIXED-ORIGINAL-COPY";
        const auto& operation = program.operations()[command];
        const auto& usage = *scalars.originalUsage();
        const auto& source = std::get<std::shared_ptr<const rhi::OriginalCommandTextureLease>>(
            sources[usage.references()[operation.firstReference].sourceIndex]);
        const auto& destination = std::get<std::shared_ptr<const rhi::OriginalCommandBufferLease>>(
            sources[usage.references()[operation.firstReference + 1u].sourceIndex]);
        if (destination->originalObject()->gpuTransferWritesSealed()
            || !rhi::OriginalCommandStateTransaction::ordinaryAttachmentState(
                *source->originalObject(),
                incomingCopy->textureSubresources,
                rhi::ResourceState::CopySrc,
                *impl_->retainedResourceStates)
            || !rhi::OriginalCommandStateTransaction::ordinaryBufferState(
                *destination->originalObject(),
                rhi::ResourceState::CopyDst,
                *impl_->retainedResourceStates))
            return "RHI-ORDINARY-MIXED-COPY-STATE";
        const auto nativeSource = vulkanRhiNativePayload(*source->originalObject());
        const auto nativeDestination = vulkanRhiNativePayload(*destination->originalObject());
        if (!nativeSource || !nativeDestination
            || !recordImageToBufferCopyImpl(
                *nativeSource, *nativeDestination, *incomingCopy, diagnostic, true))
            return "RHI-ORDINARY-MIXED-NATIVE-COPY";
        break;
    }
    default:
        return "RHI-ORDINARY-MIXED-COMMAND-PROFILE";
    }
    consumeOrdinaryAttachmentOperation();
    return nullptr;
}

} // namespace arp::rhi_vulkan
