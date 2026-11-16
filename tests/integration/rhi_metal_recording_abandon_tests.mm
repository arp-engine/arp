#include "core/memory/cpu_allocator.h"
#include "rhi/backends/metal/metal_backend_objects.h"
#include "rhi/backends/metal/metal_device.h"
#include "rhi/backends/metal/metal_native_commands.h"
#include "rhi/backends/metal/metal_staging_upload_pool.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/semantics/native_backend_capabilities.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {

constexpr std::uint32_t kTextureWidth = 16u;
constexpr std::uint32_t kTextureHeight = 16u;
constexpr std::uint32_t kUploadRowBytes = 256u;
constexpr std::uint32_t kUploadBytes = kUploadRowBytes * kTextureHeight;
constexpr std::uint64_t kFrameSerial = 1u;
constexpr std::uint64_t kTextureGeneration = 1u;
constexpr std::uint64_t kAbandonAttempts = arp::rhi_metal::kMetalNativeCommandBufferCapacity + 8u;

bool allCommandCapacityAvailable()
{
    std::pmr::string diagnostics;
    const auto capacity = arp::rhi_metal::reserveSharedMetalRhiCommandCapacity(
        arp::rhi_metal::kMetalNativeCommandBufferCapacity, diagnostics);
    return capacity && capacity->charged();
}

arp::rhi::CommandEncoderDesc textureUploadRecording(std::string_view label, std::uint32_t uploads)
{
    arp::rhi::CommandEncoderDesc desc;
    desc.label = label;
    desc.maxStagingUploads = uploads;
    // Destination texture plus staging payload per upload.
    desc.maxResourceOwners = 2u * uploads;
    desc.maxStagingUploadMetadataBytes =
        arp::rhi::CommandEncoderDesc::stagingUploadMetadataBytesRequired(uploads);
    return desc;
}

struct RecordingFixture {
    explicit RecordingFixture(std::uint64_t stagingBytes = kUploadBytes)
        : registry(arp::core::makeShared<arp::rhi_metal::MetalRhiResourceRegistry>()),
          staging({"RecordingAbandonStaging", stagingBytes, 1u, 256u, true, {2u, 64u * 1024u}})
    {
        capability = arp::rhi::semantics::nativeBackendCapabilityContract(arp::rhi::Backend::Metal);
        arp::rhi_metal::MetalRhiDeviceDesc desc;
        desc.label = "RecordingAbandonDevice";
        desc.capabilityContract = capability;
        desc.capabilityContract.queriedFromNativeDevice = true;
        desc.capabilityContract.queriedExtendedFeatures = true;
        desc.uploadStagingPageSizeBytes = stagingBytes;
        desc.uploadStagingMaxPageCount = 1u;
        desc.uploadStagingMetadata = {2u, 64u * 1024u};
        desc.memoryBudgetBytes = 1024u * 1024u;
        device = arp::rhi_metal::createMetalRhiDevice(desc).takeValue();
        arp::rhi::TextureDesc textureDesc;
        textureDesc.label = "RecordingAbandonTexture";
        textureDesc.extent = {kTextureWidth, kTextureHeight, 1u};
        textureDesc.format = arp::rhi::TextureFormat::Rgba8Unorm;
        textureDesc.usage = arp::rhi::TextureUsage::CopyDst;
        textureDesc.memory = arp::rhi::MemoryUsage::GpuOnly;
        textureDesc.initialState = arp::rhi::ResourceState::Undefined;
        texture = arp::rhi_metal::createMetalRhiTexture(
            {1u}, textureDesc, {}, std::shared_ptr<void>{}, registry);
        if (texture)
            registry->registerTexture(*texture);
    }

    arp::rhi::UploadTextureDesc upload(std::string_view label) const
    {
        arp::rhi::UploadTextureDesc desc;
        desc.label.assign(label.data(), label.size());
        desc.destinationTexture = texture->id();
        desc.extent = {kTextureWidth, kTextureHeight, 1u};
        desc.format = arp::rhi::TextureFormat::Rgba8Unorm;
        desc.bytesPerRow = kUploadRowBytes;
        desc.rowsPerImage = kTextureHeight;
        desc.subresources = range;
        desc.pixelData = pixels.data();
        desc.pixelDataSize = static_cast<std::uint32_t>(pixels.size());
        desc.backendOwnedStaging = true;
        desc.frameSerial = kFrameSerial;
        desc.resourceGeneration = kTextureGeneration;
        return desc;
    }

