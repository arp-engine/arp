#include "rhi/frontend/command/command_encoder_base.h"
#include "rhi/frontend/command/command_retention_storage.h"
#include "rhi/frontend/command/recording_lifecycle.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/frontend/diagnostics/device_diagnostic_channel.h"
#include "rhi/frontend/transfer/transfer_recorded_staging_upload.h"
#include "rhi/gpu_commands.h"
#include "rhi/gpu_device.h"
#include "rhi/semantics/compute_dispatch_recording.h"

#include <new>

namespace arp::rhi {

std::uint64_t CommandEncoderDesc::stagingUploadMetadataBytesRequired(std::uint32_t count) noexcept
{
    return RecordedStagingUploadJournal::metadataBytesRequired(count);
}

std::uint64_t CommandEncoderDesc::indexContentMetadataBytesRequired(std::uint32_t count) noexcept
{
    return count ? sizeof(common::CommandRetentionStorage)
            + std::uint64_t(count) * sizeof(GpuBuffer::InitializedIndexContent)
                 : 0u;
}

namespace {
Status recordingDeviceAvailability(
    const core::LifetimeObserver<const GpuDevice>& observer, std::uint64_t generation) noexcept
{
    const auto* device = observer.get();
    if (!device)
        return Status::failure(
            generation ? "RHI-DEVICE-RETIRED" : "RHI-RECORDING-DEVICE-DOMAIN-REQUIRED",
            {{DiagnosticContextField::DeviceGeneration, generation}});
    const auto current = device->availability();
    if (current.generation != generation)
        return Status::failure("RHI-RECORDING-FOREIGN-DEVICE-DOMAIN",
            {{DiagnosticContextField::DeviceGeneration, generation}});
    return current.active() ? Status::success()
                            : Status::failure(current.diagnosticId,
                                  {{DiagnosticContextField::DeviceGeneration, generation}});
}

// One publication boundary for owned recording objects. Lifecycle rollback or
// terminal failure belongs to the reservation held by the backend operation.
template <class T, class Execute>
Result<core::UniquePtr<T>> publishRecording(const core::LifetimeObserver<const GpuDevice>& device,
    std::uint64_t generation,
    const std::shared_ptr<const DeviceDiagnosticChannel>& diagnostics,
    Execute&& execute,
    RecordingLifecycle* lifecycle = nullptr,
    std::uint32_t additionalCommands = 1u)
{
    using Output = Result<core::UniquePtr<T>>;
    const auto reject = [&](const Status& status) {
        if (diagnostics)
            diagnostics->report(status, DiagnosticOperation::Recording);
        return Output::failure(status);
    };
    if (const auto status = recordingDeviceAvailability(device, generation); !status)
        return reject(status);
    if (lifecycle)
        if (const auto status = lifecycle->commandCapacity(additionalCommands); !status)
            return reject(status);
    try {
        auto result = execute();
        if (!result)
            return reject(result.status());
        if (!result.value())
            throw core::DiagnosticError("RHI-RECORDING-SUCCESS-OWNER-REQUIRED");
        if (const auto status = recordingDeviceAvailability(device, generation); !status)
            return reject(status);
        return result;
    } catch (const std::bad_alloc&) {
        return reject(Status::failure("RHI-RECORDING-CPU-ALLOCATION"));
    }
}

} // namespace

Status RecordingLifecycle::availability(std::uint32_t additionalCommands) const noexcept
{
    if (const auto status = recordingDeviceAvailability(device_, deviceGeneration_); !status)
        return status;
    return commandCapacity(additionalCommands);
}

Status RecordingLifecycle::validateDispatchGroups(const Extent3D& groups) const noexcept
{
    const auto* device = device_.get();
    if (!device)
        return Status::failure(
            deviceGeneration_ ? "RHI-DEVICE-RETIRED" : "RHI-RECORDING-DEVICE-DOMAIN-REQUIRED");
    const auto& limits = device->capabilities().computeResources;
    const auto* id = semantics::computeDispatchGroupCountDiagnostic(groups,
        {limits.maxComputeWorkgroupCountX,
            limits.maxComputeWorkgroupCountY,
            limits.maxComputeWorkgroupCountZ});
    return id ? Status::failure(id) : Status::success();
}

Status RecordingLifecycle::validateConsumption(
    const SecondaryCommandBuffer& recorded) const noexcept
{
    if (const auto status = availability(0u); !status)
        return status;
    if (!recorded.deviceGeneration_)
        return Status::failure("RHI-RECORDED-COMMAND-UNISSUED");
    if (recorded.deviceGeneration_ != deviceGeneration_ || recorded.device_.get() != device_.get())
        return Status::failure("RHI-RECORDING-FOREIGN-DEVICE-DOMAIN");
    return recordingDeviceAvailability(recorded.device_, recorded.deviceGeneration_);
}

Status RecordingLifecycle::validateConsumption(const RenderBundle& recorded) const noexcept
{
    if (const auto status = availability(0u); !status)
        return status;
    if (!recorded.deviceGeneration_)
        return Status::failure("RHI-RECORDED-COMMAND-UNISSUED");
    if (recorded.deviceGeneration_ != deviceGeneration_ || recorded.device_.get() != device_.get())
        return Status::failure("RHI-RECORDING-FOREIGN-DEVICE-DOMAIN");
    return recordingDeviceAvailability(recorded.device_, recorded.deviceGeneration_);
}

Status CommandEncoder::recordingAvailability(std::uint32_t additionalCommands) const noexcept
{
    return recordingLifecycle_ ? recordingLifecycle_->availability(additionalCommands)
                               : recordingDeviceAvailability(device_, deviceGeneration_);
}

Status SecondaryCommandEncoder::recordingAvailability() const noexcept
{
    return recordingDeviceAvailability(device_, deviceGeneration_);
}

Status RenderBundleEncoder::recordingAvailability() const noexcept
{
    return recordingDeviceAvailability(device_, deviceGeneration_);
}

template <class Encoder>
void DeviceRuntime::bindRecordingDevice(Encoder& encoder, const GpuDevice& device)
{
    const auto& runtime = *device.runtime_;
    const auto& lease = runtime.diagnosticLease();
    if (encoder.diagnostics_ && encoder.diagnostics_ != lease)
        throw core::DiagnosticError("RHI-RECORDING-FOREIGN-DIAGNOSTIC-CHANNEL");
    if (encoder.deviceGeneration_) {
        if (encoder.deviceGeneration_ != runtime.generation())
            throw core::DiagnosticError("RHI-RECORDING-FOREIGN-DEVICE-DOMAIN");
        return;
    }
    encoder.device_ =
        core::LifetimeObserver<const GpuDevice>(&device, runtime.facadeLifetime_.ticket());
    encoder.deviceGeneration_ = runtime.generation();
    encoder.diagnostics_ = lease;
}

Status DeviceRuntime::bindRecording(CommandEncoder& encoder,
    const GpuDevice& device,
    std::optional<std::uint32_t> maxRecordedCommands,
    std::optional<CommandValidationMode> validationMode)
{
    bindRecordingDevice(encoder, device);
    if (maxRecordedCommands
        && (!encoder.recordingLifecycle_ || !encoder.recordingLifecycle_->recordedCommands_))
        return Status::failure("RHI-RECORDING-COMMAND-CAPACITY-UNAVAILABLE");
    if (encoder.recordingLifecycle_) {
        if (validationMode)
            encoder.recordingLifecycle_->validationMode_ = *validationMode;
        const auto current = encoder.recordingLifecycle_->maxRecordedCommands_;
        if (maxRecordedCommands && current && maxRecordedCommands != current)
            return Status::failure("RHI-RECORDING-COMMAND-CAPACITY-ALREADY-BOUND");
        encoder.recordingLifecycle_->device_ = encoder.device_;
        encoder.recordingLifecycle_->deviceGeneration_ = encoder.deviceGeneration_;
        if (maxRecordedCommands)
            encoder.recordingLifecycle_->maxRecordedCommands_ = maxRecordedCommands;
        return encoder.recordingLifecycle_->commandCapacity(0u);
    }
    return Status::success();
}

void DeviceRuntime::bindRecording(SecondaryCommandEncoder& encoder, const GpuDevice& device)
{
    bindRecordingDevice(encoder, device);
}

void DeviceRuntime::bindRecording(RenderBundleEncoder& encoder, const GpuDevice& device)
{
    bindRecordingDevice(encoder, device);
}

Result<core::UniquePtr<RenderPassEncoder>> CommandEncoder::beginRenderPass(
    const RenderPassDesc& desc)
{
    return publishRecording<RenderPassEncoder>(
        device_,
        deviceGeneration_,
        diagnostics_,
        [&] {
            return executeBeginRenderPass(desc);
        },
        recordingLifecycle_);
}

Result<core::UniquePtr<ComputePassEncoder>> CommandEncoder::beginComputePass(
    const ComputePassDesc& desc)
{
    return publishRecording<ComputePassEncoder>(
        device_,
        deviceGeneration_,
        diagnostics_,
        [&] {
            return executeBeginComputePass(desc);
        },
        recordingLifecycle_);
}

Result<core::UniquePtr<TransferPassEncoder>> CommandEncoder::beginTransferPass(
    const TransferPassDesc& desc)
{
    return publishRecording<TransferPassEncoder>(
        device_,
        deviceGeneration_,
        diagnostics_,
        [&] {
            return executeBeginTransferPass(desc);
        },
        recordingLifecycle_);
}

Result<core::UniquePtr<CommandBuffer>> CommandEncoder::finish()
{
    return publishRecording<CommandBuffer>(
        device_,
        deviceGeneration_,
        diagnostics_,
        [&] {
            return executeFinish();
        },
        recordingLifecycle_,
        0u);
}

Result<core::UniquePtr<SecondaryCommandBuffer>> SecondaryCommandEncoder::finish()
{
    auto result =
        publishRecording<SecondaryCommandBuffer>(device_, deviceGeneration_, diagnostics_, [&] {
            return executeFinish();
        });
    if (result) {
        result.value()->device_ = device_;
        result.value()->deviceGeneration_ = deviceGeneration_;
    }
    return result;
}

Result<core::UniquePtr<RenderBundle>> RenderBundleEncoder::finish()
{
    auto result = publishRecording<RenderBundle>(device_, deviceGeneration_, diagnostics_, [&] {
        return executeFinish();
    });
    if (result) {
        result.value()->device_ = device_;
        result.value()->deviceGeneration_ = deviceGeneration_;
    }
    return result;
}
} // namespace arp::rhi

