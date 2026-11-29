// Compile volk once within the existing backend runtime. Keep its global symbols private.
#define VOLK_IMPLEMENTATION
#include "rhi/backends/vulkan/vulkan_runtime.h"

#include "core/io/atomic_file_service.h"
#include "core/io/file_io.h"
#include "core/memory/cpu_allocator.h"
#include "rhi/backends/vulkan/vulkan_command_domain.h"
#include "rhi/backends/vulkan/vulkan_original_device_native_loss.h"
#include "rhi/backends/vulkan/vulkan_pipeline_cache_identity.h"
#include "rhi/semantics/native_command_lowering.h"
#include "rhi/semantics/query_lowering.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <mutex>
#include <new>
#include <string_view>
#include <thread>
#include <utility>
#include <volk.h>

namespace arp::rhi_vulkan {

namespace {
struct DispatchEntry {
    const char* name;
    std::size_t offset;
};

template <typename Function>
constexpr DispatchEntry dispatchEntry(const char* name, std::size_t offset) noexcept
{
    static_assert(sizeof(Function) == sizeof(PFN_vkVoidFunction));
    return {name, offset};
}

#define ARP_VOLK_ENTRY(Table, Name) dispatchEntry<PFN_##Name>(#Name, offsetof(Table, Name)),
constexpr DispatchEntry instanceEntries[] = {
#define ARP_VOLK_INSTANCE_ENTRIES
#include "vulkan_dispatch_entries.inc"
#undef ARP_VOLK_INSTANCE_ENTRIES
};
constexpr DispatchEntry deviceEntries[] = {
#define ARP_VOLK_DEVICE_ENTRIES
#include "vulkan_dispatch_entries.inc"
#undef ARP_VOLK_DEVICE_ENTRIES
};
#undef ARP_VOLK_ENTRY

template <typename Table, std::size_t Size>
PFN_vkVoidFunction findEntry(
    const Table& table, const DispatchEntry (&entries)[Size], const char* name) noexcept
{
    static_assert(std::is_standard_layout_v<Table>);
    if (!name)
        return nullptr;
    const auto* entry = std::lower_bound(std::begin(entries),
        std::end(entries),
        name,
        [](const DispatchEntry& candidate, const char* key) {
            return std::strcmp(candidate.name, key) < 0;
        });
    if (entry == std::end(entries) || std::strcmp(entry->name, name) != 0)
        return nullptr;
    PFN_vkVoidFunction result = nullptr;
    std::memcpy(
        &result, reinterpret_cast<const unsigned char*>(&table) + entry->offset, sizeof(result));
    return result;
}

template <typename Fn> Fn functionFrom(PFN_vkVoidFunction value)
{
    Fn result = nullptr;
    static_assert(sizeof(result) == sizeof(value), "unexpected Vulkan function pointer size");
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

} // namespace

VkResult VulkanRhiRuntime::initializeLoader() noexcept
{
    // Thread-safe, once per module, never retried by dispatch accessors.
    static const VkResult result = volkInitialize();
    return result;
}

PFN_vkGetInstanceProcAddr VulkanRhiRuntime::instanceResolver() noexcept
{
    return vkGetInstanceProcAddr;
}

VulkanInstanceDispatch::VulkanInstanceDispatch(
    VkInstance instance, PFN_vkGetInstanceProcAddr resolve)
{
    if (!instance || !resolve)
        return;

    struct Context {
        VkInstance instance;
        PFN_vkGetInstanceProcAddr resolve;
    } context{instance, resolve};

    volkGenLoadInstanceTable(&table_, &context, [](void* opaque, const char* name) {
        const auto& source = *static_cast<const Context*>(opaque);
        return source.resolve(source.instance, name);
    });
}

PFN_vkVoidFunction VulkanInstanceDispatch::find(const char* name) const noexcept
{
    return findEntry(table_, instanceEntries, name);
}

VulkanDeviceDispatch::VulkanDeviceDispatch(VkDevice device, PFN_vkGetDeviceProcAddr resolve)
{
    if (!device || !resolve)
        return;

    struct Context {
        VkDevice device;
        PFN_vkGetDeviceProcAddr resolve;
    } context{device, resolve};

    volkGenLoadDeviceTable(&table_, &context, [](void* opaque, const char* name) {
        const auto& source = *static_cast<const Context*>(opaque);
        return source.resolve(source.device, name);
    });
}

PFN_vkVoidFunction VulkanDeviceDispatch::find(const char* name) const noexcept
{
    return findEntry(table_, deviceEntries, name);
}

VulkanDescriptorIndexingFeatures VulkanDescriptorIndexingFeatures::capture(
    const VkPhysicalDeviceFeatures& core, const VkPhysicalDeviceVulkan12Features& indexed) noexcept
{
    VulkanDescriptorIndexingFeatures result;
    result.dynamicallyUniform = {{core.shaderSampledImageArrayDynamicIndexing == VK_TRUE,
        core.shaderStorageImageArrayDynamicIndexing == VK_TRUE,
        core.shaderUniformBufferArrayDynamicIndexing == VK_TRUE,
        core.shaderStorageBufferArrayDynamicIndexing == VK_TRUE}};
    result.nonUniform = {{indexed.shaderSampledImageArrayNonUniformIndexing == VK_TRUE,
        indexed.shaderStorageImageArrayNonUniformIndexing == VK_TRUE,
        indexed.shaderUniformBufferArrayNonUniformIndexing == VK_TRUE,
        indexed.shaderStorageBufferArrayNonUniformIndexing == VK_TRUE}};
    result.descriptorIndexing = indexed.descriptorIndexing == VK_TRUE;
    result.vertexStoresAndAtomics = core.vertexPipelineStoresAndAtomics == VK_TRUE;
    result.fragmentStoresAndAtomics = core.fragmentStoresAndAtomics == VK_TRUE;
    return result;
}

void VulkanDescriptorIndexingFeatures::applyTo(
    VkPhysicalDeviceFeatures& core, VkPhysicalDeviceVulkan12Features& indexed) const noexcept
{
    core.shaderSampledImageArrayDynamicIndexing = dynamicallyUniform[0] ? VK_TRUE : VK_FALSE;
    core.shaderStorageImageArrayDynamicIndexing = dynamicallyUniform[1] ? VK_TRUE : VK_FALSE;
    core.shaderUniformBufferArrayDynamicIndexing = dynamicallyUniform[2] ? VK_TRUE : VK_FALSE;
    core.shaderStorageBufferArrayDynamicIndexing = dynamicallyUniform[3] ? VK_TRUE : VK_FALSE;
    indexed.shaderSampledImageArrayNonUniformIndexing = nonUniform[0] ? VK_TRUE : VK_FALSE;
    indexed.shaderStorageImageArrayNonUniformIndexing = nonUniform[1] ? VK_TRUE : VK_FALSE;
    indexed.shaderUniformBufferArrayNonUniformIndexing = nonUniform[2] ? VK_TRUE : VK_FALSE;
    indexed.shaderStorageBufferArrayNonUniformIndexing = nonUniform[3] ? VK_TRUE : VK_FALSE;
    indexed.descriptorIndexing = descriptorIndexing ? VK_TRUE : VK_FALSE;
    core.vertexPipelineStoresAndAtomics = vertexStoresAndAtomics ? VK_TRUE : VK_FALSE;
    core.fragmentStoresAndAtomics = fragmentStoresAndAtomics ? VK_TRUE : VK_FALSE;
}

bool VulkanDescriptorIndexingFeatures::subsetOf(
    const VulkanDescriptorIndexingFeatures& supported) const noexcept
{
    for (std::size_t i = 0; i < dynamicallyUniform.size(); ++i)
        if ((dynamicallyUniform[i] && !supported.dynamicallyUniform[i])
            || (nonUniform[i] && !supported.nonUniform[i]))
            return false;
    return (!descriptorIndexing || supported.descriptorIndexing)
        && (!vertexStoresAndAtomics || supported.vertexStoresAndAtomics)
        && (!fragmentStoresAndAtomics || supported.fragmentStoresAndAtomics);
}

struct VulkanRhiRuntime::Impl {
    explicit Impl(VulkanRhiRuntimeDesc runtimeDesc) : desc(std::move(runtimeDesc))
    {
        if (desc.queueFamilyCount == 0) {
            desc.queueFamilyCount = 1;
        }
        instance = desc.instance;
        physicalDevice = desc.physicalDevice;
        logicalDevice = desc.logicalDevice;
        graphicsQueue = desc.graphicsQueue;
        presentQueue = desc.presentQueue;
        surface = desc.surface;

        if (!desc.enableSyntheticRuntime) {
            if (!desc.nativeOwner) {
                admissionDiagnostic = "RHI-VULKAN-RUNTIME-OWNER-MISSING";
                return;
            }
            if (!instance || !physicalDevice || !logicalDevice
                || desc.nativeOwner->nativeInstance() != instance
                || desc.nativeOwner->nativePhysicalDevice() != physicalDevice
                || desc.nativeOwner->nativeDevice() != logicalDevice) {
                admissionDiagnostic = "RHI-VULKAN-RUNTIME-OWNER-MISMATCH";
                return;
            }
            if (!desc.getInstanceProcAddr || !desc.getDeviceProcAddr) {
                admissionDiagnostic = "RHI-DEVICE-NATIVE-RUNTIME-UNAVAILABLE";
                return;
            }
            instanceDispatch = VulkanInstanceDispatch(instance, desc.getInstanceProcAddr);
            deviceDispatch = VulkanDeviceDispatch(logicalDevice, desc.getDeviceProcAddr);
            nativeAdmitted = true;
            queryCommandDispatch();
            queryNativeRuntimeDetails();
            return;
        }

        memory.memoryTypeCount = 0;
        if (desc.hasDeviceLocalMemory) {
            memory.memoryTypes[memory.memoryTypeCount++].propertyFlags =
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        }
        if (desc.hasHostVisibleMemory) {
            memory.memoryTypes[memory.memoryTypeCount++].propertyFlags =
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        }

        capabilities.minImageCount = 2;
        capabilities.maxImageCount = 3;
        capabilities.currentExtent = {320, 180};
        capabilities.minImageExtent = {1, 1};
        capabilities.maxImageExtent = {8192, 8192};

        formats.push_back({
            VK_FORMAT_B8G8R8A8_UNORM,
            VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
        });
        presentModes.push_back(VK_PRESENT_MODE_FIFO_KHR);
        queryNativeRuntimeDetails();
    }