    arp::core::UniquePtr<arp::rhi::GpuDevice> device;
    std::shared_ptr<arp::rhi_metal::MetalRhiResourceRegistry> registry;
    arp::rhi_metal::MetalRhiStagingUploadPool staging;
    arp::rhi::semantics::NativeBackendCapabilityContract capability;
    arp::core::UniquePtr<arp::rhi::GpuTexture> texture;
    std::array<std::uint8_t, kUploadBytes> pixels{};
    arp::rhi::TextureSubresourceRange range{0u, 1u, 0u, 1u, arp::rhi::TextureAspect::Color};
};

bool verifyJournalAdmission()
{
    using namespace arp;
    RecordingFixture fixture(kUploadBytes * 2u);
    const auto create = [&](const rhi::CommandEncoderDesc& desc) {
        auto result = rhi_metal::createMetalRhiCommandEncoder(
            desc, fixture.capability, &fixture.staging, fixture.registry);
        if (result)
            rhi::DeviceRuntime::bindRecording(*result.value(), *fixture.device);
        return result;
    };
    auto insufficient = textureUploadRecording("JournalBytesOneLess", 1u);
    --insufficient.maxStagingUploadMetadataBytes;
    const auto refused = create(insufficient);
    if (refused || refused.status().diagnosticIdView() != "RHI-STAGING-JOURNAL-CPU-CAPACITY"
        || !allCommandCapacityAvailable() || fixture.staging.stats().allocatedPageCount)
        return false;
    for (const auto count : {0u, 1u}) {
        {
            auto creation = create(textureUploadRecording("JournalEntryCapacity", count));
            if (!creation)
                return false;
            auto encoder = std::move(creation).takeValue();
            if (!encoder
                    ->transition(*fixture.texture,
                        fixture.range,
                        rhi::ResourceState::Undefined,
                        rhi::ResourceState::CopyDst)
                    .ok())
                return false;
            auto transfer = encoder->beginTransferPass({}).takeValue();
            if (count && !transfer->uploadTexture(fixture.upload("AdmittedJournalEntry")).ok())
                return false;
            const auto upload = fixture.upload("ExhaustedJournalEntry");
            const auto before = fixture.staging.stats();
            const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
            const auto denied = transfer->uploadTexture(upload);
            if (denied.ok()
                || denied.status().diagnosticIdView() != "RHI-STAGING-JOURNAL-ENTRY-CAPACITY"
                || fixture.staging.stats().liveSliceCount != count
                || fixture.staging.stats().failedAllocationCount != before.failedAllocationCount
                || core::defaultCpuAllocator().stats().allocationCount != allocations)
                return false;
        }
        if (fixture.staging.stats().liveSliceCount || !allCommandCapacityAvailable()
            || fixture.texture->state() != rhi::ResourceState::Undefined)
            return false;
    }
    return true;
}

bool prepareExhaustedPartialRecording(RecordingFixture& fixture)
{
    bool transitioned = false;
    bool began = false;
    bool firstSucceeded = false;
    bool secondFailedWithBudget = false;
    bool ended = false;
    std::pmr::string secondDiagnostic;
    {
        auto encoderCreation0 = arp::rhi_metal::createMetalRhiCommandEncoder(
            textureUploadRecording("RecordingAbandonPartial", 2u),
            fixture.capability,
            &fixture.staging,
            fixture.registry);
        if (!encoderCreation0)
            return false;
        auto encoder = std::move(encoderCreation0).takeValue();
        arp::rhi::DeviceRuntime::bindRecording(*encoder, *fixture.device);
        transitioned = encoder
                           ->transition(*fixture.texture,
                               fixture.range,
                               arp::rhi::ResourceState::Undefined,
                               arp::rhi::ResourceState::CopyDst)
                           .ok();
        if (!transitioned)
            return false;
        auto transfer = encoder->beginTransferPass({"RecordingAbandonPartial"});
        began = bool(transfer);
        if (!transfer)
            return false;
        firstSucceeded = transfer.value()->uploadTexture(fixture.upload("PartialFirst")).ok();
        const auto second = transfer.value()->uploadTexture(fixture.upload("PartialSecond"));
        secondDiagnostic = second.status().diagnosticIdView();
        secondFailedWithBudget = !second.ok()
            && second.status().diagnosticIdView().find("ARP-RHI-STAGING-PAGE-COUNT-EXCEEDED")
                != std::pmr::string::npos;
        ended = transfer.value()->end().ok();
        // Deliberately do not call finish(). Destruction must abandon the
        // partially recorded native command and roll back recorded state.
    }

    const auto stats = fixture.staging.stats();
    const bool stateRolledBack = fixture.texture->state() == arp::rhi::ResourceState::Undefined;
    const bool capacityReturned = allCommandCapacityAvailable();
    const bool stagingRolledBack = stats.liveSliceCount == 0u;
    const bool valid = transitioned && began && firstSucceeded && secondFailedWithBudget && ended
        && stateRolledBack && capacityReturned && stagingRolledBack
        && stats.allocatedPageCount == 1u && stats.failedAllocationCount == 1u;
    std::fprintf(stderr,
        "recording-abandon partial transitioned=%d began=%d first=%d secondBudget=%d "
        "ended=%d stateRollback=%d stagingRollback=%d capacity=%d pages=%u live=%u "
        "failed=%u diagnostic=%s\n",
        transitioned,
        began,
        firstSucceeded,
        secondFailedWithBudget,
        ended,
        stateRolledBack,
        stagingRolledBack,
        capacityReturned,
        stats.allocatedPageCount,
        stats.liveSliceCount,
        stats.failedAllocationCount,
        secondDiagnostic.c_str());
    std::fflush(stderr);
    return valid;
}

