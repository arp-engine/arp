#pragma once

#include "rhi/frontend/command/compute_dispatch_validation_preparation.h"
#include "rhi/frontend/resource/resource_loss_validation.h"
#include "rhi/gpu_device.h"

namespace arp::rhi_metal {
class MetalDispatchValidationSession;
}

namespace arp::rhi {
// Scoped to the original device, session request, lifetime and retained proof.
// Only the native session can construct/use it; there is no public proof API.
class ComputeDispatchDomainIssuer final {
    friend class arp::rhi_metal::MetalDispatchValidationSession;
    using ProofDiagnostic = const char* (*)(const void*) noexcept;

    ComputeDispatchDomainIssuer(GpuDevice& device,
        ComputeDispatchValidationRequest request,
        OriginalDeviceLifetimeTicket lifetime,
        OriginalDeviceNativeLossObservation loss,
        std::shared_ptr<const void> proof,
        ProofDiagnostic proofDiagnostic) noexcept
        : device_(device), request_(request), lifetime_(std::move(lifetime)),
          loss_(std::move(loss)), proof_(std::move(proof)), proofDiagnostic_(proofDiagnostic)
    {}

    Result<std::shared_ptr<const ComputeDispatchValidationReservation>> reserve(
        const ComputeDispatchValidationSessionBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> quota) const
    {
        using Output = Result<std::shared_ptr<const ComputeDispatchValidationReservation>>;
        if (const auto* id = device_.validateOriginalDeviceLifetime(lifetime_))
            return Output::failure(id);
        if (const auto* id = device_.validateOriginalDeviceNativeLoss(loss_))
            return Output::failure(id);
        return device_.reserveOriginalComputeDispatchValidationImpl(
            request_, budget, std::move(quota));
    }

    Result<std::shared_ptr<const ComputeDispatchValidationDomain>> issue(
        const ComputeDispatchValidationDomainBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> quota) const
    {
        // The device remains the only domain constructor. It rechecks original
        // device/loss identity, completed retained proof, profile and quotas.
        return device_.issueOriginalComputeDispatchDomain(
            request_, lifetime_, loss_, budget, std::move(quota), proof_, proofDiagnostic_);
    }

    template <class Session>
    Result<std::shared_ptr<OriginalComputeDispatchValidation>> wrapSession(
        std::shared_ptr<Session> session, const std::shared_ptr<core::CpuMemoryQuota>& quota) const
    {
        using Facade = OriginalComputeDispatchValidation;
        using Output = Result<std::shared_ptr<Facade>>;
        if (const auto* id = device_.validateOriginalDeviceLifetime(lifetime_))
            return Output::failure(id);
        if (const auto* id = device_.validateOriginalDeviceNativeLoss(loss_))
            return Output::failure(id);
        const Facade::Operations operations{[](void* owner) {
                                                return static_cast<Session*>(owner)->advance();
                                            },
            [](void* owner) noexcept {
                return static_cast<Session*>(owner)->cancel();
            },
            [](const void* owner) noexcept {
                const auto native = static_cast<const Session*>(owner)->observe();
                return Facade::Observation{
                    native.diagnostic, native.checkedRows, native.pending, native.verified};
            },
            [](const void* owner,
                GpuDevice& device,
                const ComputeDispatchValidationDomainBudget& budget,
                std::shared_ptr<core::CpuMemoryQuota> domainQuota) {
                return static_cast<const Session*>(owner)->issueDomain(
                    device, budget, std::move(domainQuota));
            }};
        try {
            core::CpuMemoryQuotaScope scope(quota);
            // The facade retains this exact session, not a second completion graph.
            return Output::success(core::makeShared<Facade>(
                Facade::ConstructionKey{}, lifetime_, quota, session, operations));
        } catch (const std::bad_alloc&) {
            session->cancel();
            return Output::failure("RHI-DISPATCH-PREPARATION-CPU-ALLOCATION");
        }
    }

    ComputeDispatchDomainIssuer(const ComputeDispatchDomainIssuer&) = delete;
    ComputeDispatchDomainIssuer& operator=(const ComputeDispatchDomainIssuer&) = delete;
    GpuDevice& device_;
    const ComputeDispatchValidationRequest request_;
    const OriginalDeviceLifetimeTicket lifetime_;
    const OriginalDeviceNativeLossObservation loss_;
    const std::shared_ptr<const void> proof_;
    const ProofDiagnostic proofDiagnostic_;
};
} // namespace arp::rhi
