#include "rhi/frontend/resource/resource_device_lifetime.h"
#include "rhi/frontend/submission/original_submitted_buffer_read_pins.h"
#include "rhi/gpu_device.h"

namespace arp::rhi {

std::shared_ptr<OriginalSubmittedBufferReadPins> OriginalSubmittedBufferReadPins::prepareValidator(
    const GpuDevice& device,
    const std::shared_ptr<Completion>& completion,
    const Budget& budget,
    const std::shared_ptr<core::CpuMemoryQuota>& quota,
    const char*& diagnostic)
{
    diagnostic = Contract::validateBudget(budget);
    if (!diagnostic)
        diagnostic = Contract::pinCustodyLowering(device.backend(), budget.contractVersion);
    if (!diagnostic)
        diagnostic = Completion::validateOriginal(completion);
    if (!diagnostic)
        diagnostic = device.validateOriginalDeviceLifetime(completion->device_);
    if (diagnostic)
        return {};
    const auto lifetime = completion->device_.domain_.lock();
    if (lifetime->owner_ != std::this_thread::get_id()) {
        diagnostic = "RHI-SUBMISSION-READ-THREAD";
        return {};
    }
    if (!quota || quota->limitBytes() != budget.maxCpuMetadataBytes
        || device.overlapsOriginalDeviceCpuOwner(quota)
        || core::SharedOwnerProjection::overlapsOwner(quota, completion->originalMetadataQuota())) {
        diagnostic = "RHI-SUBMISSION-READ-QUOTA";
        return {};
    }
    if (lifetime->submittedReadIssuerIssued_) {
        diagnostic = "RHI-SUBMISSION-READ-ISSUER-ALREADY-PREPARED";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(quota);
        auto result = shareOriginal(core::makeUnique<OriginalSubmittedBufferReadPins>(
            ConstructionKey{}, completion, budget));
        result->self_ = result;
        lifetime->submittedReadIssuerIssued_ = true;
        return result;
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-SUBMISSION-READ-ALLOCATION";
        return {};
    }
}

template <class Execute> SubmitResult GpuQueue::submitWithAdmission(Execute&& execute)
{
    if (!device_)
        return SubmitResult::rejected(Status::failure("RHI-QUEUE-DEVICE-DOMAIN-REQUIRED"));
    const auto current = device_->availability();
    if (!current.active()) {
        observeRejectedSubmission(current);
        return SubmitResult::rejected(device_->preparationStatus(
            Status::failure(current.diagnosticId,
                {{DiagnosticContextField::DeviceGeneration, current.generation}}),
            DiagnosticOperation::Submission));
    }

    auto result = execute();
    if (!result.status())
        return result.withFailure(
            device_->preparationStatus(result.status(), DiagnosticOperation::Submission));
    // Native submission may lose the device. Reporting that failure must retain
    // the accepted completion and backend-owned in-flight resources.
    const auto published = device_->availability();
    if (!published.active())
        return result.withFailure(device_->preparationStatus(
            Status::failure(published.diagnosticId,
                {{DiagnosticContextField::DeviceGeneration, published.generation}}),
            DiagnosticOperation::Submission));
    return result;
}

SubmitResult GpuQueue::submit(const CommandBuffer& commands)
{
    return submitWithAdmission([&] {
        return executeSubmit(commands);
    });
}

SubmitResult GpuQueue::submit(const CommandBuffer& commands, GpuFence* fence)
{
    return submitWithAdmission([&] {
        return executeSubmit(commands, fence);
    });
}

SubmitResult GpuQueue::submit(const CommandBuffer& commands,
    GpuTimelineSemaphore* wait,
    std::uint64_t waitValue,
    GpuTimelineSemaphore* signal,
    std::uint64_t signalValue,
    GpuFence* fence)
{
    return submitWithAdmission([&] {
        return executeSubmit(commands, wait, waitValue, signal, signalValue, fence);
    });
}

} // namespace arp::rhi
