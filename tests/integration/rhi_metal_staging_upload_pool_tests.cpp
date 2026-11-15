#include "core/memory/cpu_allocator.h"
#include "rhi/backends/metal/metal_backend_objects.h"
#include "rhi/backends/metal/metal_device.h"
#include "rhi/backends/metal/metal_native_runtime.h"
#include "rhi/backends/metal/metal_staging_upload_pool.h"
#include "rhi/frontend/memory/memory_upload_staging_budget.h"
#include "rhi/semantics/native_backend_capabilities.h"

#include <array>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

#if defined(NDEBUG)
#error "Staging upload pool contract tests require active assertions"
#endif

namespace {

template <typename Pool> constexpr bool exposesSerialCompletion = requires(Pool & pool)
{
    pool.retireCompletedFrames(std::uint64_t{});
}

|| requires(Pool& pool)
{
    pool.completedSubmissionSerial();
}

|| requires(Pool& pool)
{
    pool.beginSubmission();
};

static_assert(!exposesSerialCompletion<arp::rhi_metal::MetalRhiStagingUploadPool>);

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

void assertMetalUploadPoolIsBackendPrivate()
{
    const auto root = projectRoot();
    const auto headerPath =
        root / "src" / "rhi" / "backends" / "metal" / "metal_staging_upload_pool.h";
    const auto appleSourcePath =
        root / "src" / "rhi" / "backends" / "metal" / "metal_staging_upload_pool.mm";
    const auto stubSourcePath =
        root / "src" / "rhi" / "backends" / "metal" / "metal_staging_upload_pool_stub.cpp";
    assert(std::filesystem::exists(headerPath));
    assert(std::filesystem::exists(appleSourcePath));
    assert(std::filesystem::exists(stubSourcePath));

    const auto publicCommands = readText(root / "src" / "rhi" / "gpu_commands.h");
    assert(publicCommands.find("MetalRhiStagingUploadPool") == std::pmr::string::npos);
    assert(publicCommands.find("MTLBuffer") == std::pmr::string::npos);

    const auto header = readText(headerPath);
    const auto appleSource = readText(appleSourcePath);
    assert(header.find("id<MTLBuffer>") == std::pmr::string::npos);
    assert(header.find("MTLBuffer") == std::pmr::string::npos);
    assert(header.find("nativeHandleExposedToUpperLayer") != std::pmr::string::npos);
    assert(appleSource.find("MTLBuffer") != std::pmr::string::npos);
    assert(appleSource.find("newBufferWithLength") != std::pmr::string::npos);
}

void assertMetalPoolSuballocatesAndRetiresExactCommand()
{
    using namespace arp::rhi_metal;

    MetalRhiStagingUploadPoolDesc poolDesc;
    poolDesc.label = "MetalUploadPool";
    poolDesc.pageSizeBytes = 4096;
    poolDesc.maxPageCount = 2;
    poolDesc.alignmentBytes = 256;
    poolDesc.preferSharedMemory = true;
    poolDesc.metadata = {2u, 64u * 1024u};

    MetalRhiStagingUploadPool pool(poolDesc);

    auto first = pool.allocate({"first", 96, 256});
    assert(first.success);
    assert(first.offsetBytes == 0);
    assert(first.sizeBytes == 96);
    assert(!first.nativeHandleExposedToUpperLayer);

    auto second = pool.allocate({"second", 256, 256});
    assert(second.success);
    assert(second.offsetBytes == 256);

    const auto beforeRetire = pool.stats();
    assert(beforeRetire.allocatedPageCount == 1u);
    assert(beforeRetire.liveSliceCount == 2u);
    assert(beforeRetire.peakAllocatedBytes >= 512u);
    assert(beforeRetire.boundedCapacity);
    assert(beforeRetire.nativeHandlesHiddenFromUpperLayer);
    assert(beforeRetire.sharedOrManagedUploadMemory);

    arp::rhi::RecordedStagingUploadJournal completed;
    assert(!completed.prepareBounded(
        2u, arp::rhi::RecordedStagingUploadJournal::metadataBytesRequired(2u)));
    auto pressure = arp::core::makeShared<arp::core::CpuMemoryQuota>(1u);
    const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
    {
        arp::core::CpuMemoryQuotaScope scope(pressure);
        assert(pool.enlist(
            completed, {first.pageIndex, first.offsetBytes, first.sizeBytes, first.frameSerial}));
        assert(pool.enlist(completed,
            {second.pageIndex, second.offsetBytes, second.sizeBytes, second.frameSerial}));
    }
    assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(completed.retireCompleted());
    const auto afterRetire = pool.stats();
    assert(afterRetire.liveSliceCount == 0u);
    assert(afterRetire.retiredSliceCount == 2u);

    auto oversized = pool.allocate({"oversized-texture", 8192, 256});
    assert(!oversized.success);
    assert(oversized.diagnostics.find("capacity") != std::pmr::string::npos);
    assert(oversized.diagnosticId == arp::core::kFrameRetiredPageSliceDiagnosticRequestExceedsPage);
    assert(oversized.diagnostics.find("uploadLabel=oversized-texture") != std::pmr::string::npos);
    assert(oversized.diagnostics.find("requestBytes=8192") != std::pmr::string::npos);
    assert(oversized.diagnostics.find("pageSizeBytes=4096") != std::pmr::string::npos);
    assert(oversized.diagnostics.find("allocatedBytes=4096") != std::pmr::string::npos);
    assert(oversized.diagnostics.find("frameSerial=") != std::pmr::string::npos);
}

void assertReducedWorkloadPoolCapacity()
{
    using namespace arp::rhi_metal;
    using namespace arp::rhi::semantics;
    constexpr UploadStagingBudgetV1 ceiling{
        1u, 16u * 1024u * 1024u, 16u * 1024u * 1024u, 16u, 256u * 1024u * 1024u, 256u};
    constexpr UploadStagingBudgetV1 workload{
        1u, 1024u * 1024u, 1024u * 1024u, 3u, 3u * 1024u * 1024u, 256u};
    static_assert(validateUploadStagingBudgetReduction(workload, ceiling).success);
    MetalRhiStagingUploadPool pool({"MetalReducedWorkload",
        workload.pageSizeBytes,
        workload.maxPageCount,
        workload.alignmentBytes,
        true,
        {2u, 64u * 1024u}});
    assert(!pool.stats().allocatedBytes);
    const auto oversized = pool.allocate(
        {"one byte over request", workload.maxRequestBytes + 1u, workload.alignmentBytes});
    assert(!oversized.success && !pool.stats().allocatedBytes);
    assert(oversized.diagnosticId == arp::core::kFrameRetiredPageSliceDiagnosticRequestExceedsPage);
    if (!describeMetalRhiNativeRuntimeBoundary().runtimeAvailableOnThisPlatform) {
        auto slice = pool.allocate(
            {"stub metadata only", workload.maxRequestBytes, workload.alignmentBytes});
        assert(slice.success && !slice.mappedData && !slice.payload);
        std::pmr::string diagnostic;
        assert(!prepareMetalRhiNativeStagingBufferForGpu(
                   slice.payload, 0u, slice.sizeBytes, diagnostic)
            && diagnostic == "RHI-METAL-STAGING-BUFFER-NATIVE-RUNTIME-UNAVAILABLE");
        assert(pool.cancel(slice) && !pool.stats().liveSliceCount);
        std::puts(
            "Metal reduced staging: metadata validator only; native mapping unavailable on this platform");
        return;
    }
    std::array<MetalRhiStagingUploadSlice, workload.maxPageCount> slices;
    for (std::size_t i = 0; i < slices.size(); ++i) {
        slices[i] =
            pool.allocate({"exact request", workload.maxRequestBytes, workload.alignmentBytes});
        assert(slices[i].success && slices[i].mappedData);
        if (describeMetalRhiNativeRuntimeBoundary().runtimeAvailableOnThisPlatform) {
            const auto native = inspectMetalRhiNativeStagingBuffer(slices[i].payload);
            assert(native.nativeRuntimeBacked && native.sizeBytes == workload.pageSizeBytes);
        }
        std::memset(slices[i].mappedData, int(i + 1u), slices[i].sizeBytes);
    }
    const auto occupied = pool.stats();
    assert(occupied.allocatedPageCount == workload.maxPageCount
        && occupied.allocatedBytes == workload.totalCapacityBytes
        && occupied.liveSliceCount == workload.maxPageCount);
    assert(!pool.allocate({"capacity exhausted", 1u, workload.alignmentBytes}).success);
    // Only unaccepted staging is cancelled here; this is native page/mapping
    // evidence on Apple, not GPU execution or a replacement completion receipt.
    assert(pool.cancel(slices[1]));
    auto replacement =
        pool.allocate({"retry cancelled page", workload.maxRequestBytes, workload.alignmentBytes});
    assert(replacement.success && replacement.pageIndex == slices[1].pageIndex);
    for (const auto i : {0u, 2u}) {
        const auto* data = static_cast<const unsigned char*>(slices[i].mappedData);
        assert(data[0] == i + 1u && data[slices[i].sizeBytes - 1u] == i + 1u);
        assert(pool.cancel(slices[i]));
    }
    assert(pool.cancel(replacement) && !pool.stats().liveSliceCount);
    assert(pool.stats().allocatedBytes == workload.totalCapacityBytes);
}

void assertMetadataCountAndCpuQuota()
{
    using namespace arp;
    using namespace rhi_metal;
    MetalRhiStagingUploadPoolDesc desc{"metadata admission", 1024u, 1u, 256u, true};
    {
        MetalRhiStagingUploadPool missing(desc);
        const auto before = core::defaultCpuAllocator().stats().allocationCount;
        const auto absent = missing.allocate({{}, 8u, 256u});
        assert(!absent.success && absent.storageDiagnostic
            && std::string_view(absent.storageDiagnostic) == "RHI-STAGING-METADATA-SLICE-CAPACITY"
            && !missing.stats().allocatedPageCount);
        assert(core::defaultCpuAllocator().stats().allocationCount == before);
    }
    desc.metadata = {2u, 1u};
    MetalRhiStagingUploadPool starved(desc);
    const auto beforeStarved = core::defaultCpuAllocator().stats().allocationCount;
    const auto refused = starved.allocate({{}, 8u, 256u});
    assert(!refused.success && refused.storageDiagnostic
        && std::string_view(refused.storageDiagnostic) == "RHI-STAGING-METADATA-CPU-ALLOCATION"
        && !starved.stats().allocatedPageCount && !starved.stats().liveSliceCount);
    assert(core::defaultCpuAllocator().stats().allocationCount == beforeStarved);
    desc.metadata = {2u, 64u * 1024u};
    MetalRhiStagingUploadPool pool(desc);
    const auto first = pool.allocate({{}, 8u, 256u});
    const auto second = pool.allocate({{}, 8u, 256u});
    assert(first.success && second.success && pool.stats().allocatedPageCount == 1u);
    const auto before = core::defaultCpuAllocator().stats().allocationCount;
    const auto full = pool.allocate({{}, 8u, 256u});
    assert(!full.success
        && std::string_view(full.storageDiagnostic)
            == core::kFrameRetiredPageSliceDiagnosticSliceCount
        && pool.stats().liveSliceCount == 2u);
    assert(core::defaultCpuAllocator().stats().allocationCount == before);
    assert(pool.cancel(first));
    const auto replacement = pool.allocate({{}, 8u, 256u});
    assert(replacement.success && replacement.offsetBytes == 512u
        && replacement.frameSerial != first.frameSerial && !pool.cancel(first));
    assert(pool.cancel(second) && pool.cancel(replacement));
}

void assertMetalPoolCancelsExactUnacceptedSlice()
{
    using namespace arp::rhi_metal;

    MetalRhiStagingUploadPool pool({"MetalExactCancel", 1024u, 1u, 256u, true, {2u, 64u * 1024u}});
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

    const auto reclaimed = pool.allocate({"reclaimed", 256u, 256u});
    assert(reclaimed.success && reclaimed.offsetBytes == 0u);
    assert(pool.cancel(reclaimed));
}

void assertMetalUploadRetirementPolicyIsExplicit()
{
    const auto root = projectRoot();
    const auto commandSource =
        readText(root / "src" / "rhi" / "backends" / "metal" / "metal_backend_commands.cpp");
    assert(commandSource.find("retireCompletedFrames(frameSerial - 1u)") == std::pmr::string::npos);
    assert(commandSource.find("beginSubmission()") == std::pmr::string::npos);
    assert(commandSource.find("completedSubmissionSerial()") == std::pmr::string::npos);
    assert(commandSource.find("completedSubmissionEpoch()") != std::pmr::string::npos);
    assert(commandSource.find("markStagingUpload") != std::pmr::string::npos);

    arp::rhi_metal::MetalRhiStagingUploadPool pool(
        {"MetalCompletionTicket", 4096u, 1u, 256u, true, {2u, 64u * 1024u}});
    const auto first = pool.allocate({"first-ticket", 4096u, 256u});
    assert(first.success);
    const auto forgedEpoch = first.frameSerial;
    const auto deferred = pool.allocate({"deferred-ticket", 4096u, 256u});
    assert(!deferred.success);
    assert(deferred.diagnosticId == arp::core::kFrameRetiredPageSliceDiagnosticPageCount);
    pool.completedSubmissionEpoch()->store(forgedEpoch, std::memory_order_release);
    assert(!pool.allocate({"forged-counter", 4096u, 256u}).success);
    arp::rhi::RecordedStagingUploadJournal journal;
    assert(!journal.prepareBounded(
        1u, arp::rhi::RecordedStagingUploadJournal::metadataBytesRequired(1u)));
    assert(pool.enlist(
        journal, {first.pageIndex, first.offsetBytes, first.sizeBytes, first.frameSerial}));
    assert(journal.retireCompleted());
    const auto recovered = pool.allocate({"recovered-ticket", 4096u, 256u});
    assert(recovered.success && recovered.frameSerial != first.frameSerial);
    // Retry telemetry remains independent of the exact allocation identity.
    // Only the original journal retired the first allocation.
    assert(pool.completedSubmissionEpoch()->load(std::memory_order_acquire) == forgedEpoch);
    pool.completedSubmissionEpoch()->fetch_add(1u, std::memory_order_release);
    assert(pool.completedSubmissionEpoch()->load(std::memory_order_acquire) == forgedEpoch + 1u);
}

void assertUnprovenCompletionCannotRetireEarlierRecording()
{
    using namespace arp::rhi_metal;
    MetalRhiStagingUploadPool pool({"UnorderedRecording", 512u, 1u, 256u, true, {2u, 64u * 1024u}});
    const auto earlier = pool.allocate({"unsubmitted", 256u, 256u});
    const auto later = pool.allocate({"later", 256u, 256u});
    assert(earlier.success && later.success);
    // Retry telemetry is not the original command's completion proof. There
    // is no serial-retirement API to turn either recording's number into one.
    pool.completedSubmissionEpoch()->fetch_add(1u, std::memory_order_release);
    const auto overlap = pool.allocate({"must-remain-full", 256u, 256u});
    assert(!overlap.success);
    assert(pool.stats().liveSliceCount == 2u);
    assert(pool.cancel(later) && pool.cancel(earlier));
}

void assertExactCompletionAndFacadeLifetime()
{
    using namespace arp;
    using namespace rhi_metal;
    rhi::RecordedStagingUploadJournal firstJournal, secondJournal;
    assert(!firstJournal.prepareBounded(
        1u, arp::rhi::RecordedStagingUploadJournal::metadataBytesRequired(1u)));
    assert(!secondJournal.prepareBounded(
        1u, arp::rhi::RecordedStagingUploadJournal::metadataBytesRequired(1u)));
    auto pool = core::makeUnique<MetalRhiStagingUploadPool>(
        MetalRhiStagingUploadPoolDesc{"ExactCompletion", 512u, 1u, 256u, true, {2u, 64u * 1024u}});
    const auto first = pool->allocate({"unsubmitted", 256u, 256u});
    const auto second = pool->allocate({"submitted-first", 256u, 256u});
    assert(first.success && second.success && first.frameSerial != second.frameSerial);
    assert(pool->enlist(
        firstJournal, {first.pageIndex, first.offsetBytes, first.sizeBytes, first.frameSerial}));
    assert(pool->enlist(secondJournal,
        {second.pageIndex, second.offsetBytes, second.sizeBytes, second.frameSerial}));
    assert(!pool->enlist(secondJournal,
        {first.pageIndex, first.offsetBytes, first.sizeBytes + 1u, first.frameSerial}));
    std::thread completion([&] {
        assert(secondJournal.retireCompleted());
    });
    completion.join();
    assert(pool->stats().liveSliceCount == 1u && pool->stats().retiredSliceCount == 1u);
    const auto reused = pool->allocate({"reuse-tail-only", 256u, 256u});
    assert(
        reused.success && reused.offsetBytes == 256u && reused.frameSerial != second.frameSerial);
    assert(!pool->cancel(second));
    assert(!pool->allocate({"earlier-still-live", 256u, 256u}).success);
    assert(pool->cancel(reused));
    pool.reset();
    // No borrowed wrapper or allocator is dereferenced after facade destruction.
    assert(firstJournal.rollback());
}

void assertMetalDeviceReportsUploadStaging()
{
    arp::rhi_metal::MetalRhiDeviceDesc desc;
    desc.label = "MetalUploadStagingContract";
    desc.memoryBudgetBytes = 16u * 1024u * 1024u;
    desc.uploadStagingPageSizeBytes = 4096u;
    desc.uploadStagingMaxPageCount = 2u;
    desc.capabilityContract =
        arp::rhi::semantics::nativeBackendCapabilityContract(arp::rhi::Backend::Metal);
    desc.capabilityContract.queriedFromNativeDevice = true;
    desc.capabilityContract.queriedExtendedFeatures = true;
    desc.capabilityContract.runtimeFeaturesQueried = true;
    desc.capabilityContract.runtimeFeatures = desc.capabilityContract.features;
    desc.enablePushConstantSetBytes = true;
    desc.enableMemorylessTransientTextures = true;
    desc.enableDrawableLifecycleGuards = true;
    desc.allowNativeHandleExposureToUpperLayers = false;
    desc.allowBlockingDrawableAcquire = false;
    desc.allowPerDrawPipelineCreation = false;
    desc.allowPerFrameShaderCompilation = false;
    desc.uploadStagingPageSizeBytes = 4096u;
    desc.uploadStagingMaxPageCount = 2u;
    const auto report = arp::rhi_metal::describeMetalRhiDevice(desc);
    assert(report.success);
    const auto runtime = arp::rhi_metal::describeMetalRhiNativeRuntimeBoundary();
    assert(report.backendOwnedUploadStagingSupported == runtime.runtimeAvailableOnThisPlatform);
    assert(report.uploadStagingNativeHandlesHidden);
    assert(report.uploadStagingBounded);
}

void assertMetalTextureUploadsRejectInvalidLayout()
{
    using namespace arp::rhi;
    using namespace arp::rhi_metal;

    if (!describeMetalRhiNativeRuntimeBoundary().runtimeAvailableOnThisPlatform) {
        return;
    }

    MetalRhiDeviceDesc desc;
    desc.label = "MetalTextureUploadLayout";
    desc.memoryBudgetBytes = 1024u * 1024u;
    desc.capabilityContract = semantics::nativeBackendCapabilityContract(Backend::Metal);
    desc.capabilityContract.queriedFromNativeDevice = true;
    desc.capabilityContract.queriedExtendedFeatures = true;
    desc.uploadStagingPageSizeBytes = 4096u;
    desc.uploadStagingMaxPageCount = 1u;
    auto device = createMetalRhiDevice(desc).takeValue();
    assert(device);
    auto encoder = device->createCommandEncoder({"MetalTextureUploadLayout"}).takeValue();
    assert(encoder);
    auto transfer = encoder->beginTransferPass({"MetalTextureUploadLayout"});
    assert(transfer);

    assert(!transfer.value()
            ->copyBufferToTexture({
                {1},
                {2},
                0,
                0,
                4,
                {0, 1, 0, 1, TextureAspect::Color},
                {4, 4, 1},
            })
            .ok());
    assert(!transfer.value()
            ->copyBufferToTexture({
                {1},
                {2},
                0,
                128,
                4,
                {0, 1, 0, 1, TextureAspect::Color},
                {4, 4, 1},
            })
            .ok());
    const auto validLayoutWithoutResources = transfer.value()->copyBufferToTexture({
        {1},
        {2},
        0,
        256,
        4,
        {0, 1, 0, 1, TextureAspect::Color},
        {4, 4, 1},
    });
    // Resource lookup/native payload validation is a separate contract. This
    // fixture intentionally has no registered native resources, so a layout
    // that passes the pitch checks must still fail closed at that boundary.
    assert(!validLayoutWithoutResources.ok());
}

void assertMetalMemoryBarrierPreservesState()
{
    using namespace arp::rhi;
    using namespace arp::rhi_metal;

    if (!describeMetalRhiNativeRuntimeBoundary().runtimeAvailableOnThisPlatform) {
        return;
    }

    MetalRhiDeviceDesc desc;
    desc.label = "MetalMemoryBarrier";
    desc.memoryBudgetBytes = 1024u * 1024u;
    desc.capabilityContract = semantics::nativeBackendCapabilityContract(Backend::Metal);
    desc.capabilityContract.queriedFromNativeDevice = true;
    desc.capabilityContract.queriedExtendedFeatures = true;
    desc.uploadStagingPageSizeBytes = 4096u;
    desc.uploadStagingMaxPageCount = 1u;
    auto device = createMetalRhiDevice(desc).takeValue();
    assert(device);

    auto buffer = device
                      ->createBuffer({
                          "MetalMemoryBarrierBuffer",
                          256u,
                          ResourceUsage::StorageBuffer,
                          MemoryUsage::GpuOnly,
                          ResourceState::ShaderWrite,
                      })
                      .takeValue();
    assert(buffer);
    auto encoder = device->createCommandEncoder({"MetalMemoryBarrier"}).takeValue();
    assert(encoder);
    const auto originalState = buffer->state();
    const auto result = encoder->memoryBarrier(*buffer,
        {
            buffer->id(),
            PipelineStage::ComputeShader,
            PipelineStage::ComputeShader,
            ResourceAccess::ShaderWrite,
            ResourceAccess::ShaderRead | ResourceAccess::ShaderWrite,
        });
    assert(result.ok());
    assert(result.stageAccessAware);
    assert(result.before == originalState && result.after == originalState);
    assert(buffer->state() == originalState);

    const auto commands = encoder->finish();
    assert(commands);
    assert(device->queue().submit(*commands.value()).success);
    device->waitIdle();
}

} // namespace

int main()
{
    assertMetadataCountAndCpuQuota();
    assertExactCompletionAndFacadeLifetime();
    assertUnprovenCompletionCannotRetireEarlierRecording();
    assertMetalUploadPoolIsBackendPrivate();
    assertMetalPoolSuballocatesAndRetiresExactCommand();
    assertReducedWorkloadPoolCapacity();
    assertMetalPoolCancelsExactUnacceptedSlice();
    assertMetalUploadRetirementPolicyIsExplicit();
    assertMetalDeviceReportsUploadStaging();
    assertMetalTextureUploadsRejectInvalidLayout();
    assertMetalMemoryBarrierPreservesState();
    return 0;
}