bool repeatExhaustedRecordingAbandon(RecordingFixture& fixture)
{
    arp::rhi_metal::MetalRhiStagingUploadSlice primed;
    if (fixture.staging.stats().liveSliceCount == 0u) {
        primed = fixture.staging.allocate({"ExhaustedRetryPrime", kUploadBytes, 256u});
        if (!primed.success)
            return false;
    }
    bool valid = true;
    std::uint64_t completedAttempts = 0u;
    for (std::uint64_t attempt = 0u; attempt < kAbandonAttempts; ++attempt) {
        if ((attempt % 8u) == 0u) {
            std::fprintf(stderr,
                "recording-abandon attempt-begin=%llu\n",
                static_cast<unsigned long long>(attempt));
            std::fflush(stderr);
        }
        bool iterationValid = false;
        {
            auto encoderCreation1 = arp::rhi_metal::createMetalRhiCommandEncoder(
                textureUploadRecording("RecordingAbandonExhausted", 1u),
                fixture.capability,
                &fixture.staging,
                fixture.registry);
            if (encoderCreation1) {
                auto encoder = std::move(encoderCreation1).takeValue();
                arp::rhi::DeviceRuntime::bindRecording(*encoder, *fixture.device);
                const auto transitioned = encoder->transition(*fixture.texture,
                    fixture.range,
                    arp::rhi::ResourceState::Undefined,
                    arp::rhi::ResourceState::CopyDst);
                auto transfer = transitioned.ok()
                    ? encoder->beginTransferPass({"RecordingAbandonExhausted"})
                    : arp::rhi::Result<arp::core::UniquePtr<arp::rhi::TransferPassEncoder>>::
                          failure(
                              arp::rhi::Status::failure(transitioned.status().diagnosticIdView()));
                if (transfer) {
                    const auto upload =
                        transfer.value()->uploadTexture(fixture.upload("ExhaustedRetry"));
                    const auto ended = transfer.value()->end();
                    iterationValid = !upload.ok() && ended.ok()
                        && upload.status().diagnosticIdView().find(
                               "ARP-RHI-STAGING-PAGE-COUNT-EXCEEDED")
                            != std::pmr::string::npos;
                }
                // Deliberately abandon without finish(), as the WOCC upload
                // helper does after a staging allocation failure.
            }
        }
        const bool stateRolledBack = fixture.texture->state() == arp::rhi::ResourceState::Undefined;
        const bool capacityReturned = allCommandCapacityAvailable();
        valid = valid && iterationValid && stateRolledBack && capacityReturned;
        if (!valid)
            break;
        ++completedAttempts;
        if ((completedAttempts % 8u) == 0u) {
            std::fprintf(stderr,
                "recording-abandon attempt-end=%llu\n",
                static_cast<unsigned long long>(completedAttempts));
            std::fflush(stderr);
        }
    }

    const auto stats = fixture.staging.stats();
    std::fprintf(stderr,
        "recording-abandon exhausted attempts=%llu/%llu valid=%d pages=%u live=%u "
        "failed=%u capacity=%d\n",
        static_cast<unsigned long long>(completedAttempts),
        static_cast<unsigned long long>(kAbandonAttempts),
        valid,
        stats.allocatedPageCount,
        stats.liveSliceCount,
        stats.failedAllocationCount,
        allCommandCapacityAvailable());
    std::fflush(stderr);
    if (primed.success && !fixture.staging.cancel(primed))
        return false;
    return valid && completedAttempts == kAbandonAttempts;
}

