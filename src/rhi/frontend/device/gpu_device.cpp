#include "rhi/gpu_device.h"

#include "core/math/unsigned_range.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/command/compute_dispatch_validation_preparation.h"
#include "rhi/frontend/descriptor/descriptor_buffer_declaration_validation.h"
#include "rhi/frontend/descriptor/descriptor_buffer_write_validation.h"
#include "rhi/frontend/descriptor/descriptor_general_write_validation.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/frontend/device/device_validation.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/memory/allocation_lifetime.h"
#include "rhi/frontend/memory/memory_allocator_backing.h"
#include "rhi/frontend/memory/memory_physical_budget_ledger.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/frontend/pipeline/pipeline_creation_validation.h"
#include "rhi/frontend/pipeline/pipeline_definition_identity.h"
#include "rhi/frontend/pipeline/pipeline_graphics_input.h"
#include "rhi/frontend/pipeline/pipeline_shader_interface_validation.h"
#include "rhi/frontend/pipeline/pipeline_single_entry_input.h"
#include "rhi/frontend/pipeline/pipeline_state_copy.h"
#include "rhi/frontend/query/query_creation.h"
#include "rhi/frontend/resource/resource_device_lifetime.h"
#include "rhi/frontend/resource/resource_device_validation.h"
#include "rhi/frontend/resource/resource_loss_validation.h"
#include "rhi/frontend/resource/resource_registration_runtime.h"
#include "rhi/frontend/submission/original_submitted_buffer_read_pins.h"
#include "rhi/frontend/transfer/transfer_index_buffer_upload.h"
#include "rhi/semantics/buffer_upload_recording.h"
#include "rhi/semantics/device_construction_lowering.h"
#include "rhi/semantics/index_buffer_upload.h"
#include "rhi/semantics/owned_graphics_command_batch.h"
#include "rhi/semantics/owned_transfer_command_batch.h"

#include <new>
#include <stdexcept>

namespace arp::rhi {

template <class Object, class Factory>
Result<core::UniquePtr<Object>> GpuDevice::createOrdinaryObject(
    Factory&& factory, DiagnosticOperation operation)
{
    using Output = Result<core::UniquePtr<Object>>;
    const auto reject = [&](Status status) {
        return Output::failure(preparationStatus(std::move(status), operation));
    };
    if (const auto current = availability(); !current.active())
        return reject(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}}));
    try {
        auto result = factory();
        if (!result)
            return reject(result.status());
        if (!result.value())
            throw core::DiagnosticError("RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED");
        if (const auto current = availability(); !current.active())
            return reject(Status::failure(current.diagnosticId,
                {{DiagnosticContextField::DeviceGeneration, current.generation}}));
        return result;
    } catch (const std::bad_alloc&) {
        return reject(Status::failure("RHI-OBJECT-CREATION-CPU-ALLOCATION"));
    }
}

template <class Resource, class Factory>
Result<core::UniquePtr<Resource>> GpuDevice::createOrdinaryResource(
    Factory&& factory, const GpuTexture* parent)
{
    using CreationResult = Result<core::UniquePtr<Resource>>;
    const auto reject = [&](Status status) -> CreationResult {
        return CreationResult::failure(
            preparationStatus(std::move(status), DiagnosticOperation::ResourceCreation));
    };
    if (const auto current = availability(); !current.active())
        return reject(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}}));
    try {
        auto candidate = factory();
        if (!candidate)
            return reject(candidate.status());
        if (const auto current = availability(); !current.active())
            return reject(Status::failure(current.diagnosticId,
                {{DiagnosticContextField::DeviceGeneration, current.generation}}));
        if constexpr (std::is_same_v<Resource, GpuBufferView>) {
            // Buffer views have no original registration profile. A Result
            // facade must not silently grant them texture-view authority.
            if (!candidate.value())
                return reject(Status::failure("RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING"));
            return candidate;
        } else {
            auto published =
                completeOriginalResourceCreation(std::move(candidate).takeValue(), parent);
            if (!published)
                return reject(published.status());
            return published;
        }
    } catch (const std::bad_alloc&) {
        return reject(Status::failure("RHI-ORIGINAL-REGISTRATION-ALLOCATION"));
    }
}

template <class T>
inline Result<OriginalAllocationAccountingRegistration>
GpuDevice::registerOriginalAllocationAccountingImpl(
    const T& resource, const OriginalAllocationAccountingDomain& domain) const noexcept
{
    using RegistrationResult = Result<OriginalAllocationAccountingRegistration>;
    static_assert(std::is_same_v<T, GpuBuffer> || std::is_same_v<T, GpuTexture>
        || std::is_same_v<T, GpuMemoryHeap>);
    const auto reject = [&](const char* id) noexcept {
        return RegistrationResult::failure(Status::failure(id,
            {{DiagnosticContextField::DeviceGeneration, availability().generation},
                {DiagnosticContextField::ResourceIdentity, resource.id().value}}));
    };
    if (const auto* id = validateOriginalDeviceLifetime(domain.device_))
        return reject(id);
    if (!domain.identity_)
        return reject("RHI-ALLOCATION-ACCOUNTING-DOMAIN-CONSUMED");
    if (const auto* id = validateOriginalResourceRegistration(resource))
        return reject(id);
    if (const auto current = availability(); !current.active())
        return reject(current.diagnosticId);
    if (!resource.originalAllocationLifetime_)
        return reject("RG-POOL-ALLOCATION-OWNER-UNAVAILABLE");
    if (resource.originalAllocationLifetime_->poolCharge_)
        return reject("RG-POOL-ALLOCATION-ALREADY-BOUND");
    return RegistrationResult::success(OriginalAllocationAccountingRegistration(
        resource.originalResourceRegistration(), domain.identity_));
}

template <class T>
inline Status GpuDevice::bindOriginalPoolAllocationReceiptImpl(
    T& resource, std::shared_ptr<const OriginalPoolAllocationReceipt> receipt) const noexcept
{
    static_assert(std::is_same_v<T, GpuBuffer> || std::is_same_v<T, GpuTexture>
        || std::is_same_v<T, GpuMemoryHeap>);
    const auto reject = [&](const char* id) noexcept {
        return Status::failure(id,
            {{DiagnosticContextField::DeviceGeneration, availability().generation},
                {DiagnosticContextField::ResourceIdentity, resource.id().value}});
    };
    if (const auto* id = validateOriginalResourceRegistration(resource))
        return reject(id);
    if (const auto current = availability(); !current.active())
        return reject(current.diagnosticId);
    if (!receipt)
        return reject("RG-POOL-ALLOCATION-RECEIPT-EMPTY");
    if (!receipt->domainIdentity_)
        return reject("RHI-ALLOCATION-ACCOUNTING-REGISTRATION-CONSUMED");
    if (const auto* id = validateOriginalResourceRegistration(receipt->registration_))
        return reject(id);
    const auto original = resource.originalResourceRegistration();
    if (receipt->registration_.generation() != original.generation()
        || !receipt->registration_.matchesIdentity(
            &resource, resource.id().value, OriginalRegisteredResourceTraits<T>::kind))
        return reject("RG-POOL-ALLOCATION-RECEIPT-RESOURCE");
    auto* lifetime = resource.originalAllocationLifetime_;
    if (!lifetime)
        return reject("RG-POOL-ALLOCATION-OWNER-UNAVAILABLE");
    if (lifetime->poolCharge_)
        return reject("RG-POOL-ALLOCATION-ALREADY-BOUND");
    if (!receipt->sharedOwnerMatches(receipt))
        return reject("RHI-ALLOCATION-ACCOUNTING-RECEIPT-OWNER");
    lifetime->poolCharge_ = std::move(receipt);
    return Status::success();
}

template <class T>
inline Result<const OriginalPoolAllocationReceipt*> GpuDevice::originalPoolAllocationReceiptImpl(
    const T& resource) const noexcept
{
    using ReceiptResult = Result<const OriginalPoolAllocationReceipt*>;
    static_assert(std::is_same_v<T, GpuBuffer> || std::is_same_v<T, GpuTexture>
        || std::is_same_v<T, GpuMemoryHeap>);
    const auto reject = [&](const char* id) noexcept {
        return ReceiptResult::failure(Status::failure(id,
            {{DiagnosticContextField::DeviceGeneration, availability().generation},
                {DiagnosticContextField::ResourceIdentity, resource.id().value}}));
    };
    if (const auto* id = validateOriginalResourceRegistration(resource))
        return reject(id);
    if (const auto current = availability(); !current.active())
        return reject(current.diagnosticId);
    const auto* lifetime = resource.originalAllocationLifetime_;
    if (!lifetime || !lifetime->poolCharge_)
        return reject("RG-POOL-ALLOCATION-RECEIPT-MISSING");
    return ReceiptResult::success(lifetime->poolCharge_.get());
}

template <class Bind>
inline Status GpuDevice::prepareOriginalLossBinding(
    std::shared_ptr<core::CpuMemoryQuota> quota, Bind&& bind)
{
    if (!runtime_->lifetime_)
        return Status::failure("RHI-ORIGINAL-DEVICE-LOSS-DOMAIN-UNPREPARED");
    if (const auto* id = runtime_->lifetime_->validate())
        return Status::failure(id);
    if (runtime_->lossBinding_)
        return Status::failure("RHI-ORIGINAL-DEVICE-LOSS-ALREADY-PREPARED");
    if (runtime_->registry_)
        return Status::failure("RHI-ORIGINAL-DEVICE-LOSS-REGISTRY-ALREADY-PREPARED");
    if (core::SharedOwnerProjection::sameControlBlock(quota, runtime_->lifetime_->quota_))
        return Status::failure("RHI-ORIGINAL-DEVICE-LOSS-QUOTA-DOMAIN");
    if (const auto current = availability(); !current.active())
        return Status::failure(current.diagnosticId);
    auto result = bind(OriginalDeviceNativeLossReceiver(runtime_->lifetime_), std::move(quota));
    if (!result)
        return result.status();
    auto binding = std::move(result).takeValue();
    if (!binding)
        return Status::failure("RHI-ORIGINAL-DEVICE-LOSS-PAYLOAD-MISSING");
    if (!binding->hasQuotaBoundSharedOwner(binding)) {
        binding->detach();
        return Status::failure("RHI-ORIGINAL-DEVICE-LOSS-PAYLOAD-OWNER");
    }
    if (const auto* id = binding->diagnostic()) {
        // Teardown can invalidate or replace the payload diagnostic.
        const auto failure = Status::failure(id);
        binding->detach();
        return failure;
    }
    runtime_->lossBinding_ = std::move(binding);
    return Status::success();
}

template <class Pipeline>
inline const char* GpuDevice::validateOriginalTypedNativeLossGroupInputs(
    const DescriptorSet& object,
    const std::shared_ptr<Pipeline>& pipeline,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas,
    const OriginalTypedNativeLossJoinRequest* synchronousJoin) const noexcept
{
    if (synchronousJoin) {
        if (!runtime_->registry_)
            return "RHI-ORIGINAL-REGISTRATION-UNPREPARED";
        if (synchronousJoin->contractVersion != 4u)
            return "RHI-ORIGINAL-TYPED-LOSS-SYNC-GROUP-VERSION";
        if (const auto* id = OriginalTypedNativeLossJoinContract::validate(
                *synchronousJoin, runtime_->registry_->budget_))
            return id;
        if (const auto* id = originalNativeLossObservationDiagnostic())
            return id;
        const OriginalDeviceNativeLossObservation loss(
            runtime_->lifetime_, originalDeviceLifetimeTicket(), runtime_->lossBinding_);
        if (const auto* failure = validateOriginalTypedNativeLossJoin(loss, *synchronousJoin))
            return failure;
        if (const auto* failure = validateOriginalResourceRegistration(object))
            return failure;
        if (!pipeline || !pipeline->sharedOwnerMatches(pipeline)
            || !pipeline->originalAcceptedSharedQuotaBound())
            return "RHI-ORIGINAL-FINITE-WRITE-PIPELINE";
        if (const auto* failure = validateOriginalResourceRegistration(*pipeline))
            return failure;
        const auto& arena = object.originalArenaOwner_;
        if (!arena || !arena->sharedOwnerMatches(arena))
            return "RHI-ORIGINAL-GENERAL-WRITE-ARENA";
        if (const auto* failure = validateOriginalResourceRegistration(*arena))
            return failure;
        if (!object.originalResourceRegistration().matchesParent(
                arena->originalResourceRegistration()))
            return "RHI-ORIGINAL-GENERAL-WRITE-ARENA-PARENT";
        for (std::size_t i = 0u; i < quotas.size(); ++i) {
            const auto& quota = quotas[i];
            if (!quota || loss.overlapsMetadataOwner(quota))
                return "RHI-ORIGINAL-TYPED-LOSS-SYNC-GROUP-QUOTA";
            if (const auto* failure =
                    object.originalResourceRegistration().independentCpuQuotaDiagnostic(quota))
                return failure;
            if (const auto* failure =
                    arena->originalResourceRegistration().independentCpuQuotaDiagnostic(quota))
                return failure;
            if (const auto* failure = pipeline->independentAcceptedCpuQuotaDiagnostic(quota))
                return failure;
            for (std::size_t j = 0u; j < i; ++j)
                if (core::SharedOwnerProjection::overlapsOwner(quota, quotas[j]))
                    return "RHI-ORIGINAL-TYPED-LOSS-SYNC-GROUP-QUOTA";
        }
        return nullptr;
    }
    if (runtime_->registry_->budget_.contractVersion == 8u)
        return "RHI-ORIGINAL-TABLE-GROUP-PUBLICATION-MISSING";
    if (runtime_->registry_->budget_.contractVersion
        != OriginalTypedNativeLossJoinContract::registrationVersion)
        return nullptr;
    if (!pipeline)
        return "RHI-ORIGINAL-FINITE-WRITE-PIPELINE";
    if (const auto* id = validateOriginalResourceRegistration(*pipeline))
        return id;
    for (const auto& quota : quotas)
        if (const auto* id =
                object.originalResourceRegistration().independentCpuQuotaDiagnostic(quota))
            return id;
    return nullptr;
}

template <class T>
inline const char* GpuDevice::validateOriginalResourceRegistrationImpl(
    const T& resource) const noexcept
{
    if constexpr (std::is_base_of_v<GpuMemoryHeap, T>) {
        return validateOriginalResourceRegistration(static_cast<const GpuMemoryHeap&>(resource));
    } else if constexpr (std::is_base_of_v<QueryPool, T>) {
        const auto& object = static_cast<const QueryPool&>(resource);
        const auto ticket = object.originalResourceRegistration();
        if (const auto* id = validateOriginalResourceRegistration(ticket))
            return id;
        if (!ticket.matchesObjectIdentity(&object, OriginalRegisteredResourceKind::QueryPool))
            return "RHI-ORIGINAL-REGISTRATION-RESOURCE-MISMATCH";
        const auto owner = object.originalFactoryOwner_.lock();
        if (!object.matchesOriginalFactoryOwner(owner) || !object.originalOwnerQuota_)
            return "RHI-ORIGINAL-QUERY-REGISTRATION-SHARED-OWNER";
        if (const auto* id = OriginalResourceRegistrationContract::queryLowering(
                backend(), runtime_->registry_->budget_.queries)
                .diagnostic)
            return id;
        return validateOriginalQueryPoolCandidate(owner);
    } else if constexpr (std::is_base_of_v<OriginalRegisteredObject, T>) {
        const auto& object = [&]() -> const auto& {
            if constexpr (std::is_base_of_v<DescriptorObject, T>
                || std::is_base_of_v<DescriptorArena, T>)
                return static_cast<const typename OriginalRegisteredDescriptorTraits<T>::Base&>(
                    resource);
            else
                return static_cast<const typename OriginalRegisteredPipelineTraits<T>::Base&>(
                    resource);
        }();
        const auto ticket = object.originalResourceRegistration();
        if (const auto* id = validateOriginalResourceRegistration(ticket))
            return id;
        if (!ticket.matchesObjectIdentity(&object, object.originalRegisteredKind()))
            return "RHI-ORIGINAL-REGISTRATION-RESOURCE-MISMATCH";
        if constexpr (std::is_base_of_v<ComputePipeline, T> || std::is_base_of_v<RenderPipeline, T>)
            if (runtime_->registry_->budget_.contractVersion == 8u) {
                if (const auto* id = object.originalFullDefinitionDiagnostic())
                    return id;
                if constexpr (std::is_base_of_v<ComputePipeline, T>) {
                    if (const auto* id = object.originalArtifactComputeDiagnostic())
                        return id;
                    if (!PipelineDefinitionIdentity::matches(
                            *object.originalComputePipelineDefinition(),
                            object.originalComputeCreation()->definition()))
                        return "RHI-ORIGINAL-TABLE-REGISTRATION-DEFINITION";
                } else {
                    if (const auto* id = object.originalArtifactGraphicsDiagnostic())
                        return id;
                    if (!PipelineDefinitionIdentity::matches(
                            *object.originalRenderPipelineDefinition(),
                            object.originalGraphicsCreation()->definition()))
                        return "RHI-ORIGINAL-TABLE-REGISTRATION-DEFINITION";
                }
            }
        if constexpr (std::is_base_of_v<ComputePipeline, T> || std::is_base_of_v<RenderPipeline, T>)
            if (OriginalResourceRegistrationContract::observesNativeLoss(
                    runtime_->registry_->budget_.contractVersion))
                return validateOriginalNativeLossPipeline(object);
        return nullptr;
    } else {
        using Traits = OriginalRegisteredResourceTraits<T>;
        const auto& object = static_cast<const typename Traits::Base&>(resource);
        const auto ticket = object.originalResourceRegistration();
        if (const auto* id = validateOriginalResourceRegistration(ticket))
            return id;
        return ticket.matchesIdentity(&object, object.id().value, Traits::kind)
            ? nullptr
            : "RHI-ORIGINAL-REGISTRATION-RESOURCE-MISMATCH";
    }
}

template <class Pipeline>
inline const char* GpuDevice::diagnoseOriginalRuntimeLengthIntervalImpl(
    const OriginalDescriptorBufferIntervalRequest& request,
    const std::shared_ptr<Pipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalDescriptorBufferIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeProfileBufferIntervalImpl<false>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output, true);
}

template <class Pipeline>
inline const char* GpuDevice::diagnoseOriginalRuntimeProfileBufferIntervalImpl(
    const OriginalDescriptorBufferIntervalRequest& request,
    const std::shared_ptr<Pipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalDescriptorBufferIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeProfileBufferIntervalImpl<false>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output, false);
}

template <class Pipeline>
inline const char* GpuDevice::diagnoseOriginalTargetMemoryBufferIntervalImpl(
    const OriginalTargetMemoryIntervalRequest& request,
    const std::shared_ptr<Pipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalTargetMemoryIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeProfileBufferIntervalImpl<true>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output, false);
}

