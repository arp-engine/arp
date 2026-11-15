#include "rhi/backends/vulkan/vulkan_device.h"
#include "rhi/frontend/device/fallback_planner.h"
#include "rhi/semantics/native_command_lowering.h"
#include "tests/fixtures/vulkan_core_capability_query_fixture.h"

#include <cassert>
#include <cstring>
#include <limits>
#include <string_view>

namespace {

using arp::rhi_vulkan::VulkanRhiRuntime;
using arp::tests::VulkanCoreCapabilityQueryFixture;

void assertClosed(const VulkanRhiRuntime& runtime, const char* diagnostic)
{
    assert(!runtime.coreQueueCapabilities().graphics);
    assert(!runtime.coreQueueCapabilities().compute);
    assert(std::strcmp(runtime.coreQueueCapabilityDiagnostic(), diagnostic) == 0);
}

void queueFlagsAndCachedReads()
{
    for (const VkQueueFlags flags : {0u,
             VkQueueFlags(VK_QUEUE_TRANSFER_BIT),
             VkQueueFlags(VK_QUEUE_GRAPHICS_BIT),
             VkQueueFlags(VK_QUEUE_COMPUTE_BIT),
             VkQueueFlags(VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)}) {
        for (std::uint32_t index = 0u; index < 2u; ++index) {
            VulkanCoreCapabilityQueryFixture query;
            query.families[index].queueFlags = flags;
            auto desc = query.descriptor();
            desc.graphicsQueueFamilyIndex = index;
            VulkanRhiRuntime runtime(desc);
            assert(runtime.valid()); // Fixture validity is not native execution.
            const auto reads = query.familyQueries;
            const auto queueReads = query.queueQueries;
            for (unsigned repeat = 0u; repeat < 100u; ++repeat) {
                const auto caps = runtime.coreQueueCapabilities();
                assert(caps.graphics == ((flags & VK_QUEUE_GRAPHICS_BIT) != 0u));
                assert(caps.compute == ((flags & VK_QUEUE_COMPUTE_BIT) != 0u));
            }
            assert(query.familyQueries == reads && reads == 2u);
            assert(query.queueQueries == queueReads && queueReads == 1u);
            if ((flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == 0u)
                assertClosed(runtime, "RHI-VULKAN-CORE-QUEUE-UNSUPPORTED");
            else
                assert(runtime.coreQueueCapabilityDiagnostic() == nullptr);
        }
    }
}

void missingAndMismatchedSources()
{
    for (unsigned failure = 0u; failure < 10u; ++failure) {
        VulkanCoreCapabilityQueryFixture query;
        auto desc = query.descriptor();
        const char* diagnostic = "RHI-VULKAN-CORE-QUEUE-IDENTITY-MISMATCH";
        switch (failure) {
        case 0u:
            query.familyQueryAvailable = false;
            diagnostic = "RHI-VULKAN-CORE-QUEUE-QUERY-UNAVAILABLE";
            break;
        case 1u:
            query.queueQueryAvailable = false;
            diagnostic = "RHI-VULKAN-CORE-QUEUE-QUERY-UNAVAILABLE";
            break;
        case 2u:
            desc.graphicsQueue = VK_NULL_HANDLE;
            diagnostic = "RHI-VULKAN-CORE-QUEUE-QUERY-UNAVAILABLE";
            break;
        case 3u:
            query.reportedCount = 3u;
            break;
        case 4u:
            desc.graphicsQueueFamilyIndex = 2u;
            break;
        case 5u:
            desc.graphicsQueueFamilyIndex = std::numeric_limits<std::uint32_t>::max();
            break;
        case 6u:
            query.reportedCount = 0u;
            break;
        case 7u:
            query.secondCount = 1u;
            break;
        case 8u:
            query.families[0].queueCount = 0u;
            break;
        case 9u:
            query.queriedQueue = arp::rhi_vulkan::syntheticHandle<VkQueue>(5u);
            break;
        }
        VulkanRhiRuntime runtime(desc);
        assertClosed(runtime, diagnostic);
    }
    for (std::uint32_t declared = 0u; declared < 4u; ++declared) {
        VulkanCoreCapabilityQueryFixture query;
        auto desc = query.descriptor();
        desc.queueFamilyCount = declared;
        VulkanRhiRuntime runtime(desc);
        assert(runtime.coreQueueCapabilityDiagnostic() == nullptr);
        assert(runtime.coreQueueCapabilities().graphics && runtime.coreQueueCapabilities().compute);
    }
    VulkanCoreCapabilityQueryFixture query;
    auto desc = query.descriptor();
    desc.enableSyntheticRuntime = true;
    VulkanRhiRuntime synthetic(desc);
    assertClosed(synthetic, "RHI-DEVICE-NATIVE-RUNTIME-UNAVAILABLE");
    assert(query.familyQueries == 0u && query.queueQueries == 0u);
}

void memoryFactsDoNotInheritDescriptorDefaults()
{
    for (unsigned failure = 0u; failure < 6u; ++failure) {
        VulkanCoreCapabilityQueryFixture query;
        if (failure == 0u)
            query.memoryQueryAvailable = false;
        if (failure == 1u)
            query.memoryTypeCount = 0u;
        if (failure == 2u)
            query.memoryTypeCount = VK_MAX_MEMORY_TYPES + 1u;
        auto desc = query.descriptor();
        if (failure == 3u)
            desc.getInstanceProcAddr = nullptr;
        if (failure == 4u)
            desc.instance = VK_NULL_HANDLE;
        if (failure == 5u)
            desc.physicalDevice = VK_NULL_HANDLE;
        desc.hasDeviceLocalMemory = true;
        desc.hasHostVisibleMemory = true;
        VulkanRhiRuntime runtime(desc);
        assert(runtime.memoryProperties().memoryTypeCount == 0u);
    }
    VulkanCoreCapabilityQueryFixture query;
    VulkanRhiRuntime runtime(query.descriptor());
    assert(runtime.memoryProperties().memoryTypeCount == 2u);
}

void unavailableDeviceCannotPublishCallerClaims()
{
    arp::rhi_vulkan::VulkanRhiDeviceDesc desc;
    desc.memoryBudgetBytes = 64u * 1024u;
    desc.uploadStagingPageSizeBytes = 16u * 1024u;
    desc.uploadStagingMaxPageCount = 1u;
    desc.capabilityContract =
        arp::rhi::semantics::nativeBackendCapabilityContract(arp::rhi::Backend::Vulkan);
    desc.capabilityContract.queriedFromNativeDevice = true;
    desc.capabilityContract.queriedExtendedFeatures = true;
    auto device = arp::rhi_vulkan::createVulkanRhiDevice(desc).takeValue();
    // The legacy diagnostic-only object is not proof of a connected device.
    assert(device);
    const auto caps = device->capabilities();
    assert(!caps.core.graphics && !caps.core.compute);
    assert(!caps.explicitFeatures.explicitBarriers);
    assert(!caps.memory.deviceLocal && !caps.memory.hostVisible);
    assert(caps.swapchain.requestedImageCount == 0u && caps.swapchain.maxFramesInFlight == 0u);
    assert(!caps.features.nativeSync && !caps.features.computeDispatch);
    assert(!caps.pushConstantLoweringHasExecutablePayload);
    for (const auto& status : caps.executionStatuses)
        assert(!status.executable);
    const auto stats = arp::rhi_vulkan::inspectVulkanRhiNativeResourceStats(*device);
    assert(!stats.runtimeConnected);
    assert(stats.nativeBufferCreateCount == 0u && stats.nativeQueueSubmitCount == 0u);
}

void indirectEnablementAndCachedReads()
{
    using namespace arp::rhi;
    using namespace arp::rhi::semantics;
    // Each scenario changes one authoritative source from the fully enabled
    // case. Injected queries prove admission only, never native execution.
    enum class Source {
        Enabled,
        Unreported,
        MultiDisabled,
        CountDisabled,
        MultiUnsupported,
        CountUnsupported,
        MissingProperties,
        MissingFeatures,
        MissingIndirectEntry,
        MissingCountEntry,
        ZeroLimit,
        BeforeCore12,
        NonGraphicsQueue,
        Synthetic
    };

    struct Case {
        Source source;
        bool fixed;
        bool multi;
        bool counted;
    };

    const Case cases[] = {
        {Source::Enabled, true, true, true},
        {Source::Unreported, true, false, false},
        {Source::MultiDisabled, true, false, true},
        {Source::CountDisabled, true, true, false},
        {Source::MultiUnsupported, true, false, true},
        {Source::CountUnsupported, true, true, false},
        {Source::MissingProperties, false, false, false},
        {Source::MissingFeatures, false, false, false},
        {Source::MissingIndirectEntry, false, false, false},
        {Source::MissingCountEntry, true, true, false},
        {Source::ZeroLimit, false, false, false},
        {Source::BeforeCore12, false, false, false},
        {Source::NonGraphicsQueue, false, false, false},
        {Source::Synthetic, false, false, false},
    };
    for (const auto& test : cases) {
        VulkanCoreCapabilityQueryFixture query;
        query.propertiesQueryAvailable = true;
        query.featuresQueryAvailable = true;
        query.indirectEntrypointsAvailable = true;
        query.indirectCountEntrypointAvailable = true;
        query.multiDrawIndirectSupported = true;
        query.drawIndirectCountSupported = true;
        query.maxDrawIndirectCount = 4u;
        auto desc = query.descriptor();
        desc.indirectDrawEnablementReported = true;
        desc.multiDrawIndirectEnabled = true;
        desc.drawIndirectCountEnabled = true;
        switch (test.source) {
        case Source::Enabled:
            break;
        case Source::Unreported:
            desc.indirectDrawEnablementReported = false;
            break;
        case Source::MultiDisabled:
            desc.multiDrawIndirectEnabled = false;
            break;
        case Source::CountDisabled:
            desc.drawIndirectCountEnabled = false;
            break;
        case Source::MultiUnsupported:
            query.multiDrawIndirectSupported = false;
            break;
        case Source::CountUnsupported:
            query.drawIndirectCountSupported = false;
            break;
        case Source::MissingProperties:
            query.propertiesQueryAvailable = false;
            break;
        case Source::MissingFeatures:
            query.featuresQueryAvailable = false;
            break;
        case Source::MissingIndirectEntry:
            query.indirectEntrypointsAvailable = false;
            break;
        case Source::MissingCountEntry:
            query.indirectCountEntrypointAvailable = false;
            break;
        case Source::ZeroLimit:
            query.maxDrawIndirectCount = 0u;
            break;
        case Source::BeforeCore12:
            query.apiVersion = VK_API_VERSION_1_1;
            break;
        case Source::NonGraphicsQueue:
            query.families[0].queueFlags = VK_QUEUE_COMPUTE_BIT;
            break;
        case Source::Synthetic:
            desc.enableSyntheticRuntime = true;
            break;
        }
        VulkanRhiRuntime runtime(desc);
        const auto propertyReads = query.propertiesQueries;
        const auto featureReads = query.featuresQueries;
        const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned repeat = 0u; repeat < 100u; ++repeat) {
            const auto& facts = runtime.indirectDrawFacts();
            assert((!vulkanIndirectDrawDiagnostic(facts, 1u, false)) == test.fixed);
            assert((!vulkanIndirectDrawDiagnostic(facts, 2u, false)) == test.multi);
            assert((!vulkanIndirectDrawDiagnostic(facts, 1u, true)) == test.counted);
            assert(vulkanIndirectDrawDiagnostic(facts, 5u, false));
        }
        assert(query.propertiesQueries == propertyReads && propertyReads <= 1u);
        assert(query.featuresQueries == featureReads && featureReads <= 1u);
        assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);

        // The same effective declaration drives capability/status publication
        // and command lowering. Runtime facts only restrict existing features.
        auto contract = nativeBackendCapabilityContract(Backend::Vulkan);
        contract.queriedFromNativeDevice = true;
        contract.features.push_back(NativeBackendFeature::DrawIndirectCount);
        applyVulkanIndirectDrawFacts(contract, runtime.indirectDrawFacts());
        assert(
            hasExecutableNativeFeature(contract, NativeBackendFeature::IndirectDraw) == test.fixed);
        assert(hasExecutableNativeFeature(contract, NativeBackendFeature::DrawIndirectCount)
            == test.counted);
        assert(hasNativeFeature(contract, NativeBackendFeature::PushConstants));
        EngineFeatureRequirementSet requirements;
        requirements.features = {
            {EngineFeature::IndirectDraw, {}}, {EngineFeature::MultiDrawIndirectCount, {}}};
        const auto plan = buildNativeEngineFallbackPlan(contract, requirements);
        DeviceCapabilities caps;
        plan.applyTo(caps);
        assert(caps.features.indirectDraw == test.fixed);
        assert(caps.features.multiDrawIndirectCount == test.counted);
        for (const auto& status : plan.executionStatuses)
            assert(status.executable
                == (status.feature == EngineFeature::IndirectDraw ? test.fixed : test.counted));
        CommandWorkloadDesc workload;
        workload.commandCount = 1u;
        workload.usesIndirectDraw = true;
        assert(
            lowerCommandWorkload(contract, workload, CommandRecordingIntent::PrimaryCommandBuffer)
                .success
            == test.fixed);
        workload.usesGpuCountedIndirectDraw = true;
        assert(
            lowerCommandWorkload(contract, workload, CommandRecordingIntent::PrimaryCommandBuffer)
                .success
            == test.counted);

        contract.features.clear();
        contract.features.push_back(NativeBackendFeature::DrawIndirectCount);
        applyVulkanIndirectDrawFacts(contract, runtime.indirectDrawFacts());
        assert(contract.features.empty()); // GPU count requires the declared indirect substrate.
        applyVulkanIndirectDrawFacts(contract, runtime.indirectDrawFacts());
        assert(contract.features.empty()); // Runtime support never opts a feature in.
    }
}

} // namespace

int main()
{
    queueFlagsAndCachedReads();
    missingAndMismatchedSources();
    memoryFactsDoNotInheritDescriptorDefaults();
    unavailableDeviceCannotPublishCallerClaims();
    indirectEnablementAndCachedReads();
}
