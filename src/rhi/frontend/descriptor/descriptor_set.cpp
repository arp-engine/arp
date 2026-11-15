#include "rhi/frontend/bindless/bindless_produced_image.h"
#include "rhi/frontend/descriptor/descriptor_buffer_write_validation.h"
#include "rhi/frontend/descriptor/descriptor_completed_texture.h"
#include "rhi/frontend/descriptor/descriptor_original_buffer_range.h"
#include "rhi/frontend/descriptor/descriptor_set_validation.h"
#include "rhi/frontend/model/completed_color_texture_view.h"
#include "rhi/frontend/resource/completed_depth_read_input.h"
#include "rhi/frontend/resource/completed_depth_texture_source.h"
#include "rhi/frontend/resource/resource_leases.h"
#include "rhi/gpu_bindless.h"
#include "rhi/gpu_device.h"
#include "rhi/gpu_extensions.h"
#include "rhi/semantics/transfer_upload_destination_validation.h"

namespace arp::rhi {

ValidationResult DescriptorSet::validateResources(DescriptorContentRequirement content) const
{
    if (!isCurrentAllocation())
        return {false, "RHI-DESCRIPTOR-ALLOCATION-STALE: descriptor set bind"};
    for (const auto& binding : layout().bindings) {
        for (std::uint32_t element = 0u; element < binding.arrayCount; ++element) {
            if (content == DescriptorContentRequirement::WrittenElements
                && !hasWrittenBindingElement(binding.binding, element))
                continue;
            const auto result = validateBindingElement(binding.binding, element);
            if (!result.success)
                return result;
        }
    }
    return {true, {}};
}

namespace {
const char* validateCompletedTextureWrite(const GpuDevice& device,
    const OriginalResourceRegistrationTicket& descriptor,
    const DescriptorBindingWrite& write,
    const OriginalCommandTextureViewSource& source,
    const OriginalCompletedTextureDescriptorRequest& request) noexcept
{
    if (write.type != DescriptorType::SampledTexture
        || write.resourceKind != DescriptorResourceKind::TextureView
        || write.resource != source.resource() || write.resourceState != ResourceState::ShaderRead
        || write.physicalLowering.enabled
        || DescriptorBufferBindingRangeContract::validateSchema(write.bufferBindingRange, false))
        return "RHI-COMPLETED-TEXTURE-DESCRIPTOR-WRITE";
    for (const auto registration : {descriptor,
             source.originalObject()->originalResourceRegistration(),
             source.originalParentLease()->originalObject()->originalResourceRegistration()})
        if (const auto* id = device.validateOriginalResourceRegistration(registration))
            return id;
    const auto decision = OriginalCompletedTextureDescriptorContract::lowering(
        device.backend(), request.contractVersion);
    if (!decision.publicationAvailable || decision.diagnostic)
        return decision.diagnostic;
    return nullptr;
}
} // namespace

const char* DescriptorSet::diagnoseOriginalCompletedDepthPublication(
    const DescriptorSetWriteObservation& observation,
    const std::shared_ptr<const OriginalCompletedDepthTextureSource>& expected) const noexcept
{
    if (!observation.matchesObject(*this))
        return "RHI-ORIGINAL-COMPLETED-DEPTH-PUBLICATION-OBSERVATION";
    if (const auto* id = OriginalCompletedDepthTextureSource::validateOriginal(expected))
        return id;
    const auto& write = observation.write();
    const auto* binding = findDescriptorSetBinding(layout(), write.binding);
    if (!binding || binding->type != DescriptorType::SampledTexture || !binding->depthTexture
        || write.arrayElement >= binding->arrayCount
        || write.resourceKind != DescriptorResourceKind::TextureView
        || write.resource != expected->originalViewSource()->resource()
        || write.resourceState != ResourceState::ShaderRead)
        return "RHI-ORIGINAL-COMPLETED-DEPTH-PUBLICATION-BINDING";
    const auto published = originalCompletedDepthPublication(write.binding, write.arrayElement);
    return published && published.get() == expected.get()
            && core::SharedOwnerProjection::sameOwner(published, expected)
        ? nullptr
        : "RHI-ORIGINAL-COMPLETED-DEPTH-PUBLICATION-OWNER";
}

ValidationResult DescriptorSet::writeOriginalTextureCell(const GpuDevice& device,
    const DescriptorBindingWrite& write,
    const std::shared_ptr<const OriginalCommandTextureViewSource>& source,
    const GpuTexture::ContentRangeExpectation& identity,
    const OriginalTextureCellDescriptorRequest& request)
{
    if (!isCurrentAllocation())
        return {false, "RHI-DESCRIPTOR-ALLOCATION-STALE"};
    if (const auto* id = contentWriteDiagnostic())
        return {false, id};
    if (const auto* id = ordinaryWriteAdmissionDiagnostic())
        return {false, id};
    if (const auto* id = OriginalTextureCellDescriptorContract::validateIntent(request))
        return {false, id};
    if (const auto* id = OriginalTextureCellDescriptorContract::validateSource(
            source, identity, request.contractVersion))
        return {false, id};
    const DescriptorBindingDesc* binding = nullptr;
    for (const auto& candidate : layout().bindings)
        if (candidate.binding == write.binding)
            binding = &candidate;
    if (!binding)
        return {false, "RHI-TEXTURE-CELL-DESCRIPTOR-BINDING"};
    if (const auto* id = OriginalTextureCellDescriptorContract::validateBinding(
            *binding, write, request.contractVersion))
        return {false, id};
    if (write.resource != source->resource()
        || source->originalObject()->desc().usage
            != (write.type == DescriptorType::StorageTexture ? TextureUsage::Storage
                                                             : TextureUsage::Sampled))
        return {false, "RHI-TEXTURE-CELL-DESCRIPTOR-WRITE"};
    for (const auto registration : {originalResourceRegistration(),
             source->originalObject()->originalResourceRegistration(),
             source->originalParentLease()->originalObject()->originalResourceRegistration()})
        if (const auto* id = device.validateOriginalResourceRegistration(registration))
            return {false, id};
    const auto decision =
        OriginalTextureCellDescriptorContract::lowering(device.backend(), request.contractVersion);
    if (!decision.publicationAvailable || decision.diagnostic)
        return {false, decision.diagnostic};
    auto result = writeOriginalTextureCellImpl(write, source, identity, request);
    if (result.success)
        commitContentWrite();
    return result;
}

ValidationResult DescriptorSet::writeOriginalCompletedTexture(const GpuDevice& device,
    const DescriptorBindingWrite& write,
    const std::shared_ptr<const OriginalCommandTextureViewSource>& source,
    const GpuTexture::ContentExpectation& content,
    const OriginalCompletedTextureDescriptorRequest& request)
{
    if (!isCurrentAllocation())
        return {false, "RHI-DESCRIPTOR-ALLOCATION-STALE"};
    if (const auto* id = contentWriteDiagnostic())
        return {false, id};
    if (const auto* id = ordinaryWriteAdmissionDiagnostic())
        return {false, id};
    if (const auto* id = OriginalCompletedTextureDescriptorContract::validateIntent(request))
        return {false, id};
    if (const auto* id = OriginalCompletedTextureDescriptorContract::validateSource(
            source, content, request.contractVersion))
        return {false, id};
    if (const auto* id = validateCompletedTextureWrite(
            device, originalResourceRegistration(), write, *source, request))
        return {false, id};
    auto result = writeOriginalCompletedTextureImpl(write, source, content, request);
    if (result.success)
        commitContentWrite();
    return result;
}

ValidationResult DescriptorSet::writeOriginalCompletedTexture(const GpuDevice& device,
    const DescriptorBindingWrite& write,
    const std::shared_ptr<const OriginalCompletedDepthTextureSource>& content,
    const OriginalCompletedTextureDescriptorRequest& request)
{
    if (!isCurrentAllocation())
        return {false, "RHI-DESCRIPTOR-ALLOCATION-STALE"};
    if (const auto* id = contentWriteDiagnostic())
        return {false, id};
    if (const auto* id = ordinaryWriteAdmissionDiagnostic())
        return {false, id};
    if (const auto* id = OriginalCompletedTextureDescriptorContract::validateIntent(request))
        return {false, id};
    if (const auto* id = OriginalCompletedTextureDescriptorContract::validateSource(
            content, request.contractVersion))
        return {false, id};
    const auto& source = content->originalViewSource();
    if (const auto* id = validateCompletedTextureWrite(
            device, originalResourceRegistration(), write, *source, request))
        return {false, id};
    auto result = writeOriginalCompletedTextureImpl(write, content);
    if (result.success)
        commitContentWrite();
    return result;
}

ValidationResult DescriptorSet::writeOriginalBufferRange(GpuDevice& device,
    const DescriptorBindingWrite& write,
    const std::shared_ptr<const OriginalCommandBufferLease>& source,
    std::uint64_t minimumBytes,
    const OriginalBufferRangeDescriptorRequest& request)
{
    if (!isCurrentAllocation())
        return {false, "RHI-DESCRIPTOR-ALLOCATION-STALE"};
    if (const auto* id = contentWriteDiagnostic())
        return {false, id};
    if (const auto* id = ordinaryWriteAdmissionDiagnostic())
        return {false, id};
    if (const auto* id = OriginalBufferRangeDescriptorContract::validateIntent(request))
        return {false, id};
    const auto decision = OriginalBufferRangeDescriptorContract::lowering(device.backend());
    if (!decision.publicationAvailable || decision.diagnostic)
        return {false, decision.diagnostic};
    if (const auto* id = device.validateOriginalResourceRegistration(*this))
        return {false, id};
    if (const auto* id = OriginalBufferRangeDescriptorContract::validateSource(
            device, write, source, minimumBytes))
        return {false, id};
    const auto* binding = findDescriptorSetBinding(layout(), write.binding);
    if (!binding || binding->dynamicOffset || binding->type != write.type
        || write.arrayElement >= binding->arrayCount)
        return {false, "RHI-BUFFER-RANGE-DESCRIPTOR-BINDING"};
    auto result = writeOriginalBufferRangeImpl(write, source);
    if (result.success)
        commitContentWrite();
    return result;
}

} // namespace arp::rhi