bool repeatOpenPassAbandon(RecordingFixture& fixture)
{
    std::uint64_t completedAttempts = 0u;
    for (std::uint64_t attempt = 0u; attempt < kAbandonAttempts; ++attempt) {
        {
            auto encoderCreation2 =
                arp::rhi_metal::createMetalRhiCommandEncoder({"RecordingAbandonOpenPass"},
                    fixture.capability,
                    &fixture.staging,
                    fixture.registry);
            if (!encoderCreation2)
                return false;
            auto encoder = std::move(encoderCreation2).takeValue();
            arp::rhi::DeviceRuntime::bindRecording(*encoder, *fixture.device);
            auto transfer = encoder->beginTransferPass({"RecordingAbandonOpenPass"});
            if (!transfer)
                return false;
            // Deliberately omit end(). Encoder abandonment must close and
            // release the native blit encoder before returning capacity.
        }
        if (!allCommandCapacityAvailable())
            return false;
        ++completedAttempts;
    }
    std::fprintf(stderr,
        "recording-abandon open-pass attempts=%llu/%llu capacity=%d\n",
        static_cast<unsigned long long>(completedAttempts),
        static_cast<unsigned long long>(kAbandonAttempts),
        allCommandCapacityAvailable());
    std::fflush(stderr);
    return completedAttempts == kAbandonAttempts;
}

bool verifyRecoveryAfterRetirement(RecordingFixture& fixture)
{
    // Unsubmitted journals cancel exact slices; a frame serial cannot retire them.
    const auto retiredStats = fixture.staging.stats();
    if (retiredStats.liveSliceCount != 0u)
        return false;

    arp::rhi_metal::MetalRhiDeviceDesc desc;
    desc.label = "RecordingAbandonRecovery";
    desc.capabilityContract =
        arp::rhi::semantics::nativeBackendCapabilityContract(arp::rhi::Backend::Metal);
    desc.capabilityContract.queriedFromNativeDevice = true;
    desc.capabilityContract.queriedExtendedFeatures = true;
    desc.uploadStagingPageSizeBytes = kUploadBytes;
    desc.uploadStagingMaxPageCount = 1u;
    desc.uploadStagingMetadata = {2u, 64u * 1024u};
    desc.memoryBudgetBytes = 1024u * 1024u;
    auto deviceCreation = arp::rhi_metal::createMetalRhiDevice(desc);
    if (!deviceCreation)
        return false;
    auto device = std::move(deviceCreation).takeValue();
    auto texture = device
                       ->createTexture({
                           "RecordingAbandonRecoveryTexture",
                           {kTextureWidth, kTextureHeight, 1u},
                           arp::rhi::TextureFormat::Rgba8Unorm,
                           arp::rhi::TextureUsage::CopyDst | arp::rhi::TextureUsage::Sampled,
                           arp::rhi::MemoryUsage::GpuOnly,
                           arp::rhi::ResourceState::Undefined,
                       })
                       .takeValue();
    if (!texture)
        return false;
    auto encoder =
        device->createCommandEncoder(textureUploadRecording("RecordingAbandonRecovery", 1u))
            .takeValue();
    if (!encoder
        || !encoder
            ->transition(*texture,
                fixture.range,
                arp::rhi::ResourceState::Undefined,
                arp::rhi::ResourceState::CopyDst)
            .ok()) {
        return false;
    }
    auto transfer = encoder->beginTransferPass({"RecordingAbandonRecovery"});
    if (!transfer)
        return false;
    auto upload = fixture.upload("RecoveryUpload");
    upload.destinationTexture = texture->id();
    upload.frameSerial = 2u;
    upload.resourceGeneration = 2u;
    const auto uploaded = transfer.value()->uploadTexture(upload);
    const auto ended = transfer.value()->end();
    if (!uploaded.ok() || !ended.ok())
        std::fprintf(stderr,
            "Recovery upload=%.*s end=%.*s\n",
            int(uploaded.status().diagnosticIdView().size()),
            uploaded.status().diagnosticIdView().data(),
            int(ended.status().diagnosticIdView().size()),
            ended.status().diagnosticIdView().data());
    if (!uploaded.ok() || !ended.ok()
        || !encoder
            ->transition(*texture,
                fixture.range,
                arp::rhi::ResourceState::CopyDst,
                arp::rhi::ResourceState::ShaderRead)
            .ok()) {
        return false;
    }
    auto commands = encoder->finish();
    if (!commands)
        return false;
    const auto submitted = device->queue().submit(*commands.value());
    if (!submitted.success)
        return false;
    device->waitIdle();
    const bool capacityReturned = allCommandCapacityAvailable();
    std::fprintf(stderr,
        "recording-abandon recovery uploaded=%d submitted=%d capacity=%d retired=%u\n",
        uploaded.ok(),
        submitted.success,
        capacityReturned,
        retiredStats.retiredSliceCount);
    std::fflush(stderr);
    return capacityReturned;
}

