#pragma once

#include "core/ownership/quota_bound_shared_identity.h"
#include "rhi/gpu_pipeline.h"

namespace arp::rhi {
class PipelineLayout;
class PipelineCreationIssuer;

// Sealed, single-construction authority. The original registration ticket
// carries the device lifetime/generation; equal descriptors are not identity.
class PipelineCreationAuthority final {
    friend class PipelineCreationIssuer;

    PipelineCreationAuthority(OriginalRegisteredResourceKind kind,
        const std::shared_ptr<PipelineLayout>& layout,
        OriginalResourceRegistrationTicket registration) noexcept
        : kind_(kind), layout_(layout), registration_(std::move(registration))
    {}

public:
    PipelineCreationAuthority(const PipelineCreationAuthority&) = delete;
    PipelineCreationAuthority& operator=(const PipelineCreationAuthority&) = delete;

    PipelineCreationAuthority(PipelineCreationAuthority&& other) noexcept
        : kind_(other.kind_), layout_(std::move(other.layout_)),
          registration_(std::move(other.registration_))
    {
        other.registration_ = {};
    }

    PipelineCreationAuthority& operator=(PipelineCreationAuthority&&) = delete;

    const char* diagnostic(OriginalRegisteredResourceKind kind,
        const std::shared_ptr<PipelineLayout>& layout) const noexcept
    {
        if (kind != kind_ || !layout
            || !core::SharedOwnerProjection::sameOwner(layout_.lock(), layout)
            || !registration_.matchesObjectIdentity(
                layout.get(), OriginalRegisteredResourceKind::PipelineLayout))
            return "RHI-PIPELINE-CREATION-AUTHORITY-IDENTITY";
        return registration_.diagnostic();
    }

private:
    const OriginalRegisteredResourceKind kind_;
    std::weak_ptr<PipelineLayout> layout_;
    OriginalResourceRegistrationTicket registration_;
};

// L2 creation evidence only. Approved actors alone may construct this original
// owner; callers see immutable intent and live diagnostics, never GPU payloads.
class OriginalComputePipelineCreation : public core::QuotaBoundSharedObjectIdentity {
protected:
    explicit OriginalComputePipelineCreation(PipelineCreationAuthority authority) noexcept
        : authority_(std::move(authority))
    {}

private:
    const PipelineCreationAuthority authority_;

public:
    virtual ~OriginalComputePipelineCreation() = default;
    virtual const std::shared_ptr<const OriginalSingleEntryPipelineInput>&
    originalInput() const noexcept = 0;
    virtual const std::shared_ptr<PipelineLayout>& originalLayout() const noexcept = 0;
    virtual const ComputePipelineDesc& definition() const noexcept = 0;
    virtual const char* validate() const noexcept = 0;
    virtual bool usesCpuQuotaDomain(
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept = 0;

    static const char* validateOriginal(
        const std::shared_ptr<const OriginalComputePipelineCreation>& self) noexcept
    {
        if (!self || !self->hasQuotaBoundSharedOwner(self))
            return "RHI-ORIGINAL-COMPUTE-CREATION-OWNER";
        if (const auto* id = self->validate())
            return id;
        return self->authority_.diagnostic(
            OriginalRegisteredResourceKind::ComputePipeline, self->originalLayout());
    }
};

class OriginalGraphicsPipelineCreation : public core::QuotaBoundSharedObjectIdentity {
protected:
    explicit OriginalGraphicsPipelineCreation(PipelineCreationAuthority authority) noexcept
        : authority_(std::move(authority))
    {}

private:
    const PipelineCreationAuthority authority_;

public:
    virtual ~OriginalGraphicsPipelineCreation() = default;
    virtual const std::shared_ptr<const OriginalGraphicsPipelineInput>&
    originalInput() const noexcept = 0;
    virtual const std::shared_ptr<PipelineLayout>& originalLayout() const noexcept = 0;
    virtual const RenderPipelineDesc& definition() const noexcept = 0;
    virtual const char* validate() const noexcept = 0;
    virtual bool usesCpuQuotaDomain(
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept = 0;

    static const char* validateOriginal(
        const std::shared_ptr<const OriginalGraphicsPipelineCreation>& self) noexcept
    {
        if (!self || !self->hasQuotaBoundSharedOwner(self))
            return "RHI-ORIGINAL-GRAPHICS-CREATION-OWNER";
        if (const auto* id = self->validate())
            return id;
        return self->authority_.diagnostic(
            OriginalRegisteredResourceKind::GraphicsPipeline, self->originalLayout());
    }
};

} // namespace arp::rhi