template <bool targetMemory, class Request, class Pipeline, class Observation>
inline const char* GpuDevice::diagnoseOriginalRuntimeProfileBufferIntervalImpl(
    const Request& request,
    const std::shared_ptr<Pipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    Observation& output,
    bool requireOperation) const noexcept
{
    using P = std::remove_const_t<Pipeline>;
    static_assert(std::is_same_v<P, ComputePipeline> || std::is_same_v<P, RenderPipeline>);
    using Contract = OriginalDescriptorBufferBindingContract;
    output = {};
    if constexpr (targetMemory) {
        if (const auto* id = OriginalTargetMemoryIntervalContract::validateIntent(request))
            return id;
        const auto decision = OriginalTargetMemoryIntervalContract::lowering(backend());
        if (!decision.diagnosticAvailable)
            return decision.diagnostic;
    } else {
        if (const auto* id = Contract::validateIntervalDiagnosticRequest(request))
            return id;
        const auto decision = Contract::intervalDiagnosticLowering(backend());
        if (!decision.captureAvailable)
            return decision.diagnostic;
    }
    if (!pipeline || !pipeline->sharedOwnerMatches(pipeline)
        || !pipeline->originalAcceptedSharedQuotaBound())
        return "RHI-ORIGINAL-RUNTIME-INTERVAL-PIPELINE-OWNER";
    if (const auto* id = validateOriginalResourceRegistration(*pipeline))
        return id;
    if (const auto* id = OriginalCommandBufferLease::validateOriginal(buffer))
        return id;
    if (const auto* id = validateOriginalResourceRegistration(*buffer->originalObject()))
        return id;
    const auto input = [&] {
        if constexpr (std::is_same_v<P, ComputePipeline>)
            return pipeline->originalComputeCreation()
                ? pipeline->originalComputeCreation()->originalInput()
                : std::shared_ptr<const OriginalSingleEntryPipelineInput>{};
        else
            return pipeline->originalGraphicsCreation()
                ? pipeline->originalGraphicsCreation()->originalInput()
                : std::shared_ptr<const OriginalGraphicsPipelineInput>{};
    }();
    if constexpr (std::is_same_v<P, ComputePipeline>) {
        if (const auto* id = pipeline->originalArtifactComputeDiagnostic())
            return id;
    } else if (const auto* id = pipeline->originalArtifactGraphicsDiagnostic())
        return id;
    using Input = std::remove_const_t<typename decltype(input)::element_type>;
    if (const auto* id = Input::packageDiagnostic(input, *pipeline->originalPackageOwner()))
        return id;
    const auto* slot = findDescriptorSetSlot(pipeline->originalLayoutOwner()->desc(), set);
    const auto* layout = slot
        ? findDescriptorSetLayout(pipeline->originalLayoutOwner()->desc(), slot->layoutName)
        : nullptr;
    const auto* selected = layout ? findDescriptorSetBinding(*layout, binding) : nullptr;
    if (!selected || selected->arrayCount != 1u || selected->tableBacked
        || selected->stages == ShaderStage::None)
        return "RHI-ORIGINAL-RUNTIME-INTERVAL-BINDING";
    if (dynamicOffset && !selected->dynamicOffset)
        return "RHI-ORIGINAL-RUNTIME-INTERVAL-DYNAMIC-BINDING";
    const auto type = selected->type;
    if constexpr (targetMemory)
        if (const auto* id =
                OriginalTargetMemoryIntervalContract::validateType(type, request.contractVersion))
            return id;
    const auto usage = type == DescriptorType::UniformBuffer ? ResourceUsage::UniformBuffer
                                                             : ResourceUsage::StorageBuffer;
    if ((buffer->layout().usage & usage) != usage)
        return "RHI-ORIGINAL-TYPED-DESCRIPTOR-RESOURCE-USAGE";
    OriginalRuntimeLengthIntervalContract::Facts facts;
    if constexpr (targetMemory) {
        if (const auto* id = OriginalTargetBufferDeclarationContract::diagnose(
                input->artifact(), set, binding, type, facts))
            return id;
    } else {
        const auto* factsId = requireOperation
            ? OriginalRuntimeLengthIntervalContract::diagnose(
                  input->artifact(), set, binding, type, facts)
            : OriginalRuntimeLengthIntervalContract::diagnoseBinding(
                  input->artifact(), set, binding, type, facts);
        if (factsId)
            return factsId;
    }
    if (!descriptorSetStageCoverage(selected->stages, static_cast<ShaderStage>(facts.stageMask)))
        return "RHI-ORIGINAL-RUNTIME-INTERVAL-STAGE-COVERAGE";
    Observation observed;
    if (const auto* id = Contract::validateFiniteInterval(type,
            range,
            buffer->layout().sizeBytes,
            dynamicOffset,
            facts.target.minimumBindingBytes,
            pipeline->originalDescriptorBufferLimits_,
            observed.range))
        return id;
    if constexpr (!targetMemory)
        if (facts.target.hasRuntimeArray)
            if (const auto* id = facts.target.runtimeArrayLength(
                    observed.range.sizeBytes, observed.runtimeLength))
                return id;
    observed.minimumBindingBytes = facts.target.minimumBindingBytes;
    observed.runtimeStrideBytes = facts.target.runtimeArrayStrideBytes;
    observed.group = facts.target.group;
    observed.binding = facts.target.binding;
    observed.stageMask = facts.stageMask;
    output = observed;
    return nullptr;
}

template <class Pipeline, class Request>
inline const char* GpuDevice::diagnoseOriginalFiniteDescriptorSourceImpl(const Request& request,
    const DescriptorSet& object,
    const std::shared_ptr<Pipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    constexpr bool targetMemory =
        std::is_same_v<Request, OriginalFiniteTargetMemorySourceDiagnosticRequest>;
    using Contract = std::conditional_t<targetMemory,
        OriginalFiniteTargetMemoryWriteContract,
        OriginalFiniteDescriptorWriteContract>;
    using P = std::remove_const_t<Pipeline>;
    static_assert(std::is_same_v<P, ComputePipeline> || std::is_same_v<P, RenderPipeline>);
    if (const auto* id = request.diagnostic())
        return id;
    if (const auto* id = Contract::sourceDiagnosticDecision(backend()).diagnostic)
        return id;
    if (!quota || quota->limitBytes() != request.sourceCpuBytes)
        return "RHI-ORIGINAL-FINITE-SOURCE-QUOTA";
    if (const auto* id = validateOriginalResourceRegistration(object))
        return id;
    if (runtime_->registry_->budget_.contractVersion
            == OriginalTypedNativeLossJoinContract::registrationVersion
        && !OriginalTypedNativeLossJoinContract::lowering(backend()).scopedGroupJoinAvailable)
        return OriginalTypedNativeLossJoinContract::groupDiagnostic();
    const std::shared_ptr<const P> original = pipeline;
    if constexpr (targetMemory)
        return object.diagnoseOriginalFiniteTargetMemorySource(
            request, original, set, writes, count, quota);
    else
        return object.diagnoseOriginalFiniteSource(request, original, set, writes, count, quota);
}

template <class Pipeline, class Request>
inline const char* GpuDevice::beginOriginalFiniteDescriptorWriteImpl(DescriptorSet& object,
    const std::shared_ptr<Pipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const Request& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    constexpr bool targetMemory = std::is_same_v<Request, OriginalFiniteTargetMemoryWriteRequest>;
    using Contract = std::conditional_t<targetMemory,
        OriginalFiniteTargetMemoryWriteContract,
        OriginalFiniteDescriptorWriteContract>;
    static_assert(
        std::is_same_v<Pipeline, ComputePipeline> || std::is_same_v<Pipeline, RenderPipeline>);
    if (const auto* id = Contract::validate(request))
        return id;
    if (semantics::DescriptorLowering::requiresLegacyWriteDecision(backend()))
        return Contract::decide(backend()).diagnostic;
    if (!count || count > request.maxBindings || !writes)
        return "RHI-ORIGINAL-FINITE-WRITE-BINDING-COUNT";
    if (const auto* id = validateOriginalResourceRegistration(object))
        return id;
    if (runtime_->registry_->budget_.contractVersion
            == OriginalTypedNativeLossJoinContract::registrationVersion
        && !OriginalTypedNativeLossJoinContract::lowering(backend()).scopedGroupJoinAvailable)
        return OriginalTypedNativeLossJoinContract::groupDiagnostic();
    if (const auto* id = validateOriginalTypedNativeLossGroupInputs(object, pipeline, quotas))
        return id;
    const auto& arena = object.originalArenaOwner_;
    if (!arena)
        return "RHI-ORIGINAL-FINITE-WRITE-ARENA";
    if (const auto* id = validateOriginalResourceRegistration(*arena))
        return id;
    if (!object.originalResourceRegistration().matchesParent(arena->originalResourceRegistration()))
        return "RHI-ORIGINAL-FINITE-WRITE-ARENA-PARENT";
    if constexpr (targetMemory)
        return object.beginOriginalFiniteTargetMemoryWrite(
            *this, arena, pipeline, set, writes, count, request, quotas);
    else
        return object.beginOriginalFiniteWrite(
            *this, arena, pipeline, set, writes, count, request, quotas);
}

template <class Pipeline>
inline const char* GpuDevice::diagnoseOriginalFiniteTargetMemoryDescriptorSourceImpl(
    const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<Pipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteDescriptorSource(
        request, object, pipeline, set, writes, count, quota);
}

template <class Pipeline>
inline const char* GpuDevice::beginOriginalFiniteTargetMemoryDescriptorWriteImpl(
    DescriptorSet& object,
    const std::shared_ptr<Pipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const OriginalFiniteTargetMemoryWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalFiniteDescriptorWrite(
        object, pipeline, set, writes, count, request, quotas);
}

template <class Pipeline>
inline const char* GpuDevice::beginOriginalWholeDescriptorWriteImpl(DescriptorSet& object,
    const std::shared_ptr<Pipeline>& pipeline,
    std::uint32_t set,
    const OriginalWholeDescriptorBufferWrite* writes,
    std::size_t count,
    const OriginalWholeDescriptorWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    static_assert(
        std::is_same_v<Pipeline, ComputePipeline> || std::is_same_v<Pipeline, RenderPipeline>);
    if (const auto* id = OriginalWholeDescriptorWriteContract::validate(request))
        return id;
    if (semantics::DescriptorLowering::requiresLegacyWriteDecision(backend()))
        return OriginalWholeDescriptorWriteContract::decide(backend()).diagnostic;
    if (!count || count > request.maxBindings || !writes)
        return "RHI-ORIGINAL-WHOLE-WRITE-BINDING-COUNT";
    if (const auto* id = validateOriginalResourceRegistration(object))
        return id;
    if (runtime_->registry_->budget_.contractVersion
            == OriginalTypedNativeLossJoinContract::registrationVersion
        && !OriginalTypedNativeLossJoinContract::lowering(backend()).scopedGroupJoinAvailable)
        return OriginalTypedNativeLossJoinContract::groupDiagnostic();
    if (const auto* id = validateOriginalTypedNativeLossGroupInputs(object, pipeline, quotas))
        return id;
    const auto& arena = object.originalArenaOwner_;
    if (!arena)
        return "RHI-ORIGINAL-WHOLE-WRITE-ARENA";
    if (const auto* id = validateOriginalResourceRegistration(*arena))
        return id;
    if (!object.originalResourceRegistration().matchesParent(arena->originalResourceRegistration()))
        return "RHI-ORIGINAL-WHOLE-WRITE-ARENA-PARENT";
    return object.beginOriginalWholeWrite(
        *this, arena, pipeline, set, writes, count, request, quotas);
}

template <class Pipeline>
inline const char* GpuDevice::beginOriginalGeneralDescriptorWriteImpl(DescriptorSet& object,
    const std::shared_ptr<Pipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandResourceSources>& sources,
    std::uint32_t set,
    const OriginalCommandDescriptorSetElement* elements,
    std::size_t count,
    const OriginalGeneralDescriptorWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    static_assert(
        std::is_same_v<Pipeline, ComputePipeline> || std::is_same_v<Pipeline, RenderPipeline>);
    if (const auto* id = OriginalGeneralDescriptorWriteContract::validate(request))
        return id;
    if (!request.sampledColor.empty()) {
        const auto decision = semantics::OriginalOrdinarySampledColorContract::lowering(
            backend(), request.sampledColor);
        if (!decision.nativeAvailable)
            return decision.diagnostic;
    }
    // An explicitly requested /4 join authenticates the original closure even
    // while a backend's complete-group publication payload remains unavailable.
    // Defaults keep their existing lowering and refusal order.
    const bool synchronousLossJoin = request.lossGroupJoinVersion || request.lossGroupJoinOptIn;
    if (semantics::DescriptorLowering::requiresSynchronousLossJoin(
            backend(), request.contractVersion, synchronousLossJoin))
        return "RHI-ORIGINAL-TYPED-LOSS-SYNC-GROUP-OPT-IN";
    if (synchronousLossJoin) {
        if ((request.contractVersion == 3u && !std::is_same_v<Pipeline, RenderPipeline>)
            || (request.contractVersion == 4u && !std::is_same_v<Pipeline, ComputePipeline>))
            return "RHI-ORIGINAL-TYPED-LOSS-SYNC-GROUP-PIPELINE-PROFILE";
        for (std::size_t i = 0u; i < quotas.size(); ++i)
            if (!quotas[i] || quotas[i]->limitBytes() != request.maxCpuBytes[i])
                return "RHI-ORIGINAL-GENERAL-WRITE-LOSS-QUOTA-LIMIT";
        const OriginalTypedNativeLossJoinRequest join{
            request.lossGroupJoinVersion, request.lossGroupJoinOptIn};
        if (const auto* id =
                validateOriginalTypedNativeLossGroupInputs(object, pipeline, quotas, &join))
            return id;
    }
    if (request.contractVersion == 3u) {
        if constexpr (!std::is_same_v<Pipeline, RenderPipeline>)
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-PIPELINE-PROFILE";
        const auto decision =
            OriginalGeneralDescriptorWriteContract::synchronousGraphicsLowering(backend());
        if (!decision.preparationAvailable)
            return decision.diagnostic;
    } else if (request.contractVersion == 4u) {
        if constexpr (!std::is_same_v<Pipeline, ComputePipeline>)
            return "RHI-SYNCHRONOUS-COMPUTE-WRITE-PIPELINE-PROFILE";
        const auto decision =
            OriginalGeneralDescriptorWriteContract::synchronousComputeLowering(backend());
        if (!decision.preparationAvailable)
            return decision.diagnostic;
    } else if (semantics::DescriptorLowering::requiresLegacyWriteDecision(backend()))
        return OriginalGeneralDescriptorWriteContract::decide(backend()).diagnostic;
    if (!count || count > request.maxBindings || !elements || !sources)
        return "RHI-ORIGINAL-GENERAL-WRITE-BINDING-COUNT";
    if (const auto* id = validateOriginalResourceRegistration(object))
        return id;
    if (!synchronousLossJoin
        && runtime_->registry_->budget_.contractVersion
            == OriginalTypedNativeLossJoinContract::registrationVersion
        && !OriginalTypedNativeLossJoinContract::lowering(backend()).scopedGroupJoinAvailable)
        return OriginalTypedNativeLossJoinContract::groupDiagnostic();
    if (!synchronousLossJoin)
        if (const auto* id = validateOriginalTypedNativeLossGroupInputs(object, pipeline, quotas))
            return id;
    const auto& arena = object.originalArenaOwner_;
    if (!arena)
        return "RHI-ORIGINAL-GENERAL-WRITE-ARENA";
    if (const auto* id = validateOriginalResourceRegistration(*arena))
        return id;
    if (!object.originalResourceRegistration().matchesParent(arena->originalResourceRegistration()))
        return "RHI-ORIGINAL-GENERAL-WRITE-ARENA-PARENT";
    return object.beginOriginalGeneralWrite(
        *this, arena, pipeline, sources, set, elements, count, request, quotas);
}

template <class T>
inline Result<core::UniquePtr<T>> GpuDevice::completeOriginalResourceCreationImpl(
    core::UniquePtr<T> resource, const GpuTexture* parent)
{
    using ResourceResult = Result<core::UniquePtr<T>>;
    using Kind = OriginalRegisteredResourceKind;
    using Traits = OriginalRegisteredResourceTraits<T>;
    using Base = typename Traits::Base;
    constexpr auto kind = Traits::kind;
    const char* diagnostic = nullptr;
    if (!resource) {
        diagnostic = "RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING";
        return ResourceResult::failure(diagnostic);
    }
    if constexpr (std::is_same_v<Base, GpuBuffer>)
        resource->gpuWriteSeal_->factoryDeviceGeneration_ = runtime_->generation();
    if (!runtime_->registry_) {
        return ResourceResult::success(std::move(resource));
    }
    if constexpr (std::is_same_v<Base, GpuSampler>) {
        // Legacy registry profiles do not silently register samplers.
        if (!runtime_->registry_->budget_.samplers.requested()) {
            return ResourceResult::success(std::move(resource));
        }
        const auto plan = OriginalResourceRegistrationContract::samplerLowering(
            backend(), runtime_->registry_->budget_.samplers);
        if (!plan.typedLifetimeIssuerAvailable) {
            diagnostic = plan.diagnostic;
            return ResourceResult::failure(diagnostic);
        }
        if (runtime_->lossBinding_) {
            using Loss = OriginalSamplerNativeLossJoinContract;
            const auto version = OriginalResourceRegistrationContract::joinsSamplerNativeLoss(
                                     runtime_->registry_->budget_)
                ? 3u
                : runtime_->registry_->budget_.contractVersion
                    == OriginalDescriptorNativeLossRegistrationContract::registrationVersion
                ? 2u
                : 1u;
            if ((diagnostic = Loss::validateRegistration(runtime_->registry_->budget_, version)))
                return ResourceResult::failure(diagnostic);
            const auto decision = Loss::lowering(backend(), version);
            if (!decision.nativeSourceAvailable) {
                diagnostic = decision.diagnostic;
                return ResourceResult::failure(diagnostic);
            }
            if ((diagnostic = originalNativeLossObservationDiagnostic()))
                return ResourceResult::failure(diagnostic);
            const OriginalDeviceNativeLossObservation observed(
                runtime_->lifetime_, originalDeviceLifetimeTicket(), runtime_->lossBinding_);
            if (version == 1u || version == 3u) {
                if ((diagnostic = validateOriginalTypedNativeLossJoin(
                         observed, {version == 3u ? 3u : 1u, true})))
                    return ResourceResult::failure(diagnostic);
            } else {
                // The independent descriptor/sampler request was consumed by
                // registration. Preserve that registry's exact weak subscription
                // and device domain; no accepted-pipeline join is inferred.
                if (!core::SharedOwnerProjection::sameOwner(
                        runtime_->registry_->loss_.lock(), observed.binding_)
                    || !core::SharedOwnerProjection::sameOwner(
                        runtime_->registry_->domain_, observed.domain_)) {
                    diagnostic = "RHI-ORIGINAL-SAMPLER-LOSS-REGISTRATION-SUBSCRIPTION";
                    return ResourceResult::failure(diagnostic);
                }
            }
        }
    }
    if ((diagnostic = runtime_->registry_->validate()))
        return ResourceResult::failure(diagnostic);
    auto& object = static_cast<Base&>(*resource);
    if (runtime_->lossBinding_ && (diagnostic = validateOriginalNativeLossResource(object)))
        return ResourceResult::failure(diagnostic);
    if (!object.id().isValid() || object.originalRegistration_.record_) {
        diagnostic = "RHI-ORIGINAL-REGISTRATION-CANDIDATE-IDENTITY";
        return ResourceResult::failure(diagnostic);
    }
    std::shared_ptr<OriginalResourceRegistration> parentRecord;
    if constexpr (std::is_same_v<Base, GpuTextureView>) {
        if (!parent) {
            diagnostic = "RHI-ORIGINAL-REGISTRATION-PARENT-MISSING";
            return ResourceResult::failure(diagnostic);
        }
        parentRecord = parent->originalRegistration_.record_;
        if (!parentRecord || parentRecord->registry_.get() != runtime_->registry_.get()
            || parentRecord->kind_ != Kind::Texture || parentRecord->object_ != parent
            || parentRecord->id_ != parent->id().value || object.textureId() != parent->id()) {
            diagnostic = "RHI-ORIGINAL-REGISTRATION-PARENT-FOREIGN";
            return ResourceResult::failure(diagnostic);
        }
        if ((diagnostic = parentRecord->validate()))
            return ResourceResult::failure(diagnostic);
    } else if (parent) {
        diagnostic = "RHI-ORIGINAL-REGISTRATION-PARENT-UNEXPECTED";
        return ResourceResult::failure(diagnostic);
    }
    try {
        auto reservation =
            reserveOriginalRegistrationRecord(kind, parentRecord, &object, object.id().value);
        if (!reservation) {
            return ResourceResult::failure(reservation.status());
        }
        auto record = std::move(reservation).takeValue();
        if ((diagnostic = record->validate()))
            return ResourceResult::failure(diagnostic);
        if ((diagnostic = bindOriginalStateDomain(object, originalDeviceLifetimeTicket())))
            return ResourceResult::failure(diagnostic);
        object.originalRegistration_.record_ = std::move(record);
        return ResourceResult::success(std::move(resource));
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-ORIGINAL-REGISTRATION-ALLOCATION";
        return ResourceResult::failure(diagnostic);
    }
}

template <class T>
inline Result<core::UniquePtr<T>> GpuDevice::publishOriginalDescriptorCandidate(
    core::UniquePtr<T> candidate, std::shared_ptr<OriginalResourceRegistration> record)
{
    using CandidateResult = Result<core::UniquePtr<T>>;
    if (!candidate)
        return CandidateResult::failure("RHI-ORIGINAL-DESCRIPTOR-FACTORY-FAILED");
    if (candidate->originalRegistration_.record_
        || candidate->originalRegisteredKind() != record->kind_)
        return CandidateResult::failure("RHI-ORIGINAL-REGISTRATION-CANDIDATE-IDENTITY");
    if (record->registry_->budget_.contractVersion
            == OriginalDescriptorNativeLossRegistrationContract::registrationVersion
        || record->registry_->budget_.contractVersion
            == OriginalTypedNativeLossJoinContract::synchronousRegistrationVersion) {
        if constexpr (std::is_same_v<T, DescriptorArena> || std::is_same_v<T, DescriptorSet>) {
            if (const auto* id = validateOriginalNativeLossDescriptor(*candidate))
                return CandidateResult::failure(id);
        } else {
            return CandidateResult::failure("RHI-ORIGINAL-DESCRIPTOR-LOSS-DOMAIN");
        }
    }
    record->object_ = candidate.get();
    if (const auto* id = record->validate())
        return CandidateResult::failure(id);
    candidate->originalRegistration_.record_ = std::move(record);
    return CandidateResult::success(std::move(candidate));
}