bool verifyAcceptedCompletionRetiresStaging()
{
    arp::rhi_metal::MetalRhiDeviceDesc desc;
    desc.label = "AcceptedCompletionRetiresStaging";
    desc.capabilityContract =
        arp::rhi::semantics::nativeBackendCapabilityContract(arp::rhi::Backend::Metal);
    desc.capabilityContract.queriedFromNativeDevice = true;
    desc.capabilityContract.queriedExtendedFeatures = true;
    desc.uploadStagingPageSizeBytes = kUploadBytes;
    desc.uploadStagingMaxPageCount = 1u;
    desc.uploadStagingMetadata = {2u, 64u * 1024u};
    desc.memoryBudgetBytes = 1024u * 1024u;
    auto deviceCreation = arp::rhi_metal::createMetalRhiDevice(desc);
    if (!deviceCreation)
        return false;
    auto device = std::move(deviceCreation).takeValue();
    auto texture = device
                       ->createTexture({
                           "AcceptedCompletionTexture",
                           {kTextureWidth, kTextureHeight, 1u},
                           arp::rhi::TextureFormat::Rgba8Unorm,
                           arp::rhi::TextureUsage::CopyDst | arp::rhi::TextureUsage::Sampled,
                           arp::rhi::MemoryUsage::GpuOnly,
                           arp::rhi::ResourceState::Undefined,
                       })
                       .takeValue();
    if (!texture)
        return false;

    std::array<std::uint8_t, kUploadBytes> pixels{};
    const arp::rhi::TextureSubresourceRange range{0u, 1u, 0u, 1u, arp::rhi::TextureAspect::Color};
    const auto submitUpload =
        [&](arp::rhi::ResourceState before, std::uint64_t generation, arp::rhi::GpuFence* fence) {
            auto encoder =
                device->createCommandEncoder(textureUploadRecording("AcceptedCompletionUpload", 1u))
                    .takeValue();
            if (!encoder
                || !encoder->transition(*texture, range, before, arp::rhi::ResourceState::CopyDst)
                    .ok()) {
                return false;
            }
            auto transfer = encoder->beginTransferPass({"AcceptedCompletionUpload"});
            if (!transfer)
                return false;
            arp::rhi::UploadTextureDesc upload;
            upload.label = "AcceptedCompletionUpload";
            upload.destinationTexture = texture->id();
            upload.extent = {kTextureWidth, kTextureHeight, 1u};
            upload.format = arp::rhi::TextureFormat::Rgba8Unorm;
            upload.bytesPerRow = kUploadRowBytes;
            upload.rowsPerImage = kTextureHeight;
            upload.subresources = range;
            upload.pixelData = pixels.data();
            upload.pixelDataSize = static_cast<std::uint32_t>(pixels.size());
            upload.backendOwnedStaging = true;
            upload.resourceGeneration = generation;
            const auto uploaded = transfer.value()->uploadTexture(upload);
            const auto ended = transfer.value()->end();
            if (!uploaded.ok() || !ended.ok()
                || !encoder
                    ->transition(*texture,
                        range,
                        arp::rhi::ResourceState::CopyDst,
                        arp::rhi::ResourceState::ShaderRead)
                    .ok()) {
                return false;
            }
            auto commands = encoder->finish();
            return commands && device->queue().submit(*commands.value(), fence).success;
        };

    auto firstFence = device->createFence().takeValue();
    if (!firstFence || firstFence->isSignaled())
        return false;
    bool hostSignalRejected = false;
    try {
        firstFence->signal();
    } catch (const std::logic_error& error) {
        hostSignalRejected =
            std::string_view(error.what()) == "RHI-METAL-FENCE-HOST-SIGNAL-UNAUTHENTICATED";
    }
    if (!hostSignalRejected || firstFence->isSignaled())
        return false;
    const auto readinessBefore = device->uploadStagingReadiness();
    if (!firstFence || !submitUpload(arp::rhi::ResourceState::Undefined, 1u, firstFence.get())) {
        return false;
    }
    firstFence->wait();
    const auto readinessAfterFirst = device->uploadStagingReadiness();
    const bool completedFirst = firstFence->isSignaled();
    const bool rebindingRejected =
        !submitUpload(arp::rhi::ResourceState::ShaderRead, 2u, firstFence.get());
    firstFence->reset();
    const bool resetUnbound = !firstFence->isSignaled();
    const bool second = submitUpload(arp::rhi::ResourceState::ShaderRead, 2u, firstFence.get());
    device->waitIdle();
    std::fprintf(stderr,
        "recording-abandon completion-retirement firstCompleted=%d second=%d\n",
        firstFence->isSignaled(),
        second);
    std::fflush(stderr);
    return completedFirst && rebindingRejected && resetUnbound && firstFence->isSignaled() && second
        && readinessAfterFirst.available() && readinessAfterFirst.advancedSince(readinessBefore);
}

