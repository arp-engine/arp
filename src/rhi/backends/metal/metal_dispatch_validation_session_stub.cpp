#include "rhi/backends/metal/metal_dispatch_validation_session.h"

namespace arp::rhi_metal {
MetalDispatchValidationSession::~MetalDispatchValidationSession() = default;

rhi::Result<std::shared_ptr<rhi::OriginalComputeDispatchValidation>>
MetalDispatchValidationSession::prepareL2(
    rhi::GpuDevice&, const rhi::ComputeDispatchValidationRequest&, const Budget&, Quotas)
{
    return rhi::Result<std::shared_ptr<rhi::OriginalComputeDispatchValidation>>::failure(
        "RHI-DISPATCH-SESSION-NATIVE-UNAVAILABLE");
}

rhi::Result<std::shared_ptr<const rhi::ComputeDispatchValidationDomain>>
MetalDispatchValidationSession::issueDomain(rhi::GpuDevice&,
    const rhi::ComputeDispatchValidationDomainBudget&,
    std::shared_ptr<core::CpuMemoryQuota>) const
{
    return rhi::Result<std::shared_ptr<const rhi::ComputeDispatchValidationDomain>>::failure(
        "RHI-DISPATCH-SESSION-NATIVE-UNAVAILABLE");
}

rhi::Result<std::shared_ptr<MetalDispatchValidationSession>>
MetalDispatchValidationSession::prepare(
    rhi::GpuDevice&, const rhi::ComputeDispatchValidationRequest&, const Budget&, Quotas)
{
    return rhi::Result<std::shared_ptr<MetalDispatchValidationSession>>::failure(
        "RHI-DISPATCH-SESSION-NATIVE-UNAVAILABLE");
}

const char* MetalDispatchValidationSession::advance()
{
    return "RHI-DISPATCH-SESSION-NATIVE-UNAVAILABLE";
}

const char* MetalDispatchValidationSession::cancel() noexcept
{
    return "RHI-DISPATCH-SESSION-NATIVE-UNAVAILABLE";
}

MetalDispatchValidationSession::Observation MetalDispatchValidationSession::observe() const noexcept
{
    return {"RHI-DISPATCH-SESSION-NATIVE-UNAVAILABLE"};
}
} // namespace arp::rhi_metal