    ~Impl()
    {
        if (!nativeAdmitted)
            return;
        finishPipelineCache();
        commands.framebufferCache.clearIdle([&](auto& resources) {
            (void)destroyVulkanRhiUncachedRenderPassResources(logicalDevice,
                functionFrom<PFN_vkDestroyFramebuffer>(deviceDispatch.find("vkDestroyFramebuffer")),
                functionFrom<PFN_vkDestroyImageView>(deviceDispatch.find("vkDestroyImageView")),
                functionFrom<PFN_vkDestroyRenderPass>(deviceDispatch.find("vkDestroyRenderPass")),
                commands.renderPassCache,
                resources);
        });
        commands.renderPassCache.clearIdle(logicalDevice,
            functionFrom<PFN_vkDestroyRenderPass>(deviceDispatch.find("vkDestroyRenderPass")));
        const auto destroyFence = functionFrom<PFN_vkDestroyFence>(
            desc.getDeviceProcAddr && logicalDevice ? deviceDispatch.find("vkDestroyFence")
                                                    : nullptr);
        if (destroyFence) {
            for (auto fence : commands.reusableFences)
                if (fence)
                    destroyFence(logicalDevice, fence, nullptr);
            for (auto& entry : presentFences)
                if (entry.fence)
                    destroyFence(logicalDevice, entry.fence, nullptr);
        }
        const auto destroyPool =
            functionFrom<PFN_vkDestroyCommandPool>(deviceDispatch.find("vkDestroyCommandPool"));
        if (destroyPool) {
            for (const auto& entry : commands.reusableCommands)
                if (entry.commandPool)
                    destroyPool(logicalDevice, entry.commandPool, nullptr);
            for (const auto& entry : commands.reusableGraphicsSections)
                if (entry.commandPool)
                    destroyPool(logicalDevice, entry.commandPool, nullptr);
        }
    }

    struct PresentFenceEntry {
        VkFence fence = VK_NULL_HANDLE;
        std::uint64_t token = 0;
        bool abandoned = false;
        bool completed = false;
    };

    void ensurePipelineCache()
    {
        if (pipelineCacheAttempted)
            return;
        pipelineCacheAttempted = true;
        if (desc.enableSyntheticRuntime) {
            pipelineCacheStatus = "SyntheticNoDriverCache";
            return;
        }
        if (!timestampFacts.propertiesQueried) {
            pipelineCacheStatus = "EquivalentUncached:IdentityQueryUnavailable";
            return;
        }
        const auto create =
            functionFrom<PFN_vkCreatePipelineCache>(deviceDispatch.find("vkCreatePipelineCache"));
        const auto destroy =
            functionFrom<PFN_vkDestroyPipelineCache>(deviceDispatch.find("vkDestroyPipelineCache"));
        if (!create || !destroy) {
            pipelineCacheStatus = "EquivalentUncached:EntryUnavailable";
            return;
        }
        if (const auto* path = std::getenv("ARP_VULKAN_PIPELINE_CACHE_PATH"); path && *path)
            pipelineCachePath = path;
        else if (const auto* base = std::getenv("LOCALAPPDATA"); base && *base) {
            pipelineCachePath = base;
            pipelineCachePath += "/arp/pipeline-cache/";
            char number[32];
            for (const auto value : {physicalDeviceProperties.vendorID,
                     physicalDeviceProperties.deviceID,
                     physicalDeviceProperties.driverVersion}) {
                const auto result = std::to_chars(number, number + sizeof(number), value, 16);
                pipelineCachePath.append(number, result.ptr);
                pipelineCachePath += '-';
            }
            for (const auto value : physicalDeviceProperties.pipelineCacheUUID) {
                constexpr char digits[] = "0123456789abcdef";
                pipelineCachePath += digits[value >> 4];
                pipelineCachePath += digits[value & 15];
            }
            pipelineCachePath += ".bin";
        }
        core::BinaryFileReadResult input;
        if (!pipelineCachePath.empty())
            input = core::readBinaryFile(
                pipelineCachePath.c_str(), VulkanPipelineCacheIdentity::maximumFileBytes);
        const bool compatible = input.success
            && VulkanPipelineCacheIdentity::matches(
                {input.bytes.data(), input.bytes.size()}, physicalDeviceProperties);
        VkPipelineCacheCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
        if (compatible) {
            info.initialDataSize = input.bytes.size() - VulkanPipelineCacheIdentity::envelopeBytes;
            info.pInitialData = input.bytes.data() + VulkanPipelineCacheIdentity::envelopeBytes;
        }
        const auto result = create(logicalDevice, &info, nullptr, &pipelineCache);
        if (result != VK_SUCCESS || pipelineCache == VK_NULL_HANDLE) {
            pipelineCache = VK_NULL_HANDLE;
            if (result == VK_ERROR_DEVICE_LOST)
                pipelineCacheInitializationResult = result;
            pipelineCacheStatus = "EquivalentUncached:CacheCreationFailed";
            return;
        }
        pipelineCacheStatus = "NativeDriverCache";
        pipelineCacheInputStatus = compatible ? "CompatibleLoaded"
            : input.success                   ? "IncompatibleRejected"
                                              : "EmptyOrMissing";
        pipelineCacheLoadedBytes = compatible ? info.initialDataSize : 0;
    }

