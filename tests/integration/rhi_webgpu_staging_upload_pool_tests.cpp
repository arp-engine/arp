#include "../fixtures/cpp_source_evidence.h"
#include "../fixtures/webgpu_original_texture_upload_source_fixture.h"
#include "core/memory/cpu_allocator.h"
#include "rhi/backends/webgpu/webgpu_device.h"
#include "rhi/backends/webgpu/webgpu_staging_upload_pool.h"
#include "rhi/frontend/model/transfer_policy.h"
#include "rhi/semantics/native_backend_capabilities.h"
#include "rhi/semantics/webgpu_runtime_capability_bridge.h"
#include "rhi/semantics/webgpu_runtime_profile.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>

#if defined(NDEBUG)
#error "Staging upload pool contract tests require active assertions"
#endif

namespace {

arp::tests::CppSourceEvidence readText(const std::filesystem::path& path)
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

void assertWebGpuUploadPoolIsBackendPrivate()
{
    const auto root = projectRoot();
    const auto headerPath =
        root / "src" / "rhi" / "backends" / "webgpu" / "webgpu_staging_upload_pool.h";
    const auto sourcePath =
        root / "src" / "rhi" / "backends" / "webgpu" / "webgpu_staging_upload_pool.cpp";
    assert(std::filesystem::exists(headerPath));
    assert(std::filesystem::exists(sourcePath));

    const auto publicCommands = readText(root / "src" / "rhi" / "gpu_commands.h");
    assert(publicCommands.find("WebGpuRhiStagingUploadPool") == std::pmr::string::npos);
    assert(publicCommands.find("WGPUBuffer") == std::pmr::string::npos);

    const auto header = readText(headerPath);
    const auto source = readText(sourcePath);
    assert(header.find("WGPUBuffer") == std::pmr::string::npos);
    assert(source.find("reserveImmediateQueueWrite") != std::pmr::string::npos);
    assert(source.find("releaseImmediateQueueWrite") != std::pmr::string::npos);
    const auto native = readText(root / "src/rhi/backends/webgpu/webgpu_native_resources.cpp");
    assert(native.find("wgpuQueueWriteBuffer") != std::pmr::string::npos
        || native.find("queue.writeBuffer") != std::pmr::string::npos);
}

template <class Pool> constexpr bool exposesPersistentStaging = requires(Pool & pool)
{
    pool.allocate({});
}

|| requires(Pool& pool)
{
    pool.beginSubmission();
}

|| requires(Pool& pool)
{
    pool.completedSubmissionSerial();
}

|| requires(Pool& pool)
{
    pool.retireCompletedFrames(1u);
};

void assertWebGpuImmediateBudgetTracksActualCopyBytes()
{
    using namespace arp;
    using namespace rhi_webgpu;
    static_assert(!exposesPersistentStaging<WebGpuRhiStagingUploadPool>);
    WebGpuRhiStagingUploadPool pool({"ImmediateBudget", 1024u, 256u, true});
    const auto first = pool.reserveImmediateQueueWrite(96u, 0u);
    const auto second = pool.reserveImmediateQueueWrite(256u, 256u);
    assert(first && first.value() == 256u && second && second.value() == 256u);
    const auto held = pool.stats();
    assert(held.writeCount == 2u && held.liveWriteCount == 2u);
    assert(held.liveBytes == 512u && held.peakBytes == 512u);

    const auto over = pool.reserveImmediateQueueWrite(513u, 256u);
    assert(!over
        && over.status().diagnosticIdView()
            == rhi::semantics::kUploadStagingInFlightCapacityDiagnostic);
    assert(pool.stats().liveBytes == held.liveBytes && pool.stats().writeCount == held.writeCount);
    pool.releaseImmediateQueueWrite(second.value());
    pool.releaseImmediateQueueWrite(first.value());
    assert(!pool.stats().liveBytes && !pool.stats().liveWriteCount);
    assert(pool.stats().releasedWriteCount == 2u);

    const auto entire = pool.reserveImmediateQueueWrite(1024u, 256u);
    assert(entire && entire.value() == 1024u);
    assert(!pool.reserveImmediateQueueWrite(1u, 256u));
    WebGpuRhiStagingUploadPool independent({"IndependentBudget", 256u, 256u, true});
    const auto separate = independent.reserveImmediateQueueWrite(1u, 256u);
    assert(separate && independent.stats().liveBytes == 256u);
    independent.releaseImmediateQueueWrite(separate.value());
    pool.releaseImmediateQueueWrite(entire.value());
    assert(pool.stats().peakBytes == 1024u && !pool.stats().liveBytes);
}

void assertWebGpuImmediateBudgetRejectsInvalidAndOverflowingInput()
{
    using namespace arp;
    using namespace rhi_webgpu;
    WebGpuRhiStagingUploadPool pool({"ImmediateLimits", 1024u, 256u, true});
    const auto zero = pool.reserveImmediateQueueWrite(0u, 256u);
    assert(!zero
        && zero.status().diagnosticIdView() == core::kFrameRetiredPageSliceDiagnosticSizeZero);
    const auto oversized = pool.reserveImmediateQueueWrite(1025u, 256u);
    assert(!oversized
        && oversized.status().diagnosticIdView()
            == core::kFrameRetiredPageSliceDiagnosticRequestExceedsPage);
    assert(!pool.stats().liveBytes && pool.stats().failedWriteCount == 2u);

    WebGpuRhiStagingUploadPool disabled({"NoQueueWrite", 1024u, 256u, false});
    const auto refused = disabled.reserveImmediateQueueWrite(1u, 256u);
    assert(!refused
        && refused.status().diagnosticIdView() == core::kFrameRetiredPageSliceDiagnosticNoCapacity);
    WebGpuRhiStagingUploadPool absent({"NoCapacity", 0u, 256u, true});
    const auto missing = absent.reserveImmediateQueueWrite(1u, 256u);
    assert(!missing
        && missing.status().diagnosticIdView() == core::kFrameRetiredPageSliceDiagnosticNoCapacity);

    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    WebGpuRhiStagingUploadPool range({"AlignmentOverflow", maximum, 256u, true});
    const auto overflow = range.reserveImmediateQueueWrite(maximum, 256u);
    assert(!overflow
        && overflow.status().diagnosticIdView()
            == core::kFrameRetiredPageSliceDiagnosticAlignmentRange);
    assert(!range.stats().liveBytes);
    const auto exact = range.reserveImmediateQueueWrite(maximum, 1u);
    assert(exact && exact.value() == maximum && range.stats().liveBytes == maximum);
    assert(!range.reserveImmediateQueueWrite(1u, 1u));
    range.releaseImmediateQueueWrite(exact.value());
    assert(!range.stats().liveBytes);
}

void assertWebGpuImmediateBudgetNeedsNoSliceMetadata()
{
    using namespace arp;
    using namespace rhi_webgpu;
    WebGpuRhiStagingUploadPool pool({"ScalarAdmission", 8192u, 1u, true});
    auto pressure = core::makeShared<core::CpuMemoryQuota>(1u);
    const auto before = core::defaultCpuAllocator().stats().allocationCount;
    {
        core::CpuMemoryQuotaScope scope(pressure);
        // More simultaneous writes than the deleted synthetic ring ceiling.
        // No per-write object, page directory or slice array is allocated.
        for (std::uint32_t i = 0u; i < 5000u; ++i) {
            const auto admitted = pool.reserveImmediateQueueWrite(1u, 1u);
            assert(admitted && admitted.value() == 1u);
        }
        assert(pool.stats().liveBytes == 5000u && pool.stats().liveWriteCount == 5000u);
        const auto refused = pool.reserveImmediateQueueWrite(8192u, 1u);
        assert(!refused
            && refused.status().diagnosticIdView()
                == rhi::semantics::kUploadStagingInFlightCapacityDiagnostic);
        for (std::uint32_t i = 0u; i < 5000u; ++i)
            pool.releaseImmediateQueueWrite(1u);
        for (std::uint32_t i = 0u; i < 2u; ++i) {
            const auto reused = pool.reserveImmediateQueueWrite(8192u, 1u);
            assert(reused && reused.value() == 8192u);
            pool.releaseImmediateQueueWrite(reused.value());
        }
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == before);
    assert(!pressure->liveBytes());
    assert(!pool.stats().liveBytes && !pool.stats().liveWriteCount);
    assert(pool.stats().releasedWriteCount == pool.stats().writeCount);
}

void assertMetadataCeilingsLowerWithoutRetainedSlices()
{
    using namespace arp;
    using namespace rhi::semantics;
    using Storage = UploadStagingMetadataStorage;
    const UploadStagingMetadataBudget budget{4096u, 4u * 1024u * 1024u};
    for (const auto backend : {rhi::Backend::Vulkan, rhi::Backend::Metal}) {
        const auto plan = lowerUploadStagingMetadata(backend, budget, 4u);
        assert(!plan.diagnostic && plan.storage == Storage::RetainedPageSlices);
        assert(lowerUploadStagingMetadata(backend, {}, 4u).diagnostic);
        assert(lowerUploadStagingMetadata(backend, budget, UINT32_MAX).diagnostic);
    }
    assert(
        lowerUploadStagingMetadata(rhi::Backend::Null, budget).storage == Storage::ValidationOnly);
    assert(!lowerUploadStagingMetadata(rhi::Backend::Null, budget).diagnostic);
    assert(lowerUploadStagingMetadata(rhi::Backend::WebGL, budget).diagnostic);
    assert(!lowerUploadStagingMetadata(rhi::Backend::WebGL, {}).diagnostic);
    const auto immediate = lowerUploadStagingMetadata(rhi::Backend::WebGPU, budget);
    assert(!immediate.diagnostic && immediate.storage == Storage::ImmediateCopy);
    assert(!lowerUploadStagingMetadata(rhi::Backend::WebGPU, {}).diagnostic);

    rhi_webgpu::WebGpuRhiStagingUploadPoolDesc desc{"ExplicitMetadataCeiling", 1024u, 256u, true};
    desc.metadata = budget;
    rhi_webgpu::WebGpuRhiStagingUploadPool pool(desc);
    const auto before = core::defaultCpuAllocator().stats().allocationCount;
    auto pressure = core::makeShared<core::CpuMemoryQuota>(1u);
    const auto prepared = core::defaultCpuAllocator().stats().allocationCount;
    {
        core::CpuMemoryQuotaScope scope(pressure);
        for (unsigned i = 0; i < 100; ++i) {
            const auto copy = pool.reserveImmediateQueueWrite(513u, 256u);
            assert(copy && copy.value() == 768u);
            assert(pool.stats().metadataStorage == Storage::ImmediateCopy);
            assert(pool.stats().retainedSliceMetadataBytes == 0u);
            pool.releaseImmediateQueueWrite(copy.value());
        }
    }
    assert(prepared >= before && core::defaultCpuAllocator().stats().allocationCount == prepared);
    assert(!pressure->liveBytes() && !pool.stats().liveBytes);
    for (const auto invalid :
        {UploadStagingMetadataBudget{1u, 0u}, UploadStagingMetadataBudget{0u, 4096u}}) {
        desc.metadata = invalid;
        rhi_webgpu::WebGpuRhiStagingUploadPool rejected(desc);
        const auto plan = lowerUploadStagingMetadata(rhi::Backend::WebGPU, invalid);
        assert(plan.diagnostic);
        const auto copy = rejected.reserveImmediateQueueWrite(256u, 256u);
        assert(!copy && copy.status().diagnosticIdView() == plan.diagnostic);
        const auto stats = rejected.stats();
        assert(stats.liveBytes == 0u && stats.writeCount == 0u && stats.failedWriteCount == 1u);
    }
}

void assertWebGpuUploadRetirementPolicyIsExplicit()
{
    const auto root = projectRoot();
    const auto commandSource =
        readText(root / "src" / "rhi" / "backends" / "webgpu" / "webgpu_backend_commands.cpp");
    assert(commandSource.find("stagingUploadPool_->retireCompletedFrames(frameSerial - 1u)")
        == std::pmr::string::npos);
    assert(commandSource.find("beginSubmission()") == std::pmr::string::npos);
    assert(commandSource.find("completedSubmissionSerial()") == std::pmr::string::npos);
    assert(commandSource.find("RecordedStagingUploadJournal") == std::pmr::string::npos);
    assert(commandSource.find("markStagingUpload") == std::pmr::string::npos);
    const auto nativeRuntime =
        readText(root / "src" / "rhi" / "backends" / "webgpu" / "webgpu_native_runtime.cpp");
    assert(nativeRuntime.find("webGpuNativeTrackStagingUploadUntilCompletion")
        == std::pmr::string::npos);
    assert(nativeRuntime.find("RetainedUploadBuffers") == std::pmr::string::npos);
    assert(nativeRuntime.find("webGpuNativeTrackQueueSubmission") == std::pmr::string::npos);
    assert(nativeRuntime.find("kWebGpuMaxPendingSubmissions") == std::pmr::string::npos);
    assert(nativeRuntime.find("g_webGpuBackpressureEnabled") == std::pmr::string::npos);
    const auto uploadBegin =
        commandSource.find("uploadTexture(const rhi::UploadTextureDesc& desc)");
    const auto unavailable =
        commandSource.find("RHI-WEBGPU-STAGING-COPY-PATH-UNAVAILABLE", uploadBegin);
    const auto reserve = commandSource.find("reserveImmediateQueueWrite(", uploadBegin);
    const auto write = commandSource.find("nativePayload_->recordTextureUpload(", uploadBegin);
    const auto retire = commandSource.find("releaseImmediateQueueWrite(", uploadBegin);
    assert(uploadBegin < unavailable && unavailable < reserve && reserve < write && write < retire);
    const auto uploadEnd = commandSource.find("readbackTexture(", retire);
    const auto uploadSource = commandSource.substr(uploadBegin, uploadEnd - uploadBegin);
    assert(uploadSource.find("stagingSubmissionSerial_") == std::pmr::string::npos);
    assert(uploadSource.find("stagingUploads_") == std::pmr::string::npos);
}

void assertWebGpuDeviceReportsUploadStaging()
{
    arp::rhi_webgpu::WebGpuRhiDeviceDesc desc;
    desc.label = "WebGpuUploadStagingContract";
    desc.memoryBudgetBytes = 16u * 1024u * 1024u;
    arp::rhi::WebGpuRuntimeProbe probe;
    probe.browserRuntime = true;
    probe.canvasSurface = true;
    probe.nativeDevice = true;
    probe.computeDispatch = true;
    probe.storageTextureBinding = true;
    probe.storageBuffer = true;
    probe.maxTexture2DSize = 4096;
    probe.maxColorAttachments = 4;
    probe.maxDescriptorBindings = 16;
    probe.maxSampledTexturesPerShaderStage = 16;
    probe.uniformBufferOffsetAlignment = 256;
    probe.storageBufferOffsetAlignment = 256;
    probe.maxUniformBufferBindingSize = 65536;
    probe.maxStorageBufferBindingSize = 134217728;
    desc.runtimeProfile = arp::rhi::buildWebGpuRuntimeProfile(probe);
    auto bridge = arp::rhi::semantics::buildWebGpuRuntimeCapabilityContract(desc.runtimeProfile);
    assert(bridge.success);
    desc.capabilityContract = bridge.contract;
    desc.pushConstantUploadRingByteCapacity = 4096;
    desc.uploadStagingByteCapacity = 8u * 1024u * 1024u;
    desc.requireComputeStorageRuntimePromotion = true;
    desc.uploadStagingMetadata = {4096u, 4u * 1024u * 1024u};
    const auto report = arp::rhi_webgpu::describeWebGpuRhiDevice(desc);
    assert(report.success);
    assert(report.backendOwnedUploadStagingSupported);
    assert(report.uploadStagingNativeHandlesHidden);
    assert(report.uploadStagingBounded);
    assert(report.pushConstantUploadRingByteCapacity == 4096u);
    assert(report.uploadStagingByteCapacity == 8u * 1024u * 1024u);
    assert(!report.uploadStagingMetadataLowering.diagnostic
        && report.uploadStagingMetadataLowering.storage
            == arp::rhi::semantics::UploadStagingMetadataStorage::ImmediateCopy);
    assert(!report.retainedUploadSliceMetadataBytes);
    for (const auto invalid : {arp::rhi::semantics::UploadStagingMetadataBudget{1u, 0u},
             arp::rhi::semantics::UploadStagingMetadataBudget{0u, 4096u}}) {
        desc.uploadStagingMetadata = invalid;
        const auto rejected = arp::rhi_webgpu::describeWebGpuRhiDevice(desc);
        assert(!rejected.success && !rejected.creationStatus
            && rejected.creationStatus.diagnosticIdView()
                == rejected.uploadStagingMetadataLowering.diagnostic);
    }
}

void assertWebGpuTextureUploadMetadataIsExplicit()
{
    const auto root = projectRoot();
    const auto backendCommands =
        readText(root / "src" / "rhi" / "backends" / "webgpu" / "webgpu_backend_commands.cpp");
    const auto nativeTransfer =
        readText(root / "src" / "rhi" / "backends" / "webgpu" / "webgpu_native_commands.cpp");
    const auto nativeCopies = readText(
        root / "src" / "rhi" / "backends" / "webgpu" / "webgpu_native_transfer_copy_lowering.h");

    assert(backendCommands.find("copyLayoutValid(") != std::pmr::string::npos);
    assert(backendCommands.find("texture upload destination, range, format or layout is invalid")
        != std::pmr::string::npos);
    assert(nativeCopies.find("explicit row and slice pitch") != std::pmr::string::npos);
    assert(nativeCopies.find("row pitch must be 256-byte aligned") != std::pmr::string::npos);
    assert(nativeTransfer.find("wgpuQueueWriteTexture") != std::pmr::string::npos);
}

void assertWebGpuTextureUploadUsesEffectiveSubresourceBase()
{
    const auto root = projectRoot();
    const auto backendCommands =
        readText(root / "src" / "rhi" / "backends" / "webgpu" / "webgpu_backend_commands.cpp");
    const auto nativeTransfer =
        readText(root / "src" / "rhi" / "backends" / "webgpu" / "webgpu_native_commands.cpp");

    assert(backendCommands.find("stagingSubmissionSerial_") == std::pmr::string::npos);
    assert(backendCommands.find("markStagingUpload") == std::pmr::string::npos);
    assert(backendCommands.find("`sourceUploadBuffer` is already the explicit backend-owned upload")
        != std::pmr::string::npos);
    assert(backendCommands.find("reserveImmediateQueueWrite(") != std::pmr::string::npos);
    assert(backendCommands.find("releaseImmediateQueueWrite(") != std::pmr::string::npos);
    const auto deviceSource =
        readText(root / "src" / "rhi" / "backends" / "webgpu" / "webgpu_device.cpp");
    assert(deviceSource.find("uploadStagingByteCapacity") != std::pmr::string::npos);
    assert(deviceSource.find("pushConstantUploadRingByteCapacity") != std::pmr::string::npos);
    assert(nativeTransfer.find("const auto effectiveMipLevel = desc.mipLevel != 0")
        != std::pmr::string::npos);
    assert(nativeTransfer.find("const auto effectiveArrayLayer = desc.arrayLayer != 0")
        != std::pmr::string::npos);
    assert(nativeTransfer.find("destinationInfo.mipLevel = effectiveMipLevel")
        != std::pmr::string::npos);
    assert(nativeTransfer.find("desc.destinationOffset.depth") != std::pmr::string::npos);
    assert(nativeTransfer.find("effectiveArrayLayer") != std::pmr::string::npos);
}

} // namespace

int main()
{
    arp::test::WebGpuOriginalTextureUploadSourceFixture::verifyContract();
    arp::test::WebGpuOriginalTextureUploadDestinationFixture::verifyContract();
    assertWebGpuUploadPoolIsBackendPrivate();
    assertWebGpuImmediateBudgetTracksActualCopyBytes();
    assertWebGpuImmediateBudgetRejectsInvalidAndOverflowingInput();
    assertWebGpuImmediateBudgetNeedsNoSliceMetadata();
    assertMetadataCeilingsLowerWithoutRetainedSlices();
    assertWebGpuUploadRetirementPolicyIsExplicit();
    assertWebGpuDeviceReportsUploadStaging();
    assertWebGpuTextureUploadMetadataIsExplicit();
    assertWebGpuTextureUploadUsesEffectiveSubresourceBase();
    return 0;
}