bool verifyRetiredPassEnds()
{
    using namespace arp;
    using namespace rhi_metal;
    RecordingFixture fixture;
    if (!fixture.device)
        return false;
    const rhi::TextureDesc colorDesc{"RetiredPassColor",
        {kTextureWidth, kTextureHeight, 1u},
        rhi::TextureFormat::Rgba8Unorm,
        rhi::TextureUsage::RenderAttachment,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::ColorAttachment};
    auto createdColor = fixture.device->createTexture(colorDesc);
    if (!createdColor)
        return false;
    auto color = std::move(createdColor).takeValue();
    fixture.registry->registerTexture(*color);
    const auto make = [&] {
        rhi::CommandEncoderDesc recording{"RetiredPassEnd"};
        recording.maxResourceOwners = 1u; // The render attachment texture.
        auto result = createMetalRhiCommandEncoder(
            recording, fixture.capability, &fixture.staging, fixture.registry);
        if (result)
            rhi::DeviceRuntime::bindRecording(*result.value(), *fixture.device);
        return result;
    };
    auto renderEncoder = make();
    auto computeEncoder = make();
    auto transferEncoder = make();
    if (!renderEncoder || !computeEncoder || !transferEncoder)
        return false;
    rhi::RenderPassDesc renderDesc;
    rhi::RenderPassColorAttachmentDesc attachment;
    attachment.target = color->id();
    attachment.format = colorDesc.format;
    attachment.loadOp = rhi::LoadOp::Clear;
    renderDesc.colorAttachments.push_back(attachment);
    auto render = renderEncoder.value()->beginRenderPass(renderDesc);
    auto compute = computeEncoder.value()->beginComputePass({"RetiredCompute"});
    auto transfer = transferEncoder.value()->beginTransferPass({"RetiredTransfer"});
    if (!render || !compute || !transfer)
        return false;
    const auto renderNative = metalRhiNativePayloadFor(*renderEncoder.value());
    const auto computeNative = metalRhiNativePayloadFor(*computeEncoder.value());
    const auto transferNative = metalRhiNativePayloadFor(*transferEncoder.value());
    if (!renderNative || !computeNative || !transferNative
        || !renderNative->stats()->nativeRenderEncoderCreated
        || !computeNative->stats()->nativeComputeEncoderCreated
        || !transferNative->stats()->nativeBlitEncoderCreated)
        return false;
    const auto renderCount = renderEncoder.value()->recordedCommandCount();
    const auto computeCount = computeEncoder.value()->recordedCommandCount();
    const auto transferCount = transferEncoder.value()->recordedCommandCount();
    fixture.device->retireOriginalDeviceLifetime();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0u; i < 1000u; ++i)
        if (render.value()->end().status().diagnosticIdView() != "RHI-DEVICE-RETIRED"
            || compute.value()->end().status().diagnosticIdView() != "RHI-DEVICE-RETIRED"
            || transfer.value()->end().status().diagnosticIdView() != "RHI-DEVICE-RETIRED")
            return false;
    const bool refused =
        renderEncoder.value()->finish().status().diagnosticIdView() == "RHI-DEVICE-RETIRED"
        && computeEncoder.value()->finish().status().diagnosticIdView() == "RHI-DEVICE-RETIRED"
        && transferEncoder.value()->finish().status().diagnosticIdView() == "RHI-DEVICE-RETIRED";
    return refused && renderEncoder.value()->recordedCommandCount() == renderCount
        && computeEncoder.value()->recordedCommandCount() == computeCount
        && transferEncoder.value()->recordedCommandCount() == transferCount
        && !renderNative->stats()->nativeCommandBufferFinished
        && !computeNative->stats()->nativeCommandBufferFinished
        && !transferNative->stats()->nativeCommandBufferFinished
        && core::defaultCpuAllocator().stats().allocationCount == allocations;
}

