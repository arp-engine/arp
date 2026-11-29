#include "rhi/frontend/device/device_runtime.h"

#include "core/math/unsigned_range.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/command/compute_dispatch_validation_preparation.h"
#include "rhi/frontend/device/device_validation.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/memory/allocation_lifetime.h"
#include "rhi/frontend/memory/memory_allocator_backing.h"
#include "rhi/frontend/memory/memory_physical_budget_ledger.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "rhi/frontend/pipeline/pipeline_shader_interface_validation.h"
#include "rhi/frontend/resource/resource_device_validation.h"
#include "rhi/frontend/resource/resource_loss_validation.h"
#include "rhi/frontend/transfer/transfer_index_buffer_upload.h"
#include "rhi/gpu_device.h"
#include "rhi/semantics/buffer_upload_recording.h"
#include "rhi/semantics/device_construction_lowering.h"
#include "rhi/semantics/index_buffer_upload.h"
#include "rhi/semantics/owned_graphics_command_batch.h"
#include "rhi/semantics/owned_transfer_command_batch.h"

#include <new>
#include <stdexcept>

namespace arp::rhi {

SharedDeviceInvariantReport validateSharedDeviceInvariants(Backend expectedBackend,
    std::string_view backendName,
    Backend capabilityContractBackend,
    std::uint64_t memoryBudgetBytes,
    bool allowNativeHandleExposureToUpperLayers,
    bool allowPerDrawPipelineCreation,
    bool allowPerFrameShaderCompilation,
    bool extensionEnabled)
{
    SharedDeviceInvariantReport report;
    report.success = true;

    if (const auto* diagnostic =
            semantics::DeviceConstructionBackendAdmission::diagnostic(expectedBackend)) {
        report.success = false;
        report.creationStatus = Status::failure(diagnostic);
        report.diagnostics = diagnostic;
        return report;
    }

    if (capabilityContractBackend != expectedBackend) {
        report.success = false;
        report.creationStatus = Status::failure("RHI-DEVICE-CAPABILITY-BACKEND-MISMATCH");
        report.diagnostics = core::pmr::String(backendName, &core::defaultCpuMemoryResource())
            + " RHI device capability contract backend does not match";
        return report;
    }

    if (memoryBudgetBytes == 0) {
        report.success = false;
        report.creationStatus = Status::failure("RHI-DEVICE-MEMORY-BUDGET");
        report.diagnostics = core::pmr::String(backendName, &core::defaultCpuMemoryResource())
            + " RHI device requires sanitized memory budget telemetry";
        return report;
    }

    if (!extensionEnabled) {
        if (allowNativeHandleExposureToUpperLayers) {
            report.success = false;
            report.creationStatus = Status::failure("RHI-DEVICE-NATIVE-HANDLE-EXPOSURE");
            report.diagnostics = core::pmr::String(backendName, &core::defaultCpuMemoryResource())
                + " RHI device must not expose native handles upward";
            return report;
        }

        if (allowPerDrawPipelineCreation) {
            report.success = false;
            report.creationStatus = Status::failure("RHI-DEVICE-PER-DRAW-PIPELINE");
            report.diagnostics = core::pmr::String(backendName, &core::defaultCpuMemoryResource())
                + " RHI device must not allow per-draw pipeline creation";
            return report;
        }

        if (allowPerFrameShaderCompilation) {
            report.success = false;
            report.creationStatus = Status::failure("RHI-DEVICE-PER-FRAME-SHADER");
            report.diagnostics = core::pmr::String(backendName, &core::defaultCpuMemoryResource())
                + " RHI device must not allow per-frame shader compilation";
            return report;
        }
    }

    report.nativeHandleExposedToUpperLayer = allowNativeHandleExposureToUpperLayers;
    report.perDrawPipelineCreationAllowed = allowPerDrawPipelineCreation;
    report.perFrameShaderCompilationAllowed = allowPerFrameShaderCompilation;
    return report;
}

DeviceCapabilities makeSharedDeviceCapabilities(
    Backend backend, std::string_view deviceNameFallback, const std::pmr::string& label)
{
    DeviceCapabilities caps;
    caps.backend = backend;
    caps.deviceName = label.empty() ? deviceNameFallback : std::string_view(label);
    caps.swapchain = {0u, 0u};
    return caps;
}

void revokeUnavailableNativeDeviceCapabilities(DeviceCapabilities& caps)
{
    caps.core = {};
    caps.computeResources = {};
    caps.explicitFeatures = {};
    caps.features = {};
    caps.memory = {};
    caps.swapchain = {0u, 0u};
    caps.commandRetention = {};
    caps.pushConstantLoweringHasExecutablePayload = false;
    caps.pushConstantLoweringOutcome = PushConstantLoweringOutcome::DiagnosticFailure;
    caps.pushConstantLoweringDiagnosticId = "RHI-DEVICE-NATIVE-RUNTIME-UNAVAILABLE";
    caps.pushConstantLoweringTelemetryLabel = "DeviceCapabilitySeed/1:Unavailable";
}

OriginalDeviceLifetimeTicket::OriginalDeviceLifetimeTicket(
    const std::shared_ptr<OriginalDeviceLifetime>& domain) noexcept
    : domain_(domain), epoch_(domain->epoch_.ticket()), issued_(true)
{}

const char* OriginalDeviceLifetimeTicket::diagnostic() const noexcept
{
    const auto domain = domain_.lock();
    if (!domain)
        return "RHI-ORIGINAL-DEVICE-LIFETIME-EXPIRED";
    if (const auto* id = domain->validate())
        return id;
    return epoch_.isCurrent() ? nullptr : "RHI-ORIGINAL-DEVICE-LIFETIME-STALE";
}

bool OriginalDeviceLifetimeTicket::terminallyRevoked() const noexcept
{
    if (!issued_)
        return false;
    const auto domain = domain_.lock();
    return !domain
        || domain->terminal_.load(std::memory_order_acquire)
        != OriginalDeviceLifetime::Terminal::None;
}

const char* OriginalDeviceNativeLossReceiver::diagnostic() const noexcept
{
    const auto domain = domain_.lock();
    return domain ? domain->validate() : "RHI-ORIGINAL-DEVICE-LIFETIME-EXPIRED";
}

void OriginalDeviceNativeLossReceiver::deliverNativeLoss() const noexcept
{
    if (const auto domain = domain_.lock()) {
        auto expected = OriginalDeviceLifetime::Terminal::None;
        domain->terminal_.compare_exchange_strong(expected,
            OriginalDeviceLifetime::Terminal::NativeLost,
            std::memory_order_acq_rel,
            std::memory_order_acquire);
    }
}

bool GpuMemoryHeap::originalPoolAllocationCharged() const noexcept
{
    return originalAllocationLifetime_ && originalAllocationLifetime_->hasPoolCharge();
}

Result<IndexBufferUpload> GpuDevice::uploadIndexBuffer(const IndexBufferUploadDesc& desc,
    const IndexBufferUploadBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> contentQuota)
try {
    using UploadResult = Result<IndexBufferUpload>;
    BufferUploadCpuTimer cpu(desc.cpuTimings);
    const auto current = availability();
    if (!current.active())
        return UploadResult::failure(current.diagnosticId);
    std::uint32_t copies = 0u;
    if (const auto* id = semantics::IndexBufferUploadContract::inspect(
            desc, budget, contentQuota ? contentQuota->limitBytes() : 0u, copies))
        return UploadResult::failure(id);
    const auto caps = capabilities();
    const bool paired = !desc.vertexBytes.empty();
    if (const auto* id = semantics::BufferUploadRecordingContract::inspect(backend(),
            budget.prototypeBatch,
            caps.prototypeCommandBatch,
            copies,
            budget.maxRecordingCpuBytes,
            budget.ownedTransferBatch,
            caps.ownedTransferCommandBatch,
            paired))
        return UploadResult::failure(id);
    const auto lowering = semantics::IndexBufferUploadContract::lowering(backend(),
        budget.prototypeBatch ? &*budget.prototypeBatch : nullptr,
        caps.prototypeCommandBatch,
        budget.ownedTransferBatch ? &*budget.ownedTransferBatch : nullptr,
        caps.ownedTransferCommandBatch);
    if (!lowering.available)
        return UploadResult::failure(lowering.diagnostic);
    if (!caps.memory.deviceLocal || !caps.memory.hostVisible
        || !caps.explicitFeatures.explicitBarriers)
        return UploadResult::failure("RHI-INDEX-UPLOAD-EXECUTION-UNAVAILABLE");
    if (overlapsOriginalDeviceCpuOwner(contentQuota))
        return UploadResult::failure("RHI-INDEX-UPLOAD-CONTENT-QUOTA-DOMAIN");

    std::shared_ptr<const IndexInputConsumptionContract> indices;
    {
        core::CpuMemoryQuotaScope scope(contentQuota);
        indices = core::makeShared<IndexInputConsumptionContract>(desc.littleEndianBytes.data(),
            desc.littleEndianBytes.size(),
            desc.format,
            core::UnsignedElementSpan::ByteOrder::LittleEndian,
            IndexInputConsumptionContract::PrimitiveRestart::Disabled);
    }
    if (const auto* id = indices->diagnostic())
        return UploadResult::failure(id);
    const auto bytes = indices->bytes().size();
    cpu.mark(&BufferUploadCpuTimings::prepareNs);
    auto destinationCreation = createBuffer({"IndexUpload.Destination",
        bytes,
        ResourceUsage::IndexBuffer | ResourceUsage::CopyDst
            | (desc.readbackSource ? ResourceUsage::CopySrc : ResourceUsage::None),
        MemoryUsage::GpuOnly,
        ResourceState::CopyDst});
    if (!destinationCreation)
        return UploadResult::failure(destinationCreation.status());
    auto destination = std::move(destinationCreation).takeValue();
    auto stagingCreation = createBuffer({"IndexUpload.Source",
        bytes,
        ResourceUsage::CopySrc | ResourceUsage::CopyDst,
        MemoryUsage::CpuToGpu,
        ResourceState::CopySrc});
    if (!stagingCreation)
        return UploadResult::failure(stagingCreation.status());
    auto staging = std::move(stagingCreation).takeValue();
    core::UniquePtr<GpuBuffer> vertices, vertexStaging;
    if (paired) {
        auto vertexCreation = createBuffer({"ResidentMesh.Vertices",
            desc.vertexBytes.size(),
            ResourceUsage::VertexBuffer | ResourceUsage::CopyDst
                | (desc.readbackSource ? ResourceUsage::CopySrc : ResourceUsage::None),
            MemoryUsage::GpuOnly,
            ResourceState::CopyDst});
        if (!vertexCreation)
            return UploadResult::failure(vertexCreation.status());
        vertices = std::move(vertexCreation).takeValue();
        auto sourceCreation = createBuffer({"ResidentMesh.VertexUpload",
            desc.vertexBytes.size(),
            ResourceUsage::CopySrc | ResourceUsage::CopyDst,
            MemoryUsage::CpuToGpu,
            ResourceState::CopySrc});
        if (!sourceCreation)
            return UploadResult::failure(sourceCreation.status());
        vertexStaging = std::move(sourceCreation).takeValue();
    }
    cpu.mark(&BufferUploadCpuTimings::createBuffersNs);
    if (const auto written = writeBuffer(*staging, indices->bytes().data(), bytes); !written)
        return UploadResult::failure(written);
    staging->sealWrites();
    destination->sealHostWrites();
    if (paired) {
        if (const auto written =
                writeBuffer(*vertexStaging, desc.vertexBytes.data(), desc.vertexBytes.size());
            !written)
            return UploadResult::failure(written);
        vertexStaging->sealWrites();
        vertices->sealHostWrites();
    }
    cpu.mark(&BufferUploadCpuTimings::writeStagingNs);

    CommandEncoderDesc commandsDesc;
    commandsDesc.label = paired ? "ResidentMesh.Upload" : "IndexUpload";
    semantics::BufferUploadRecordingContract::configure(
        commandsDesc, budget.prototypeBatch, copies, budget.ownedTransferBatch, paired);
    auto recordingQuota = core::makeShared<core::CpuMemoryQuota>(budget.maxRecordingCpuBytes);
    core::CpuMemoryQuotaScope recordingScope(recordingQuota);
    auto encoderCreation = createCommandEncoder(commandsDesc);
    if (!encoderCreation)
        return UploadResult::failure(encoderCreation.status());
    auto encoder = std::move(encoderCreation).takeValue();
    auto passCreation =
        encoder->beginTransferPass({paired ? "ResidentMesh.Copy" : "IndexUpload.Copy"});
    if (!passCreation)
        return UploadResult::failure(passCreation.status());
    auto pass = std::move(passCreation).takeValue();
    const auto recordCopies = [&](const GpuBuffer& source, const GpuBuffer& target) {
        for (std::uint64_t offset = 0u; offset < target.desc().sizeBytes;) {
            const auto count = std::min(budget.maxCopyBytes, target.desc().sizeBytes - offset);
            const auto copied =
                pass->copyBufferToBuffer({source.id(), target.id(), offset, offset, count});
            if (!copied)
                return copied.status();
            offset += count;
        }
        return Status::success();
    };
    if (const auto copied = recordCopies(*staging, *destination); !copied)
        return UploadResult::failure(copied);
    if (paired)
        if (const auto copied = recordCopies(*vertexStaging, *vertices); !copied)
            return UploadResult::failure(copied);
    if (const auto ended = pass->end(); !ended)
        return UploadResult::failure(ended.status());
    pass.reset();
    ResourceBarrierDesc barrier;
    barrier.resource = destination->id();
    barrier.before = ResourceState::CopyDst;
    barrier.after = ResourceState::ShaderRead;
    barrier.sourceStages = PipelineStage::Transfer;
    barrier.destinationStages = PipelineStage::VertexInput;
    barrier.sourceAccess = ResourceAccess::TransferWrite;
    barrier.destinationAccess = ResourceAccess::IndexRead;
    if (const auto transitioned = encoder->transition(*destination, barrier); !transitioned)
        return UploadResult::failure(transitioned.status());
    if (paired) {
        barrier.resource = vertices->id();
        barrier.destinationAccess = ResourceAccess::VertexAttributeRead;
        if (const auto transitioned = encoder->transition(*vertices, barrier); !transitioned)
            return UploadResult::failure(transitioned.status());
    }
    auto commandCreation = encoder->finish();
    if (!commandCreation)
        return UploadResult::failure(commandCreation.status());
    auto commands = std::move(commandCreation).takeValue();
    cpu.mark(&BufferUploadCpuTimings::recordNs);
    auto submitted = queue().submit(*commands);
    cpu.mark(&BufferUploadCpuTimings::submitNs);
    if (!submitted.accepted())
        return UploadResult::failure(submitted.status());
    // No fallible allocation after acceptance. The backend command retains
    // staging/destination payloads independently of these public wrappers.
    destination->sealWrites();
    if (paired)
        vertices->sealWrites();
    if (submitted.completion()->kind() != lowering.completion)
        return UploadResult::success({std::move(destination),
            submitted.withFailure(Status::failure("RHI-INDEX-UPLOAD-COMPLETION-KIND")),
            std::move(vertices)});
    if (submitted.success) {
        destination->gpuWriteSeal_->indexContentRevision_.store(1u, std::memory_order_release);
        destination->initializedIndexContent_ =
            GpuBuffer::InitializedIndexContent(std::move(indices),
                destination->gpuWriteSeal_,
                1u,
                desc.maxAnalysisIndices,
                submitted.completion());
    }
    return UploadResult::success(
        {std::move(destination), std::move(submitted), std::move(vertices)});
} catch (const std::bad_alloc&) {
    return Result<IndexBufferUpload>::failure("RHI-INDEX-UPLOAD-CPU-ALLOCATION");
} catch (const std::length_error&) {
    return Result<IndexBufferUpload>::failure("RHI-INDEX-UPLOAD-CPU-ALLOCATION");
}

} // namespace arp::rhi