    void finishPipelineCache() noexcept
    {
        if (!pipelineCacheAttempted)
            return;
        if (pipelineCache) {
            try {
                pipelineCacheSaveStatus = !pipelineCacheUses ? "Unused"
                    : originalDeviceLost                     ? "DeviceLost"
                    : pipelineCachePath.empty()              ? "PathDisabled"
                                                             : "QueryUnavailableOrFailed";
                const auto getData = functionFrom<PFN_vkGetPipelineCacheData>(
                    deviceDispatch.find("vkGetPipelineCacheData"));
                std::size_t size = 0;
                // Cold discovery also creates the cache for heap-only devices.
                // Releasing their last resource must not allocate or write an
                // unchanged cache from the resource retirement path.
                if (pipelineCacheUses && !originalDeviceLost && !pipelineCachePath.empty()
                    && getData
                    && getData(logicalDevice, pipelineCache, &size, nullptr) == VK_SUCCESS && size
                    && size <= VulkanPipelineCacheIdentity::maximumFileBytes
                            - VulkanPipelineCacheIdentity::envelopeBytes) {
                    core::pmr::Vector<std::uint8_t> output(&core::defaultCpuMemoryResource());
                    output.resize(size + VulkanPipelineCacheIdentity::envelopeBytes);
                    VulkanPipelineCacheIdentity::envelope(output.data(), physicalDeviceProperties);
                    const auto capacity = size;
                    const auto result = getData(logicalDevice,
                        pipelineCache,
                        &size,
                        output.data() + VulkanPipelineCacheIdentity::envelopeBytes);
                    if (result == VK_SUCCESS && size <= capacity) {
                        pipelineCacheSaveStatus = "InvalidDriverHeader";
                        output.resize(size + VulkanPipelineCacheIdentity::envelopeBytes);
                        VulkanPipelineCacheIdentity::seal(output.data(), output.size());
                        if (VulkanPipelineCacheIdentity::matches(
                                {output.data(), output.size()}, physicalDeviceProperties)) {
                            std::error_code error;
                            const auto parent =
                                std::filesystem::path(pipelineCachePath.c_str()).parent_path();
                            if (!parent.empty())
                                std::filesystem::create_directories(parent, error);
                            pipelineCacheSaveStatus =
                                error ? "DirectoryFailed" : "AtomicReplaceFailed";
                            if (!error) {
                                core::io::AtomicFileService files(
                                    1, VulkanPipelineCacheIdentity::maximumFileBytes);
                                const auto request =
                                    files.replace(pipelineCachePath, std::move(output));
                                if (request) {
                                    core::io::AtomicFileResult saved;
                                    // Teardown only: the bounded file worker owns
                                    // replacement; no disk write enters a frame.
                                    while (!files.take(request, saved)) {
                                        files.poll();
                                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                                    }
                                    if (saved.success) {
                                        pipelineCacheSavedBytes = size;
                                        pipelineCacheSaveStatus = "Saved";
                                    }
                                }
                            }
                        }
                    } else {
                        pipelineCacheSaveStatus = "DataIncompleteOrFailed";
                    }
                }
            } catch (...) {
                // Persistence is an optional accelerator. Keep the previous
                // atomic file and report failure without changing execution.
                pipelineCacheSaveStatus = "Exception";
            }
            const auto destroy = functionFrom<PFN_vkDestroyPipelineCache>(
                deviceDispatch.find("vkDestroyPipelineCache"));
            destroy(logicalDevice, pipelineCache, nullptr);
            pipelineCache = VK_NULL_HANDLE;
        }
        std::fprintf(stderr,
            "[vulkan-pipeline-cache] status=%s input=%s save=%s uses=%llu loaded=%llu saved=%llu\n",
            pipelineCacheStatus,
            pipelineCacheInputStatus,
            pipelineCacheSaveStatus,
            static_cast<unsigned long long>(pipelineCacheUses),
            static_cast<unsigned long long>(pipelineCacheLoadedBytes),
            static_cast<unsigned long long>(pipelineCacheSavedBytes));
    }

    void retireCompletedPresentFences()
    {
        const auto getStatus =
            functionFrom<PFN_vkGetFenceStatus>(deviceDispatch.find("vkGetFenceStatus"));
        if (!getStatus)
            return;
        for (auto& entry : presentFences) {
            if (entry.token && !entry.completed && getStatus(logicalDevice, entry.fence) == VK_SUCCESS) {
                entry.completed = true;
                if (entry.abandoned)
                    entry.token = 0;
            }
        }
    }