bool verifyOrdinaryOwnerCapacity()
{
    using namespace arp;
    using namespace rhi_metal;
    for (const auto capacity : {0u, 1u, 2u}) {
        RecordingFixture fixture;
        if (!fixture.texture)
            return false;
        core::pmr::String diagnostic;
        diagnostic.reserve(256u);
        auto command = createMetalRhiNativeCommandPayload(
            "OrdinaryOwnerCapacity", fixture.registry, &diagnostic, 0u, 0u, 0u, {}, capacity);
        if (!command || !command->stats()->nativeRuntimeBacked)
            return false;
        const auto slice = fixture.staging.allocate({"BoundedOwnerUpload", kUploadBytes, 256u});
        if (!slice.success || !slice.mappedData)
            return false;
        std::memcpy(slice.mappedData, fixture.pixels.data(), kUploadBytes);
        auto journal = core::makeUnique<rhi::RecordedStagingUploadJournal>();
        if (journal->prepareBounded(
                1u, rhi::RecordedStagingUploadJournal::metadataBytesRequired(1u)))
            throw std::runtime_error("journal metadata preparation failed");
        if (!fixture.staging.enlist(
                *journal, {slice.pageIndex, slice.offsetBytes, slice.sizeBytes, slice.frameSerial}))
            return false;
        const auto upload = fixture.upload("BoundedOwnerUpload");
        std::weak_ptr<MetalRhiNativeTexturePayload> texture =
            metalRhiNativePayloadFor(*fixture.texture);
        if (!prepareMetalRhiNativeStagingBufferForGpu(
                slice.payload, slice.offsetBytes, kUploadBytes, diagnostic)
            || !command->recordBlitPassBegin(diagnostic))
            return false;
        const auto copied = command->recordUploadStagingTextureCopy(
            slice.payload, slice.offsetBytes, upload, diagnostic);
        if (capacity < 2u) {
            if (copied || diagnostic != "RHI-RECORDING-RESOURCE-OWNER-CAPACITY"
                || command->stats()->nativeBlitCopyEncoded)
                return false;
            // A failed texture+staging batch must not retain its first owner.
            fixture.texture.reset();
            if (!texture.expired())
                return false;
            command.reset();
            journal.reset();
            if (fixture.staging.stats().liveSliceCount != 0u)
                return false;
            continue;
        }
        if (!copied || !command->stats()->nativeBlitCopyEncoded)
            return false;
        auto exhausted = core::makeShared<core::CpuMemoryQuota>(1u);
        const auto before = core::defaultCpuAllocator().stats().allocationCount;
        {
            core::CpuMemoryQuotaScope scope(exhausted);
            if (!command->recordUploadStagingTextureCopy(
                    slice.payload, slice.offsetBytes, upload, diagnostic))
                return false;
        }
        if (core::defaultCpuAllocator().stats().allocationCount != before
            || !command->recordBlitPassEnd(diagnostic) || !command->finish(diagnostic))
            return false;
        command->adoptStagingUploads(std::move(journal));
        command->markStagingUpload(fixture.staging.completedSubmissionEpoch());
        // Release the wrapper before submit: recorded owners, not registry
        // entries or an upper-layer lifetime, must carry the native texture.
        fixture.texture.reset();
        if (texture.expired())
            return false;
        MetalRhiNativeQueueStats queue;
        auto completion = command->preparedCompletionState();
        if (!command->submit(queue, completion, {}, 0u, {}, 0u, diagnostic))
            return false;
        command.reset();
        if (!completion->wait() || !texture.expired()
            || fixture.staging.stats().liveSliceCount != 0u)
            return false;
    }
    return true;
}