template <class T, class Factory, class Validate>
inline Result<core::UniquePtr<T>> GpuDevice::allocateOriginalDescriptor(
    const std::shared_ptr<DescriptorArena>& arena,
    OriginalRegisteredResourceKind kind,
    Factory&& factory,
    Validate&& validate)
{
    using CandidateResult = Result<core::UniquePtr<T>>;
    try {
        auto reservation = reserveOriginalDescriptorRegistration(kind, arena);
        if (!reservation)
            return CandidateResult::failure(reservation.status());
        auto record = std::move(reservation).takeValue();
        const auto current = availability();
        if (!current.active())
            return CandidateResult::failure(Status::failure(current.diagnosticId,
                {{DiagnosticContextField::DeviceGeneration, current.generation}}));
        auto creation = factory();
        if (!creation)
            return CandidateResult::failure(creation.status());
        auto candidate = std::move(creation).takeValue();
        if (candidate
            && (!candidate->allocation().success || candidate->originalArenaOwner_
                || !validate(*candidate)
                || !candidate->allocationEpochTicket().sameCurrentEpoch(record->allocationEpoch_)))
            return CandidateResult::failure("RHI-ORIGINAL-DESCRIPTOR-CANDIDATE-CONTRACT");
        if (candidate)
            candidate->originalArenaOwner_ = arena;
        return publishOriginalDescriptorCandidate(std::move(candidate), std::move(record));
    } catch (const std::bad_alloc&) {
        return CandidateResult::failure("RHI-ORIGINAL-REGISTRATION-ALLOCATION");
    }
}

template <class Pipeline,
    class Contract,
    bool TableExpansion,
    class Creation,
    class Budget,
    class Factory>
inline Result<core::UniquePtr<Pipeline>> GpuDevice::createOriginalAcceptedArtifactPipeline(
    const std::shared_ptr<const Creation>& creation,
    Budget budget,
    const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota,
    std::uint32_t minimumRegistryVersion,
    const char* registryId,
    const char* quotaId,
    const char* domainId,
    OriginalRegisteredResourceKind kind,
    Factory&& factory)
{
    using PipelineResult = Result<core::UniquePtr<Pipeline>>;
    const char* diagnostic = nullptr;
    if ((diagnostic = Contract::validateBudget(budget)))
        return PipelineResult::failure(diagnostic);
    if ((diagnostic = originalResourceRegistrationDiagnostic()))
        return PipelineResult::failure(diagnostic);
    if (runtime_->registry_->budget_.contractVersion < minimumRegistryVersion) {
        diagnostic = registryId;
        return PipelineResult::failure(diagnostic);
    }
    if (const auto current = availability(); !current.active())
        return PipelineResult::failure(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}}));
    if ((diagnostic = Creation::validateOriginal(creation)))
        return PipelineResult::failure(diagnostic);
    const bool expanded = bool(creation->originalInput()->tableExpansion());
    if (expanded != TableExpansion
        || (TableExpansion && runtime_->registry_->budget_.contractVersion != 8u)
        || (!TableExpansion && runtime_->registry_->budget_.contractVersion == 8u)) {
        diagnostic = "RHI-ORIGINAL-TABLE-FACTORY-PROFILE";
        return PipelineResult::failure(diagnostic);
    }
    const auto decision = [&] {
        if constexpr (std::is_same_v<Contract, OriginalAcceptedGraphicsPipelineFactoryContract>
            || std::is_same_v<Contract, OriginalAcceptedComputePipelineFactoryContract>)
            return Contract::lowering(backend(), true, budget.contractVersion);
        else
            return Contract::lowering(backend(), true);
    }();
    if (!decision.factoryEligible) {
        diagnostic = decision.diagnostic;
        return PipelineResult::failure(diagnostic);
    }
    if (!wrapperQuota || wrapperQuota->limitBytes() != budget.maxCpuWrapperBytes) {
        diagnostic = quotaId;
        return PipelineResult::failure(diagnostic);
    }
    const std::array domains{wrapperQuota,
        runtime_->registry_->quota_,
        runtime_->lifetime_->quota_,
        creation->originalMetadataQuota()};
    if (!core::SharedOwnerProjection::hasIndependentOwners(
            domains.size(), [&](std::size_t i) -> const auto& {
                return domains[i];
            })) {
        diagnostic = domainId;
        return PipelineResult::failure(diagnostic);
    }
    for (const auto& quota :
        std::array{wrapperQuota, runtime_->registry_->quota_, runtime_->lifetime_->quota_})
        if (creation->usesCpuQuotaDomain(quota)) {
            diagnostic = domainId;
            return PipelineResult::failure(diagnostic);
        }
    if (OriginalResourceRegistrationContract::observesNativeLoss(
            runtime_->registry_->budget_.contractVersion)) {
        const auto loss = runtime_->registry_->loss_.lock();
        if (!loss || runtime_->registry_->overlapsCpuQuota(wrapperQuota)
            || creation->usesCpuQuotaDomain(loss->originalMetadataQuota())) {
            diagnostic = "RHI-ORIGINAL-TYPED-LOSS-PIPELINE-QUOTA-DOMAIN";
            return PipelineResult::failure(diagnostic);
        }
    }
    core::CpuMemoryQuotaScope wrapper(wrapperQuota);
    auto candidate = [&] {
        if constexpr (std::is_same_v<Pipeline, RenderPipeline>)
            return createOriginalPipeline<Pipeline>(creation->definition(),
                creation->originalLayout(),
                kind,
                std::forward<Factory>(factory),
                {},
                creation);
        else
            return createOriginalPipeline<Pipeline>(creation->definition(),
                creation->originalLayout(),
                kind,
                std::forward<Factory>(factory),
                creation);
    }();
    if (candidate) {
        candidate.value()->originalWrapperQuota_ = wrapperQuota;
        candidate.value()->originalWrapperCpuBytes_ = budget.maxCpuWrapperBytes;
    }
    return candidate;
}

template <class Pipeline, class Desc, class Factory>
inline Result<core::UniquePtr<Pipeline>> GpuDevice::createOriginalPipeline(const Desc& desc,
    const std::shared_ptr<PipelineLayout>& layout,
    OriginalRegisteredResourceKind kind,
    Factory&& factory,
    std::shared_ptr<const OriginalComputePipelineCreation> creation,
    std::shared_ptr<const OriginalGraphicsPipelineCreation> graphicsCreation)
{
    using PipelineResult = Result<core::UniquePtr<Pipeline>>;
    const char* diagnostic = nullptr;
    try {
        if (runtime_->registry_ && runtime_->registry_->budget_.contractVersion >= 5u
            && kind == OriginalRegisteredResourceKind::ComputePipeline && !creation) {
            diagnostic = "RHI-ACCEPTED-COMPUTE-FACTORY-CREATION-MISSING";
            return PipelineResult::failure(diagnostic);
        }
        if (runtime_->registry_ && runtime_->registry_->budget_.contractVersion >= 6u
            && kind == OriginalRegisteredResourceKind::GraphicsPipeline && !graphicsCreation) {
            diagnostic = "RHI-ACCEPTED-GRAPHICS-FACTORY-CREATION-MISSING";
            return PipelineResult::failure(diagnostic);
        }
        auto reservation = reserveOriginalPipelineRegistration(kind, layout);
        if (!reservation)
            return PipelineResult::failure(reservation.status());
        auto record = std::move(reservation).takeValue();
        if (desc.layout != layout.get()) {
            diagnostic = "RHI-ORIGINAL-PIPELINE-LAYOUT-MISMATCH";
            return PipelineResult::failure(diagnostic);
        }
        if (!desc.shaderPackage) {
            diagnostic = "RHI-ORIGINAL-PIPELINE-PACKAGE-MISSING";
            return PipelineResult::failure(diagnostic);
        }
        if (runtime_->registry_->budget_.contractVersion >= 4u) {
            core::CpuMemoryQuotaScope scope(runtime_->registry_->quota_);
            using Contract = PipelineShaderDeclarationContract;
            if constexpr (std::is_same_v<Desc, RenderPipelineDesc>) {
                const bool fragment = !desc.fragmentShader.entryPoint.empty(),
                           tessellation = desc.topology == PrimitiveTopology::PatchList;
                const auto count = 1u + (fragment ? 1u : 0u) + (tessellation ? 2u : 0u);
                const auto entryAt = [&](std::size_t i) -> const ShaderEntrypoint& {
                    if (!i)
                        return desc.vertexShader;
                    if (fragment && i == 1u)
                        return desc.fragmentShader;
                    return i == 1u + (fragment ? 1u : 0u) ? desc.tessellationControlShader
                                                          : desc.tessellationEvaluationShader;
                };
                diagnostic = graphicsCreation && runtime_->registry_->budget_.contractVersion == 8u
                    ? Contract::validateTableExpansion({1u, true},
                          graphicsCreation->originalInput(),
                          layout->desc(),
                          *desc.shaderPackage,
                          count,
                          Contract::Kind::GraphicsPipeline,
                          entryAt)
                    : graphicsCreation
                    ? Contract::validateOriginal(graphicsCreation->originalInput(),
                          layout->desc(),
                          *desc.shaderPackage,
                          count,
                          Contract::Kind::GraphicsPipeline,
                          entryAt)
                    : Contract::validate(layout->desc(),
                          *desc.shaderPackage,
                          count,
                          Contract::Kind::GraphicsPipeline,
                          entryAt);
            } else {
                const auto entryAt = [&](std::size_t) -> const ShaderEntrypoint& {
                    return desc.computeShader;
                };
                diagnostic = creation && runtime_->registry_->budget_.contractVersion == 8u
                    ? Contract::validateTableExpansion({1u, true},
                          creation->originalInput(),
                          layout->desc(),
                          *desc.shaderPackage,
                          1u,
                          Contract::Kind::ComputePipeline,
                          entryAt)
                    : creation ? Contract::validateOriginal(creation->originalInput(),
                                     layout->desc(),
                                     *desc.shaderPackage,
                                     1u,
                                     Contract::Kind::ComputePipeline,
                                     entryAt)
                               : Contract::validate(layout->desc(),
                                     *desc.shaderPackage,
                                     1u,
                                     Contract::Kind::ComputePipeline,
                                     entryAt);
            }
            if (diagnostic)
                return PipelineResult::failure(diagnostic);
        }
        std::shared_ptr<const ShaderPackageDesc> package;
        std::shared_ptr<Desc> definition;
        {
            core::CpuMemoryQuotaScope scope(runtime_->registry_->quota_);
            package = core::makeShared<ShaderPackageDesc>(
                ShaderPackageStateCopy::copy(*desc.shaderPackage));
            if (runtime_->registry_->budget_.contractVersion >= 4u) {
                if constexpr (std::is_same_v<Desc, RenderPipelineDesc>)
                    definition = core::makeShared<Desc>(RenderPipelineStateCopy::copy(desc));
                else
                    definition = core::makeShared<Desc>(ComputePipelineStateCopy::copy(desc));
                definition->layout = layout.get();
                definition->shaderPackage = package.get();
            }
        }
        Desc frozen;
        if (!definition) {
            if constexpr (std::is_same_v<Desc, RenderPipelineDesc>)
                frozen = RenderPipelineStateCopy::copy(desc);
            else
                frozen = ComputePipelineStateCopy::copy(desc);
            frozen.shaderPackage = package.get();
        }
        if (const auto current = availability(); !current.active())
            return PipelineResult::failure(Status::failure(current.diagnosticId,
                {{DiagnosticContextField::DeviceGeneration, current.generation}}));
        auto candidateResult = factory(definition ? *definition : frozen);
        if (!candidateResult)
            return PipelineResult::failure(candidateResult.status());
        auto candidate = std::move(candidateResult).takeValue();
        if (!candidate)
            return PipelineResult::failure("RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
        if (candidate->originalRegistration_.record_ || candidate->originalLayoutOwner_
            || candidate->originalPackageOwner_ || candidate->originalRenderDefinition_
            || candidate->originalComputeDefinition_ || candidate->originalComputeCreation_
            || candidate->originalGraphicsCreation_) {
            diagnostic = "RHI-ORIGINAL-REGISTRATION-CANDIDATE-IDENTITY";
            return PipelineResult::failure(diagnostic);
        }
        if (candidate->layout() != layout.get() || !candidate->validationReport().success) {
            diagnostic = "RHI-ORIGINAL-PIPELINE-CANDIDATE-DEFINITION";
            return PipelineResult::failure(diagnostic);
        }
        if (creation && (diagnostic = candidate->acceptedWrapperSealDiagnostic(creation)))
            return PipelineResult::failure(diagnostic);
        if (graphicsCreation
            && (diagnostic = candidate->acceptedWrapperSealDiagnostic(graphicsCreation)))
            return PipelineResult::failure(diagnostic);
        if (OriginalResourceRegistrationContract::observesNativeLoss(
                runtime_->registry_->budget_.contractVersion)
            && (diagnostic = validateOriginalNativeLossPipeline(*candidate)))
            return PipelineResult::failure(diagnostic);
        record->object_ = candidate.get();
        if ((diagnostic = record->validate()))
            return PipelineResult::failure(diagnostic);
        candidate->originalLayoutOwner_ = layout;
        candidate->originalPackageOwner_ = std::move(package);
        if constexpr (std::is_same_v<Desc, RenderPipelineDesc>)
            candidate->originalRenderDefinition_ = std::move(definition);
        else
            candidate->originalComputeDefinition_ = std::move(definition);
        candidate->originalComputeCreation_ = std::move(creation);
        candidate->originalGraphicsCreation_ = std::move(graphicsCreation);
        candidate->originalRegistration_.record_ = std::move(record);
        return PipelineResult::success(std::move(candidate));
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-ORIGINAL-REGISTRATION-ALLOCATION";
        return PipelineResult::failure(diagnostic);
    }
}

template <class Control>
inline const char* GpuDevice::bindOriginalControlDomain(
    const Control* control, const OriginalDeviceLifetimeTicket& ticket) noexcept
{
    if (!control)
        return nullptr;
    if (!control->active())
        return "RHI-ORIGINAL-RESOURCE-STATE-DOMAIN-INACTIVE";
    if (control->pending())
        return "RHI-ORIGINAL-RESOURCE-STATE-DOMAIN-PENDING";
    return control->domain_.bind(ticket);
}

AllocatorBackingObservation GpuDevice::observeAllocatorBacking(std::uint32_t version) const
{
    return AllocatorBackingContract::unavailable(backend(), version);
}

GpuDevice::GpuDevice(std::shared_ptr<const DiagnosticSink> sink)
    : runtime_(core::makeUnique<DeviceRuntime>(std::move(sink)))
{}

std::shared_ptr<const DeviceDiagnosticChannel> GpuDevice::diagnosticLease() const noexcept
{
    return runtime_->diagnosticLease();
}

void GpuDevice::reportDiagnostic(const Status& status, DiagnosticOperation operation) const noexcept
{
    if (const auto& channel = runtime_->diagnosticLease())
        channel->report(status, operation);
}

Status GpuDevice::preparationStatus(Status status, DiagnosticOperation operation) const noexcept
{
    if (!status && !status.contextCount())
        status = Status::failure(status.diagnosticId(),
            {{DiagnosticContextField::DeviceGeneration, runtime_->generation()}});
    reportDiagnostic(status, operation);
    return status;
}

Status GpuDevice::preparationStatus(
    const char* diagnostic, DiagnosticOperation operation) const noexcept
{
    if (!diagnostic)
        return Status::success();
    auto status = Status::failure(
        diagnostic, {{DiagnosticContextField::DeviceGeneration, runtime_->generation()}});
    reportDiagnostic(status, operation);
    return status;
}

void GpuDevice::publishCapabilities(DeviceCapabilities capabilities)
{
    if (capabilities.backend != backend())
        throw core::DiagnosticError("RHI-DEVICE-CAPABILITIES-BACKEND-IDENTITY");
    runtime_->publish(std::move(capabilities));
}

const DeviceCapabilities& GpuDevice::capabilities() const noexcept
{
    return runtime_->capabilities();
}

DeviceAvailability GpuDevice::availability() const noexcept
{
    if (!runtime_->availability().active())
        return runtime_->availability();
    if (runtime_->lifetime_) {
        switch (runtime_->lifetime_->terminal_.load(std::memory_order_acquire)) {
        case OriginalDeviceLifetime::Terminal::NativeLost:
            runtime_->lose();
            break;
        case OriginalDeviceLifetime::Terminal::Retired:
        case OriginalDeviceLifetime::Terminal::Shutdown:
            runtime_->retire();
            break;
        case OriginalDeviceLifetime::Terminal::None:
            break;
        }
    }
    if (backendDeviceLost())
        runtime_->lose();
    return runtime_->availability();
}

Status GpuDevice::writeBuffer(
    GpuBuffer& buffer, const void* data, std::uint64_t sizeBytes, std::uint64_t offsetBytes)
{
    const auto current = availability();
    const auto reject = [&](const char* id) {
        auto status = Status::failure(id,
            {{DiagnosticContextField::DeviceGeneration, current.generation},
                {DiagnosticContextField::ResourceIdentity, buffer.id().value},
                {DiagnosticContextField::RequestedBytes, sizeBytes}});
        reportDiagnostic(status, DiagnosticOperation::Transfer);
        return status;
    };
    if (!current.active())
        return reject(current.diagnosticId);
    const bool tracked = buffer.initializedIndexContent_.has_value();
    if (tracked) {
        if (buffer.hostWritesSealed())
            return reject("RHI-BUFFER-HOST-WRITES-SEALED");
        if (!data || !sizeBytes || offsetBytes > buffer.desc().sizeBytes
            || sizeBytes > buffer.desc().sizeBytes - offsetBytes)
            return reject("RHI-INDEX-CONTENT-WRITE-RANGE");
        if (buffer.gpuWriteSeal_->factoryDeviceGeneration_ != current.generation)
            return reject("RHI-INDEX-CONTENT-DEVICE-MISMATCH");
        if (runtime_->registry_)
            if (const auto* id = validateOriginalResourceRegistration(buffer))
                return reject(id);
    }
    auto& access = buffer.gpuWriteSeal_->indexContentAccess_;
    if (tracked) {
        std::uint64_t expected = 0u;
        if (!access.compare_exchange_strong(
                expected, UINT64_MAX, std::memory_order_acq_rel, std::memory_order_acquire))
            return reject(expected == UINT64_MAX ? "RHI-INDEX-CONTENT-WRITE-IN-PROGRESS"
                                                 : "RHI-SUBMISSION-READ-PINNED");
        const auto revision = buffer.gpuWriteSeal_->indexContentRevision();
        if (revision == UINT64_MAX) {
            access.store(0u, std::memory_order_release);
            return reject("RHI-INDEX-CONTENT-REVISION-EXHAUSTED");
        }
        // Native writes may partially mutate before reporting failure. Once
        // admitted to that boundary, the earlier content proof cannot survive.
        buffer.gpuWriteSeal_->indexContentRevision_.store(revision + 1u, std::memory_order_release);
    }
    const auto status = [&]() {
        try {
            return executeBufferWrite(buffer, data, sizeBytes, offsetBytes);
        } catch (const std::bad_alloc&) {
            return Status::failure("RHI-BUFFER-WRITE-CPU-ALLOCATION");
        } catch (...) {
            if (tracked)
                access.store(0u, std::memory_order_release);
            throw;
        }
    }();
    // Release before reporting: a diagnostic observer can reenter cold APIs.
    if (tracked)
        access.store(0u, std::memory_order_release);
    if (status || !status.contextCount())
        return status ? status : reject(status.diagnosticId());
    reportDiagnostic(status, DiagnosticOperation::Transfer);
    return status;
}

Status GpuDevice::writeIndexBuffer(GpuBuffer& buffer,
    const void* data,
    std::uint64_t sizeBytes,
    IndexFormat format,
    std::uint64_t maxAnalysisIndices)
{
    const auto reject = [&](const char* id) {
        return preparationStatus(Status::failure(id,
                                     {{DiagnosticContextField::ResourceIdentity, buffer.id().value},
                                         {DiagnosticContextField::RequestedBytes, sizeBytes}}),
            DiagnosticOperation::Transfer);
    };
    if (const auto current = availability(); !current.active())
        return reject(current.diagnosticId);
    const auto& desc = buffer.desc();
    const auto indexBytes = IndexInputConsumptionContract::elementBytes(format);
    if (!indexBytes)
        return reject("RHI-INDEX-INPUT-FORMAT-UNKNOWN");
    const auto permitted =
        ResourceUsage::IndexBuffer | ResourceUsage::CopySrc | ResourceUsage::CopyDst;
    if (desc.memory != MemoryUsage::CpuToGpu
        || (desc.usage & ResourceUsage::IndexBuffer) == ResourceUsage::None
        || (desc.usage & permitted) != desc.usage || !sizeBytes || sizeBytes != desc.sizeBytes
        || sizeBytes > SIZE_MAX || sizeBytes % indexBytes)
        return reject("RHI-INDEX-CONTENT-WRITE-DESC");
    if (!maxAnalysisIndices)
        return reject("RHI-INDEX-INPUT-ANALYSIS-CAPACITY");
    if (buffer.hostWritesSealed())
        return reject("RHI-BUFFER-HOST-WRITES-SEALED");
    if (buffer.gpuWriteSeal_->factoryDeviceGeneration_ != runtime_->generation())
        return reject("RHI-INDEX-CONTENT-DEVICE-MISMATCH");
    if (runtime_->registry_)
        if (const auto* id = validateOriginalResourceRegistration(buffer))
            return reject(id);
    // Ordinary creation binds the existing state control and facade generation.
    // It does not require the independent Prototype original registry profile.
    if (!buffer.originalStateControl_ || buffer.originalStateBindingInvalid_
        || !buffer.originalStateControl_->active())
        return reject("RHI-ORIGINAL-BUFFER-STATE-SOURCE-MISSING");
    if (buffer.originalStateControl_->pending())
        return reject("RHI-ORIGINAL-BUFFER-STATE-PENDING");
    try {
        auto indices = core::makeShared<IndexInputConsumptionContract>(data,
            static_cast<std::size_t>(sizeBytes),
            format,
            core::UnsignedElementSpan::ByteOrder::LittleEndian,
            IndexInputConsumptionContract::PrimitiveRestart::Disabled);
        if (const auto* id = indices->diagnostic())
            return reject(id);
        // Upload the captured snapshot, not a second read of caller storage.
        const auto written = writeBuffer(buffer, indices->bytes().data(), indices->bytes().size());
        if (!written)
            return written;
        if (const auto current = availability(); !current.active())
            return reject(current.diagnosticId);
        buffer.sealGpuWrites();
        auto revision = buffer.gpuWriteSeal_->indexContentRevision();
        if (!revision) {
            revision = 1u;
            buffer.gpuWriteSeal_->indexContentRevision_.store(revision, std::memory_order_release);
        }
        buffer.initializedIndexContent_ = GpuBuffer::InitializedIndexContent(
            std::move(indices), buffer.gpuWriteSeal_, revision, maxAnalysisIndices);
        return Status::success();
    } catch (const std::bad_alloc&) {
        return reject("RHI-INDEX-CONTENT-CPU-ALLOCATION");
    } catch (const std::length_error&) {
        return reject("RHI-INDEX-CONTENT-CPU-ALLOCATION");
    }
}

Result<core::UniquePtr<DescriptorArena>> GpuDevice::createDescriptorArena(
    const DescriptorArenaDesc& desc)
{
    return createOrdinaryObject<DescriptorArena>(
        [&] {
            return executeDescriptorArenaCreation(desc);
        },
        DiagnosticOperation::ResourceCreation);
}

Result<core::UniquePtr<CommandEncoder>> GpuDevice::createCommandEncoder(
    const CommandEncoderDesc& desc)
{
    if (desc.validationMode != CommandValidationMode::Runtime
        && desc.validationMode != CommandValidationMode::Full)
        return Result<core::UniquePtr<CommandEncoder>>::failure(preparationStatus(
            Status::failure("RHI-RECORDING-VALIDATION-MODE"), DiagnosticOperation::Recording));
    if (desc.ownedTransferBatch) {
        const auto* id = OwnedTransferCommandBatchContract::profileDiagnostic(desc);
        if (!id)
            id = OwnedTransferCommandBatchContract::lowering(
                backend(), *desc.ownedTransferBatch, capabilities().ownedTransferCommandBatch)
                     .diagnostic;
        if (id) {
            const auto status = Status::failure(id);
            reportDiagnostic(status, DiagnosticOperation::Recording);
            return Result<core::UniquePtr<CommandEncoder>>::failure(status);
        }
    }
    if (desc.ownedBatch) {
        const auto* id = OwnedGraphicsCommandBatchContract::profileDiagnostic(desc);
        if (!id)
            id = OwnedGraphicsCommandBatchContract::lowering(
                capabilities().backend, *desc.ownedBatch, capabilities().ownedGraphicsCommandBatch)
                     .diagnostic;
        if (id) {
            const auto status = Status::failure(id);
            reportDiagnostic(status, DiagnosticOperation::Recording);
            return Result<core::UniquePtr<CommandEncoder>>::failure(status);
        }
    }
    if (desc.maxRecordedCommandCount && (desc.retentionBudget || desc.prototypeBatch)) {
        const auto status = Status::failure("RHI-RECORDING-COMMAND-CAPACITY-PROFILE");
        reportDiagnostic(status, DiagnosticOperation::Recording);
        return Result<core::UniquePtr<CommandEncoder>>::failure(status);
    }
    auto result = createOrdinaryObject<CommandEncoder>(
        [&] {
            return executeCommandEncoderCreation(desc);
        },
        DiagnosticOperation::Recording);
    if (result) {
        const auto status = DeviceRuntime::bindRecording(
            *result.value(), *this, desc.maxRecordedCommandCount, desc.validationMode);
        if (!status) {
            reportDiagnostic(status, DiagnosticOperation::Recording);
            return Result<core::UniquePtr<CommandEncoder>>::failure(status);
        }
    }
    return result;
}

Result<core::UniquePtr<SecondaryCommandEncoder>> GpuDevice::createSecondaryCommandEncoder(
    const SecondaryCommandEncoderDesc& desc)
{
    auto result = createOrdinaryObject<SecondaryCommandEncoder>(
        [&] {
            return executeSecondaryCommandEncoderCreation(desc);
        },
        DiagnosticOperation::Recording);
    if (result)
        DeviceRuntime::bindRecording(*result.value(), *this);
    return result;
}

Result<core::UniquePtr<RenderBundleEncoder>> GpuDevice::createRenderBundleEncoder(
    const RenderBundleDesc& desc)
{
    auto result = createOrdinaryObject<RenderBundleEncoder>(
        [&] {
            if (desc.maxPushConstantUpdates > desc.maxCommandCount)
                return Result<core::UniquePtr<RenderBundleEncoder>>::failure(
                    "RHI-RENDER-BUNDLE-PUSH-CONSTANT-BUDGET");
            if (desc.maxPushConstantUpdates
                && !capabilities().ownedGraphicsCommandBatch.renderBundles)
                return Result<core::UniquePtr<RenderBundleEncoder>>::failure(
                    "RHI-RENDER-BUNDLE-PUSH-CONSTANTS-UNAVAILABLE");
            return executeRenderBundleEncoderCreation(desc);
        },
        DiagnosticOperation::Recording);
    if (result)
        DeviceRuntime::bindRecording(*result.value(), *this);
    return result;
}

Result<core::UniquePtr<Swapchain>> GpuDevice::createSwapchain(const SwapchainDesc& desc)
{
    return createOrdinaryObject<Swapchain>(
        [&] {
            return executeSwapchainCreation(desc);
        },
        DiagnosticOperation::ResourceCreation);
}

Result<core::UniquePtr<GpuFence>> GpuDevice::createFence()
{
    return createOrdinaryObject<GpuFence>(
        [&] {
            return executeFenceCreation();
        },
        DiagnosticOperation::ResourceCreation);
}

Result<core::UniquePtr<GpuSemaphore>> GpuDevice::createSemaphore()
{
    return createOrdinaryObject<GpuSemaphore>(
        [&] {
            return executeSemaphoreCreation();
        },
        DiagnosticOperation::ResourceCreation);
}

Result<core::UniquePtr<GpuTimelineSemaphore>> GpuDevice::createTimelineSemaphore(
    std::uint64_t initialValue)
{
    return createOrdinaryObject<GpuTimelineSemaphore>(
        [&] {
            return executeTimelineSemaphoreCreation(initialValue);
        },
        DiagnosticOperation::ResourceCreation);
}

Result<core::UniquePtr<GpuTexture>> GpuDevice::createTexture(const TextureDesc& desc)
{
    return createOrdinaryResource<GpuTexture>([&] {
        return executeTextureCreation(desc);
    });
}

Result<core::UniquePtr<GpuTexture>> GpuDevice::createPlacedTexture(
    const TextureDesc& desc, const GpuMemoryHeap& heap, std::uint64_t offsetBytes)
{
    return createOrdinaryResource<GpuTexture>([&] {
        return executePlacedTextureCreation(desc, heap, offsetBytes);
    });
}

Result<core::UniquePtr<GpuTextureView>> GpuDevice::createTextureView(
    const GpuTexture& texture, const TextureViewDesc& desc)
{
    return createOrdinaryResource<GpuTextureView>(
        [&] {
            return executeTextureViewCreation(texture, desc);
        },
        &texture);
}

Result<core::UniquePtr<GpuBuffer>> GpuDevice::createBuffer(const BufferDesc& desc)
{
    return createOrdinaryResource<GpuBuffer>([&] {
        return executeBufferCreation(desc);
    });
}

Result<core::UniquePtr<GpuBufferView>> GpuDevice::createBufferView(
    const GpuBuffer& buffer, const BufferViewDesc& desc)
{
    return createOrdinaryResource<GpuBufferView>([&] {
        return executeBufferViewCreation(buffer, desc);
    });
}

Result<core::UniquePtr<GpuSampler>> GpuDevice::createSampler(const SamplerDesc& desc)
{
    return createOrdinaryResource<GpuSampler>([&] {
        return executeSamplerCreation(desc);
    });
}

Result<core::UniquePtr<QueryPool>> GpuDevice::createQueryPool(const QueryPoolDesc& desc)
{
    using QueryResult = Result<core::UniquePtr<QueryPool>>;
    const auto reject = [&](Status status) -> QueryResult {
        reportDiagnostic(status, DiagnosticOperation::ResourceCreation);
        return QueryResult::failure(std::move(status));
    };
    if (const auto current = availability(); !current.active())
        return reject(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}}));
    try {
        auto result = executeQueryPoolCreation(desc);
        if (!result)
            return reject(result.status());
        if (!result.value())
            throw core::DiagnosticError("RHI-QUERY-POOL-SUCCESS-OWNER-REQUIRED");
        if (const auto current = availability(); !current.active())
            return reject(Status::failure(current.diagnosticId,
                {{DiagnosticContextField::DeviceGeneration, current.generation}}));
        return result;
    } catch (const std::bad_alloc&) {
        return reject(Status::failure("RHI-QUERY-POOL-CPU-ALLOCATION"));
    }
}