namespace arp::rhi {

CommandValidationResult CommandEncoderBase::markCommandFail(std::string_view diagnosticId)
{
    lastValidation_ = CommandValidationResult::failure(diagnosticId, commandCount_);
    return lastValidation_;
}

RecordingLifecycle::PassReservation CommandEncoderBase::reservePass(
    std::string_view activeDiagnostic)
{
    if (isFinished()) {
        markCommandFail(lifecycle_.state() == CommandRecordingState::Failed
                ? "RHI-COMMAND-ENCODER-FAILED"
                : "RHI command encoder has already been finished");
        return {};
    }
    if (hasActivePass()) {
        markCommandFail(activeDiagnostic);
        return {};
    }
    auto reservation = lifecycle_.reservePass(&commandCount_);
    if (!reservation)
        markCommandFail("RHI-COMMAND-PASS-RESERVATION-ACTIVE");
    return reservation;
}

bool CommandEncoderBase::finishGuard(std::string_view unclosedPassDiagnostic)
{
    if (isFinished()) {
        markCommandFail(lifecycle_.state() == CommandRecordingState::Failed
                ? "RHI-COMMAND-ENCODER-FAILED"
                : "RHI command encoder has already been finished");
        return false;
    }
    if (hasActivePass()) {
        markCommandFail(unclosedPassDiagnostic);
        return false;
    }
    if (!lifecycle_.beginFinish()) {
        markCommandFail("RHI-COMMAND-PASS-RESERVATION-ACTIVE");
        return false;
    }
    return true;
}

} // namespace arp::rhi
