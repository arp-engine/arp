#include "rhi/frontend/bindless/bindless_graphics_binding.h"

#include "rhi/frontend/bindless/bindless_graphics_execution.h"
#include "rhi/frontend/bindless/bindless_root_sequence.h"
#include "rhi/frontend/bindless/bindless_workload_device_preflight.h"
#include "rhi/gpu_extensions.h"

namespace arp::rhi {

namespace {
constexpr auto domain = BindlessBindingDomain::Graphics;

bool validGraphicsStages(ShaderStage stages)
{
    return stages == ShaderStage::Vertex || stages == (ShaderStage::Vertex | ShaderStage::Fragment);
}
} // namespace

ValidationResult BindlessGraphicsBindingOwners::validate() const
{
    const auto identity = validateIdentity();
    return identity.success ? desc_.snapshot->validate() : identity;
}

ValidationResult BindlessGraphicsBindingOwners::validateIdentity() const
{
    if (desc_.pipeline && !desc_.pipeline->sharedOwnerMatches(desc_.pipeline))
        return {
            false, bindlessBindingDiagnostic(domain, BindlessBindingDiagnostic::OwnersMismatch)};
    const auto valid = validateBindlessBindingIdentity(domain,
        desc_.optIn,
        desc_.snapshot,
        desc_.plan,
        desc_.generation,
        authorization_,
        desc_.pipeline ? desc_.pipeline->bindlessAuthorization() : nullptr);
    if (!valid.success)
        return valid;
    if (!validGraphicsStages(stages_) || desc_.pipeline->bindlessShaderStages() != stages_)
        return {false, bindlessBindingDiagnostic(domain, BindlessBindingDiagnostic::StageMismatch)};
    return {true, {}};
}

ValidationResult BindlessPreparedGraphicsBinding::validateForRecord(
    const RenderPipeline& pipeline, const BindlessAccessDeclarations& accesses) const
{
    const DescriptorSet* descriptor = nullptr;
    return descriptorForRecord(pipeline, accesses, descriptor);
}

ValidationResult BindlessPreparedGraphicsBinding::descriptorForRecord(
    const RenderPipeline& pipeline,
    const BindlessAccessDeclarations& accesses,
    const DescriptorSet*& descriptor) const
{
    return validatePreparedBindlessBindingForRecord(*this,
        pipeline,
        accesses,
        owners_ ? owners_->stages() : ShaderStage::None,
        domain,
        descriptor,
        [this](const DescriptorSet& validatedDescriptor) {
            return validateRecordPayload(validatedDescriptor);
        });
}

BindlessGraphicsBindingPool::BindlessGraphicsBindingPool(
    const BindlessCrossExtension& issuer, BindlessGraphicsBindingBudget budget)
    : issuer_(&issuer), preparation_(issuer, budget, domain)
{}

std::shared_ptr<const BindlessPreparedGraphicsBinding> BindlessGraphicsBindingPool::prepare(
    BindlessGraphicsBindingDesc desc, core::pmr::String& diagnostic)
{
    if (desc.pipeline && !desc.pipeline->sharedOwnerMatches(desc.pipeline)) {
        diagnostic = bindlessBindingDiagnostic(domain, BindlessBindingDiagnostic::OwnersMismatch);
        return {};
    }
    auto reservation = preparation_.prepare(desc.optIn,
        desc.snapshot,
        bool(desc.pipeline),
        desc.plan,
        desc.generation,
        desc.pipeline ? desc.pipeline->bindlessAuthorization() : nullptr,
        diagnostic);
    if (!reservation)
        return {};
    if (!validGraphicsStages(desc.pipeline->bindlessShaderStages())) {
        diagnostic = bindlessBindingDiagnostic(domain, BindlessBindingDiagnostic::StageMismatch);
        return {};
    }
    auto owners = core::makeShared<BindlessGraphicsBindingOwners>(
        BindlessGraphicsBindingOwners::ConstructionKey{},
        std::move(desc),
        std::move(reservation.authorization),
        std::move(reservation.count),
        std::move(reservation.bytes));
    auto binding = issuer_->prepareGraphicsBinding(owners, preparation_.budget(), diagnostic);
    if (!binding)
        return {};
    if (!binding->sharedOwnerMatches(binding)) {
        diagnostic = bindlessBindingDiagnostic(domain, BindlessBindingDiagnostic::PayloadMismatch);
        return {};
    }
    const auto payload = preparation_.validatePayload(binding->owners() == owners,
        binding->argumentBufferCount(),
        binding->argumentBufferBytes());
    if (!payload.success) {
        diagnostic = payload.diagnostics;
        return {};
    }
    const auto valid = binding->validatePayload();
    if (!valid.success) {
        diagnostic = valid.diagnostics;
        return {};
    }
    binding->bindOriginalFactoryOwner(binding);
    return binding;
}

} // namespace arp::rhi