Result<std::shared_ptr<QueryPool>> GpuDevice::createOriginalQueryPool(
    std::shared_ptr<const QueryPoolInputSnapshot> input,
    const OriginalQueryPoolCreationBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> ownerQuota)
{
    using QueryResult = Result<std::shared_ptr<QueryPool>>;
    const auto rejectStatus = [&](Status status) -> QueryResult {
        reportDiagnostic(status, DiagnosticOperation::ResourceCreation);
        return QueryResult::failure(std::move(status));
    };
    const auto reject = [&](const char* id) -> QueryResult {
        return rejectStatus(Status::failure(id));
    };
    // Existing registered-domain diagnostics retain precedence over the
    // facade gate. No reservation or native operation occurs before both.
    if (runtime_->registry_) {
        if (const auto* id = runtime_->registry_->validate())
            return reject(id);
    }
    if (const auto current = availability(); !current.active())
        return rejectStatus(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}}));
    if (!runtime_->registry_)
        return reject("RHI-ORIGINAL-QUERY-REGISTRATION-REQUIRED");
    if (const auto* id = OriginalResourceRegistrationContract::queryLowering(
            backend(), runtime_->registry_->budget_.queries)
            .diagnostic)
        return reject(id);
    if (runtime_->lossBinding_
        || OriginalResourceRegistrationContract::observesNativeLoss(
            runtime_->registry_->budget_.contractVersion)) {
        if (!OriginalResourceRegistrationContract::joinsQueryNativeLoss(
                runtime_->registry_->budget_))
            return reject("RHI-ORIGINAL-QUERY-NATIVE-LOSS-JOIN-UNAVAILABLE");
        if (const auto* id =
                OriginalQueryNativeLossJoinContract::validate(runtime_->registry_->budget_))
            return reject(id);
        const auto decision = OriginalQueryNativeLossJoinContract::lowering(backend());
        if (!decision.nativeSourceAvailable)
            return reject(decision.diagnostic);
        const auto loss = observeOriginalDeviceNativeLoss();
        if (!loss)
            return rejectStatus(loss.status());
        if (const auto* id = validateOriginalTypedNativeLossJoin(loss.value(), {3u, true}))
            return reject(id);
    }
    if (const auto* id = budget.diagnostic())
        return reject(id);
    if (!input || !input->hasQuotaBoundSharedOwner(input))
        return reject("RHI-QUERY-CREATION-INPUT");
    if (const auto validation = input->validateDescriptor(); !validation.success)
        return reject(validation.diagnostics);
    if (!ownerQuota || ownerQuota->limitBytes() != budget.maxCpuOwnerBytes)
        return reject("RHI-VULKAN-ORIGINAL-QUERY-QUOTA");
    if (runtime_->registry_->overlapsCpuQuota(ownerQuota)
        || runtime_->registry_->overlapsCpuQuota(input->originalMetadataQuota())
        || core::SharedOwnerProjection::overlapsOwner(ownerQuota, input->originalMetadataQuota()))
        return reject("RHI-ORIGINAL-QUERY-REGISTRATION-QUOTA-DOMAIN");
    try {
        auto reservation = reserveOriginalRegistrationRecord(
            OriginalRegisteredResourceKind::QueryPool, {}, nullptr, 0u);
        if (!reservation)
            return rejectStatus(reservation.status());
        auto record = std::move(reservation).takeValue();
        auto candidateResult = createOriginalQueryPoolCandidate(input, budget, ownerQuota);
        if (!candidateResult)
            return rejectStatus(candidateResult.status());
        auto candidate = std::move(candidateResult).takeValue();
        if (!candidate)
            return reject("RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        if (candidate->originalRegistration_.record_ || !candidate->originalFactoryOwner_.expired()
            || !core::SharedOwnerProjection::sameOwner(candidate->originalInput(), input)
            || candidate->count() != input->scalarFields().count()
            || candidate->type() != input->scalarFields().type())
            return reject("RHI-ORIGINAL-QUERY-REGISTRATION-CANDIDATE");
        if (const auto* id = validateOriginalQueryPoolCandidate(candidate))
            return reject(id);
        // The original shared control block already exists. These assignments
        // allocate nothing and do not transfer an arbitrary borrowed wrapper.
        record->object_ = static_cast<const QueryPool*>(candidate.get());
        if (const auto* id = record->validate())
            return reject(id);
        if (const auto current = availability(); !current.active())
            return rejectStatus(Status::failure(current.diagnosticId,
                {{DiagnosticContextField::DeviceGeneration, current.generation}}));
        candidate->originalRegistration_.record_ = std::move(record);
        candidate->originalOwnerQuota_ = std::move(ownerQuota);
        candidate->originalFactoryOwner_ = candidate;
        return QueryResult::success(std::move(candidate));
    } catch (const std::bad_alloc&) {
        return reject("RHI-ORIGINAL-REGISTRATION-ALLOCATION");
    }
}

const char* GpuDevice::originalMemoryHeapCreationDiagnostic() const noexcept
{
    if (!runtime_->registry_ || !runtime_->registry_->budget_.heaps.requested())
        return nullptr;
    if (const auto* id = runtime_->registry_->validate())
        return id;
    if (runtime_->lossBinding_)
        return "RHI-ORIGINAL-HEAP-NATIVE-LOSS-JOIN-UNAVAILABLE";
    return OriginalResourceRegistrationContract::heapLowering(
        backend(), runtime_->registry_->budget_.heaps)
        .diagnostic;
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const GpuMemoryHeap& heap) const noexcept
{
    const auto ticket = heap.originalResourceRegistration();
    if (const auto* id = validateOriginalResourceRegistration(ticket))
        return id;
    return ticket.matchesIdentity(
               &heap, heap.id().value, OriginalRegisteredResourceKind::MemoryHeap)
        ? nullptr
        : "RHI-ORIGINAL-REGISTRATION-RESOURCE-MISMATCH";
}

const char* GpuDevice::originalMemoryHeapPlacementDiagnostic(
    const GpuMemoryHeap& heap) const noexcept
{
    const bool requested = runtime_->registry_ && runtime_->registry_->budget_.heaps.requested();
    if (!requested && !heap.originalRegistration_.record_)
        return nullptr;
    if (const auto* id = originalMemoryHeapCreationDiagnostic())
        return id;
    return validateOriginalResourceRegistration(heap);
}

const char* GpuDevice::originalPoolAllocationRegistrationDiagnostic() const noexcept
{
    if (const auto* id = originalDeviceLifetimeTicket().diagnostic())
        return id;
    return runtime_->registry_ ? runtime_->registry_->validate()
                               : "RG-POOL-ALLOCATION-REGISTRATION-REQUIRED";
}

const char* GpuDevice::originalPoolHeapAllocationRegistrationDiagnostic() const noexcept
{
    if (const auto* id = originalPoolAllocationRegistrationDiagnostic())
        return id;
    if (!runtime_->registry_->budget_.heaps.requested())
        return "RG-POOL-HEAP-REGISTRATION-REQUIRED";
    return originalMemoryHeapCreationDiagnostic();
}

Result<OriginalAllocationAccountingDomain>
GpuDevice::createOriginalAllocationAccountingDomain() const noexcept
{
    using DomainResult = Result<OriginalAllocationAccountingDomain>;
    const auto reject = [&](const char* id) noexcept {
        return DomainResult::failure(Status::failure(
            id, {{DiagnosticContextField::DeviceGeneration, availability().generation}}));
    };
    if (const auto* id = originalPoolAllocationRegistrationDiagnostic())
        return reject(id);
    if (const auto current = availability(); !current.active())
        return reject(current.diagnosticId);
    const auto identity = OriginalAllocationAccountingDomain::identities_.tryAcquire();
    if (!identity)
        return reject("RHI-ALLOCATION-ACCOUNTING-IDENTITY-EXHAUSTED");
    return DomainResult::success(
        OriginalAllocationAccountingDomain(originalDeviceLifetimeTicket(), identity));
}

GpuDevice::~GpuDevice()
{
    closeOriginalDeviceLifetimeForShutdown();
}

OriginalDeviceLifetimeTicket GpuDevice::originalDeviceLifetimeTicket() const noexcept
{
    return runtime_->lifetime_ && !runtime_->lifetime_->validate()
        ? OriginalDeviceLifetimeTicket(runtime_->lifetime_)
        : OriginalDeviceLifetimeTicket{};
}

const char* GpuDevice::validateOriginalDeviceLifetime(
    const OriginalDeviceLifetimeTicket& ticket) const noexcept
{
    const auto domain = ticket.domain_.lock();
    if (!domain)
        return "RHI-ORIGINAL-DEVICE-LIFETIME-EXPIRED";
    if (!runtime_->lifetime_ || domain.get() != runtime_->lifetime_.get()
        || domain->device_ != this)
        return "RHI-ORIGINAL-DEVICE-LIFETIME-FOREIGN-DEVICE";
    if (const auto* id = ticket.diagnostic())
        return id;
    return availability().diagnosticId;
}

Result<std::shared_ptr<OriginalComputeDispatchValidation>>
GpuDevice::prepareOriginalComputeDispatchValidation(const ComputeDispatchValidationRequest& request,
    const ComputeDispatchValidationSessionBudget& budget,
    ComputeDispatchValidationSessionQuotas quotas)
{
    using Output = Result<std::shared_ptr<OriginalComputeDispatchValidation>>;
    const auto reject = [this](const auto& id) {
        return Output::failure(preparationStatus(id));
    };
    const char* diagnostic = ComputeDispatchValidationSessionContract::inspect(request, budget);
    if (diagnostic
        || (diagnostic =
                ComputeDispatchValidationSessionContract::reservationDiagnostic(backend())))
        return reject(diagnostic);
    if ((diagnostic = originalDeviceNativeLossDiagnostic())
        || (diagnostic = ComputeDispatchValidationSessionContract::inspectQuotas(budget, quotas)))
        return reject(diagnostic);
    for (const auto& quota : {quotas.session, quotas.artifact, quotas.input, quotas.pipeline})
        if (overlapsOriginalDeviceCpuOwner(quota)) {
            diagnostic = "RHI-DISPATCH-SESSION-DEVICE-QUOTA-OVERLAP";
            return reject(diagnostic);
        }
    if (const auto state = availability(); !state.active())
        return reject(state.diagnosticId);
    auto payload = prepareOriginalComputeDispatchValidationPayload(request, budget, quotas);
    if (!payload)
        return reject(payload.status());
    auto prepared = std::move(payload).takeValue();
    if (!prepared)
        return reject("RHI-DISPATCH-PREPARATION-PAYLOAD");
    if (!prepared->sharedOwnerMatches(prepared)
        || !core::SharedOwnerProjection::sameOwner(prepared->quota_, quotas.session)
        || (diagnostic = validateOriginalDeviceLifetime(prepared->lifetime_))) {
        // Rejecting a borrowed/foreign facade cannot mutate its original work.
        // The original callback retains any submitted native owners regardless.
        if (!diagnostic)
            diagnostic = "RHI-DISPATCH-PREPARATION-OWNER";
        return reject(diagnostic);
    }
    return Output::success(std::move(prepared));
}