bool verifyReverseSubmissionRetiresExactStaging()
{
    using namespace arp;
    using namespace rhi_metal;
    RecordingFixture fixture(2u * kUploadBytes);
    if (!fixture.texture)
        return false;
    core::pmr::String diagnostic;
    auto record = [&](const char* label) {
        auto command = createMetalRhiNativeCommandPayload(
            label, fixture.registry, &diagnostic, 0u, 0u, 0u, {}, 2u);
        if (!command)
            return command;
        const auto slice = fixture.staging.allocate({label, kUploadBytes, 256u});
        if (!slice.success || !slice.mappedData)
            return std::shared_ptr<MetalRhiNativeCommandPayload>{};
        std::memcpy(slice.mappedData, fixture.pixels.data(), kUploadBytes);
        auto journal = core::makeUnique<rhi::RecordedStagingUploadJournal>();
        if (journal->prepareBounded(
                1u, rhi::RecordedStagingUploadJournal::metadataBytesRequired(1u)))
            throw std::runtime_error("journal metadata preparation failed");
        if (!fixture.staging.enlist(
                *journal, {slice.pageIndex, slice.offsetBytes, slice.sizeBytes, slice.frameSerial}))
            return std::shared_ptr<MetalRhiNativeCommandPayload>{};
        if (!prepareMetalRhiNativeStagingBufferForGpu(
                slice.payload, slice.offsetBytes, kUploadBytes, diagnostic)
            || !command->recordBlitPassBegin(diagnostic)
            || !command->recordUploadStagingTextureCopy(
                slice.payload, slice.offsetBytes, fixture.upload(label), diagnostic)
            || !command->recordBlitPassEnd(diagnostic) || !command->finish(diagnostic))
            return std::shared_ptr<MetalRhiNativeCommandPayload>{};
        command->adoptStagingUploads(std::move(journal));
        command->markStagingUpload(fixture.staging.completedSubmissionEpoch());
        return command;
    };
    auto first = record("RecordedFirst");
    auto second = record("SubmittedFirst");
    if (!first || !second)
        return false;
    MetalRhiNativeQueueStats queue;
    auto completed = second->preparedCompletionState();
    if (!second->submit(queue, completed, {}, 0u, {}, 0u, diagnostic))
        return false;
    if (!completed->wait())
        return false;
    const auto afterSecond = fixture.staging.stats();
    const auto tail = fixture.staging.allocate({"ExactTail", kUploadBytes, 256u});
    const bool exact = afterSecond.liveSliceCount == 1u && afterSecond.retiredSliceCount == 1u
        && tail.success && tail.offsetBytes == kUploadBytes;
    if (tail.success)
        fixture.staging.cancel(tail);
    completed = first->preparedCompletionState();
    if (!first->submit(queue, completed, {}, 0u, {}, 0u, diagnostic))
        return false;
    if (!completed->wait())
        return false;
    const auto afterFirst = fixture.staging.stats();
    std::fprintf(stderr,
        "metal-staging reverse-submission retained=%u retired=%u finalLive=%u exact=%d\n",
        afterSecond.liveSliceCount,
        afterSecond.retiredSliceCount,
        afterFirst.liveSliceCount,
        exact);
    return exact && afterFirst.liveSliceCount == 0u && afterFirst.retiredSliceCount == 2u;
}

} // namespace

int main()
{
    @autoreleasepool {
        RecordingFixture fixture;
        if (!fixture.device || !fixture.texture || !allCommandCapacityAvailable())
            return 1;
        const bool owners = verifyJournalAdmission() && verifyOrdinaryOwnerCapacity();
        const bool partial = owners && prepareExhaustedPartialRecording(fixture);
        const bool repeated = repeatExhaustedRecordingAbandon(fixture);
        const bool openPass = repeated && repeatOpenPassAbandon(fixture);
        const bool recovered = openPass && verifyRecoveryAfterRetirement(fixture);
        const bool completionRetired = recovered && verifyAcceptedCompletionRetiresStaging();
        const bool reverseRetired =
            completionRetired && verifyReverseSubmissionRetiresExactStaging();
        const bool retiredPassEnds = reverseRetired && verifyRetiredPassEnds();
        return partial && repeated && openPass && recovered && completionRetired && reverseRetired
                && retiredPassEnds
            ? 0
            : 1;
    }
}