    void queryNativeRuntimeDetails()
    {
        // Descriptor memory flags belong only to the explicit synthetic fixture.
        // A missing native query source must not leave those flags observable.
        if (!desc.enableSyntheticRuntime)
            memory = {};
        if (!nativeAdmitted || instance == VK_NULL_HANDLE || physicalDevice == VK_NULL_HANDLE
            || desc.getInstanceProcAddr == nullptr) {
            return;
        }

        queryCoreQueueCapabilities();

        auto* getMemoryProperties = functionFrom<PFN_vkGetPhysicalDeviceMemoryProperties>(
            instanceDispatch.find("vkGetPhysicalDeviceMemoryProperties"));
        if (getMemoryProperties) {
            getMemoryProperties(physicalDevice, &memory);
            if (memory.memoryTypeCount == 0u || memory.memoryTypeCount > VK_MAX_MEMORY_TYPES) {
                memory = {};
                memoryStatus = rhi::Status::failure("RHI-VULKAN-MEMORY-PROPERTIES-INVALID");
            }
        } else {
            memoryStatus = rhi::Status::failure("RHI-VULKAN-MEMORY-QUERY-UNAVAILABLE");
        }

        auto* getPhysicalDeviceProperties = functionFrom<PFN_vkGetPhysicalDeviceProperties>(
            instanceDispatch.find("vkGetPhysicalDeviceProperties"));
        if (getPhysicalDeviceProperties) {
            getPhysicalDeviceProperties(physicalDevice, &physicalDeviceProperties);
        }
        timestampFacts.propertiesQueried = getPhysicalDeviceProperties != nullptr;
        timestampFacts.apiCore12 = physicalDeviceProperties.apiVersion >= VK_API_VERSION_1_2;
        timestampFacts.timestampPeriodNanoseconds = physicalDeviceProperties.limits.timestampPeriod;
        timestampFacts.enablementReported = desc.hostQueryResetEnablementReported;
        timestampFacts.hostResetEnabled = desc.hostQueryResetEnabled;

        indexing = {};
        indirectFirstInstanceEnabled = false;
        auto* getFeatures = functionFrom<PFN_vkGetPhysicalDeviceFeatures2>(
            instanceDispatch.find("vkGetPhysicalDeviceFeatures2"));
        if (getPhysicalDeviceProperties && getFeatures
            && physicalDeviceProperties.apiVersion >= VK_API_VERSION_1_2) {
            VkPhysicalDeviceVulkan12Features features12{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            VkPhysicalDeviceVulkan11Features features11{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
            features12.pNext = &features11;
            VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            features.pNext = &features12;
            getFeatures(physicalDevice, &features);
            indirectDraw.queried =
                coreQueue.graphics && commandDispatch.drawIndexedIndirect != nullptr;
            indirectDraw.maxDrawCount = physicalDeviceProperties.limits.maxDrawIndirectCount;
            indirectDraw.multiDrawIndirectEnabled = desc.indirectDrawEnablementReported
                && desc.multiDrawIndirectEnabled && features.features.multiDrawIndirect == VK_TRUE;
            indirectDraw.drawIndirectCountEnabled = desc.indirectDrawEnablementReported
                && desc.drawIndirectCountEnabled && features12.drawIndirectCount == VK_TRUE
                && commandDispatch.drawIndexedIndirectCount != nullptr;
            timestampFacts.featuresQueried = true;
            timestampFacts.hostResetSupported = features12.hostQueryReset == VK_TRUE;
            timelineSemaphoreSupported = features12.timelineSemaphore == VK_TRUE;
            shaderDrawParametersEnabled = desc.shaderDrawParametersEnablementReported
                && desc.shaderDrawParametersEnabled && features11.shaderDrawParameters == VK_TRUE;
            indirectFirstInstanceEnabled = desc.indirectFirstInstanceEnablementReported
                && desc.indirectFirstInstanceEnabled
                && features.features.drawIndirectFirstInstance == VK_TRUE;
            indexing.queried = true;
            indexing.limits = physicalDeviceProperties.limits;
            // maxStorageBufferRange limits a binding slice, not VkBuffer size.
            // Query maintenance4 only with explicit physical support.
            bool maintenance4 = physicalDeviceProperties.apiVersion >= VK_API_VERSION_1_3;
            auto* enumerateExtensions = functionFrom<PFN_vkEnumerateDeviceExtensionProperties>(
                instanceDispatch.find("vkEnumerateDeviceExtensionProperties"));
            if (!maintenance4 && enumerateExtensions) {
                std::uint32_t count = 0u;
                if (enumerateExtensions(physicalDevice, nullptr, &count, nullptr) == VK_SUCCESS) {
                    core::pmr::Vector<VkExtensionProperties> extensions{
                        &core::defaultCpuMemoryResource()};
                    extensions.resize(count);
                    if (enumerateExtensions(physicalDevice, nullptr, &count, extensions.data())
                        == VK_SUCCESS)
                        for (std::uint32_t i = 0u; i < count; ++i)
                            if (std::string_view(extensions[i].extensionName)
                                == VK_KHR_MAINTENANCE_4_EXTENSION_NAME)
                                maintenance4 = true;
                }
            }
            auto* getProperties2 = functionFrom<PFN_vkGetPhysicalDeviceProperties2>(
                instanceDispatch.find("vkGetPhysicalDeviceProperties2"));
            if (!getProperties2)
                getProperties2 = functionFrom<PFN_vkGetPhysicalDeviceProperties2>(
                    instanceDispatch.find("vkGetPhysicalDeviceProperties2KHR"));
            if (maintenance4 && getProperties2) {
                VkPhysicalDeviceMaintenance4Properties resourceLimits{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES};
                VkPhysicalDeviceProperties2 properties{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
                properties.pNext = &resourceLimits;
                getProperties2(physicalDevice, &properties);
                indexing.maintenance4Queried = true;
                indexing.maxBufferSize = resourceLimits.maxBufferSize;
            }
            indexing.supported =
                VulkanDescriptorIndexingFeatures::capture(features.features, features12);
            indexing.enablementReported = desc.descriptorIndexingEnablementReported;
            if (indexing.enablementReported) {
                indexing.enabled = desc.descriptorIndexingEnabled;
                indexing.enabledFeaturesSupported = indexing.enabled.subsetOf(indexing.supported);
            }
            indexing.diagnosticId = !indexing.enablementReported
                ? "RHI-VULKAN-INDEXING-ENABLEMENT-MISSING"
                : !indexing.enabledFeaturesSupported ? "RHI-VULKAN-INDEXING-ENABLEMENT-UNSUPPORTED"
                                                     : "RHI-VULKAN-INDEXING-ENABLEMENT-VERIFIED";
        }

        timestampFacts.entrypointsAvailable = timestampEntrypointsAvailable();
        if (surface == VK_NULL_HANDLE) {
            return;
        }

        formats.clear();
        presentModes.clear();
        capabilities = {};

        auto* getSurfaceCapabilities = functionFrom<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
            instanceDispatch.find("vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
        auto* getSurfaceFormats = functionFrom<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(
            instanceDispatch.find("vkGetPhysicalDeviceSurfaceFormatsKHR"));
        auto* getPresentModes = functionFrom<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(
            instanceDispatch.find("vkGetPhysicalDeviceSurfacePresentModesKHR"));
        if (!getSurfaceCapabilities || !getSurfaceFormats || !getPresentModes) {
            return;
        }

        if (getSurfaceCapabilities(physicalDevice, surface, &capabilities) != VK_SUCCESS) {
            capabilities = {};
            return;
        }

        std::uint32_t formatCount = 0;
        if (getSurfaceFormats(physicalDevice, surface, &formatCount, nullptr) == VK_SUCCESS
            && formatCount > 0) {
            formats.resize(formatCount);
            if (getSurfaceFormats(physicalDevice, surface, &formatCount, formats.data())
                != VK_SUCCESS) {
                formats.clear();
            } else {
                formats.resize(formatCount);
            }
        }

        std::uint32_t presentModeCount = 0;
        if (getPresentModes(physicalDevice, surface, &presentModeCount, nullptr) == VK_SUCCESS
            && presentModeCount > 0) {
            presentModes.resize(presentModeCount);
            if (getPresentModes(physicalDevice, surface, &presentModeCount, presentModes.data())
                != VK_SUCCESS) {
                presentModes.clear();
            } else {
                presentModes.resize(presentModeCount);
            }
        }
    }

    void queryCoreQueueCapabilities()
    {
        timestampFacts.queueVerified = false;
        timestampFacts.timestampValidBits = 0u;
        coreQueue = {};
        coreQueueDiagnostic = "RHI-VULKAN-CORE-QUEUE-QUERY-UNAVAILABLE";
        if (logicalDevice == VK_NULL_HANDLE || graphicsQueue == VK_NULL_HANDLE)
            return;
        const auto query = functionFrom<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            instanceDispatch.find("vkGetPhysicalDeviceQueueFamilyProperties"));
        if (!query)
            return;
        std::uint32_t count = 0u;
        query(physicalDevice, &count, nullptr);
        if (count == 0u || desc.graphicsQueueFamilyIndex >= count) {
            coreQueueDiagnostic = "RHI-VULKAN-CORE-QUEUE-IDENTITY-MISMATCH";
            return;
        }
        // The actual native query count bounds this cold temporary allocation.
        // desc.queueFamilyCount is legacy selected-queue metadata, not the
        // physical device's family count or authority for these native facts.
        core::pmr::Vector<VkQueueFamilyProperties> families{&core::defaultCpuMemoryResource()};
        families.resize(count);
        query(physicalDevice, &count, families.data());
        if (count != families.size() || families[desc.graphicsQueueFamilyIndex].queueCount == 0u) {
            coreQueueDiagnostic = "RHI-VULKAN-CORE-QUEUE-IDENTITY-MISMATCH";
            return;
        }
        const auto flags = families[desc.graphicsQueueFamilyIndex].queueFlags;
        const auto getQueue = functionFrom<PFN_vkGetDeviceQueue>(
            desc.getDeviceProcAddr ? deviceDispatch.find("vkGetDeviceQueue") : nullptr);
        if (!getQueue)
            return;
        VkQueue queriedQueue = VK_NULL_HANDLE;
        getQueue(logicalDevice, desc.graphicsQueueFamilyIndex, 0u, &queriedQueue);
        if (queriedQueue == VK_NULL_HANDLE || queriedQueue != graphicsQueue) {
            coreQueueDiagnostic = "RHI-VULKAN-CORE-QUEUE-IDENTITY-MISMATCH";
            return;
        }
        coreQueue.graphics = (flags & VK_QUEUE_GRAPHICS_BIT) != 0u;
        coreQueue.compute = (flags & VK_QUEUE_COMPUTE_BIT) != 0u;
        coreQueueDiagnostic =
            coreQueue.graphics || coreQueue.compute ? nullptr : "RHI-VULKAN-CORE-QUEUE-UNSUPPORTED";
        timestampFacts.queueVerified = coreQueueDiagnostic == nullptr;
        timestampFacts.timestampValidBits =
            families[desc.graphicsQueueFamilyIndex].timestampValidBits;
    }

    bool timestampEntrypointsAvailable() const noexcept
    {
        if (!desc.getDeviceProcAddr || !logicalDevice)
            return false;
        for (const char* name : {"vkCreateQueryPool",
                 "vkDestroyQueryPool",
                 "vkResetQueryPool",
                 "vkCmdWriteTimestamp",
                 "vkGetQueryPoolResults"})
            if (!deviceDispatch.find(name))
                return false;
        return true;
    }

    void queryCommandDispatch()
    {
        commandDispatch.bindPipeline =
            functionFrom<PFN_vkCmdBindPipeline>(deviceDispatch.find("vkCmdBindPipeline"));
        commandDispatch.bindDescriptorSets = functionFrom<PFN_vkCmdBindDescriptorSets>(
            deviceDispatch.find("vkCmdBindDescriptorSets"));
        commandDispatch.bindVertexBuffers =
            functionFrom<PFN_vkCmdBindVertexBuffers>(deviceDispatch.find("vkCmdBindVertexBuffers"));
        commandDispatch.bindIndexBuffer =
            functionFrom<PFN_vkCmdBindIndexBuffer>(deviceDispatch.find("vkCmdBindIndexBuffer"));
        commandDispatch.pushConstants =
            functionFrom<PFN_vkCmdPushConstants>(deviceDispatch.find("vkCmdPushConstants"));
        commandDispatch.draw = functionFrom<PFN_vkCmdDraw>(deviceDispatch.find("vkCmdDraw"));
        commandDispatch.drawIndexed =
            functionFrom<PFN_vkCmdDrawIndexed>(deviceDispatch.find("vkCmdDrawIndexed"));
        commandDispatch.drawIndexedIndirect = functionFrom<PFN_vkCmdDrawIndexedIndirect>(
            deviceDispatch.find("vkCmdDrawIndexedIndirect"));
        commandDispatch.drawIndexedIndirectCount = functionFrom<PFN_vkCmdDrawIndexedIndirectCount>(
            deviceDispatch.find("vkCmdDrawIndexedIndirectCount"));
        commandDispatch.dispatch =
            functionFrom<PFN_vkCmdDispatch>(deviceDispatch.find("vkCmdDispatch"));
        commandDispatch.dispatchIndirect =
            functionFrom<PFN_vkCmdDispatchIndirect>(deviceDispatch.find("vkCmdDispatchIndirect"));
        commandDispatch.setViewport =
            functionFrom<PFN_vkCmdSetViewport>(deviceDispatch.find("vkCmdSetViewport"));
        commandDispatch.setScissor =
            functionFrom<PFN_vkCmdSetScissor>(deviceDispatch.find("vkCmdSetScissor"));
        commandDispatch.pipelineBarrier =
            functionFrom<PFN_vkCmdPipelineBarrier>(deviceDispatch.find("vkCmdPipelineBarrier"));
        commandDispatch.beginRenderPass =
            functionFrom<PFN_vkCmdBeginRenderPass>(deviceDispatch.find("vkCmdBeginRenderPass"));
        commandDispatch.nextSubpass =
            functionFrom<PFN_vkCmdNextSubpass>(deviceDispatch.find("vkCmdNextSubpass"));
        commandDispatch.endRenderPass =
            functionFrom<PFN_vkCmdEndRenderPass>(deviceDispatch.find("vkCmdEndRenderPass"));
        descriptorTracing = std::getenv("ARP_FORWARD_PLUS_DESCRIPTOR_TRACE") != nullptr;
    }

    VulkanRhiRuntimeDesc desc;
    VulkanInstanceDispatch instanceDispatch;
    VulkanDeviceDispatch deviceDispatch;
    VulkanRhiCommandDispatch commandDispatch;
    bool descriptorTracing = false;
    VulkanRhiCommandDomain commands;
    std::mutex pipelineCacheMutex;
    VkPipelineCache pipelineCache = VK_NULL_HANDLE;
    VkResult pipelineCacheInitializationResult = VK_SUCCESS;
    const char* pipelineCacheSaveStatus = "NotAttempted";
    bool pipelineCacheAttempted = false;
    const char* pipelineCacheStatus = "NotRequested";
    const char* pipelineCacheInputStatus = "NotLoaded";
    core::pmr::String pipelineCachePath{&core::defaultCpuMemoryResource()};
    std::uint64_t pipelineCacheUses = 0, pipelineCacheLoadedBytes = 0, pipelineCacheSavedBytes = 0;
    bool nativeAdmitted = false;
    const char* admissionDiagnostic = nullptr;
    rhi::Status memoryStatus;
    rhi::CoreCapabilities coreQueue;
    const char* coreQueueDiagnostic = "RHI-VULKAN-CORE-QUEUE-QUERY-UNAVAILABLE";
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice logicalDevice = VK_NULL_HANDLE;
    VkQueue graphicsQueue = VK_NULL_HANDLE;
    VkQueue presentQueue = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory{};
    VkPhysicalDeviceProperties physicalDeviceProperties{};
    VulkanDescriptorIndexingInspection indexing;
    bool indirectFirstInstanceEnabled = false;
    rhi::semantics::VulkanIndirectDrawFacts indirectDraw;
    bool shaderDrawParametersEnabled = false;
    bool timelineSemaphoreSupported = false;
    rhi::semantics::VulkanTimestampQueryFacts timestampFacts;
    VkSurfaceCapabilitiesKHR capabilities{};
    std::pmr::vector<VkSurfaceFormatKHR> formats;
    std::pmr::vector<VkPresentModeKHR> presentModes;
    mutable std::mutex presentFenceMutex;
    std::array<PresentFenceEntry, kVulkanMaxPendingPresentFences> presentFences{};
    std::uint64_t nextPresentToken = 1u;
    // NativeResultLoss/1 authors one synchronous source subscription. Weak
    // custody avoids a runtime/binding cycle and never publishes raw userdata.
    std::weak_ptr<VulkanOriginalDeviceNativeResultLoss> originalResultLoss;
    std::atomic<bool> originalDeviceLost{false};
};

VulkanRhiCommandDomain& VulkanRhiRuntime::commandDomain() const noexcept
{
    return impl_->commands;
}

VkResult VulkanRhiRuntime::createCachedGraphicsPipeline(PFN_vkCreateGraphicsPipelines create,
    const VkGraphicsPipelineCreateInfo& info,
    VkPipeline& output) const
{
    std::lock_guard lock(impl_->pipelineCacheMutex);
    impl_->ensurePipelineCache();
    if (impl_->pipelineCacheInitializationResult != VK_SUCCESS) {
        captureOriginalDeviceLoss(impl_->pipelineCacheInitializationResult);
        return impl_->pipelineCacheInitializationResult;
    }
    if (impl_->pipelineCache)
        ++impl_->pipelineCacheUses;
    return create(impl_->logicalDevice, impl_->pipelineCache, 1, &info, nullptr, &output);
}

VkResult VulkanRhiRuntime::createCachedComputePipeline(PFN_vkCreateComputePipelines create,
    const VkComputePipelineCreateInfo& info,
    VkPipeline& output) const
{
    std::lock_guard lock(impl_->pipelineCacheMutex);
    impl_->ensurePipelineCache();
    if (impl_->pipelineCacheInitializationResult != VK_SUCCESS) {
        captureOriginalDeviceLoss(impl_->pipelineCacheInitializationResult);
        return impl_->pipelineCacheInitializationResult;
    }
    if (impl_->pipelineCache)
        ++impl_->pipelineCacheUses;
    return create(impl_->logicalDevice, impl_->pipelineCache, 1, &info, nullptr, &output);
}

VulkanRhiRuntime::VulkanRhiRuntime(const VulkanRhiRuntimeDesc& desc)
    : impl_(arp::core::makeShared<Impl>(desc))
{
    // Cache identity/path belongs to the runtime's cold ownership domain.
    // Lazy initialization inside a pipeline factory would retain its path
    // against that factory's temporary native quota after a failed creation.
    if (impl_->nativeAdmitted) {
        impl_->ensurePipelineCache();
        captureOriginalDeviceLoss(impl_->pipelineCacheInitializationResult);
    }
}

const char* VulkanRhiRuntime::attachOriginalResultLoss(
    const std::shared_ptr<VulkanOriginalDeviceNativeResultLoss>& binding) noexcept
{
    if (!impl_ || !valid() || syntheticRuntime() || !logicalDevice())
        return "RHI-ORIGINAL-RESULT-LOSS-NATIVE-SOURCE-UNAVAILABLE";
    if (impl_->originalDeviceLost)
        return "RHI-VULKAN-RESULT-LOSS-RUNTIME-LOST";
    if (!binding || !binding->hasQuotaBoundSharedOwner(binding) || binding->runtime_.get() != this)
        return "RHI-VULKAN-RESULT-LOSS-BINDING-OWNER";
    if (!impl_->originalResultLoss.expired())
        return "RHI-VULKAN-RESULT-LOSS-SOURCE-CAPACITY";
    impl_->originalResultLoss = binding;
    return nullptr;
}

const char* VulkanRhiRuntime::validateOriginalResultLoss(
    const VulkanOriginalDeviceNativeResultLoss* binding) const noexcept
{
    if (!impl_ || !valid() || syntheticRuntime() || !logicalDevice())
        return "RHI-ORIGINAL-RESULT-LOSS-NATIVE-SOURCE-UNAVAILABLE";
    if (impl_->originalDeviceLost)
        return "RHI-VULKAN-RESULT-LOSS-RUNTIME-LOST";
    const auto retained = impl_->originalResultLoss.lock();
    return retained && retained.get() == binding && retained->hasQuotaBoundSharedOwner(retained)
        ? nullptr
        : "RHI-VULKAN-RESULT-LOSS-SOURCE-IDENTITY";
}

const char* VulkanRhiRuntime::detachOriginalResultLoss(
    const VulkanOriginalDeviceNativeResultLoss* binding) noexcept
{
    if (!impl_)
        return "RHI-VULKAN-RESULT-LOSS-RUNTIME-MISSING";
    const auto retained = impl_->originalResultLoss.lock();
    // A binding's last-owner destructor may already see an expired weak slot.
    if (!retained) {
        impl_->originalResultLoss.reset();
        return nullptr;
    }
    if (retained.get() != binding)
        return "RHI-VULKAN-RESULT-LOSS-SOURCE-IDENTITY";
    impl_->originalResultLoss.reset();
    return nullptr;
}

void VulkanRhiRuntime::captureOriginalDeviceLoss(VkResult result) const noexcept
{
    if (result != VK_ERROR_DEVICE_LOST || !impl_ || syntheticRuntime() || impl_->originalDeviceLost)
        return;
    impl_->originalDeviceLost = true;
    if (const auto binding = impl_->originalResultLoss.lock())
        binding->deliverNativeLoss();
}

bool VulkanRhiRuntime::valid() const
{
    if (!impl_) {
        return false;
    }
    if (impl_->desc.enableSyntheticRuntime) {
        return true;
    }
    return impl_->nativeAdmitted;
}

bool VulkanRhiRuntime::deviceLost() const noexcept
{
    return impl_ && impl_->originalDeviceLost.load(std::memory_order_acquire);
}

const char* VulkanRhiRuntime::admissionDiagnostic() const noexcept
{
    return impl_ ? impl_->admissionDiagnostic : "RHI-DEVICE-NATIVE-RUNTIME-UNAVAILABLE";
}

bool VulkanRhiRuntime::syntheticRuntime() const
{
    return valid() && impl_->desc.enableSyntheticRuntime;
}

bool VulkanRhiRuntime::nativeHandlesPrivate() const
{
    return !impl_ || impl_->desc.nativeHandlesPrivate;
}

rhi::CoreCapabilities VulkanRhiRuntime::coreQueueCapabilities() const noexcept
{
    return valid() && !syntheticRuntime() && !impl_->originalDeviceLost ? impl_->coreQueue
                                                                        : rhi::CoreCapabilities{};
}

const char* VulkanRhiRuntime::coreQueueCapabilityDiagnostic() const noexcept
{
    if (!valid() || syntheticRuntime() || impl_->originalDeviceLost)
        return "RHI-DEVICE-NATIVE-RUNTIME-UNAVAILABLE";
    return impl_->coreQueueDiagnostic;
}

const std::pmr::string& VulkanRhiRuntime::label() const
{
    static const std::pmr::string empty;
    return impl_ ? impl_->desc.label : empty;
}

VkInstance VulkanRhiRuntime::instance() const
{
    return valid() ? impl_->instance : VK_NULL_HANDLE;
}

PFN_vkGetInstanceProcAddr VulkanRhiRuntime::getInstanceProcAddr() const
{
    return impl_ && impl_->nativeAdmitted ? impl_->desc.getInstanceProcAddr : nullptr;
}

PFN_vkVoidFunction VulkanRhiRuntime::getInstanceProcAddr(const char* name) const
{
    return impl_ && impl_->nativeAdmitted ? impl_->instanceDispatch.find(name) : nullptr;
}

PFN_vkGetDeviceProcAddr VulkanRhiRuntime::getDeviceProcAddr() const
{
    return impl_ && impl_->nativeAdmitted ? impl_->desc.getDeviceProcAddr : nullptr;
}

PFN_vkVoidFunction VulkanRhiRuntime::getDeviceProcAddr(const char* name) const
{
    return impl_ && impl_->nativeAdmitted && name ? impl_->deviceDispatch.find(name) : nullptr;
}

const VulkanRhiCommandDispatch& VulkanRhiRuntime::commandDispatch() const noexcept
{
    static const VulkanRhiCommandDispatch empty;
    return impl_ && impl_->nativeAdmitted ? impl_->commandDispatch : empty;
}

bool VulkanRhiRuntime::descriptorTracingEnabled() const noexcept
{
    return impl_ && impl_->nativeAdmitted && impl_->descriptorTracing;
}

VkPhysicalDevice VulkanRhiRuntime::physicalDevice() const
{
    return valid() ? impl_->physicalDevice : VK_NULL_HANDLE;
}

VkDevice VulkanRhiRuntime::logicalDevice() const
{
    return valid() ? impl_->logicalDevice : VK_NULL_HANDLE;
}

VkQueue VulkanRhiRuntime::graphicsQueue() const
{
    return valid() ? impl_->graphicsQueue : VK_NULL_HANDLE;
}

VkQueue VulkanRhiRuntime::presentQueue() const
{
    return valid() ? impl_->presentQueue : VK_NULL_HANDLE;
}

VkSurfaceKHR VulkanRhiRuntime::surface() const
{
    return valid() ? impl_->surface : VK_NULL_HANDLE;
}

bool VulkanRhiRuntime::presentFenceEnabled() const noexcept
{
    return impl_ && impl_->nativeAdmitted && impl_->desc.swapchainMaintenance1Enabled
        && impl_->logicalDevice;
}

bool VulkanRhiRuntime::reservePresentFence(
    VkFence& fence, std::uint64_t& token, std::pmr::string& diagnostics)
{
    fence = VK_NULL_HANDLE;
    token = 0;
    if (!presentFenceEnabled()) {
        diagnostics = "RHI-VULKAN-PRESENT-FENCE-UNAVAILABLE";
        return false;
    }
    std::lock_guard lock(impl_->presentFenceMutex);
    impl_->retireCompletedPresentFences();
    auto* slot = static_cast<Impl::PresentFenceEntry*>(nullptr);
    for (auto& entry : impl_->presentFences)
        if (!entry.token) {
            slot = &entry;
            break;
        }
    if (!slot) {
        diagnostics = "RHI-VULKAN-PRESENT-FENCE-CAPACITY";
        return false;
    }
    if (impl_->nextPresentToken == std::numeric_limits<std::uint64_t>::max()) {
        diagnostics = "RHI-VULKAN-PRESENT-FENCE-TOKEN-EXHAUSTED";
        return false;
    }
    // A consumed token leaves a signaled fence owned by this runtime slot.
    // Keep the old token invalid and publish the new one only after reset.
    if (slot->fence) {
        const auto resetFence = functionFrom<PFN_vkResetFences>(getDeviceProcAddr("vkResetFences"));
        if (!resetFence || resetFence(impl_->logicalDevice, 1u, &slot->fence) != VK_SUCCESS) {
            diagnostics = "RHI-VULKAN-PRESENT-FENCE-RESET-FAILED";
            return false;
        }
        fence = slot->fence;
    } else {
        const auto createFence = functionFrom<PFN_vkCreateFence>(getDeviceProcAddr("vkCreateFence"));
        if (!createFence) {
            diagnostics = "RHI-VULKAN-PRESENT-FENCE-CREATE-UNAVAILABLE";
            return false;
        }
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (createFence(impl_->logicalDevice, &info, nullptr, &fence) != VK_SUCCESS || !fence) {
            diagnostics = "RHI-VULKAN-PRESENT-FENCE-CREATE-FAILED";
            return false;
        }
    }
    token = impl_->nextPresentToken++;
    *slot = {fence, token, false, false};
    diagnostics.clear();
    return true;
}

bool VulkanRhiRuntime::presentFenceCompleted(std::uint64_t token) const
{
    if (!presentFenceEnabled() || !token)
        return false;
    std::lock_guard lock(impl_->presentFenceMutex);
    impl_->retireCompletedPresentFences();
    for (auto& entry : impl_->presentFences)
        if (entry.token == token) {
            if (!entry.completed)
                return false;
            entry.token = 0;
            return true;
        }
    return false;
}

bool VulkanRhiRuntime::waitPresentFenceUntil(std::uint64_t token,
    std::chrono::steady_clock::time_point deadline,
    std::pmr::string& diagnostics)
{
    if (!presentFenceEnabled() || !token) {
        diagnostics = "RHI-VULKAN-PRESENT-FENCE-UNAVAILABLE";
        return false;
    }
    std::lock_guard lock(impl_->presentFenceMutex);
    impl_->retireCompletedPresentFences();
    for (auto& entry : impl_->presentFences) {
        if (entry.token != token)
            continue;
        if (entry.completed) {
            entry.token = 0;
            diagnostics.clear();
            return true;
        }
        const auto now = std::chrono::steady_clock::now();
        if (deadline <= now) {
            diagnostics = "RHI-VULKAN-COMPLETION-DEADLINE-EXPIRED";
            return false;
        }
        const auto waitForFences =
            functionFrom<PFN_vkWaitForFences>(getDeviceProcAddr("vkWaitForFences"));
        if (!waitForFences) {
            diagnostics = "RHI-VULKAN-PRESENT-FENCE-WAIT-UNAVAILABLE";
            return false;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
        const auto waited = waitForFences(
            impl_->logicalDevice, 1u, &entry.fence, VK_TRUE, static_cast<std::uint64_t>(remaining));
        if (waited != VK_SUCCESS) {
            diagnostics = waited == VK_TIMEOUT   ? "RHI-VULKAN-COMPLETION-DEADLINE-EXPIRED"
                : waited == VK_ERROR_DEVICE_LOST ? "RHI-VULKAN-COMPLETION-DEVICE-LOST"
                                                 : "RHI-VULKAN-PRESENT-FENCE-WAIT-FAILED";
            return false;
        }
        entry.completed = true;
        entry.token = 0;
        diagnostics.clear();
        return true;
    }
    diagnostics = "RHI-VULKAN-PRESENT-FENCE-TOKEN-INVALID";
    return false;
}

void VulkanRhiRuntime::abandonPresentFence(std::uint64_t token) const
{
    if (!presentFenceEnabled() || !token)
        return;
    std::lock_guard lock(impl_->presentFenceMutex);
    for (auto& entry : impl_->presentFences)
        if (entry.token == token) {
            entry.abandoned = true;
            if (entry.completed)
                entry.token = 0;
            break;
        }
    impl_->retireCompletedPresentFences();
}

bool VulkanRhiRuntime::drainPresentFencesUntil(
    std::chrono::steady_clock::time_point deadline, std::pmr::string& diagnostics)
{
    if (!presentFenceEnabled()) {
        diagnostics = "RHI-VULKAN-PRESENT-FENCE-UNAVAILABLE";
        return false;
    }
    if (deadline == std::chrono::steady_clock::time_point{}
        || deadline <= std::chrono::steady_clock::now()) {
        diagnostics = "RHI-VULKAN-COMPLETION-DEADLINE-EXPIRED";
        return false;
    }
    std::lock_guard lock(impl_->presentFenceMutex);
    impl_->retireCompletedPresentFences();
    const auto waitForFences =
        functionFrom<PFN_vkWaitForFences>(getDeviceProcAddr("vkWaitForFences"));
    if (!waitForFences) {
        diagnostics = "RHI-VULKAN-PRESENT-FENCE-WAIT-UNAVAILABLE";
        return false;
    }
    for (auto& entry : impl_->presentFences) {
        if (!entry.token || entry.completed)
            continue;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            diagnostics = "RHI-VULKAN-COMPLETION-DEADLINE-EXPIRED";
            return false;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
        const auto waited = waitForFences(
            impl_->logicalDevice, 1u, &entry.fence, VK_TRUE, static_cast<std::uint64_t>(remaining));
        if (waited != VK_SUCCESS) {
            diagnostics = waited == VK_TIMEOUT   ? "RHI-VULKAN-COMPLETION-DEADLINE-EXPIRED"
                : waited == VK_ERROR_DEVICE_LOST ? "RHI-VULKAN-COMPLETION-DEVICE-LOST"
                                                 : "RHI-VULKAN-PRESENT-FENCE-WAIT-FAILED";
            impl_->retireCompletedPresentFences();
            return false;
        }
    }
    impl_->retireCompletedPresentFences();
    diagnostics.clear();
    return true;
}

std::uint32_t VulkanRhiRuntime::graphicsQueueFamilyIndex() const
{
    return impl_ ? impl_->desc.graphicsQueueFamilyIndex : 0;
}

std::uint32_t VulkanRhiRuntime::presentQueueFamilyIndex() const
{
    return impl_ ? impl_->desc.presentQueueFamilyIndex : 0;
}

std::uint32_t VulkanRhiRuntime::queueFamilyCount() const
{
    return impl_ ? impl_->desc.queueFamilyCount : 0;
}

bool VulkanRhiRuntime::refreshSurfaceDetails()
{
    if (!impl_ || !valid()) {
        return false;
    }
    impl_->queryNativeRuntimeDetails();
    if (impl_->desc.enableSyntheticRuntime || impl_->surface == VK_NULL_HANDLE) {
        return true;
    }
    return !impl_->formats.empty() && !impl_->presentModes.empty();
}

const VkPhysicalDeviceMemoryProperties& VulkanRhiRuntime::memoryProperties() const
{
    static const VkPhysicalDeviceMemoryProperties empty{};
    return impl_ ? impl_->memory : empty;
}

rhi::Status VulkanRhiRuntime::memoryPropertiesStatus() const noexcept
{
    return impl_ ? impl_->memoryStatus
                 : rhi::Status::failure("RHI-DEVICE-NATIVE-RUNTIME-UNAVAILABLE");
}

const VkPhysicalDeviceLimits& VulkanRhiRuntime::nativeLimits() const noexcept
{
    static const VkPhysicalDeviceLimits empty{};
    return impl_ && !coreQueueCapabilityDiagnostic() ? impl_->physicalDeviceProperties.limits
                                                     : empty;
}

float VulkanRhiRuntime::maxSamplerAnisotropy() const
{
    if (!impl_) {
        return 1.0f;
    }
    const float limit = impl_->physicalDeviceProperties.limits.maxSamplerAnisotropy;
    // A zero limit indicates the properties were never queried (synthetic
    // runtime). Clamp to the Vulkan minimum of 1.0 so callers that disable
    // anisotropy (maxAnisotropy <= 1.0) are unaffected.
    return limit > 0.0f ? limit : 1.0f;
}

const VkSurfaceCapabilitiesKHR& VulkanRhiRuntime::surfaceCapabilities() const
{
    static const VkSurfaceCapabilitiesKHR empty{};
    return impl_ ? impl_->capabilities : empty;
}

const VulkanDescriptorIndexingInspection& VulkanRhiRuntime::descriptorIndexing() const
{
    static const VulkanDescriptorIndexingInspection unavailable;
    return valid() && !syntheticRuntime() ? impl_->indexing : unavailable;
}

bool VulkanRhiRuntime::indirectFirstInstanceEnabled() const noexcept
{
    return valid() && !syntheticRuntime() && impl_->indirectFirstInstanceEnabled;
}

const rhi::semantics::VulkanIndirectDrawFacts& VulkanRhiRuntime::indirectDrawFacts() const noexcept
{
    static const rhi::semantics::VulkanIndirectDrawFacts unavailable;
    return impl_ && impl_->nativeAdmitted && !coreQueueCapabilityDiagnostic() ? impl_->indirectDraw
                                                                              : unavailable;
}

bool VulkanRhiRuntime::timelineSemaphoreEnabled() const noexcept
{
    return valid() && !syntheticRuntime() && impl_->timelineSemaphoreSupported
        && impl_->desc.timelineSemaphoreEnablementReported && impl_->desc.timelineSemaphoreEnabled;
}

bool VulkanRhiRuntime::shaderDrawParametersEnabled() const noexcept
{
    return valid() && !syntheticRuntime() && !impl_->originalDeviceLost
        && !coreQueueCapabilityDiagnostic() && impl_->shaderDrawParametersEnabled;
}

const char* VulkanRhiRuntime::timestampQueryDiagnostic() const noexcept
{
    if (!valid() || syntheticRuntime() || impl_->originalDeviceLost)
        return "RHI-VULKAN-TIMESTAMP-RUNTIME-UNAVAILABLE";
    if (const auto* id =
            rhi::semantics::QueryLowering::vulkanTimestampDiagnostic(impl_->timestampFacts))
        return id;
    return impl_->timestampEntrypointsAvailable() ? nullptr : "RHI-VULKAN-TIMESTAMP-ENTRYPOINTS";
}

bool VulkanRhiRuntime::timestampQueriesEnabled() const noexcept
{
    return !timestampQueryDiagnostic();
}

rhi::semantics::OriginalQueryCreationFacts
VulkanRhiRuntime::originalQueryCreationFacts() const noexcept
{
    rhi::semantics::OriginalQueryCreationFacts facts;
    facts.vulkanRuntimeDiagnostic = timestampQueryDiagnostic();
    if (impl_)
        facts.vulkanTimestamp = impl_->timestampFacts;
    return facts;
}

const std::pmr::vector<VkSurfaceFormatKHR>& VulkanRhiRuntime::surfaceFormats() const
{
    static const std::pmr::vector<VkSurfaceFormatKHR> empty;
    return impl_ ? impl_->formats : empty;
}

const std::pmr::vector<VkPresentModeKHR>& VulkanRhiRuntime::presentModes() const
{
    static const std::pmr::vector<VkPresentModeKHR> empty;
    return impl_ ? impl_->presentModes : empty;
}

rhi::Result<std::shared_ptr<VulkanRhiRuntime>> createVulkanRhiRuntime(
    const VulkanRhiRuntimeDesc& desc)
{
    using Output = rhi::Result<std::shared_ptr<VulkanRhiRuntime>>;
    try {
        auto runtime = core::makeShared<VulkanRhiRuntime>(desc);
        if (!runtime->valid())
            return Output::failure(runtime->admissionDiagnostic());
        return Output::success(std::move(runtime));
    } catch (const std::bad_alloc&) {
        return Output::failure("RHI-VULKAN-RUNTIME-CPU-ALLOCATION");
    }
}

VulkanRhiRuntimeInspection inspectVulkanRhiRuntime(const VulkanRhiRuntime& runtime)
{
    VulkanRhiRuntimeInspection inspection;
    inspection.success = runtime.valid() && runtime.nativeHandlesPrivate();
    inspection.runtimeOwned = runtime.valid();
    inspection.nativeHandlesPrivate = runtime.nativeHandlesPrivate();
    inspection.nativeDeviceAvailable =
        runtime.valid() && !runtime.syntheticRuntime() && runtime.logicalDevice() != VK_NULL_HANDLE;
    inspection.nativeSurfaceAvailable =
        inspection.nativeDeviceAvailable && runtime.surface() != VK_NULL_HANDLE;
    inspection.syntheticRuntime = runtime.syntheticRuntime();
    inspection.queueFamilyCount = runtime.queueFamilyCount();
    if (!runtime.valid()) {
        inspection.diagnostics = runtime.admissionDiagnostic();
    } else if (!runtime.nativeHandlesPrivate()) {
        inspection.diagnostics = "Vulkan RHI runtime native handles must stay private";
    }
    return inspection;
}

} // namespace arp::rhi_vulkan