Result<std::shared_ptr<const ComputeDispatchValidationDomain>>
GpuDevice::issueOriginalComputeDispatchDomain(
    const std::shared_ptr<OriginalComputeDispatchValidation>& prepared,
    const ComputeDispatchValidationDomainBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota)
{
    using Output = Result<std::shared_ptr<const ComputeDispatchValidationDomain>>;
    const auto reject = [this](const auto& id) {
        return Output::failure(preparationStatus(id));
    };
    if (!prepared || !prepared->sharedOwnerMatches(prepared))
        return reject("RHI-DISPATCH-PREPARATION-OWNER");
    if (const auto* id = validateOriginalDeviceLifetime(prepared->lifetime_))
        return reject(id);
    auto result =
        prepared->operations_.issue(prepared->session_.get(), *this, budget, std::move(quota));
    if (!result)
        return reject(result.status());
    if (!result.value())
        return reject("RHI-DISPATCH-DOMAIN-PROOF");
    return result;
}

Result<std::shared_ptr<const ComputeDispatchValidationReservation>>
GpuDevice::reserveOriginalComputeDispatchValidationImpl(
    const ComputeDispatchValidationRequest& request,
    const ComputeDispatchValidationSessionBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota)
{
    using Output = Result<std::shared_ptr<const ComputeDispatchValidationReservation>>;
    const char* diagnostic = ComputeDispatchValidationSessionContract::inspect(request, budget);
    if (diagnostic
        || (diagnostic =
                ComputeDispatchValidationSessionContract::reservationDiagnostic(backend())))
        return Output::failure(diagnostic);
    if ((diagnostic = originalDeviceNativeLossDiagnostic()))
        return Output::failure(diagnostic);
    if (!quota || quota->limitBytes() != budget.maxCpuMetadataBytes
        || overlapsOriginalDeviceCpuOwner(quota)) {
        diagnostic = "RHI-DISPATCH-SESSION-QUOTA-LIMIT";
        return Output::failure(diagnostic);
    }
    if (const auto state = availability(); !state.active())
        return Output::failure(state.diagnosticId);
    bool expected = false;
    if (!runtime_->lifetime_->computeDispatchValidationPending_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel, std::memory_order_acquire)) {
        diagnostic = "RHI-DISPATCH-SESSION-DEVICE-BUSY";
        return Output::failure(diagnostic);
    }
    try {
        core::CpuMemoryQuotaScope scope(std::move(quota));
        return Output::success(core::makeShared<ComputeDispatchValidationReservation>(
            ComputeDispatchValidationReservation::ConstructionKey{}, runtime_->lifetime_));
    } catch (const std::bad_alloc&) {
        runtime_->lifetime_->computeDispatchValidationPending_.store(
            false, std::memory_order_release);
        diagnostic = "RHI-DISPATCH-SESSION-CPU-ALLOCATION";
        return Output::failure(diagnostic);
    }
}

Result<std::shared_ptr<const ComputeDispatchValidationDomain>>
GpuDevice::issueOriginalComputeDispatchDomain(const ComputeDispatchValidationRequest& request,
    const OriginalDeviceLifetimeTicket& lifetime,
    const OriginalDeviceNativeLossObservation& loss,
    const ComputeDispatchValidationDomainBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    std::shared_ptr<const void> proof,
    ComputeDispatchValidationDomain::ProofDiagnostic validateProof)
{
    using Output = Result<std::shared_ptr<const ComputeDispatchValidationDomain>>;
    const char* diagnostic =
        ComputeDispatchValidationDomainContract::inspect(budget, quota ? quota->limitBytes() : 0u);
    if (diagnostic
        || (diagnostic = ComputeDispatchValidationDomainContract::issuanceDiagnostic(backend())))
        return Output::failure(diagnostic);
    if ((diagnostic = validateOriginalDeviceLifetime(lifetime))
        || (diagnostic = validateOriginalDeviceNativeLoss(loss)))
        return Output::failure(diagnostic);
    if (!proof || !validateProof) {
        diagnostic = "RHI-DISPATCH-DOMAIN-PROOF";
        return Output::failure(diagnostic);
    }
    if ((diagnostic = validateProof(proof.get())))
        return Output::failure(diagnostic);
    if (overlapsOriginalDeviceCpuOwner(quota)) {
        diagnostic = "RHI-DISPATCH-DOMAIN-QUOTA-OVERLAP";
        return Output::failure(diagnostic);
    }
    ComputeDispatchValidationPlan checked;
    if ((diagnostic = ComputeDispatchValidationContract::inspect(request, checked)))
        return Output::failure(diagnostic);
    if (const auto state = availability(); !state.active())
        return Output::failure(state.diagnosticId);
    try {
        core::CpuMemoryQuotaScope scope(quota);
        return Output::success(core::makeShared<ComputeDispatchValidationDomain>(
            ComputeDispatchValidationDomain::ConstructionKey{},
            request,
            lifetime,
            loss,
            budget,
            std::move(quota),
            std::move(proof),
            validateProof));
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-DISPATCH-DOMAIN-CPU-ALLOCATION";
        return Output::failure(diagnostic);
    }
}

Result<std::shared_ptr<const ComputeDispatchValidationReservation>>
GpuDevice::reserveOriginalComputeDispatchValidation(const ComputeDispatchValidationRequest& request,
    const ComputeDispatchValidationSessionBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota)
{
    auto result = reserveOriginalComputeDispatchValidationImpl(request, budget, std::move(quota));
    if (!result)
        return decltype(result)::failure(preparationStatus(result.status()));
    return result;
}

const char* GpuDevice::validateOriginalComputeDispatchDomain(
    const std::shared_ptr<const ComputeDispatchValidationDomain>& domain,
    Extent3D workgroup,
    Extent3D groups) const noexcept
{
    if (!domain || !domain->sharedOwnerMatches(domain))
        return "RHI-DISPATCH-DOMAIN-OWNER";
    if (const auto* id = validateOriginalDeviceLifetime(domain->lifetime_))
        return id;
    if (const auto* id = validateOriginalDeviceNativeLoss(domain->loss_))
        return id;
    if (const auto* id = domain->diagnostic())
        return id;
    return ComputeDispatchValidationContract::contains(domain->request_, workgroup, groups);
}

void GpuDevice::retireOriginalDeviceLifetime() noexcept
{
    // Preserve loss as the first terminal reason even if retirement follows.
    (void)availability();
    runtime_->retire();
    if (runtime_->lifetime_)
        runtime_->lifetime_->invalidate(OriginalDeviceLifetime::Terminal::Retired);
    if (runtime_->lossBinding_)
        runtime_->lossBinding_->retireObservers();
}

const char* GpuDevice::originalDeviceNativeLossDiagnostic() const noexcept
{
    if (!runtime_->lifetime_)
        return "RHI-ORIGINAL-DEVICE-LOSS-DOMAIN-UNPREPARED";
    if (const auto* id = runtime_->lifetime_->validate())
        return id;
    return runtime_->lossBinding_ ? runtime_->lossBinding_->diagnostic()
                                  : "RHI-ORIGINAL-DEVICE-LOSS-UNPREPARED";
}

const char* GpuDevice::originalNativeLossObservationDiagnostic() const noexcept
{
    if (const auto* id = originalDeviceNativeLossDiagnostic())
        return id;
    if (!runtime_->lossBinding_->hasQuotaBoundSharedOwner(runtime_->lossBinding_))
        return "RHI-ORIGINAL-DEVICE-LOSS-OBSERVATION-OWNER";
    OriginalDeviceNativeLossObservation result(
        runtime_->lifetime_, originalDeviceLifetimeTicket(), runtime_->lossBinding_);
    return result.diagnostic();
}

Result<OriginalDeviceNativeLossObservation>
GpuDevice::observeOriginalDeviceNativeLoss() const noexcept
{
    using ObservationResult = Result<OriginalDeviceNativeLossObservation>;
    if (const auto* id = originalNativeLossObservationDiagnostic())
        return ObservationResult::failure(Status::failure(
            id, {{DiagnosticContextField::DeviceGeneration, runtime_->generation()}}));
    return ObservationResult::success(OriginalDeviceNativeLossObservation(
        runtime_->lifetime_, originalDeviceLifetimeTicket(), runtime_->lossBinding_));
}

const char* GpuDevice::validateOriginalDeviceNativeLoss(
    const OriginalDeviceNativeLossObservation& observation) const noexcept
{
    if (!observation.domain_ || !observation.binding_)
        return "RHI-ORIGINAL-DEVICE-LOSS-OBSERVATION-UNISSUED";
    if (!core::SharedOwnerProjection::sameOwner(runtime_->lifetime_, observation.domain_)
        || !core::SharedOwnerProjection::sameOwner(runtime_->lossBinding_, observation.binding_)
        || observation.domain_->device_ != this)
        return "RHI-ORIGINAL-DEVICE-LOSS-OBSERVATION-FOREIGN";
    return observation.diagnostic();
}

const char* GpuDevice::validateOriginalTypedNativeLossJoin(
    const OriginalDeviceNativeLossObservation& observation) const noexcept
{
    return validateOriginalTypedNativeLossJoin(observation, {1u, true});
}

const char* GpuDevice::validateOriginalTypedNativeLossJoin(
    const OriginalDeviceNativeLossObservation& observation,
    const OriginalTypedNativeLossJoinRequest& request) const noexcept
{
    if (const auto* id = validateOriginalDeviceNativeLoss(observation))
        return id;
    if (request.contractVersion != 1u && request.contractVersion != 2u
        && request.contractVersion != 3u && request.contractVersion != 4u)
        return "RHI-ORIGINAL-TYPED-LOSS-JOIN-VERSION";
    if (!request.prototypeOptIn)
        return "RHI-ORIGINAL-TYPED-LOSS-JOIN-OPT-IN";
    if (!runtime_->registry_
        || runtime_->registry_->budget_.contractVersion
            != (request.contractVersion == 1u
                    ? OriginalTypedNativeLossJoinContract::registrationVersion
                    : request.contractVersion == 2u
                    ? OriginalTypedNativeLossJoinContract::tableRegistrationVersion
                    : OriginalTypedNativeLossJoinContract::synchronousRegistrationVersion))
        return request.contractVersion == 1u
            ? "RHI-ORIGINAL-NATIVE-CLOSURE-TYPED-LOSS-WEBGPU-JOIN-MISSING"
            : "RHI-ORIGINAL-NATIVE-CLOSURE-TABLE-LOSS-WEBGPU-JOIN-MISSING";
    if (const auto* id =
            OriginalTypedNativeLossJoinContract::validate(request, runtime_->registry_->budget_))
        return id;
    if (request.contractVersion == 4u) {
        const auto decision = OriginalTypedNativeLossJoinContract::lowering(backend(), 4u);
        if (!decision.scopedGroupJoinAvailable)
            return decision.diagnostic;
    }
    if (const auto* id = runtime_->registry_->validate())
        return id;
    const auto subscription = runtime_->registry_->loss_.lock();
    if (!core::SharedOwnerProjection::sameOwner(subscription, observation.binding_)
        || !core::SharedOwnerProjection::sameOwner(
            runtime_->registry_->domain_, observation.domain_))
        return "RHI-ORIGINAL-TYPED-LOSS-REGISTRATION-SUBSCRIPTION";
    return nullptr;
}

Status GpuDevice::detachOriginalDeviceNativeLoss() noexcept
{
    if (!runtime_->lossBinding_)
        return preparationStatus(
            "RHI-ORIGINAL-DEVICE-LOSS-UNPREPARED", DiagnosticOperation::Retirement);
    if (const auto* id = runtime_->lossBinding_->detach())
        return preparationStatus(id, DiagnosticOperation::Retirement);
    retireOriginalDeviceLifetime();
    return preparationStatus(nullptr, DiagnosticOperation::Retirement);
}

const char* GpuDevice::validateOriginalNativeLossDescriptor(const DescriptorArena&) const noexcept
{
    return "RHI-ORIGINAL-DESCRIPTOR-LOSS-ARENA-SOURCE-MISSING";
}

const char* GpuDevice::validateOriginalNativeLossDescriptor(const DescriptorSet&) const noexcept
{
    return "RHI-ORIGINAL-DESCRIPTOR-LOSS-SET-SOURCE-MISSING";
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const OriginalResourceRegistrationTicket& ticket) const noexcept
{
    const auto record = ticket.record_.lock();
    if (!record)
        return "RHI-ORIGINAL-REGISTRATION-EXPIRED";
    if (!runtime_->registry_ || record->registry_.get() != runtime_->registry_.get()
        || record->registry_->device_ != this)
        return "RHI-ORIGINAL-REGISTRATION-FOREIGN-DEVICE";
    if (const auto* id = record->validate())
        return id;
    return availability().diagnosticId;
}

const char* GpuDevice::originalResourceRegistrationDiagnostic() const noexcept
{
    return runtime_->registry_ ? runtime_->registry_->validate()
                               : "RHI-ORIGINAL-REGISTRATION-UNPREPARED";
}

semantics::PhysicalBudgetLedgerReport GpuDevice::physicalBudgetLedger() const
{
    semantics::PhysicalBudgetLedgerReport report;
    report.backend = backend();
    return report;
}

semantics::DirectObjectTelemetryReport GpuDevice::directObjectTelemetry() const
{
    semantics::DirectObjectTelemetryReport report;
    report.backend = backend();
    return report;
}

GpuTimingSample GpuDevice::latestGpuTiming() const
{
    return {};
}

semantics::UploadStagingReadiness GpuDevice::uploadStagingReadiness() const
{
    return semantics::uploadStagingReadinessUnavailable();
}

FrameCaptureCapability GpuDevice::frameCaptureCapability(FrameCaptureTool tool) const
{
    return unavailableFrameCaptureCapability(backend(), tool, "ARP-RHI-FRAME-CAPTURE-UNSUPPORTED");
}

FrameCaptureResult GpuDevice::beginFrameCapture(const FrameCaptureRequest&)
{
    return unavailableFrameCaptureResult("ARP-RHI-FRAME-CAPTURE-UNSUPPORTED");
}

FrameCaptureResult GpuDevice::endFrameCapture()
{
    return unavailableFrameCaptureResult("ARP-RHI-FRAME-CAPTURE-UNSUPPORTED");
}

GpuPipelineStatisticsSample GpuDevice::latestPipelineStatistics() const
{
    return {};
}

GpuPipelineStatisticsSample GpuDevice::readPipelineStatistics(
    const QueryPool& queryPool, std::uint32_t queryIndex) const
{
    GpuPipelineStatisticsSample sample;
    sample.queryIndex = queryIndex;
    if (queryPool.type() != QueryType::PipelineStatistics || queryIndex >= queryPool.count()) {
        sample.availability = PipelineStatisticsAvailability::DiagnosticFailure;
        sample.diagnostic = "RHI pipeline-statistics query identity is invalid";
        return sample;
    }
    sample.availability = PipelineStatisticsAvailability::Unsupported;
    sample.diagnostic = "backend does not expose pipeline-statistics query readback";
    return sample;
}

void GpuDevice::waitIdle()
{
    throw core::DiagnosticError("RHI-DEVICE-IDLE-IMPLEMENTATION-UNAVAILABLE");
}

semantics::ShutdownDrainReport GpuDevice::drainForShutdown(
    const semantics::ShutdownDrainRequest& request)
{
    const auto now = std::chrono::steady_clock::now();
    return semantics::rejectedShutdownDrainReport(backend(), now, request, now);
}

GpuQueue* GpuDevice::computeQueue()
{
    return nullptr;
}

Result<TexturePlacementRequirements> GpuDevice::queryTexturePlacementRequirements(
    const TextureDesc& desc)
{
    using Output = Result<TexturePlacementRequirements>;
    const auto reject = [&](Status status) {
        return Output::failure(preparationStatus(std::move(status), DiagnosticOperation::Query));
    };
    if (const auto current = availability(); !current.active())
        return reject(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}}));
    try {
        auto result = executeTexturePlacementQuery(desc);
        if (!result)
            return reject(result.status());
        if (const auto current = availability(); !current.active())
            return reject(Status::failure(current.diagnosticId,
                {{DiagnosticContextField::DeviceGeneration, current.generation}}));
        if (!result.value().sizeBytes || !core::isPowerOfTwoUnsigned(result.value().alignmentBytes))
            throw core::DiagnosticError("RHI-TEXTURE-PLACEMENT-QUERY-SUCCESS-REQUIREMENTS");
        return result;
    } catch (const std::bad_alloc&) {
        return reject(Status::failure("RHI-TEXTURE-PLACEMENT-QUERY-CPU-ALLOCATION"));
    }
}

Result<TexturePlacementRequirements> GpuDevice::executeTexturePlacementQuery(const TextureDesc&)
{
    return Result<TexturePlacementRequirements>::failure("RHI-TEXTURE-PLACEMENT-QUERY-UNAVAILABLE");
}

Result<std::uint64_t> GpuDevice::queryOriginalContentTextureAllocation(
    const TextureDesc& desc, std::uint32_t creationVersion)
{
    using AllocationResult = Result<std::uint64_t>;
    const auto reject = [&](const auto& id) {
        return AllocationResult::failure(
            preparationStatus(id, DiagnosticOperation::ResourceCreation));
    };
    if (!OriginalTextureContentCreationContract::hasNativeAllocationBudget(creationVersion))
        return reject("RHI-CANONICAL-CONTENT-CREATION-NATIVE-QUERY-PROFILE");
    std::uint64_t texels = 0u;
    const auto* diagnostic = OriginalTextureContentCreationContract::isCellCreation(creationVersion)
        ? OriginalTextureContentCreationContract::inspectCellLayout(
              desc, UINT64_MAX, texels, creationVersion)
        : semantics::TextureUploadDestinationValidation::validate(
              desc, texels, ResourceState::Undefined);
    if (diagnostic)
        return reject(diagnostic);
    const auto decision =
        OriginalTextureContentCreationContract::lowering(backend(), creationVersion);
    if (!decision.exclusiveCreationAvailable)
        return reject(decision.diagnostic);
    if (const auto current = availability(); !current.active())
        return reject(current.diagnosticId);
    auto result = queryOriginalContentTextureAllocationPayload(desc);
    if (!result)
        return reject(result.status());
    if (!result.value())
        return reject("RHI-CANONICAL-CONTENT-CREATION-NATIVE-PAYLOAD-MISSING");
    return result;
}

Result<std::uint64_t> GpuDevice::queryOriginalContentTextureAllocationPayload(const TextureDesc&)
{
    return Result<std::uint64_t>::failure("RHI-CANONICAL-CONTENT-CREATION-NATIVE-PAYLOAD-MISSING");
}

