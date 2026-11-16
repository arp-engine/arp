#pragma once
#include "rhi/frontend/bindless/bindless_shader_package.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/gpu_bindless.h"

#include <type_traits>

namespace arp::rhi {

enum class BindlessBindingDomain { Compute, Graphics };
enum class BindlessBindingDiagnostic {
    Stale,
    Unavailable,
    Budget,
    OwnersMissing,
    OwnersMismatch,
    AuthorizationInvalid,
    PlanMismatch,
    Footprint,
    PoolFull,
    ResidentBudget,
    PayloadMismatch,
    PipelineMismatch,
    StageMismatch,
    CommandBudget
};

class ARP_API BindlessPreparedBinding : public core::SharedObjectIdentity {
    friend class BindlessComputeBindingPool;
    friend class BindlessGraphicsBindingPool;
    friend class OriginalCommandBindlessRootSource;

public:
    virtual ~BindlessPreparedBinding() = default;
    virtual ValidationResult validateOwners() const = 0;
    virtual std::shared_ptr<const BindlessAuthorization> authorization() const noexcept = 0;
    virtual ValidationResult validatePayload() const = 0;
    virtual std::uint32_t argumentBufferCount() const noexcept = 0;
    virtual std::uint64_t argumentBufferBytes() const noexcept = 0;

    bool originalFactoryOwnerMatches(
        const std::shared_ptr<const BindlessPreparedBinding>& owner) const noexcept
    {
        const auto issued = originalFactoryOwner_.lock();
        return issued && sharedOwnerMatches(owner)
            && core::SharedOwnerProjection::sameOwner(issued, owner);
    }

protected:
    // Called only after the nonvirtual recording entry has checked identity,
    // current authorization, snapshot resources and complete declared accesses.
    // The conservative default keeps independently supplied implementations safe.
    virtual ValidationResult validateRecordPayload(const DescriptorSet&) const
    {
        return validatePayload();
    }

private:
    void bindOriginalFactoryOwner(
        const std::shared_ptr<const BindlessPreparedBinding>& owner) const noexcept
    {
        originalFactoryOwner_ = owner;
    }

    mutable std::weak_ptr<const BindlessPreparedBinding> originalFactoryOwner_;
};

// PreparedBinding/1 recording retains the exact factory-issued owner, including
// both pool charges, through actual backend completion or unsubmitted abandonment.
// The per-command shared Compute/Graphics ceiling is maxBindlessPipelines.
// This contract does not authorize canonical Root recording/state publication;
// those operations require their own journal and completion admission.

ARP_API const char* bindlessBindingDiagnostic(
    BindlessBindingDomain, BindlessBindingDiagnostic) noexcept;
ARP_API ValidationResult validateBindlessBindingIdentity(BindlessBindingDomain,
    bool optIn,
    const std::shared_ptr<const BindlessSnapshot>&,
    const BindlessLoweringPlan&,
    std::uint64_t generation,
    const std::shared_ptr<const BindlessAuthorization>& authorization,
    const std::shared_ptr<const BindlessAuthorization>& pipelineAuthorization);

struct BindlessBindingReservation {
    std::shared_ptr<const BindlessAuthorization> authorization;
    std::shared_ptr<core::AtomicCapacityLease> count, bytes;

    explicit operator bool() const noexcept { return authorization && count && bytes; }
};

class ARP_API BindlessBindingPreparationPool final {
public:
    BindlessBindingPreparationPool(
        const BindlessCrossExtension&, BindlessBindingBudget, BindlessBindingDomain);
    BindlessBindingPreparationPool(const BindlessBindingPreparationPool&) = delete;
    BindlessBindingPreparationPool& operator=(const BindlessBindingPreparationPool&) = delete;
    BindlessBindingReservation prepare(bool optIn,
        const std::shared_ptr<const BindlessSnapshot>&,
        bool pipelinePresent,
        const BindlessLoweringPlan&,
        std::uint64_t generation,
        std::shared_ptr<const BindlessAuthorization>,
        core::pmr::String& diagnostic);
    ValidationResult validatePayload(
        bool ownersMatch, std::uint32_t argumentCount, std::uint64_t argumentBytes) const;

    std::uint64_t liveBindings() const noexcept { return counts_->used(); }

    std::uint64_t chargedBytes() const noexcept { return bytes_->used(); }

    const BindlessBindingBudget& budget() const noexcept { return budget_; }

private:
    const BindlessCrossExtension* issuer_;
    core::LifetimeEpoch::Ticket lifetime_;
    BindlessBindingBudget budget_;
    BindlessBindingDomain domain_;
    std::shared_ptr<core::AtomicCapacityBudget> counts_, bytes_;
};

template <class Binding, class Pipeline, class ValidatePayload>
ValidationResult validatePreparedBindlessBindingForRecord(const Binding& binding,
    const Pipeline& pipeline,
    const BindlessAccessDeclarations& accesses,
    ShaderStage stages,
    BindlessBindingDomain domain,
    const DescriptorSet*& descriptor,
    ValidatePayload validatePayload)
{
    descriptor = nullptr;
    if (!binding.owners() || binding.owners()->desc().pipeline.get() != &pipeline)
        return {
            false, bindlessBindingDiagnostic(domain, BindlessBindingDiagnostic::PipelineMismatch)};
    if (!binding.owners()->sharedOwnerMatches(binding.owners()))
        return {
            false, bindlessBindingDiagnostic(domain, BindlessBindingDiagnostic::OwnersMismatch)};
    const auto& desc = binding.owners()->desc();
    if (!desc.pipeline->sharedOwnerMatches(desc.pipeline))
        return {
            false, bindlessBindingDiagnostic(domain, BindlessBindingDiagnostic::OwnersMismatch)};
    auto valid = validateBindlessBindingIdentity(domain,
        desc.optIn,
        desc.snapshot,
        desc.plan,
        desc.generation,
        binding.owners()->authorization(),
        pipeline.bindlessAuthorization());
    if (!valid.success)
        return valid;
    if constexpr (std::is_same_v<Pipeline, RenderPipeline>) {
        if ((stages != ShaderStage::Vertex
                && stages != (ShaderStage::Vertex | ShaderStage::Fragment))
            || pipeline.bindlessShaderStages() != stages)
            return {
                false, bindlessBindingDiagnostic(domain, BindlessBindingDiagnostic::StageMismatch)};
    }
    const DescriptorSet* candidate = nullptr;
    valid = desc.snapshot->descriptorForRecord(desc.plan,
        binding.owners()->authorization()->plan(),
        desc.generation,
        accesses,
        stages,
        candidate);
    if (!valid.success)
        return valid;
    valid = validatePayload(*candidate);
    if (valid.success)
        descriptor = candidate;
    return valid;
}

} // namespace arp::rhi
