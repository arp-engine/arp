#include "core/memory/cpu_allocator.h"
#include "rhi/backends/vulkan/vulkan_allocator.h"
#include "rhi/backends/vulkan/vulkan_device.h"
#include "rhi/backends/vulkan/vulkan_native_commands.h"
#include "rhi/backends/vulkan/vulkan_runtime.h"
#include "rhi/backends/vulkan/vulkan_staging_upload_pool.h"
#include "rhi/frontend/memory/memory_physical_budget_ledger.h"
#include "rhi/semantics/vulkan_device_capability_query.h"
#include "tests/fixtures/vulkan_heap_owner_fixture.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#if defined(NDEBUG)
#error "Staging upload pool contract tests require active assertions"
#endif

namespace {

std::pmr::string readText(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::ostringstream stream;
    stream << file.rdbuf();
    return arp::core::toPmrString(stream.str());
}

std::filesystem::path projectRoot()
{
#if defined(ARP_SOURCE_DIR)
    return std::filesystem::path(ARP_SOURCE_DIR);
#else
    auto current = std::filesystem::current_path();
    while (!current.empty()) {
        if (std::filesystem::exists(current / "CMakeLists.txt")
            && std::filesystem::exists(current / "src" / "rhi")) {
            return current;
        }
        const auto parent = current.parent_path();
        if (parent == current) {
            break;
        }
        current = parent;
    }
    return std::filesystem::current_path();
#endif
}

arp::core::UniquePtr<arp::rhi::GpuDevice> makeSyntheticVulkanDevice()
{
    arp::rhi::semantics::vulkan::VulkanDeviceCapabilitySnapshot snapshot;
    snapshot.queriedFromNativeDevice = true;
    snapshot.queriedExtendedFeatures = true;
    snapshot.maxPushConstantSizeBytes = 256;
    snapshot.supportsDescriptorIndexing = true;
    snapshot.supportsTimelineSynchronization = true;
    snapshot.supportsSecondaryCommandBuffers = true;
    snapshot.queueFamilyCount = 2;
    snapshot.hasDeviceLocalMemory = true;
    snapshot.hasHostVisibleMemory = true;

    arp::rhi_vulkan::VulkanRhiRuntimeDesc runtimeDesc;
    runtimeDesc.label = "SyntheticUploadRetirementRuntime";
    runtimeDesc.enableSyntheticRuntime = true;
    runtimeDesc.nativeHandlesPrivate = true;
    runtimeDesc.queueFamilyCount = snapshot.queueFamilyCount;
    runtimeDesc.hasDeviceLocalMemory = snapshot.hasDeviceLocalMemory;
    runtimeDesc.hasHostVisibleMemory = snapshot.hasHostVisibleMemory;
    const auto runtime = arp::rhi_vulkan::createVulkanRhiRuntime(runtimeDesc).takeValue();
    assert(runtime);

    arp::rhi_vulkan::VulkanRhiDeviceDesc desc;
    desc.label = "SyntheticUploadRetirementDevice";
    desc.capabilityContract =
        arp::rhi::semantics::vulkan::buildVulkanNativeCapabilityContract(snapshot);
    desc.memoryBudgetBytes = 64u * 1024u * 1024u;
    desc.runtime = runtime;
    desc.requireNativeResourceAllocation = true;
    desc.allowNativeHandleExposureToUpperLayers = false;
    desc.allowBlockingFrameWaits = false;
    desc.allowPerDrawPipelineCreation = false;
    desc.allowPerFrameShaderCompilation = false;
    return arp::rhi_vulkan::createVulkanRhiDevice(desc).takeValue();
}

void assertPoolIsBackendPrivateAndVmaBacked()
{
    const auto root = projectRoot();
    const auto header =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_staging_upload_pool.h");
    const auto source =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_staging_upload_pool.cpp");
    const auto publicCommands = readText(root / "src" / "rhi" / "gpu_commands.h");

    assert(header.find("VmaAllocator") == std::pmr::string::npos);
    assert(header.find("VmaAllocation") == std::pmr::string::npos);
    assert(publicCommands.find("VulkanRhiStagingUploadPool") == std::pmr::string::npos);
    assert(source.find("createBuffer") != std::pmr::string::npos);
    assert(source.find("MemoryUsage::CpuToGpu") != std::pmr::string::npos);
    assert(source.find("ResourceUsage::CopySrc") != std::pmr::string::npos);
    assert(source.find("vkMapMemory") == std::pmr::string::npos);
    assert(source.find("vkUnmapMemory") == std::pmr::string::npos);
    assert(source.find("vkAllocateMemory") == std::pmr::string::npos);
}

void assertValidatorPoolSuballocatesAndRetiresExactSlices()
{
    using namespace arp::rhi;
    using namespace arp::rhi_vulkan;

    VulkanRhiAllocatorDesc allocatorDesc;
    allocatorDesc.label = "SyntheticVulkanAllocator";
    allocatorDesc.memoryBudgetBytes = 64u * 1024u;
    allocatorDesc.enableVmaAllocator = true;
    allocatorDesc.exposeNativeAllocationsToUpperLayer = false;

    VulkanRhiRuntimeDesc runtimeDesc;
    runtimeDesc.label = "SyntheticUploadPoolRuntime";
    runtimeDesc.enableSyntheticRuntime = true;
    runtimeDesc.nativeHandlesPrivate = true;
    const auto runtime = createVulkanRhiRuntime(runtimeDesc).takeValue();
    assert(runtime);

    VulkanRhiAllocator allocator(allocatorDesc, runtime);

    VulkanRhiStagingUploadPoolDesc poolDesc;
    poolDesc.label = "UploadPool";
    poolDesc.pageSizeBytes = 4096;
    poolDesc.maxPageCount = 2;
    poolDesc.alignmentBytes = 256;
    poolDesc.metadata = {2u, 64u * 1024u};

    VulkanRhiStagingUploadPool pool(poolDesc, allocator);

    auto first = pool.allocate({"first", 96, 256});
    assert(first.success);
    assert(first.offsetBytes == 0);
    assert(first.sizeBytes == 96);
    assert(!first.nativeHandleExposedToUpperLayer);

    auto second = pool.allocate({"second", 256, 256});
    assert(second.success);
    assert(second.offsetBytes == 256);

    const auto beforeRetire = pool.stats();
    assert(beforeRetire.liveSliceCount == 2);
    assert(beforeRetire.allocatedPageCount == 1);
    assert(beforeRetire.peakAllocatedBytes >= 512);
    assert(beforeRetire.boundedCapacity);
    assert(beforeRetire.nativeHandlesHiddenFromUpperLayer);

    RecordedStagingUploadJournal completion;
    assert(!completion.prepareBounded(
        2u, arp::rhi::RecordedStagingUploadJournal::metadataBytesRequired(2u)));
    assert(pool.enlist(
        completion, {first.pageIndex, first.offsetBytes, first.sizeBytes, first.frameSerial}));
    assert(pool.enlist(
        completion, {second.pageIndex, second.offsetBytes, second.sizeBytes, second.frameSerial}));
    assert(completion.retireCompleted());
    const auto afterRetire = pool.stats();
    assert(afterRetire.liveSliceCount == 0);
    assert(afterRetire.retiredSliceCount == 2);

    auto oversized = pool.allocate({"oversized", 8192, 256});
    assert(!oversized.success);
    assert(oversized.diagnostics.find("capacity") != std::pmr::string::npos);
}

void assertMetadataCountAndCpuQuota(
    const std::shared_ptr<arp::rhi_vulkan::VulkanRhiRuntime>& runtime)
{
    using namespace arp;
    using namespace rhi_vulkan;
    VulkanRhiAllocator allocator({"metadata admission", 64u * 1024u, true, false}, runtime);
    VulkanRhiStagingUploadPoolDesc desc{"metadata admission", 1024u, 1u, 256u};
    {
        VulkanRhiStagingUploadPool missing(desc, allocator);
        const auto before = core::defaultCpuAllocator().stats().allocationCount;
        const auto absent = missing.allocate({{}, 8u, 256u});
        assert(!absent.success && absent.storageDiagnostic
            && std::string_view(absent.storageDiagnostic) == "RHI-STAGING-METADATA-SLICE-CAPACITY"
            && !missing.stats().allocatedPageCount);
        assert(core::defaultCpuAllocator().stats().allocationCount == before);
    }
    desc.metadata = {2u, 1u};
    VulkanRhiStagingUploadPool starved(desc, allocator);
    const auto beforeStarved = core::defaultCpuAllocator().stats().allocationCount;
    const auto refused = starved.allocate({{}, 8u, 256u});
    assert(!refused.success && refused.storageDiagnostic
        && std::string_view(refused.storageDiagnostic) == "RHI-STAGING-METADATA-CPU-ALLOCATION"
        && !starved.stats().allocatedPageCount && !starved.stats().liveSliceCount);
    assert(core::defaultCpuAllocator().stats().allocationCount == beforeStarved);
    desc.metadata = {2u, 64u * 1024u};
    VulkanRhiStagingUploadPool pool(desc, allocator);
    const auto first = pool.allocate({{}, 8u, 256u});
    const auto second = pool.allocate({{}, 8u, 256u});
    assert(first.success && second.success && pool.stats().allocatedPageCount == 1u);
    const auto before = core::defaultCpuAllocator().stats().allocationCount;
    const auto full = pool.allocate({{}, 8u, 256u});
    assert(!full.success
        && std::string_view(full.storageDiagnostic)
            == core::kFrameRetiredPageSliceDiagnosticSliceCount);
    assert(pool.stats().liveSliceCount == 2u
        && core::defaultCpuAllocator().stats().allocationCount == before);
    assert(pool.cancel(first));
    const auto replacement = pool.allocate({{}, 8u, 256u});
    assert(replacement.success && replacement.offsetBytes == 512u
        && replacement.frameSerial != first.frameSerial && !pool.cancel(first));
    assert(pool.cancel(second) && pool.cancel(replacement));
}

void assertPoolCancelsExactUnacceptedSlice()
{
    using namespace arp::rhi_vulkan;

    VulkanRhiRuntimeDesc runtimeDesc;
    runtimeDesc.label = "ExactCancelRuntime";
    runtimeDesc.enableSyntheticRuntime = true;
    runtimeDesc.nativeHandlesPrivate = true;
    const auto runtime = createVulkanRhiRuntime(runtimeDesc).takeValue();
    assert(runtime);
    assertMetadataCountAndCpuQuota(runtime);

    VulkanRhiAllocatorDesc allocatorDesc;
    allocatorDesc.label = "ExactCancelAllocator";
    allocatorDesc.memoryBudgetBytes = 64u * 1024u;
    allocatorDesc.enableVmaAllocator = true;
    VulkanRhiAllocator allocator(allocatorDesc, runtime);
    VulkanRhiStagingUploadPool pool(
        {"VulkanExactCancel", 1024u, 1u, 256u, 0u, {2u, 64u * 1024u}}, allocator);

    const auto first = pool.allocate({"first", 96u, 256u});
    const auto second = pool.allocate({"second", 256u, 256u});
    assert(first.success && first.offsetBytes == 0u);
    assert(second.success && second.offsetBytes == 256u);
    assert(pool.cancel(first));
    assert(pool.stats().liveSliceCount == 1u);

    const auto third = pool.allocate({"third", 256u, 256u});
    assert(third.success && third.offsetBytes == 512u);
    assert(pool.cancel(third));
    assert(pool.cancel(second));
    assert(pool.stats().liveSliceCount == 0u);

    const auto receipt = [](const auto& slice) {
        return arp::rhi::RecordedStagingUploadSlice{
            slice.pageIndex, slice.offsetBytes, slice.sizeBytes, slice.frameSerial};
    };
    const auto reused = pool.allocate({"same position", first.sizeBytes, 256u});
    assert(reused.success && reused.pageIndex == first.pageIndex
        && reused.offsetBytes == first.offsetBytes && reused.sizeBytes == first.sizeBytes
        && reused.frameSerial != first.frameSerial);
    arp::rhi::RecordedStagingUploadJournal journal;
    assert(!journal.prepareBounded(
        1u, arp::rhi::RecordedStagingUploadJournal::metadataBytesRequired(1u)));
    const auto reject = [&](const arp::rhi::RecordedStagingUploadSlice& stale) {
        assert(!pool.cancel(stale) && !pool.enlist(journal, stale) && journal.empty());
        assert(pool.stats().liveSliceCount == 1u && !pool.stats().retiredSliceCount);
    };
    reject(receipt(first));
    auto forged = receipt(reused);
    ++forged.sizeBytes;
    reject(forged);
    forged = receipt(reused);
    ++forged.offsetBytes;
    reject(forged);
    assert(pool.enlist(journal, receipt(reused)) && journal.retireCompleted());
    assert(!pool.stats().liveSliceCount && pool.stats().retiredSliceCount == 1u);

    arp::rhi::RecordedStagingUploadSlice former;
    {
        VulkanRhiStagingUploadPool other(
            {"other pool", 1024u, 1u, 256u, 0u, {1u, 64u * 1024u}}, allocator);
        const auto allocation = other.allocate({"same coordinates", first.sizeBytes, 256u});
        assert(allocation.success && allocation.offsetBytes == reused.offsetBytes
            && allocation.pageIndex == reused.pageIndex && allocation.sizeBytes == reused.sizeBytes
            && allocation.frameSerial != reused.frameSerial);
        assert(!other.cancel(receipt(reused)) && !other.enlist(journal, receipt(reused))
            && journal.empty() && other.stats().liveSliceCount == 1u);
        former = receipt(allocation);
        assert(other.cancel(allocation));
    }
    VulkanRhiStagingUploadPool recreated(
        {"other pool", 1024u, 1u, 256u, 0u, {1u, 64u * 1024u}}, allocator);
    const auto current = recreated.allocate({"after facade destruction", first.sizeBytes, 256u});
    assert(current.success && current.offsetBytes == former.offsetBytes
        && current.pageIndex == former.pageIndex && current.sizeBytes == former.sizeBytes
        && current.frameSerial != former.frameSerial);
    assert(!recreated.cancel(former) && !recreated.enlist(journal, former) && journal.empty()
        && recreated.stats().liveSliceCount == 1u);
    assert(recreated.enlist(journal, receipt(current)) && journal.retireCompleted()
        && !recreated.stats().liveSliceCount && recreated.stats().retiredSliceCount == 1u);
}

void assertExplicitRequestLimitAndAlignmentFloor()
{
    using namespace arp::rhi_vulkan;
    VulkanRhiRuntimeDesc runtimeDesc;
    runtimeDesc.enableSyntheticRuntime = true;
    const auto runtime = createVulkanRhiRuntime(runtimeDesc).takeValue();
    assert(runtime);
    VulkanRhiAllocator allocator({"request policy", 65536u, true, false}, runtime);
    VulkanRhiStagingUploadPoolDesc desc{"request policy", 2048u, 1u, 512u};
    desc.maxRequestBytes = 512u;
    desc.metadata = {2u, 64u * 1024u};
    VulkanRhiStagingUploadPool pool(desc, allocator);
    const auto refused = pool.allocate({"one over", 513u, 1u});
    assert(!refused.success && refused.diagnosticId == "ARP-RHI-STAGING-REQUEST-LIMIT");
    assert(pool.stats().allocatedPageCount == 0u && pool.stats().liveSliceCount == 0u
        && pool.stats().failedAllocationCount == 1u);
    const auto invalid = pool.allocate({"invalid alignment", 1u, 3u});
    assert(!invalid.success && invalid.diagnosticId == "ARP-RHI-STAGING-ALIGNMENT-INVALID");
    assert(pool.stats().allocatedPageCount == 0u);
    const auto first = pool.allocate({"small", 1u, 1u});
    const auto second = pool.allocate({"exact", 512u, 1u});
    assert(first.success && first.offsetBytes == 0u);
    assert(second.success && second.offsetBytes == 512u);
    assert(pool.cancel(first) && pool.cancel(second));
}

void assertDeviceConsumesValidatedPolicy()
{
    using namespace arp::rhi_vulkan;
    using namespace arp::rhi::semantics;
    VulkanRhiDeviceDesc desc;
    desc.memoryBudgetBytes = 65536u;
    desc.capabilityContract = nativeBackendCapabilityContract(arp::rhi::Backend::Vulkan);
    const UploadStagingBudgetV1 policy{1u, 512u, 2048u, 2u, 4096u, 512u};
    for (unsigned field = 0; field < 7; ++field) {
        auto bad = policy;
        if (field == 0)
            bad.version = 999u;
        if (field == 1)
            bad.maxRequestBytes = 0u;
        if (field == 2)
            bad.pageSizeBytes = 511u;
        if (field == 3)
            bad.maxPageCount = 0u;
        if (field == 4)
            bad.totalCapacityBytes = 4095u;
        if (field == 5)
            bad.alignmentBytes = 3u;
        if (field == 6) {
            bad.pageSizeBytes = std::numeric_limits<std::uint64_t>::max();
            bad.totalCapacityBytes = 0u;
        }
        desc.uploadStagingBudget = bad;
        const auto expected = validateUploadStagingBudget(bad);
        const auto report = describeVulkanRhiDevice(desc);
        assert(!report.success && report.diagnostics == expected.diagnosticId);
        const auto rejected = createVulkanRhiDevice(desc);
        assert(!rejected && rejected.status().diagnosticIdView() == expected.diagnosticId);
        assert(report.creationStatus.diagnosticIdView() == expected.diagnosticId);
    }
    desc.uploadStagingBudget = policy;
    // Supplied policy overrides legacy backend defaults, even invalid legacy values.
    desc.uploadStagingPageSizeBytes = 0u;
    desc.uploadStagingMaxPageCount = 0u;
    assert(describeVulkanRhiDevice(desc).success);
    auto device = createVulkanRhiDevice(desc).takeValue();
    assert(device);
    const auto observed =
        device->physicalBudgetLedger().category(PhysicalBudgetCategory::UploadStaging);
    assert(
        observed.observed() && observed.capacity == policy.totalCapacityBytes && !observed.current);
    desc.uploadStagingBudget.reset();
    desc.uploadStagingPageSizeBytes = std::numeric_limits<std::uint64_t>::max();
    desc.uploadStagingMaxPageCount = 2u;
    assert(!describeVulkanRhiDevice(desc).success && !createVulkanRhiDevice(desc));
}

void assertIncompleteCommandDoesNotReleaseAnotherCommandsSlice()
{
    using namespace arp::rhi;
    using namespace arp::rhi_vulkan;

    VulkanRhiAllocatorDesc allocatorDesc;
    allocatorDesc.label = "DistinctCommandRetirementAllocator";
    allocatorDesc.memoryBudgetBytes = 64u * 1024u;
    allocatorDesc.enableVmaAllocator = true;

    VulkanRhiRuntimeDesc runtimeDesc;
    runtimeDesc.label = "DistinctCommandRetirementRuntime";
    runtimeDesc.enableSyntheticRuntime = true;
    runtimeDesc.nativeHandlesPrivate = true;
    const auto runtime = createVulkanRhiRuntime(runtimeDesc).takeValue();
    assert(runtime);

    VulkanRhiAllocator allocator(allocatorDesc, runtime);
    VulkanRhiStagingUploadPool pool(
        {"DistinctCommandRetirementPool", 1024u, 1u, 256u, 0u, {2u, 64u * 1024u}}, allocator);

    const auto firstCommand = pool.allocate({"first-command", 256u, 256u});
    const auto secondCommand = pool.allocate({"second-command", 256u, 256u});
    assert(firstCommand.success && firstCommand.offsetBytes == 0u);
    assert(secondCommand.success && secondCommand.offsetBytes == 256u);

    RecordedStagingUploadJournal completion;
    assert(!completion.prepareBounded(
        2u, arp::rhi::RecordedStagingUploadJournal::metadataBytesRequired(2u)));
    assert(pool.enlist(completion,
        {firstCommand.pageIndex,
            firstCommand.offsetBytes,
            firstCommand.sizeBytes,
            firstCommand.frameSerial}));
    assert(completion.retireCompleted());
    const auto afterFirstCompletion = pool.stats();
    assert(afterFirstCompletion.liveSliceCount == 1u);

    const auto thirdCommand = pool.allocate({"third-command", 256u, 256u});
    assert(thirdCommand.success && thirdCommand.offsetBytes == 512u);
}

void assertCommandEncoderRetainsExactStagingJournal()
{
    const auto root = projectRoot();
    const auto commandObjects =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_command_objects.cpp");

    assert(commandObjects.find("gNextUploadRetirementSerial") == std::pmr::string::npos);
    assert(commandObjects.find("retainRecordedStagingUploads(stagingUploads_")
        != std::pmr::string::npos);
    assert(
        commandObjects.find("completedVulkanRhiSubmittedFrameSerial()") == std::pmr::string::npos);
    assert(commandObjects.find("desc.frameSerial != 0") == std::pmr::string::npos);
}

void assertNativeSwapchainSlotsRetireAfterSubmittedFrameCompletion()
{
    const auto root = projectRoot();
    const auto swapchainSource =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_swapchain.cpp");
    const auto nativeResourceHeader =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_native_resources.h");
    const auto nativeGraphicsSource =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_native_commands.cpp");

    assert(swapchainSource.find("#include \"rhi/backends/vulkan/vulkan_native_commands.h\"")
        != std::pmr::string::npos);
    assert(swapchainSource.find("retireCompletedNativeFrameSlots()") != std::pmr::string::npos);
    assert(
        swapchainSource.find("completedVulkanRhiSubmittedFrameSerial()") == std::pmr::string::npos);
    assert(swapchainSource.find("pollVulkanLegacyPresentRetirement") != std::pmr::string::npos);
    assert(
        swapchainSource.find("markFrameSlotPresented(frame.frameIndex)") != std::pmr::string::npos);
    assert(swapchainSource.find("backendVulkanSwapchainFrameSerial() const override")
        != std::pmr::string::npos);
    assert(nativeResourceHeader.find("backendVulkanSwapchainFrameSerial() const")
        != std::pmr::string::npos);
    assert(nativeGraphicsSource.find("colorTarget.backendVulkanSwapchainFrameSerial()")
        != std::pmr::string::npos);
}

void assertValidatorUploadsDoNotPublishNativeFrameSerial()
{
    using namespace arp::rhi;

    auto device = makeSyntheticVulkanDevice();
    assert(device);
    auto upload = device
                      ->createBuffer({
                          "SyntheticUploadSource",
                          256u,
                          ResourceUsage::CopySrc,
                          MemoryUsage::CpuToGpu,
                          ResourceState::CopySrc,
                      })
                      .takeValue();
    auto destination = device
                           ->createBuffer({
                               "SyntheticUploadDestination",
                               256u,
                               ResourceUsage::CopyDst,
                               MemoryUsage::GpuOnly,
                               ResourceState::CopyDst,
                           })
                           .takeValue();
    assert(upload && destination);

    auto encoder = device->createCommandEncoder({"SyntheticUploadRetirement"}).takeValue();
    assert(encoder);
    auto transfer = encoder->beginTransferPass({"SyntheticUploadRetirement"});
    assert(transfer);
    const auto uploaded = transfer.value()->uploadBuffer({
        "SyntheticUploadRetirement",
        upload->id(),
        destination->id(),
        256u,
        StagingIntent::Upload,
        true,
        77u,
    });
    assert(uploaded.ok());
    assert(transfer.value()->end().ok());
    auto commands = encoder->finish();
    assert(commands);
    const auto submitted = device->queue().submit(*commands.value());
    assert(submitted.success);
    arp::rhi_vulkan::retireCompletedVulkanRhiSubmittedCommands(*device);
    assert(arp::rhi_vulkan::completedVulkanRhiSubmittedFrameSerial(*device) == 0u);
    // Buffer-to-buffer upload consumes its supplied native source directly.
    // No staging slice was allocated, so no staging completion epoch is issued.
    assert(device->uploadStagingReadiness().completionEpoch == 0u);
}

int nativePolicy()
{
    using namespace arp;
    using namespace rhi;
    using namespace rhi::semantics;
    tests::VulkanHeadlessRuntime native;
    if (!native.runtime() || !native.runtime()->valid())
        return 77;
    assertMetadataCountAndCpuQuota(native.runtime());
    // Two explicitly packed 256-byte rows fill the sole page exactly.
    constexpr std::uint32_t row = kTextureUploadRowPitchAlignment;
    constexpr std::uint32_t bytes = row * 2u;
    const UploadStagingBudgetV1 policy{1u, bytes, bytes, 1u, bytes, row};
    const UploadStagingMetadataBudget metadata{2u, 64u * 1024u};
    auto device = tests::VulkanHeapOwnerFixture::makeDevice(
        native.runtime(), false, 16u * 1024u * 1024u, nullptr, &policy, &metadata);
    assert(device);
    const auto staging = [&]() {
        const auto report = device->physicalBudgetLedger();
        assert(report.valid());
        const auto result = report.category(PhysicalBudgetCategory::UploadStaging);
        assert(result.observed() && result.capacity == bytes
            && result.chargeRelation == PhysicalBudgetChargeRelation::OverlapsResourceAllocation);
        return result;
    };
    assert(!staging().current);
    TextureDesc image;
    image.label = "native policy upload";
    image.extent = {2u, 2u, 1u};
    image.format = TextureFormat::Rgba8Unorm;
    image.usage = TextureUsage::CopyDst | TextureUsage::CopySrc;
    auto texture = device->createTexture(image).takeValue();
    auto second = device->createTexture(image).takeValue();
    auto readback = device
                        ->createBuffer({"policy readback",
                            bytes,
                            ResourceUsage::CopyDst,
                            MemoryUsage::GpuToCpu,
                            ResourceState::CopyDst})
                        .takeValue();
    assert(texture && second && readback);
    std::array<std::uint8_t, bytes + 1u> pixels{};
    for (std::uint32_t y = 0; y < 2u; ++y)
        for (std::uint32_t x = 0; x < 8u; ++x)
            pixels[y * row + x] = static_cast<std::uint8_t>(17u + y * 8u + x);
    const auto recording = [](const char* label) {
        CommandEncoderDesc desc{label};
        desc.maxStagingUploads = 1u;
        desc.maxStagingUploadMetadataBytes =
            CommandEncoderDesc::stagingUploadMetadataBytesRequired(1u);
        return desc;
    };
    {
        auto insufficient = recording("journal bytes one less");
        --insufficient.maxStagingUploadMetadataBytes;
        const auto refused = device->createCommandEncoder(insufficient);
        assert(
            !refused && refused.status().diagnosticIdView() == "RHI-STAGING-JOURNAL-CPU-CAPACITY");
        auto zero = device->createCommandEncoder({"zero journal"}).takeValue();
        auto pass = zero->beginTransferPass({}).takeValue();
        const auto refusedUpload = pass->uploadTexture({});
        assert(!refusedUpload.ok()
            && refusedUpload.status().diagnosticIdView() == "RHI-STAGING-JOURNAL-ENTRY-CAPACITY");
        assert(!staging().current && !staging().liveCount && !staging().rejectionCount);
    }
    UploadTextureDesc upload;
    upload.label = "native staging policy";
    upload.destinationTexture = texture->id();
    upload.extent = image.extent;
    upload.format = image.format;
    upload.bytesPerRow = row;
    upload.rowsPerImage = 2u;
    upload.pixelData = pixels.data();
    upload.pixelDataSize = bytes;
    {
        auto rejected =
            device->createCommandEncoder(recording("missing upload destination")).takeValue();
        assert(rejected);
        auto pass = rejected->beginTransferPass({"missing upload destination"});
        assert(pass);
        auto missing = upload;
        missing.destinationTexture = allocateGpuResourceId();
        const auto denied = pass.value()->uploadTexture(missing);
        assert(!denied.ok()
            && denied.status().diagnosticIdView()
                == "Vulkan RHI native texture upload requires a tracked destination texture");
        assert(!staging().current && !staging().liveCount && !staging().rejectionCount);
        assert(pass.value()->end().ok());
    }
    {
        auto rejected = device->createCommandEncoder(recording("request one over")).takeValue();
        assert(rejected);
        auto pass = rejected->beginTransferPass({"request one over"});
        auto over = upload;
        ++over.pixelDataSize;
        const auto denied = pass.value()->uploadTexture(over);
        assert(
            !denied.ok() && denied.status().diagnosticIdView() == "ARP-RHI-STAGING-REQUEST-LIMIT");
        assert(!staging().current && !staging().liveCount && staging().rejectionCount == 1u);
        assert(pass.value()->end().ok());
    }
    {
        auto rejected =
            device->createCommandEncoder(recording("invalid native upload pitch")).takeValue();
        assert(rejected
            && rejected->transition(*texture, ResourceState::Undefined, ResourceState::CopyDst)
                .ok());
        auto pass = rejected->beginTransferPass({"invalid native upload pitch"});
        assert(pass);
        auto invalid = upload;
        --invalid.bytesPerRow;
        const auto denied = pass.value()->uploadTexture(invalid);
        assert(!denied.ok()
            && denied.status().diagnosticIdView()
                == "Vulkan RHI native texture upload row pitch must be 256-byte aligned");
        // The native page is cached, but the rejected copy owns no slice and
        // cannot advance completion telemetry or authorize initialized output.
        assert(staging().current == bytes && !staging().liveCount && !staging().retiredCount
            && !device->uploadStagingReadiness().completionEpoch);
        assert(pass.value()->end().ok());
    }
    {
        auto limited = device->createCommandEncoder(recording("one journal entry")).takeValue();
        assert(
            limited->transition(*texture, ResourceState::Undefined, ResourceState::CopyDst).ok());
        auto pass = limited->beginTransferPass({}).takeValue();
        assert(pass->uploadTexture(upload).ok());
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        const auto failedBefore = staging().rejectionCount;
        const auto exhausted = pass->uploadTexture(upload);
        assert(!exhausted.ok()
            && exhausted.status().diagnosticIdView() == "RHI-STAGING-JOURNAL-ENTRY-CAPACITY"
            && core::defaultCpuAllocator().stats().allocationCount == allocations);
        assert(staging().liveCount == 1u && staging().rejectionCount == failedBefore);
    }
    assert(!staging().liveCount && texture->state() == ResourceState::Undefined);
    auto encoder = device->createCommandEncoder(recording("native policy copy")).takeValue();
    assert(encoder
        && encoder->transition(*texture, ResourceState::Undefined, ResourceState::CopyDst).ok());
    auto pass = encoder->beginTransferPass({"native policy copy"});
    assert(pass && pass.value()->uploadTexture(upload).ok() && pass.value()->end().ok());
    std::move(pass).takeValue().reset();
    assert(encoder->transition(*texture, ResourceState::CopyDst, ResourceState::CopySrc).ok());
    pass = encoder->beginTransferPass({"native policy readback"});
    TextureToBufferCopyDesc copy;
    copy.sourceTexture = texture->id();
    copy.destinationBuffer = readback->id();
    copy.extent = image.extent;
    copy.bytesPerRow = row;
    copy.rowsPerImage = 2u;
    assert(pass && pass.value()->copyTextureToBuffer(copy).ok() && pass.value()->end().ok());
    std::move(pass).takeValue().reset();
    auto commands = encoder->finish();
    auto gate = device->createTimelineSemaphore(0u).takeValue();
    auto fence = device->createFence().takeValue();
    assert(commands && gate && fence);
    const auto epoch = device->uploadStagingReadiness().completionEpoch;
    assert(device->queue()
            .submit(*commands.value(), gate.get(), 1u, nullptr, 0u, fence.get())
            .success);
    const bool pending = !fence->isSignaled() && staging().liveCount == 1u;
    std::move(commands).takeValue().reset();
    encoder.reset();
    auto blocked = device->createCommandEncoder(recording("in flight staging refusal")).takeValue();
    assert(blocked);
    pass = blocked->beginTransferPass({"in flight staging refusal"});
    upload.destinationTexture = second->id();
    const auto denied = pass.value()->uploadTexture(upload);
    const bool exhausted = !denied.ok()
        && denied.status().diagnosticIdView() == "ARP-RHI-STAGING-PAGE-COUNT-EXCEEDED"
        && staging().liveCount == 1u && staging().current == bytes
        && device->uploadStagingReadiness().completionEpoch == epoch;
    assert(pass.value()->end().ok());
    std::move(pass).takeValue().reset();
    blocked.reset();
    // Unblock before asserting in-flight observations, including the red path.
    gate->signal(1u);
    fence->wait();
    device->waitIdle();
    assert(pending && exhausted);
    assert(!staging().liveCount && staging().current == bytes && staging().retiredCount == 1u
        && device->uploadStagingReadiness().completionEpoch > epoch);
    core::pmr::String diagnostic;
    auto payload = rhi_vulkan::vulkanRhiNativePayload(*readback);
    assert(payload && payload->backendMappedData()
        && payload->backendInvalidateMappedRead(0u, bytes, diagnostic));
    const auto* actual = static_cast<const std::uint8_t*>(payload->backendMappedData());
    for (std::uint32_t y = 0; y < 2u; ++y)
        assert(std::memcmp(actual + y * row, pixels.data() + y * row, 8u) == 0);
    auto recovered = device->createCommandEncoder(recording("recovered staging")).takeValue();
    assert(recovered
        && recovered->transition(*second, ResourceState::Undefined, ResourceState::CopyDst).ok());
    pass = recovered->beginTransferPass({"recovered staging"});
    assert(pass && pass.value()->uploadTexture(upload).ok() && pass.value()->end().ok());
    assert(staging().liveCount == 1u && staging().peak == bytes);
    std::move(pass).takeValue().reset();
    recovered.reset();
    assert(!staging().liveCount && staging().current == bytes);
    std::puts(
        "VulkanUploadStagingPolicy/1 native PASS: missing destination, request refusal, failed-copy rollback, exact upload/readback, pending-page refusal, exact retirement and recovery");
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--native-policy")
        return nativePolicy();
    assertPoolIsBackendPrivateAndVmaBacked();
    assertValidatorPoolSuballocatesAndRetiresExactSlices();
    assertPoolCancelsExactUnacceptedSlice();
    assertExplicitRequestLimitAndAlignmentFloor();
    assertDeviceConsumesValidatedPolicy();
    assertIncompleteCommandDoesNotReleaseAnotherCommandsSlice();
    assertCommandEncoderRetainsExactStagingJournal();
    assertNativeSwapchainSlotsRetireAfterSubmittedFrameCompletion();
    assertValidatorUploadsDoNotPublishNativeFrameSerial();
    return 0;
}