Result<core::UniquePtr<GpuTexture>> GpuDevice::createOriginalContentTexture(const TextureDesc& desc,
    const OriginalTextureContentCreationBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> contentQuota)
{
    using TextureResult = Result<core::UniquePtr<GpuTexture>>;
    const auto reject = [&](const auto& id) {
        return TextureResult::failure(preparationStatus(id, DiagnosticOperation::ResourceCreation));
    };
    const char* diagnostic = nullptr;
    std::uint64_t texels = 0u;
    diagnostic = OriginalTextureContentCreationContract::inspect(desc, budget, texels);
    if (diagnostic)
        return reject(diagnostic);
    const auto decision =
        OriginalTextureContentCreationContract::lowering(backend(), budget.contractVersion);
    if (!decision.exclusiveCreationAvailable) {
        diagnostic = decision.diagnostic;
        return reject(diagnostic);
    }
    if (budget.nativeAllocationObservation) {
        const auto allocation = OriginalNativeAllocationObservationContract::lowering(
            backend(), budget.nativeAllocationObservation->contractVersion);
        if (!allocation.reserveThenObserve) {
            diagnostic = allocation.diagnostic;
            return reject(diagnostic);
        }
    }
    if (!contentQuota || contentQuota->limitBytes() != budget.maxCpuContentBytes) {
        diagnostic = "RHI-CANONICAL-CONTENT-CREATION-QUOTA";
        return reject(diagnostic);
    }
    if (!runtime_->lifetime_ || !runtime_->registry_) {
        diagnostic = "RHI-CANONICAL-CONTENT-CREATION-DEVICE-UNPREPARED";
        return reject(diagnostic);
    }
    auto loss = observeOriginalDeviceNativeLoss();
    if (!loss)
        return reject(loss.status());
    if (const auto current = availability(); !current.active())
        return reject(current.diagnosticId);
    const std::array domains{contentQuota,
        runtime_->lifetime_->quota_,
        runtime_->registry_->quota_,
        core::currentCpuMemoryQuota(),
        runtime_->lossBinding_->originalMetadataQuota()};
    if (!core::SharedOwnerProjection::hasIndependentOwners(
            domains.size(), [&](std::size_t i) noexcept {
                return domains[i];
            })) {
        diagnostic = "RHI-CANONICAL-CONTENT-CREATION-QUOTA-DOMAIN";
        return reject(diagnostic);
    }
    try {
        core::UniquePtr<common::OriginalTextureContentControl> content;
        {
            core::CpuMemoryQuotaScope scope(contentQuota);
            if (OriginalTextureContentCreationContract::isCellCreation(budget.contractVersion)) {
                const auto geometry = semantics::OriginalTextureStateRange::capture(
                    desc, budget.maxContentCells, diagnostic);
                if (!geometry)
                    return reject(diagnostic);
                if (geometry->cellCount() > SIZE_MAX) {
                    diagnostic = "RHI-CANONICAL-CONTENT-CREATION-CELL-SIZE";
                    return reject(diagnostic);
                }
                content = core::makeUnique<common::OriginalTextureContentControl>(
                    common::OriginalTextureContentControl::ConstructionKey{},
                    budget,
                    loss.value(),
                    contentQuota,
                    *geometry);
            } else
                content = core::makeUnique<common::OriginalTextureContentControl>(
                    common::OriginalTextureContentControl::ConstructionKey{},
                    budget,
                    loss.value(),
                    contentQuota);
        }
        auto payload = createOriginalContentTexturePayload(desc, decision, budget);
        if (!payload)
            return reject(payload.status());
        auto result = std::move(payload).takeValue();
        if (!result)
            return reject("RHI-CANONICAL-CONTENT-CREATION-NATIVE-PAYLOAD-MISSING");
        if ((diagnostic = validateOriginalResourceRegistration(*result)))
            return reject(diagnostic);
        const auto allocationBytes = result->allocation().estimatedSizeBytes;
        if (result->originalContent_
            || (OriginalTextureContentCreationContract::hasNativeAllocationBudget(
                    budget.contractVersion)
                    ? (!allocationBytes || allocationBytes > budget.maxNativeAllocationBytes
                          || result->desc().initialState != ResourceState::Undefined
                          || result->state() != ResourceState::Undefined)
                    : allocationBytes != texels)) {
            diagnostic = "RHI-CANONICAL-CONTENT-CREATION-BINDING";
            return reject(diagnostic);
        }
        result->originalContent_ = std::move(content);
        return TextureResult::success(std::move(result));
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-CANONICAL-CONTENT-CREATION-ALLOCATION";
        return reject(diagnostic);
    } catch (const std::length_error&) {
        diagnostic = "RHI-CANONICAL-CONTENT-CREATION-ALLOCATION";
        return reject(diagnostic);
    }
}

bool GpuDevice::overlapsOriginalDeviceCpuOwner(
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    if (!quota)
        return false;
    const auto same = [&](const std::shared_ptr<core::CpuMemoryQuota>& other) noexcept {
        return other
            && (quota.get() == other.get()
                || core::SharedOwnerProjection::sameControlBlock(quota, other));
    };
    return (runtime_->lifetime_ && same(runtime_->lifetime_->quota_))
        || (runtime_->registry_ && same(runtime_->registry_->quota_))
        || (runtime_->lossBinding_ && same(runtime_->lossBinding_->originalMetadataQuota()));
}

const char* GpuDevice::poolReuseStateDiagnostic(const GpuBuffer& buffer) noexcept
{
    if (buffer.originalStateBindingInvalid_)
        return "RHI-ORIGINAL-BUFFER-STATE-CONTROL-BINDING";
    const auto* control = buffer.originalStateControl_;
    if (!control)
        return "RHI-ORIGINAL-BUFFER-STATE-SOURCE-MISSING";
    if (const auto* id = control->originalDomainDiagnostic())
        return id;
    if (!control->active())
        return "RHI-ORIGINAL-BUFFER-STATE-INACTIVE";
    if (!semantics::isBufferResourceState(control->state()))
        return "RHI-ORIGINAL-BUFFER-STATE-VALUE";
    if (control->submittedReaders_)
        return "RHI-SUBMISSION-READ-PINNED";
    return control->pending() ? "RHI-ORIGINAL-BUFFER-STATE-PENDING" : nullptr;
}

const char* GpuDevice::poolReuseStateDiagnostic(const GpuTexture& texture) noexcept
{
    if (texture.originalContentExclusive())
        return "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE";
    if (texture.originalStateBindingInvalid_)
        return "RHI-ORIGINAL-TEXTURE-STATE-CONTROL-BINDING";
    std::optional<ResourceState> state;
    if (const auto* control = texture.originalNormalizedState_) {
        if (!control->geometry().matches(texture.desc()))
            return "RHI-ORIGINAL-TEXTURE-STATE-LAYOUT";
        if (const auto* id =
                control->committedDiagnostic(defaultTextureSubresourceRange(texture.desc())))
            return id;
        state = control->uniformWholeState();
        if (!state)
            return "RHI-ORIGINAL-TEXTURE-STATE-NONUNIFORM";
    } else {
        const auto* uniform = texture.originalUniformState_;
        if (!uniform || !texture.originalUniformGeometry_)
            return "RHI-ORIGINAL-TEXTURE-STATE-SOURCE-MISSING";
        if (!texture.originalUniformGeometry_->matches(texture.desc()))
            return "RHI-ORIGINAL-TEXTURE-STATE-LAYOUT";
        if (const auto* id = uniform->originalDomainDiagnostic())
            return id;
        if (!uniform->active())
            return "RHI-ORIGINAL-TEXTURE-STATE-INACTIVE";
        if (uniform->pending())
            return "RHI-ORIGINAL-TEXTURE-STATE-PENDING";
        if (texture.desc().format == TextureFormat::Depth24Stencil8)
            return "RHI-ORIGINAL-TEXTURE-STATE-ASPECT-CONTROL-UNPROVEN";
        state = uniform->state();
        if (!semantics::isTextureResourceState(texture.desc().format, *state))
            return "RHI-RESOURCE-STATE-INVALID";
    }
    if (texture.desc().format == TextureFormat::Depth24Stencil8
        && *state != ResourceState::Undefined)
        return "RHI-POOL-REUSE-TEXTURE-ASPECT-NORMALIZATION-UNSUPPORTED";
    return nullptr;
}

Status GpuDevice::prepareTextureForPoolReuse(GpuTexture& texture)
{
    const auto current = availability();
    if (!current.active())
        return Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation},
                {DiagnosticContextField::ResourceIdentity, texture.id().value}});
    try {
        return executeTexturePoolReuse(texture);
    } catch (const std::bad_alloc&) {
        return Status::failure("RHI-POOL-REUSE-TEXTURE-CPU-ALLOCATION",
            {{DiagnosticContextField::ResourceIdentity, texture.id().value}});
    }
}

Status GpuDevice::executeTexturePoolReuse(GpuTexture&)
{
    return Status::failure("RHI-POOL-REUSE-TEXTURE-UNSUPPORTED");
}

Status GpuDevice::prepareBufferForPoolReuse(GpuBuffer& buffer)
{
    const auto current = availability();
    if (!current.active())
        return Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation},
                {DiagnosticContextField::ResourceIdentity, buffer.id().value}});
    try {
        return executeBufferPoolReuse(buffer);
    } catch (const std::bad_alloc&) {
        return Status::failure("RHI-POOL-REUSE-BUFFER-CPU-ALLOCATION",
            {{DiagnosticContextField::ResourceIdentity, buffer.id().value}});
    }
}

Status GpuDevice::executeBufferPoolReuse(GpuBuffer&)
{
    return Status::failure("RHI-POOL-REUSE-BUFFER-UNSUPPORTED");
}

Result<core::UniquePtr<GpuMemoryHeap>> GpuDevice::createMemoryHeap(
    std::uint64_t sizeBytes, std::uint64_t alignmentBytes, MemoryUsage usage)
{
    using HeapResult = Result<core::UniquePtr<GpuMemoryHeap>>;
    const auto invoke = [&]() -> HeapResult {
        const auto current = availability();
        if (!current.active())
            return HeapResult::failure(Status::failure(current.diagnosticId,
                {{DiagnosticContextField::DeviceGeneration, current.generation}}));
        try {
            return executeMemoryHeapCreation(sizeBytes, alignmentBytes, usage);
        } catch (const std::bad_alloc&) {
            return HeapResult::failure(Status::failure("RHI-MEMORY-HEAP-CPU-ALLOCATION",
                {{DiagnosticContextField::RequestedBytes, sizeBytes}}));
        }
    };
    auto result = invoke();
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::ResourceCreation);
    else if (!result.value())
        throw core::DiagnosticError("RHI-MEMORY-HEAP-SUCCESS-OWNER-REQUIRED");
    return result;
}

Result<core::UniquePtr<DescriptorArena>> GpuDevice::createOriginalDescriptorArena(
    const DescriptorArenaDesc& desc)
{
    using ArenaResult = Result<core::UniquePtr<DescriptorArena>>;
    const auto invoke = [&]() -> ArenaResult {
        try {
            auto reservation = reserveOriginalDescriptorRegistration(
                OriginalRegisteredResourceKind::DescriptorArena, {});
            if (!reservation)
                return ArenaResult::failure(reservation.status());
            auto record = std::move(reservation).takeValue();
            const auto current = availability();
            if (!current.active())
                return ArenaResult::failure(Status::failure(current.diagnosticId,
                    {{DiagnosticContextField::DeviceGeneration, current.generation}}));
            auto creation = executeDescriptorArenaCreation(desc);
            if (!creation)
                return ArenaResult::failure(creation.status());
            auto candidate = std::move(creation).takeValue();
            if (candidate && !candidate->allocationEpochTicket().isCurrent())
                return ArenaResult::failure("RHI-ORIGINAL-DESCRIPTOR-ALLOCATION-EPOCH-MISSING");
            return publishOriginalDescriptorCandidate(std::move(candidate), std::move(record));
        } catch (const std::bad_alloc&) {
            return ArenaResult::failure("RHI-ORIGINAL-REGISTRATION-ALLOCATION");
        }
    };
    auto result = invoke();
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::ResourceCreation);
    return result;
}

Result<core::UniquePtr<DescriptorSet>> GpuDevice::allocateOriginalDescriptorSet(
    const std::shared_ptr<DescriptorArena>& arena, const DescriptorSetDesc& desc)
{
    auto result = allocateOriginalDescriptor<DescriptorSet>(
        arena,
        OriginalRegisteredResourceKind::Descriptor,
        [&] {
            return arena->allocateDescriptorSet(desc);
        },
        [&](const DescriptorSet& candidate) {
            return validateExactDescriptorSetLayout(desc.layout, candidate).success;
        });
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::ResourceCreation);
    return result;
}

Result<core::UniquePtr<DescriptorTable>> GpuDevice::allocateOriginalDescriptorTable(
    const std::shared_ptr<DescriptorArena>& arena, const DescriptorTableDesc& desc)
{
    using TableResult = Result<core::UniquePtr<DescriptorTable>>;
    const auto invoke = [&]() -> TableResult {
        if (runtime_->registry_ && runtime_->registry_->budget_.contractVersion == 8u)
            if (const auto* id =
                    PipelineShaderDeclarationContract::validateRegisteredDepthTable(desc))
                return TableResult::failure(id);
        return allocateOriginalDescriptor<DescriptorTable>(
            arena,
            OriginalRegisteredResourceKind::DescriptorTable,
            [&] {
                return arena->allocateDescriptorTable(desc);
            },
            [&](const DescriptorTable& candidate) {
                return descriptorTableDefinitionMatches(desc, candidate.desc());
            });
    };
    auto result = invoke();
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::ResourceCreation);
    return result;
}

void* GpuDevice::queryInterface(std::string_view extensionId) noexcept
{
    return nullptr;
}

Result<core::UniquePtr<RenderPipeline>> GpuDevice::createAcceptedOriginalGraphicsPipeline(
    const RenderPipelineDesc&,
    const std::shared_ptr<const OriginalGraphicsPipelineCreation>&,
    const std::shared_ptr<core::CpuMemoryQuota>&)
{
    return Result<core::UniquePtr<RenderPipeline>>::failure(
        "RHI-ACCEPTED-GRAPHICS-FACTORY-APPROVED-PAYLOAD-MISSING");
}

Result<core::UniquePtr<ComputePipeline>> GpuDevice::createAcceptedOriginalComputePipeline(
    const ComputePipelineDesc&,
    const std::shared_ptr<const OriginalComputePipelineCreation>&,
    const std::shared_ptr<core::CpuMemoryQuota>&)
{
    return Result<core::UniquePtr<ComputePipeline>>::failure(
        "RHI-ACCEPTED-COMPUTE-FACTORY-APPROVED-PAYLOAD-MISSING");
}

Result<core::UniquePtr<GpuTexture>> GpuDevice::createOriginalContentTexturePayload(
    const TextureDesc&,
    const OriginalTextureContentCreationContract::Decision&,
    const OriginalTextureContentCreationBudget&)
{
    return Result<core::UniquePtr<GpuTexture>>::failure(
        "RHI-CANONICAL-CONTENT-CREATION-NATIVE-PAYLOAD-MISSING");
}

void GpuDevice::closeOriginalDeviceLifetimeForShutdown() noexcept
{
    runtime_->retire();
    if (runtime_->lifetime_)
        runtime_->lifetime_->invalidate(OriginalDeviceLifetime::Terminal::Shutdown);
    if (runtime_->lossBinding_)
        runtime_->lossBinding_->shutdown();
}

Result<std::shared_ptr<OriginalComputeDispatchValidation>>
GpuDevice::prepareOriginalComputeDispatchValidationPayload(const ComputeDispatchValidationRequest&,
    const ComputeDispatchValidationSessionBudget&,
    ComputeDispatchValidationSessionQuotas)
{
    return Result<std::shared_ptr<OriginalComputeDispatchValidation>>::failure(
        "RHI-DISPATCH-PREPARATION-NATIVE-UNAVAILABLE");
}

Result<std::shared_ptr<OriginalDeviceNativeLossBinding>> GpuDevice::bindOriginalDeviceNativeLoss(
    const OriginalDeviceNativeLossReceiver&,
    const OriginalDeviceNativeLossBudget&,
    std::shared_ptr<core::CpuMemoryQuota>)
{
    return Result<std::shared_ptr<OriginalDeviceNativeLossBinding>>::failure(
        "RHI-ORIGINAL-DEVICE-LOSS-NATIVE-SOURCE-UNAVAILABLE");
}

Result<std::shared_ptr<OriginalDeviceNativeLossBinding>>
GpuDevice::bindOriginalDeviceNativeResultLoss(const OriginalDeviceNativeLossReceiver&,
    const OriginalDeviceNativeResultLossBudget&,
    std::shared_ptr<core::CpuMemoryQuota>)
{
    return Result<std::shared_ptr<OriginalDeviceNativeLossBinding>>::failure(
        "RHI-ORIGINAL-RESULT-LOSS-NATIVE-SOURCE-UNAVAILABLE");
}

Result<std::shared_ptr<OriginalDeviceNativeLossBinding>> GpuDevice::bindOriginalObservedNativeLoss(
    const OriginalDeviceNativeLossReceiver&,
    const OriginalDeviceNativeLossBudget&,
    const OriginalDeviceNativeLossObserverRequest&,
    std::shared_ptr<core::CpuMemoryQuota>)
{
    return Result<std::shared_ptr<OriginalDeviceNativeLossBinding>>::failure(
        "RHI-ORIGINAL-LOSS-OBSERVER-WEBGPU-BINDING-MISSING");
}

const char* GpuDevice::validateOriginalNativeLossResource(const GpuBuffer&) const noexcept
{
    return nullptr;
}

const char* GpuDevice::validateOriginalNativeLossResource(const GpuTexture&) const noexcept
{
    return nullptr;
}

const char* GpuDevice::validateOriginalNativeLossResource(const GpuTextureView&) const noexcept
{
    return nullptr;
}

const char* GpuDevice::validateOriginalNativeLossResource(const GpuSampler&) const noexcept
{
    return "RHI-ORIGINAL-SAMPLER-NATIVE-LOSS-JOIN-MISSING";
}

const char* GpuDevice::validateOriginalNativeLossPipeline(const ComputePipeline&) const noexcept
{
    return "RHI-ORIGINAL-TYPED-LOSS-PIPELINE-NATIVE-SOURCE-UNAVAILABLE";
}

const char* GpuDevice::validateOriginalNativeLossPipeline(const RenderPipeline&) const noexcept
{
    return "RHI-ORIGINAL-TYPED-LOSS-PIPELINE-NATIVE-SOURCE-UNAVAILABLE";
}

Result<std::shared_ptr<OriginalResourceRegistration>>
GpuDevice::reserveOriginalPipelineRegistration(
    OriginalRegisteredResourceKind kind, const std::shared_ptr<PipelineLayout>& layout)
{
    using Contract = OriginalResourceRegistrationContract;
    using RegistrationResult = Result<std::shared_ptr<OriginalResourceRegistration>>;
    const char* diagnostic = nullptr;
    diagnostic = originalResourceRegistrationDiagnostic();
    if (diagnostic)
        return RegistrationResult::failure(diagnostic);
    if (runtime_->registry_->budget_.contractVersion < 2u) {
        diagnostic = "RHI-ORIGINAL-REGISTRATION-TYPED-VERSION";
        return RegistrationResult::failure(diagnostic);
    }
    if (runtime_->lossBinding_ && runtime_->registry_->budget_.contractVersion <= 6u) {
        diagnostic = "RHI-ORIGINAL-PIPELINE-NATIVE-LOSS-JOIN-MISSING";
        return RegistrationResult::failure(diagnostic);
    }
    if (OriginalResourceRegistrationContract::observesNativeLoss(
            runtime_->registry_->budget_.contractVersion)
        && Contract::isPipeline(kind)
        && !OriginalTypedNativeLossJoinContract::lowering(backend(),
            runtime_->registry_->budget_.contractVersion == 10u      ? 3u
                : runtime_->registry_->budget_.contractVersion == 8u ? 2u
                                                                     : 1u)
            .acceptedPipelineJoinAvailable) {
        diagnostic = OriginalTypedNativeLossJoinContract::pipelineDiagnostic();
        return RegistrationResult::failure(diagnostic);
    }
    std::shared_ptr<OriginalResourceRegistration> parent;
    if (Contract::isPipeline(kind)) {
        if (!layout || !layout->sharedOwnerMatches(layout)) {
            diagnostic = "RHI-ORIGINAL-PIPELINE-LAYOUT-OWNER";
            return RegistrationResult::failure(diagnostic);
        }
        if ((diagnostic = validateOriginalResourceRegistration(*layout)))
            return RegistrationResult::failure(diagnostic);
        parent = layout->originalRegistration_.record_;
    }
    return reserveOriginalRegistrationRecord(kind, parent, nullptr, 0u);
}

Result<std::shared_ptr<OriginalResourceRegistration>>
GpuDevice::reserveOriginalDescriptorRegistration(
    OriginalRegisteredResourceKind kind, const std::shared_ptr<DescriptorArena>& arena)
{
    using RegistrationResult = Result<std::shared_ptr<OriginalResourceRegistration>>;
    if (const auto* id = originalResourceRegistrationDiagnostic())
        return RegistrationResult::failure(id);
    if (runtime_->registry_->budget_.contractVersion < 3u) {
        return RegistrationResult::failure("RHI-ORIGINAL-REGISTRATION-DESCRIPTOR-VERSION");
    }
    if (runtime_->lossBinding_ && runtime_->registry_->budget_.contractVersion <= 6u) {
        return RegistrationResult::failure("RHI-ORIGINAL-DESCRIPTOR-NATIVE-LOSS-JOIN-MISSING");
    }
    if (runtime_->registry_->budget_.contractVersion
            == OriginalTypedNativeLossJoinContract::registrationVersion
        && kind == OriginalRegisteredResourceKind::DescriptorTable) {
        return RegistrationResult::failure("RHI-ORIGINAL-TYPED-LOSS-DESCRIPTOR-TABLE-CLOSED");
    }
    std::shared_ptr<OriginalResourceRegistration> parent;
    core::LifetimeEpoch::Ticket epoch;
    if (OriginalResourceRegistrationContract::isDescriptor(kind)) {
        if (!arena || !arena->sharedOwnerMatches(arena)) {
            return RegistrationResult::failure("RHI-ORIGINAL-DESCRIPTOR-ARENA-OWNER");
        }
        if (const auto* id = validateOriginalResourceRegistration(*arena))
            return RegistrationResult::failure(id);
        parent = arena->originalRegistration_.record_;
        epoch = arena->allocationEpochTicket();
        if (!epoch.isCurrent()) {
            return RegistrationResult::failure("RHI-ORIGINAL-DESCRIPTOR-ALLOCATION-EPOCH-MISSING");
        }
    }
    return reserveOriginalRegistrationRecord(kind, parent, nullptr, 0u, std::move(epoch));
}

const char* GpuDevice::bindOriginalStateDomain(
    GpuBuffer& object, const OriginalDeviceLifetimeTicket& ticket) noexcept
{
    return bindOriginalControlDomain(object.originalStateControl_, ticket);
}

