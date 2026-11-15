#include "rhi/frontend/memory/allocation_lifetime.h"
#include "rhi/frontend/resource/resource_loss_validation.h"
#include "rhi/frontend/resource/resource_registration_runtime.h"
#include "rhi/gpu_device.h"

namespace arp::rhi {

const char* OriginalResourceRegistrationTicket::diagnostic() const noexcept
{
    const auto record = record_.lock();
    return record ? record->validate() : "RHI-ORIGINAL-REGISTRATION-EXPIRED";
}

bool OriginalResourceRegistrationTicket::matchesIdentity(
    const void* object, std::uint64_t id, OriginalRegisteredResourceKind kind) const noexcept
{
    const auto record = record_.lock();
    return OriginalResourceRegistrationContract::hasResourceId(kind) && record
        && !record->validate() && record->object_ == object && record->id_ == id
        && record->kind_ == kind;
}

bool OriginalResourceRegistrationTicket::matchesObjectIdentity(
    const void* object, OriginalRegisteredResourceKind kind) const noexcept
{
    const auto record = record_.lock();
    return OriginalResourceRegistrationContract::isTypedObject(kind) && record
        && !record->validate() && record->object_ == object && record->kind_ == kind
        && record->id_ == 0u;
}

bool OriginalResourceRegistrationTicket::matchesParent(
    const OriginalResourceRegistrationTicket& input) const noexcept
{
    const auto record = record_.lock();
    const auto parent = input.record_.lock();
    return record && parent && !record->validate() && !parent->validate()
        && (record->kind_ == OriginalRegisteredResourceKind::TextureView
            || OriginalResourceRegistrationContract::isPipeline(record->kind_)
            || OriginalResourceRegistrationContract::isDescriptor(record->kind_))
        && record->parent_.lock() == parent;
}

std::uint64_t OriginalResourceRegistrationTicket::generation() const noexcept
{
    const auto record = record_.lock();
    return record && !record->validate() ? record->generation_ : 0u;
}

const char* OriginalResourceRegistrationTicket::independentCpuQuotaDiagnostic(
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    const auto record = record_.lock();
    if (!record)
        return "RHI-ORIGINAL-REGISTRATION-EXPIRED";
    if (const auto* id = record->validate())
        return id;
    return !quota || record->registry_->overlapsCpuQuota(quota)
        ? "RHI-ORIGINAL-REGISTRATION-QUOTA-DOMAIN"
        : nullptr;
}

} // namespace arp::rhi