const char* GpuDevice::bindOriginalStateDomain(
    GpuTexture& object, const OriginalDeviceLifetimeTicket& ticket) noexcept
{
    if (object.originalNormalizedState_)
        return bindOriginalControlDomain(object.originalNormalizedState_, ticket);
    return bindOriginalControlDomain(object.originalUniformState_, ticket);
}

const char* GpuDevice::bindOriginalStateDomain(
    GpuTextureView&, const OriginalDeviceLifetimeTicket&) noexcept
{
    return nullptr;
}

const char* GpuDevice::bindOriginalStateDomain(
    GpuSampler&, const OriginalDeviceLifetimeTicket&) noexcept
{
    // Immutable sampler state has no memory-barrier control domain.
    return nullptr;
}

Status GpuDevice::prepareOriginalDeviceLifetime(
    const OriginalDeviceLifetimeBudget& budget, std::shared_ptr<core::CpuMemoryQuota> quota)
{
    if (const auto* id = OriginalDeviceLifetimeContract::validateIntent(budget))
        return preparationStatus(id);
    if (const auto* id = OriginalDeviceLifetimeContract::lowering(backend()).diagnostic)
        return preparationStatus(id);
    if (!quota || quota->limitBytes() != budget.maxCpuMetadataBytes)
        return preparationStatus("RHI-ORIGINAL-DEVICE-LIFETIME-QUOTA");
    if (runtime_->lifetime_)
        return preparationStatus("RHI-ORIGINAL-DEVICE-LIFETIME-ALREADY-PREPARED");
    if (const auto state = availability(); !state.active())
        return preparationStatus(state.diagnosticId);
    try {
        core::CpuMemoryQuotaScope scope(quota);
        auto domain = core::makeShared<OriginalDeviceLifetime>(
            OriginalDeviceLifetime::ConstructionKey{}, this, budget, std::move(quota));
        if (const auto* id = domain->validate())
            return preparationStatus(id);
        runtime_->lifetime_ = std::move(domain);
        return preparationStatus(nullptr);
    } catch (const std::bad_alloc&) {
        return preparationStatus("RHI-ORIGINAL-DEVICE-LIFETIME-ALLOCATION");
    }
}

Status GpuDevice::prepareOriginalDeviceNativeResultLoss(
    const OriginalDeviceNativeResultLossBudget& budget, std::shared_ptr<core::CpuMemoryQuota> quota)
{
    if (const auto* id = OriginalDeviceNativeResultLossContract::validateIntent(
            budget, quota ? quota->limitBytes() : 0u))
        return preparationStatus(id);
    const auto lowering = OriginalDeviceNativeResultLossContract::lowering(backend());
    if (!lowering.bindingAvailable || lowering.diagnostic)
        return preparationStatus(
            lowering.diagnostic ? lowering.diagnostic : "RHI-ORIGINAL-RESULT-LOSS-LOWERING");
    return preparationStatus(
        prepareOriginalLossBinding(std::move(quota), [&](const auto& receiver, auto metadata) {
            return bindOriginalDeviceNativeResultLoss(receiver, budget, std::move(metadata));
        }));
}

Status GpuDevice::prepareOriginalDeviceNativeLoss(
    const OriginalDeviceNativeLossBudget& budget, std::shared_ptr<core::CpuMemoryQuota> quota)
{
    if (const auto* id = OriginalDeviceNativeLossContract::validateIntent(
            budget, quota ? quota->limitBytes() : 0u))
        return preparationStatus(id);
    if (const auto* id = OriginalDeviceNativeLossContract::lowering(backend()).diagnostic)
        return preparationStatus(id);
    return preparationStatus(
        prepareOriginalLossBinding(std::move(quota), [&](const auto& receiver, auto metadata) {
            return bindOriginalDeviceNativeLoss(receiver, budget, std::move(metadata));
        }));
}

Status GpuDevice::prepareOriginalDeviceNativeLoss(const OriginalDeviceNativeLossBudget& budget,
    const OriginalDeviceNativeLossObserverRequest& request,
    std::shared_ptr<core::CpuMemoryQuota> quota)
{
    OriginalDeviceNativeLossObserverContract::Requirements requirements;
    if (const auto* id = OriginalDeviceNativeLossObserverContract::inspect(
            budget, request, quota ? quota->limitBytes() : 0u, requirements))
        return preparationStatus(id);
    const auto lowering = OriginalDeviceNativeLossObserverContract::lowering(backend());
    if (!lowering.bindingAvailable)
        return preparationStatus(lowering.diagnostic);
    return preparationStatus(
        prepareOriginalLossBinding(std::move(quota), [&](const auto& receiver, auto metadata) {
            return bindOriginalObservedNativeLoss(receiver, budget, request, std::move(metadata));
        }));
}

Result<OriginalAllocationAccountingRegistration> GpuDevice::registerOriginalAllocationAccounting(
    const GpuBuffer& resource, const OriginalAllocationAccountingDomain& domain) const noexcept
{
    return registerOriginalAllocationAccountingImpl<GpuBuffer>(resource, domain);
}

Result<OriginalAllocationAccountingRegistration> GpuDevice::registerOriginalAllocationAccounting(
    const GpuTexture& resource, const OriginalAllocationAccountingDomain& domain) const noexcept
{
    return registerOriginalAllocationAccountingImpl<GpuTexture>(resource, domain);
}

Result<OriginalAllocationAccountingRegistration> GpuDevice::registerOriginalAllocationAccounting(
    const GpuMemoryHeap& resource, const OriginalAllocationAccountingDomain& domain) const noexcept
{
    return registerOriginalAllocationAccountingImpl<GpuMemoryHeap>(resource, domain);
}

Status GpuDevice::bindOriginalPoolAllocationReceipt(GpuBuffer& resource,
    std::shared_ptr<const OriginalPoolAllocationReceipt> receipt) const noexcept
{
    return bindOriginalPoolAllocationReceiptImpl<GpuBuffer>(resource, std::move(receipt));
}

Status GpuDevice::bindOriginalPoolAllocationReceipt(GpuTexture& resource,
    std::shared_ptr<const OriginalPoolAllocationReceipt> receipt) const noexcept
{
    return bindOriginalPoolAllocationReceiptImpl<GpuTexture>(resource, std::move(receipt));
}

Status GpuDevice::bindOriginalPoolAllocationReceipt(GpuMemoryHeap& resource,
    std::shared_ptr<const OriginalPoolAllocationReceipt> receipt) const noexcept
{
    return bindOriginalPoolAllocationReceiptImpl<GpuMemoryHeap>(resource, std::move(receipt));
}

Result<const OriginalPoolAllocationReceipt*> GpuDevice::originalPoolAllocationReceipt(
    const GpuBuffer& resource) const noexcept
{
    return originalPoolAllocationReceiptImpl<GpuBuffer>(resource);
}

Result<const OriginalPoolAllocationReceipt*> GpuDevice::originalPoolAllocationReceipt(
    const GpuTexture& resource) const noexcept
{
    return originalPoolAllocationReceiptImpl<GpuTexture>(resource);
}

Result<const OriginalPoolAllocationReceipt*> GpuDevice::originalPoolAllocationReceipt(
    const GpuMemoryHeap& resource) const noexcept
{
    return originalPoolAllocationReceiptImpl<GpuMemoryHeap>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const GpuBuffer& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<GpuBuffer>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const GpuTexture& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<GpuTexture>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const GpuTextureView& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<GpuTextureView>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const GpuSampler& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<GpuSampler>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const PipelineLayout& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<PipelineLayout>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const RenderPipeline& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<RenderPipeline>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const ComputePipeline& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<ComputePipeline>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const DescriptorArena& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<DescriptorArena>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const DescriptorSet& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<DescriptorSet>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const DescriptorTable& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<DescriptorTable>(resource);
}

const char* GpuDevice::validateOriginalResourceRegistration(
    const QueryPool& resource) const noexcept
{
    return validateOriginalResourceRegistrationImpl<QueryPool>(resource);
}

Result<core::UniquePtr<GpuBuffer>> GpuDevice::completeOriginalResourceCreation(
    core::UniquePtr<GpuBuffer> resource, const GpuTexture* parent)
{
    return completeOriginalResourceCreationImpl<GpuBuffer>(std::move(resource), parent);
}

Result<core::UniquePtr<GpuTexture>> GpuDevice::completeOriginalResourceCreation(
    core::UniquePtr<GpuTexture> resource, const GpuTexture* parent)
{
    return completeOriginalResourceCreationImpl<GpuTexture>(std::move(resource), parent);
}

Result<core::UniquePtr<GpuTextureView>> GpuDevice::completeOriginalResourceCreation(
    core::UniquePtr<GpuTextureView> resource, const GpuTexture* parent)
{
    return completeOriginalResourceCreationImpl<GpuTextureView>(std::move(resource), parent);
}

Result<core::UniquePtr<GpuSampler>> GpuDevice::completeOriginalResourceCreation(
    core::UniquePtr<GpuSampler> resource, const GpuTexture* parent)
{
    return completeOriginalResourceCreationImpl<GpuSampler>(std::move(resource), parent);
}

Result<core::UniquePtr<GpuMemoryHeap>> GpuDevice::createOriginalMemoryHeapImpl(
    void* context, Result<core::UniquePtr<GpuMemoryHeap>> (*factory)(void*))
{
    using HeapResult = Result<core::UniquePtr<GpuMemoryHeap>>;
    if (const auto* id = originalMemoryHeapCreationDiagnostic())
        return HeapResult::failure(id);
    try {
        const bool requested =
            runtime_->registry_ && runtime_->registry_->budget_.heaps.requested();
        std::shared_ptr<OriginalResourceRegistration> record;
        if (requested) {
            auto reservation = reserveOriginalRegistrationRecord(
                OriginalRegisteredResourceKind::MemoryHeap, {}, nullptr, 0u);
            if (!reservation)
                return HeapResult::failure(reservation.status());
            record = std::move(reservation).takeValue();
        }
        auto candidate = factory(context);
        if (!candidate)
            return HeapResult::failure(candidate.status());
        auto heap = std::move(candidate).takeValue();
        if (!heap)
            return HeapResult::failure("RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        if (!requested)
            return HeapResult::success(std::move(heap));
        if (!heap->id().isValid() || heap->originalRegistration_.record_)
            return HeapResult::failure("RHI-ORIGINAL-REGISTRATION-CANDIDATE-IDENTITY");
        if (const auto* id = originalMemoryHeapCreationDiagnostic())
            return HeapResult::failure(id);
        record->object_ = heap.get();
        record->id_ = heap->id().value;
        if (const auto* id = record->validate())
            return HeapResult::failure(id);
        heap->originalRegistration_.record_ = std::move(record);
        return HeapResult::success(std::move(heap));
    } catch (const std::bad_alloc&) {
        return HeapResult::failure("RHI-ORIGINAL-REGISTRATION-ALLOCATION");
    }
}

Status GpuDevice::prepareOriginalTypedNativeLossRegistration(
    const OriginalTypedNativeLossJoinRequest& request,
    const OriginalResourceRegistrationBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    const OriginalDeviceNativeLossObservation& loss)
{
    if (const auto* id = OriginalTypedNativeLossJoinContract::validate(request, budget))
        return preparationStatus(id);
    if (budget.queryNativeLoss.requested()) {
        if (const auto* id = OriginalQueryNativeLossJoinContract::validate(budget))
            return preparationStatus(id);
        const auto query = OriginalQueryNativeLossJoinContract::lowering(backend());
        if (!query.nativeSourceAvailable)
            return preparationStatus(query.diagnostic);
    }
    if (budget.samplerNativeLoss.requested()) {
        if (const auto* id =
                OriginalSamplerNativeLossJoinContract::validateRegistration(budget, 3u))
            return preparationStatus(id);
        const auto sampler = OriginalSamplerNativeLossJoinContract::lowering(backend(), 3u);
        if (!sampler.nativeSourceAvailable)
            return preparationStatus(sampler.diagnostic);
    }
    const auto decision =
        OriginalTypedNativeLossJoinContract::lowering(backend(), request.contractVersion);
    if (!decision.registrationAvailable)
        return preparationStatus(decision.diagnostic);
    if (const auto* id = validateOriginalDeviceNativeLoss(loss))
        return preparationStatus(id);
    if (!quota
        || core::SharedOwnerProjection::overlapsOwner(
            quota, runtime_->lossBinding_->originalMetadataQuota()))
        return preparationStatus("RHI-ORIGINAL-TYPED-LOSS-QUOTA-DOMAIN");
    return preparationStatus(
        prepareOriginalResourceRegistrationImpl(budget, std::move(quota), runtime_->lossBinding_));
}

Status GpuDevice::prepareOriginalDescriptorNativeLossRegistration(
    const OriginalTypedNativeLossJoinRequest& request,
    const OriginalResourceRegistrationBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    const OriginalDeviceNativeLossObservation& loss)
{
    using Contract = OriginalDescriptorNativeLossRegistrationContract;
    if (const auto* id = Contract::validate(request, budget))
        return preparationStatus(id);
    const auto decision = Contract::lowering(backend(), request.contractVersion);
    if (!decision.registrationAvailable)
        return preparationStatus(decision.diagnostic);
    if (const auto* id = validateOriginalDeviceNativeLoss(loss))
        return preparationStatus(id);
    if (!quota || loss.overlapsMetadataOwner(quota))
        return preparationStatus("RHI-ORIGINAL-DESCRIPTOR-LOSS-QUOTA-DOMAIN");
    return preparationStatus(
        prepareOriginalResourceRegistrationImpl(budget, std::move(quota), runtime_->lossBinding_));
}

const char* GpuDevice::prepareOriginalResourceRegistrationImpl(
    const OriginalResourceRegistrationBudget& budget,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    std::weak_ptr<const OriginalDeviceNativeLossBinding> loss)
{
    if (budget.samplerNativeLoss.requested()) {
        if (loss.expired())
            return "RHI-ORIGINAL-SYNC-SAMPLER-LOSS-SUBSCRIPTION";
        if (const auto* id =
                OriginalSamplerNativeLossJoinContract::validateRegistration(budget, 3u))
            return id;
        const auto sampler = OriginalSamplerNativeLossJoinContract::lowering(backend(), 3u);
        if (!sampler.nativeSourceAvailable)
            return sampler.diagnostic;
    }
    if (budget.queries.requested()) {
        if (const auto* id =
                OriginalResourceRegistrationContract::queryLowering(backend(), budget.queries)
                    .diagnostic)
            return id;
        if (runtime_->lossBinding_ || !loss.expired() || budget.queryNativeLoss.requested()) {
            if (!OriginalResourceRegistrationContract::joinsQueryNativeLoss(budget))
                return "RHI-ORIGINAL-QUERY-NATIVE-LOSS-JOIN-UNAVAILABLE";
            if (const auto* id = OriginalQueryNativeLossJoinContract::validate(budget))
                return id;
            const auto decision = OriginalQueryNativeLossJoinContract::lowering(backend());
            if (!decision.nativeSourceAvailable)
                return decision.diagnostic;
            const auto subscription = loss.lock();
            if (!subscription
                || !core::SharedOwnerProjection::sameOwner(subscription, runtime_->lossBinding_))
                return "RHI-ORIGINAL-QUERY-LOSS-SUBSCRIPTION";
        }
    }
    if (budget.heaps.requested()) {
        if (const auto* id =
                OriginalResourceRegistrationContract::heapLowering(backend(), budget.heaps)
                    .diagnostic)
            return id;
        if (runtime_->lossBinding_ || !loss.expired())
            return "RHI-ORIGINAL-HEAP-NATIVE-LOSS-JOIN-UNAVAILABLE";
    }
    if (!runtime_->lifetime_)
        return "RHI-ORIGINAL-REGISTRATION-DEVICE-UNPREPARED";
    if (const auto* id = runtime_->lifetime_->validate())
        return id;
    if (!quota || quota->limitBytes() != budget.maxCpuMetadataBytes
        || quota.get() == runtime_->lifetime_->quota_.get())
        return "RHI-ORIGINAL-REGISTRATION-QUOTA";
    if (runtime_->registry_)
        return "RHI-ORIGINAL-REGISTRATION-ALREADY-PREPARED";
    if (const auto current = availability(); !current.active())
        return current.diagnosticId;
    try {
        core::CpuMemoryQuotaScope scope(quota);
        auto registry = core::makeShared<OriginalResourceRegistrationRegistry>(
            OriginalResourceRegistrationRegistry::ConstructionKey{},
            this,
            runtime_->lifetime_,
            originalDeviceLifetimeTicket(),
            budget,
            std::move(quota),
            std::move(loss));
        if (const auto* id = registry->validate())
            return id;
        runtime_->registry_ = std::move(registry);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "RHI-ORIGINAL-REGISTRATION-ALLOCATION";
    }
}

Status GpuDevice::prepareOriginalResourceRegistration(
    const OriginalResourceRegistrationBudget& budget, std::shared_ptr<core::CpuMemoryQuota> quota)
{
    if (const auto* id = OriginalResourceRegistrationContract::validateIntent(budget))
        return preparationStatus(id);
    if (const auto* id =
            OriginalResourceRegistrationContract::lowering(backend(), budget.contractVersion)
                .diagnostic)
        return preparationStatus(id);
    return preparationStatus(prepareOriginalResourceRegistrationImpl(budget, std::move(quota), {}));
}

Result<std::shared_ptr<OriginalResourceRegistration>> GpuDevice::reserveOriginalRegistrationRecord(
    OriginalRegisteredResourceKind kind,
    const std::shared_ptr<OriginalResourceRegistration>& parent,
    const void* object,
    std::uint64_t id,
    core::LifetimeEpoch::Ticket epoch)
{
    using RegistrationResult = Result<std::shared_ptr<OriginalResourceRegistration>>;
    if (!runtime_->registry_)
        return RegistrationResult::failure("RHI-ORIGINAL-REGISTRATION-UNPREPARED");
    using Contract = OriginalResourceRegistrationContract;
    auto* capacity = runtime_->registry_->capacity(kind);
    if (!capacity || capacity->used() >= capacity->capacity()) {
        return RegistrationResult::failure("RHI-ORIGINAL-REGISTRATION-KIND-CAPACITY");
    }
    if (Contract::ownerCount(kind, runtime_->registry_->budget_.contractVersion)
        > runtime_->registry_->owners_.capacity() - runtime_->registry_->owners_.used()) {
        return RegistrationResult::failure("RHI-ORIGINAL-REGISTRATION-OWNER-CAPACITY");
    }
    const auto generation = runtime_->registry_->generations_.tryAcquire();
    if (!generation) {
        return RegistrationResult::failure("RHI-ORIGINAL-REGISTRATION-GENERATION-EXHAUSTED");
    }
    core::CpuMemoryQuotaScope scope(runtime_->registry_->quota_);
    auto record = core::makeShared<OriginalResourceRegistration>(
        OriginalResourceRegistration::ConstructionKey{},
        runtime_->registry_,
        object,
        id,
        kind,
        generation,
        parent,
        std::move(epoch));
    if (!record->kindCapacity_.charged()) {
        return RegistrationResult::failure("RHI-ORIGINAL-REGISTRATION-KIND-CAPACITY");
    }
    if (!record->ownerCapacity_.charged()) {
        return RegistrationResult::failure("RHI-ORIGINAL-REGISTRATION-OWNER-CAPACITY");
    }
    return RegistrationResult::success(std::move(record));
}

const char* GpuDevice::diagnoseOriginalRuntimeLengthInterval(
    const OriginalDescriptorBufferIntervalRequest& request,
    const std::shared_ptr<ComputePipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalDescriptorBufferIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeLengthIntervalImpl<ComputePipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalRuntimeLengthInterval(
    const OriginalDescriptorBufferIntervalRequest& request,
    const std::shared_ptr<RenderPipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalDescriptorBufferIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeLengthIntervalImpl<RenderPipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalRuntimeLengthInterval(
    const OriginalDescriptorBufferIntervalRequest& request,
    const std::shared_ptr<const ComputePipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalDescriptorBufferIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeLengthIntervalImpl<const ComputePipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalRuntimeLengthInterval(
    const OriginalDescriptorBufferIntervalRequest& request,
    const std::shared_ptr<const RenderPipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalDescriptorBufferIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeLengthIntervalImpl<const RenderPipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalRuntimeProfileBufferInterval(
    const OriginalDescriptorBufferIntervalRequest& request,
    const std::shared_ptr<ComputePipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalDescriptorBufferIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeProfileBufferIntervalImpl<ComputePipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalRuntimeProfileBufferInterval(
    const OriginalDescriptorBufferIntervalRequest& request,
    const std::shared_ptr<RenderPipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalDescriptorBufferIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeProfileBufferIntervalImpl<RenderPipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalRuntimeProfileBufferInterval(
    const OriginalDescriptorBufferIntervalRequest& request,
    const std::shared_ptr<const ComputePipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalDescriptorBufferIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeProfileBufferIntervalImpl<const ComputePipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalRuntimeProfileBufferInterval(
    const OriginalDescriptorBufferIntervalRequest& request,
    const std::shared_ptr<const RenderPipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalDescriptorBufferIntervalObservation& output) const noexcept
{
    return diagnoseOriginalRuntimeProfileBufferIntervalImpl<const RenderPipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalTargetMemoryBufferInterval(
    const OriginalTargetMemoryIntervalRequest& request,
    const std::shared_ptr<ComputePipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalTargetMemoryIntervalObservation& output) const noexcept
{
    return diagnoseOriginalTargetMemoryBufferIntervalImpl<ComputePipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalTargetMemoryBufferInterval(
    const OriginalTargetMemoryIntervalRequest& request,
    const std::shared_ptr<RenderPipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalTargetMemoryIntervalObservation& output) const noexcept
{
    return diagnoseOriginalTargetMemoryBufferIntervalImpl<RenderPipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalTargetMemoryBufferInterval(
    const OriginalTargetMemoryIntervalRequest& request,
    const std::shared_ptr<const ComputePipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalTargetMemoryIntervalObservation& output) const noexcept
{
    return diagnoseOriginalTargetMemoryBufferIntervalImpl<const ComputePipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalTargetMemoryBufferInterval(
    const OriginalTargetMemoryIntervalRequest& request,
    const std::shared_ptr<const RenderPipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
    std::uint32_t set,
    std::uint32_t binding,
    const DescriptorBufferBindingRange& range,
    std::uint32_t dynamicOffset,
    OriginalTargetMemoryIntervalObservation& output) const noexcept
{
    return diagnoseOriginalTargetMemoryBufferIntervalImpl<const RenderPipeline>(
        request, pipeline, buffer, set, binding, range, dynamicOffset, output);
}

const char* GpuDevice::diagnoseOriginalFiniteTargetMemoryDescriptorSource(
    const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<ComputePipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteTargetMemoryDescriptorSourceImpl<ComputePipeline>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::diagnoseOriginalFiniteTargetMemoryDescriptorSource(
    const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<RenderPipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteTargetMemoryDescriptorSourceImpl<RenderPipeline>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::diagnoseOriginalFiniteTargetMemoryDescriptorSource(
    const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<const ComputePipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteTargetMemoryDescriptorSourceImpl<const ComputePipeline>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::diagnoseOriginalFiniteTargetMemoryDescriptorSource(
    const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<const RenderPipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteTargetMemoryDescriptorSourceImpl<const RenderPipeline>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::beginOriginalFiniteTargetMemoryDescriptorWrite(DescriptorSet& object,
    const std::shared_ptr<ComputePipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const OriginalFiniteTargetMemoryWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalFiniteTargetMemoryDescriptorWriteImpl<ComputePipeline>(
        object, pipeline, set, writes, count, request, quotas);
}

const char* GpuDevice::beginOriginalFiniteTargetMemoryDescriptorWrite(DescriptorSet& object,
    const std::shared_ptr<RenderPipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const OriginalFiniteTargetMemoryWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalFiniteTargetMemoryDescriptorWriteImpl<RenderPipeline>(
        object, pipeline, set, writes, count, request, quotas);
}

const char* GpuDevice::beginOriginalWholeDescriptorWrite(DescriptorSet& object,
    const std::shared_ptr<ComputePipeline>& pipeline,
    std::uint32_t set,
    const OriginalWholeDescriptorBufferWrite* writes,
    std::size_t count,
    const OriginalWholeDescriptorWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalWholeDescriptorWriteImpl<ComputePipeline>(
        object, pipeline, set, writes, count, request, quotas);
}

const char* GpuDevice::beginOriginalWholeDescriptorWrite(DescriptorSet& object,
    const std::shared_ptr<RenderPipeline>& pipeline,
    std::uint32_t set,
    const OriginalWholeDescriptorBufferWrite* writes,
    std::size_t count,
    const OriginalWholeDescriptorWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalWholeDescriptorWriteImpl<RenderPipeline>(
        object, pipeline, set, writes, count, request, quotas);
}

const char* GpuDevice::beginOriginalGeneralDescriptorWrite(DescriptorSet& object,
    const std::shared_ptr<ComputePipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandResourceSources>& sources,
    std::uint32_t set,
    const OriginalCommandDescriptorSetElement* elements,
    std::size_t count,
    const OriginalGeneralDescriptorWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalGeneralDescriptorWriteImpl<ComputePipeline>(
        object, pipeline, sources, set, elements, count, request, quotas);
}

const char* GpuDevice::beginOriginalGeneralDescriptorWrite(DescriptorSet& object,
    const std::shared_ptr<RenderPipeline>& pipeline,
    const std::shared_ptr<const OriginalCommandResourceSources>& sources,
    std::uint32_t set,
    const OriginalCommandDescriptorSetElement* elements,
    std::size_t count,
    const OriginalGeneralDescriptorWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalGeneralDescriptorWriteImpl<RenderPipeline>(
        object, pipeline, sources, set, elements, count, request, quotas);
}

const char* GpuDevice::diagnoseOriginalFiniteDescriptorSource(
    const OriginalFiniteDescriptorSourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<ComputePipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteDescriptorSourceImpl<ComputePipeline,
        OriginalFiniteDescriptorSourceDiagnosticRequest>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::diagnoseOriginalFiniteDescriptorSource(
    const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<ComputePipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteDescriptorSourceImpl<ComputePipeline,
        OriginalFiniteTargetMemorySourceDiagnosticRequest>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::diagnoseOriginalFiniteDescriptorSource(
    const OriginalFiniteDescriptorSourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<RenderPipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteDescriptorSourceImpl<RenderPipeline,
        OriginalFiniteDescriptorSourceDiagnosticRequest>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::diagnoseOriginalFiniteDescriptorSource(
    const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<RenderPipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteDescriptorSourceImpl<RenderPipeline,
        OriginalFiniteTargetMemorySourceDiagnosticRequest>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::diagnoseOriginalFiniteDescriptorSource(
    const OriginalFiniteDescriptorSourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<const ComputePipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteDescriptorSourceImpl<const ComputePipeline,
        OriginalFiniteDescriptorSourceDiagnosticRequest>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::diagnoseOriginalFiniteDescriptorSource(
    const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<const ComputePipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteDescriptorSourceImpl<const ComputePipeline,
        OriginalFiniteTargetMemorySourceDiagnosticRequest>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::diagnoseOriginalFiniteDescriptorSource(
    const OriginalFiniteDescriptorSourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<const RenderPipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteDescriptorSourceImpl<const RenderPipeline,
        OriginalFiniteDescriptorSourceDiagnosticRequest>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::diagnoseOriginalFiniteDescriptorSource(
    const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
    const DescriptorSet& object,
    const std::shared_ptr<const RenderPipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    return diagnoseOriginalFiniteDescriptorSourceImpl<const RenderPipeline,
        OriginalFiniteTargetMemorySourceDiagnosticRequest>(
        request, object, pipeline, set, writes, count, quota);
}

const char* GpuDevice::beginOriginalFiniteDescriptorWrite(DescriptorSet& object,
    const std::shared_ptr<ComputePipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const OriginalFiniteDescriptorWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalFiniteDescriptorWriteImpl<ComputePipeline,
        OriginalFiniteDescriptorWriteRequest>(
        object, pipeline, set, writes, count, request, quotas);
}

const char* GpuDevice::beginOriginalFiniteDescriptorWrite(DescriptorSet& object,
    const std::shared_ptr<ComputePipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const OriginalFiniteTargetMemoryWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalFiniteDescriptorWriteImpl<ComputePipeline,
        OriginalFiniteTargetMemoryWriteRequest>(
        object, pipeline, set, writes, count, request, quotas);
}

const char* GpuDevice::beginOriginalFiniteDescriptorWrite(DescriptorSet& object,
    const std::shared_ptr<RenderPipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const OriginalFiniteDescriptorWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalFiniteDescriptorWriteImpl<RenderPipeline,
        OriginalFiniteDescriptorWriteRequest>(
        object, pipeline, set, writes, count, request, quotas);
}

const char* GpuDevice::beginOriginalFiniteDescriptorWrite(DescriptorSet& object,
    const std::shared_ptr<RenderPipeline>& pipeline,
    std::uint32_t set,
    const OriginalFiniteDescriptorBufferWrite* writes,
    std::size_t count,
    const OriginalFiniteTargetMemoryWriteRequest& request,
    const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const
{
    return beginOriginalFiniteDescriptorWriteImpl<RenderPipeline,
        OriginalFiniteTargetMemoryWriteRequest>(
        object, pipeline, set, writes, count, request, quotas);
}

Result<core::UniquePtr<PipelineLayout>> GpuDevice::createPipelineLayout(
    const PipelineLayoutDesc& desc)
{
    return createOrdinaryObject<PipelineLayout>(
        [&] {
            return executePipelineLayoutCreation(desc);
        },
        DiagnosticOperation::PipelineCreation);
}

Result<core::UniquePtr<RenderPipeline>> GpuDevice::createRenderPipeline(
    const RenderPipelineDesc& desc)
{
    return createOrdinaryObject<RenderPipeline>(
        [&] {
            return executeRenderPipelineCreation(desc);
        },
        DiagnosticOperation::PipelineCreation);
}

Result<core::UniquePtr<ComputePipeline>> GpuDevice::createComputePipeline(
    const ComputePipelineDesc& desc)
{
    return createOrdinaryObject<ComputePipeline>(
        [&] {
            return executeComputePipelineCreation(desc);
        },
        DiagnosticOperation::PipelineCreation);
}

Result<core::UniquePtr<PipelineLayout>> GpuDevice::createOriginalPipelineLayout(
    const PipelineLayoutDesc& desc)
{
    using LayoutResult = Result<core::UniquePtr<PipelineLayout>>;
    const auto invoke = [&]() -> LayoutResult {
        try {
            auto reservation = reserveOriginalPipelineRegistration(
                OriginalRegisteredResourceKind::PipelineLayout, {});
            if (!reservation)
                return LayoutResult::failure(reservation.status());
            auto record = std::move(reservation).takeValue();
            if (const auto current = availability(); !current.active())
                return LayoutResult::failure(Status::failure(current.diagnosticId,
                    {{DiagnosticContextField::DeviceGeneration, current.generation}}));
            auto creation = executePipelineLayoutCreation(desc);
            if (!creation)
                return LayoutResult::failure(creation.status());
            auto candidate = std::move(creation).takeValue();
            if (!candidate)
                return LayoutResult::failure("RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
            if (candidate->originalRegistration_.record_)
                return LayoutResult::failure("RHI-ORIGINAL-REGISTRATION-CANDIDATE-IDENTITY");
            record->object_ = candidate.get();
            if (const auto* id = record->validate())
                return LayoutResult::failure(id);
            candidate->originalRegistration_.record_ = std::move(record);
            return LayoutResult::success(std::move(candidate));
        } catch (const std::bad_alloc&) {
            return LayoutResult::failure("RHI-ORIGINAL-REGISTRATION-ALLOCATION");
        }
    };
    auto result = invoke();
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::PipelineCreation);
    return result;
}

Result<core::UniquePtr<RenderPipeline>> GpuDevice::createOriginalRenderPipeline(
    const RenderPipelineDesc& desc, const std::shared_ptr<PipelineLayout>& layout)
{
    auto result = createOriginalPipeline<RenderPipeline>(desc,
        layout,
        OriginalRegisteredResourceKind::GraphicsPipeline,
        [&](const RenderPipelineDesc& frozen) {
            return executeRenderPipelineCreation(frozen);
        });
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::PipelineCreation);
    return result;
}

Result<core::UniquePtr<ComputePipeline>> GpuDevice::createOriginalComputePipeline(
    const ComputePipelineDesc& desc, const std::shared_ptr<PipelineLayout>& layout)
{
    auto result = createOriginalPipeline<ComputePipeline>(desc,
        layout,
        OriginalRegisteredResourceKind::ComputePipeline,
        [&](const ComputePipelineDesc& frozen) {
            return executeComputePipelineCreation(frozen);
        });
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::PipelineCreation);
    return result;
}

Result<core::UniquePtr<ComputePipeline>> GpuDevice::createOriginalArtifactComputePipeline(
    const std::shared_ptr<const OriginalComputePipelineCreation>& creation,
    OriginalAcceptedPipelineFactoryBudget budget,
    const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota)
{
    auto result = createOriginalAcceptedArtifactPipeline<ComputePipeline,
        OriginalAcceptedComputePipelineFactoryContract>(creation,
        budget,
        wrapperQuota,
        5u,
        "RHI-ACCEPTED-COMPUTE-FACTORY-REGISTRY-VERSION",
        "RHI-ACCEPTED-COMPUTE-FACTORY-QUOTA",
        "RHI-ACCEPTED-COMPUTE-FACTORY-QUOTA-DOMAIN",
        OriginalRegisteredResourceKind::ComputePipeline,
        [&](const ComputePipelineDesc& frozen) {
            return createAcceptedOriginalComputePipeline(frozen, creation, wrapperQuota);
        });
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::PipelineCreation);
    return result;
}

Result<core::UniquePtr<RenderPipeline>> GpuDevice::createOriginalArtifactGraphicsPipeline(
    const std::shared_ptr<const OriginalGraphicsPipelineCreation>& creation,
    OriginalAcceptedPipelineFactoryBudget budget,
    const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota)
{
    auto result = createOriginalAcceptedArtifactPipeline<RenderPipeline,
        OriginalAcceptedGraphicsPipelineFactoryContract>(creation,
        budget,
        wrapperQuota,
        6u,
        "RHI-ACCEPTED-GRAPHICS-FACTORY-REGISTRY-VERSION",
        "RHI-ACCEPTED-GRAPHICS-FACTORY-QUOTA",
        "RHI-ACCEPTED-GRAPHICS-FACTORY-QUOTA-DOMAIN",
        OriginalRegisteredResourceKind::GraphicsPipeline,
        [&](const RenderPipelineDesc& frozen) {
            return createAcceptedOriginalGraphicsPipeline(frozen, creation, wrapperQuota);
        });
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::PipelineCreation);
    return result;
}

Result<core::UniquePtr<ComputePipeline>> GpuDevice::createOriginalTableExpansionComputePipeline(
    const std::shared_ptr<const OriginalComputePipelineCreation>& creation,
    OriginalAcceptedTableExpansionPipelineBudget budget,
    const std::shared_ptr<core::CpuMemoryQuota>& quota)
{
    auto result = createOriginalAcceptedArtifactPipeline<ComputePipeline,
        OriginalAcceptedTableExpansionPipelineContract,
        true>(creation,
        budget,
        quota,
        8u,
        "RHI-ORIGINAL-TABLE-FACTORY-REGISTRY-VERSION",
        "RHI-ORIGINAL-TABLE-FACTORY-QUOTA",
        "RHI-ORIGINAL-TABLE-FACTORY-QUOTA-DOMAIN",
        OriginalRegisteredResourceKind::ComputePipeline,
        [&](const ComputePipelineDesc& frozen) {
            return createAcceptedOriginalComputePipeline(frozen, creation, quota);
        });
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::PipelineCreation);
    return result;
}

Result<core::UniquePtr<RenderPipeline>> GpuDevice::createOriginalTableExpansionGraphicsPipeline(
    const std::shared_ptr<const OriginalGraphicsPipelineCreation>& creation,
    OriginalAcceptedTableExpansionPipelineBudget budget,
    const std::shared_ptr<core::CpuMemoryQuota>& quota)
{
    auto result = createOriginalAcceptedArtifactPipeline<RenderPipeline,
        OriginalAcceptedTableExpansionPipelineContract,
        true>(creation,
        budget,
        quota,
        8u,
        "RHI-ORIGINAL-TABLE-FACTORY-REGISTRY-VERSION",
        "RHI-ORIGINAL-TABLE-FACTORY-QUOTA",
        "RHI-ORIGINAL-TABLE-FACTORY-QUOTA-DOMAIN",
        OriginalRegisteredResourceKind::GraphicsPipeline,
        [&](const RenderPipelineDesc& frozen) {
            return createAcceptedOriginalGraphicsPipeline(frozen, creation, quota);
        });
    if (!result)
        reportDiagnostic(result.status(), DiagnosticOperation::PipelineCreation);
    return result;
}

Result<std::shared_ptr<const OriginalComputePipelineCreation>>
GpuDevice::createOriginalSynchronousComputeCreation(
    const std::shared_ptr<const OriginalSingleEntryPipelineInput>& input,
    const std::shared_ptr<PipelineLayout>& layout,
    const ComputePipelineDesc& desc,
    const OriginalSynchronousComputeCreationBudget& budget,
    const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
    const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota)
{
    using CreationResult = Result<std::shared_ptr<const OriginalComputePipelineCreation>>;
    if (const auto* id = OriginalSynchronousComputeCreationContract::validateBudget(budget))
        return CreationResult::failure(
            preparationStatus(id, DiagnosticOperation::PipelineCreation));
    if (const auto current = availability(); !current.active())
        return CreationResult::failure(
            preparationStatus(current.diagnosticId, DiagnosticOperation::PipelineCreation));
    try {
        auto result = executeOriginalSynchronousComputeCreation(
            input, layout, desc, budget, ownerQuota, nativeQuota);
        if (!result)
            return CreationResult::failure(
                preparationStatus(result.status(), DiagnosticOperation::PipelineCreation));
        if (!result.value())
            throw core::DiagnosticError("RHI-SYNC-COMPUTE-CREATION-NULL-SUCCESS");
        return result;
    } catch (const std::bad_alloc&) {
        return CreationResult::failure(preparationStatus(
            "RHI-SYNC-COMPUTE-CREATION-ALLOCATION", DiagnosticOperation::PipelineCreation));
    }
}

Result<std::shared_ptr<const OriginalGraphicsPipelineCreation>>
GpuDevice::createOriginalSynchronousGraphicsCreation(
    const std::shared_ptr<const OriginalGraphicsPipelineInput>& input,
    const std::shared_ptr<PipelineLayout>& layout,
    const RenderPipelineDesc& desc,
    const OriginalSynchronousGraphicsCreationBudget& budget,
    const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
    const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota)
{
    using CreationResult = Result<std::shared_ptr<const OriginalGraphicsPipelineCreation>>;
    if (const auto* id = OriginalSynchronousGraphicsCreationContract::validateBudget(budget))
        return CreationResult::failure(
            preparationStatus(id, DiagnosticOperation::PipelineCreation));
    if (const auto current = availability(); !current.active())
        return CreationResult::failure(
            preparationStatus(current.diagnosticId, DiagnosticOperation::PipelineCreation));
    try {
        auto result = executeOriginalSynchronousGraphicsCreation(
            input, layout, desc, budget, ownerQuota, nativeQuota);
        if (!result)
            return CreationResult::failure(
                preparationStatus(result.status(), DiagnosticOperation::PipelineCreation));
        if (!result.value())
            throw core::DiagnosticError("RHI-SYNC-GRAPHICS-CREATION-NULL-SUCCESS");
        return result;
    } catch (const std::bad_alloc&) {
        return CreationResult::failure(preparationStatus(
            "RHI-SYNC-GRAPHICS-CREATION-ALLOCATION", DiagnosticOperation::PipelineCreation));
    }
}

Result<std::shared_ptr<const OriginalComputePipelineCreation>>
GpuDevice::executeOriginalSynchronousComputeCreation(
    const std::shared_ptr<const OriginalSingleEntryPipelineInput>&,
    const std::shared_ptr<PipelineLayout>&,
    const ComputePipelineDesc&,
    const OriginalSynchronousComputeCreationBudget& budget,
    const std::shared_ptr<core::CpuMemoryQuota>&,
    const std::shared_ptr<core::CpuMemoryQuota>&)
{
    return Result<std::shared_ptr<const OriginalComputePipelineCreation>>::failure(
        OriginalSynchronousComputeCreationContract::lowering(backend(), budget, {}).diagnostic);
}

Result<std::shared_ptr<const OriginalGraphicsPipelineCreation>>
GpuDevice::executeOriginalSynchronousGraphicsCreation(
    const std::shared_ptr<const OriginalGraphicsPipelineInput>&,
    const std::shared_ptr<PipelineLayout>&,
    const RenderPipelineDesc&,
    const OriginalSynchronousGraphicsCreationBudget& budget,
    const std::shared_ptr<core::CpuMemoryQuota>&,
    const std::shared_ptr<core::CpuMemoryQuota>&)
{
    return Result<std::shared_ptr<const OriginalGraphicsPipelineCreation>>::failure(
        OriginalSynchronousGraphicsCreationContract::lowering(backend(), budget, {}).diagnostic);
}

void GpuDevice::bindSubmissionQueue(GpuQueue& queue) const
{
    if (queue.device_ && queue.device_ != this)
        throw core::DiagnosticError("RHI-QUEUE-FOREIGN-DEVICE-DOMAIN");
    queue.device_ = this;
}

} // namespace arp::rhi
