#include "core/math/unsigned_range.h"
#include "rhi/frontend/bindless/bindless_compute_binding.h"
#include "rhi/frontend/bindless/bindless_graphics_binding.h"
#include "rhi/frontend/bindless/bindless_graphics_execution.h"
#include "rhi/frontend/bindless/bindless_image_and_indirect_validation.h"
#include "rhi/frontend/bindless/bindless_indirect_packet.h"
#include "rhi/frontend/bindless/bindless_mixed_entry_flow.h"
#include "rhi/frontend/bindless/bindless_root_execution.h"
#include "rhi/frontend/bindless/bindless_root_fence_execution.h"
#include "rhi/frontend/bindless/bindless_root_sequence.h"
#include "rhi/frontend/bindless/bindless_shader_package.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/frontend/bindless/bindless_snapshot_allocation.h"
#include "rhi/frontend/bindless/bindless_snapshot_metadata.h"
#include "rhi/frontend/bindless/bindless_workload_device_preflight.h"
#include "rhi/frontend/command/command_geometry_content.h"
#include "rhi/frontend/descriptor/descriptor_resource_validation.h"
#include "rhi/frontend/model/command_indirect_commands.h"
#include "rhi/frontend/resource/completed_depth_read_input.h"
#include "rhi/frontend/resource/completed_depth_texture_source.h"
#include "rhi/gpu_bindless.h"
#include "rhi/gpu_extensions.h"
#include "rhi/semantics/bindless_original_execution_lowering.h"
#include "rhi/semantics/bindless_original_preparation_lowering.h"
#include "rhi/semantics/command_lowering.h"

#include <algorithm>
#include <cassert>
#include <limits>
#include <utility>

namespace arp::rhi {

std::shared_ptr<const BindlessAuthorization> BindlessCrossExtension::authorize(
    std::shared_ptr<const BindlessShaderPackage> package,
    const BindlessSnapshot& snapshot,
    core::pmr::String& diagnostic) const
{
    diagnostic.clear();
    if (!package) {
        diagnostic = "RHI-BINDLESS-AUTHORIZATION-PACKAGE-MISSING";
        return {};
    }
    if (!package->sharedOwnerMatches(package)) {
        diagnostic = "RHI-BINDLESS-AUTHORIZATION-PACKAGE-OWNER-MISMATCH";
        return {};
    }
    const auto validation = snapshot.validatePackage(*this, package->artifact());
    if (!validation.success) {
        diagnostic = validation.diagnostics;
        return {};
    }
    const auto issuance = validateAuthorization(*package, snapshot);
    if (!issuance.success) {
        diagnostic = issuance.diagnostics;
        return {};
    }
    return core::makeShared<BindlessAuthorization>(BindlessAuthorization::ConstructionKey{},
        this,
        lifetime_.ticket(),
        std::move(package),
        snapshot.plan());
}

core::UniquePtr<ComputePipeline> BindlessCrossExtension::createComputePipeline(
    std::shared_ptr<const BindlessAuthorization>,
    core::StringView,
    core::pmr::String& diagnostic) const
{
    diagnostic = "RHI-BINDLESS-PIPELINE-EXECUTION-UNAVAILABLE";
    return {};
}

core::UniquePtr<RenderPipeline> BindlessCrossExtension::createRenderPipeline(
    std::shared_ptr<const BindlessAuthorization>,
    const RenderPipelineDesc&,
    core::StringView,
    core::StringView,
    core::pmr::String& diagnostic) const
{
    diagnostic = "RHI-BINDLESS-PIPELINE-EXECUTION-UNAVAILABLE";
    return {};
}

core::UniquePtr<RenderPipeline> BindlessCrossExtension::createRenderPipeline(
    std::shared_ptr<const BindlessAuthorization>,
    const RenderPipelineDesc&,
    core::StringView,
    core::StringView,
    const BindlessGraphicsPushRequest& request,
    core::pmr::String& diagnostic) const
{
    const auto* id = request.diagnostic();
    diagnostic = id ? id : "RHI-BINDLESS-GRAPHICS-PUSH-PIPELINE-UNAVAILABLE";
    return {};
}

std::uint64_t BindlessCrossExtension::queryOriginalInitializedBufferAllocation(GpuDevice& device,
    const BufferDesc& desc,
    std::uint32_t contentVersion,
    const char*& diagnostic) const
{
    diagnostic = nullptr;
    const auto lowering =
        OriginalHostGeometryContentContract::lowering(device.backend(), contentVersion);
    if (!lowering.initializationAvailable || lowering.diagnostic) {
        diagnostic = lowering.diagnostic;
        return 0u;
    }
    if (device.queryInterface(kExtensionBindlessCross) != this) {
        diagnostic = "RHI-HOST-INITIALIZED-BUFFER-DEVICE-ISSUER";
        return 0u;
    }
    if (!desc.sizeBytes || desc.memory != MemoryUsage::CpuToGpu
        || desc.initialState != ResourceState::ShaderRead) {
        diagnostic = "RHI-HOST-GEOMETRY-CONTENT-LAYOUT";
        return 0u;
    }
    const auto bytes = queryOriginalSnapshotBufferAllocation(desc, diagnostic);
    if (diagnostic)
        return 0u;
    if (bytes < desc.sizeBytes) {
        diagnostic = "RHI-HOST-INITIALIZED-BUFFER-ALLOCATION-QUERY";
        return 0u;
    }
    return bytes;
}

std::shared_ptr<const OriginalInitializedGeometrySource>
BindlessCrossExtension::prepareOriginalInitializedBuffer(GpuDevice& device,
    const OriginalInitializedBufferRequest& request,
    const char*& diagnostic) const
{
    diagnostic = OriginalHostGeometryContentContract::validateDeclaration(
        request.desc, request.byteCount, request.budget);
    if (diagnostic)
        return {};
    if (!request.bytes) {
        diagnostic = "RHI-HOST-GEOMETRY-CONTENT-PAYLOAD";
        return {};
    }
    const auto allocation = queryOriginalInitializedBufferAllocation(
        device, request.desc, request.budget.contractVersion, diagnostic);
    if (diagnostic)
        return {};
    if (allocation > request.budget.maxRetainedBufferBytes) {
        diagnostic = "RHI-HOST-GEOMETRY-CONTENT-BYTE-CAPACITY";
        return {};
    }
    if ((diagnostic = OriginalHostGeometryContentContract::validateQuotas(
             device, request.budget, request.quotas)))
        return {};
    auto actor = prepareOriginalInitializedBufferPayload(device, request, diagnostic);
    if (diagnostic)
        return {};
    if (!actor || !actor->hasQuotaBoundSharedOwner(actor)
        || actor->initializedBytes() != request.byteCount) {
        diagnostic = "RHI-HOST-INITIALIZED-BUFFER-ACTOR";
        return {};
    }
    if ((diagnostic = OriginalCommandBufferLease::validateOriginal(actor->originalLease())))
        return {};
    if ((diagnostic = device.validateOriginalResourceRegistration(
             *actor->originalLease()->originalObject())))
        return {};
    return actor;
}

std::shared_ptr<const OriginalInitializedGeometrySource>
BindlessCrossExtension::prepareOriginalInitializedBufferPayload(
    GpuDevice&, const OriginalInitializedBufferRequest&, const char*& diagnostic) const
{
    diagnostic = "RHI-HOST-INITIALIZED-BUFFER-PAYLOAD-UNAVAILABLE";
    return {};
}

std::shared_ptr<const OriginalBindlessRootExecution>
BindlessCrossExtension::prepareOriginalRootExecution(GpuDevice& device,
    const OriginalBindlessRootExecutionInputs& inputs,
    const OriginalBindlessRootExecutionBudget& budget,
    core::pmr::String& diagnostic) const
{
    diagnostic.clear();
    if (const auto* id = inputs.initializedGraphics.diagnostic()) {
        diagnostic = id;
        return {};
    }
    if (const auto* id = budget.validate()) {
        diagnostic = id;
        return {};
    }
    if (const auto* id = OriginalBindlessInitializedGraphicsContract::validateExecutionBudget(
            device.backend(), inputs.initializedGraphics, budget.closure)) {
        diagnostic = id;
        return {};
    }
    const auto lowering = semantics::OriginalBindlessExecutionLowering::lowering(
        device.backend(), budget.intent.contractVersion);
    if (!lowering.executionAvailable || !lowering.completionAvailable || lowering.diagnostic) {
        diagnostic = lowering.diagnostic;
        return {};
    }
    if (device.queryInterface(kExtensionBindlessCross) != this) {
        diagnostic = "RHI-BINDLESS-ROOT-EXECUTION-DEVICE-ISSUER";
        return {};
    }
    if (!semantics::OriginalBindlessExecutionLowering::capabilityAvailable(
            capabilities(), budget.intent.contractVersion)
        || !capabilities().faultReadbackContractVersion) {
        diagnostic = "RHI-BINDLESS-ROOT-EXECUTION-CAPABILITY";
        return {};
    }
    if (const auto* id = OriginalBindlessInitializedGraphicsContract::validateRootInput(
            inputs.root, inputs.initializedGraphics)) {
        diagnostic = id;
        return {};
    }
    if (const auto* id = OriginalBindlessRootNativeExecutionContract::validateProfile(
            budget.intent, inputs.root->originalSnapshot()->plan(), budget.lifecycle)) {
        diagnostic = id;
        return {};
    }
    if (const auto* id = inputs.roots.validateInitializedSources(inputs.root,
            budget.closure,
            {inputs.geometry,
                inputs.geometryCount,
                inputs.initializedShader,
                inputs.initializedShaderCount})) {
        diagnostic = id;
        return {};
    }
    const bool geometry = OriginalBindlessRootNativeClosureContract::hasInitializedGeometry(
        inputs.roots.closureBudget(inputs.root, budget.closure));
    if (geometry && capabilities().originalInitializedGeometryExecutionContractVersion != 1u) {
        diagnostic = "RHI-BINDLESS-ROOT-EXECUTION-GEOMETRY-CAPABILITY-OR-INPUTS";
        return {};
    }
    const bool produced = budget.intent.contractVersion == 16u;
    if (const auto* id =
            inputs.producedGeometry.validatePublic(inputs.roots, inputs.transaction, produced)) {
        diagnostic = id;
        return {};
    }
    if (produced) {
        if (!inputs.nextRoot || !inputs.finalRoot) {
            diagnostic = "RHI-BINDLESS-PRODUCED-CALLBACK-EXECUTION-INPUTS";
            return {};
        }
    } else if (budget.intent.contractVersion == 12u) {
        const auto flow = OriginalBindlessMixedEntryFlowContract::inspect(
            {inputs.root, inputs.nextRoot, inputs.finalRoot},
            inputs.inventory,
            budget.mixedEntries);
        if (flow.diagnostic) {
            diagnostic = flow.diagnostic;
            return {};
        }
    } else if (inputs.finalRoot) {
        diagnostic = "RHI-BINDLESS-ROOT-EXECUTION-INPUT-SCHEMA";
        return {};
    } else if (budget.intent.contractVersion == 10u) {
        if (const auto* id = OriginalCommandBindlessRootSource::validateOriginal(inputs.nextRoot)) {
            diagnostic = id;
            return {};
        }
        if (const auto* id = OriginalBindlessStorageExecutionContract::validatePair(
                *inputs.root, *inputs.nextRoot)) {
            diagnostic = id;
            return {};
        }
    } else if (inputs.nextRoot) {
        diagnostic = "RHI-BINDLESS-ROOT-EXECUTION-INPUT-SCHEMA";
        return {};
    }
    if (const auto* id =
            OriginalBindlessRootReadbackSequence::inspectInput(inputs.readback, inputs.readbacks)) {
        diagnostic = id;
        return {};
    }
    const std::array roots{inputs.root, inputs.nextRoot, inputs.finalRoot};
    if (!inputs.readback) {
        diagnostic = "RHI-BINDLESS-ROOT-EXECUTION-INPUTS";
        return {};
    }
    if (const auto* id = OriginalBindlessRootSequenceContract::inspectPublicInput(
            inputs.roots, roots, inputs.inventory, inputs.readback->originalProgram())) {
        diagnostic = id;
        return {};
    }
    OriginalBindlessWorkloadDeviceReport resources;
    if (const auto* id = OriginalBindlessWorkloadDevicePreflight::validate(
            inputs.inventory, device, resources, budget.requireWorkloadRetention)) {
        diagnostic = id;
        return {};
    }
    return prepareOriginalRootExecutionPayload(device, inputs, budget, diagnostic);
}

std::shared_ptr<const OriginalBindlessRootExecution>
BindlessCrossExtension::prepareOriginalRootExecutionPayload(GpuDevice&,
    const OriginalBindlessRootExecutionInputs&,
    const OriginalBindlessRootExecutionBudget&,
    core::pmr::String& diagnostic) const
{
    diagnostic = "RHI-BINDLESS-ROOT-EXECUTION-PAYLOAD-UNAVAILABLE";
    return {};
}

std::shared_ptr<const BindlessPreparedComputeBinding> BindlessCrossExtension::prepareComputeBinding(
    std::shared_ptr<const BindlessComputeBindingOwners>,
    const BindlessComputeBindingBudget&,
    core::pmr::String& diagnostic) const
{
    diagnostic = "RHI-BINDLESS-PREPARED-COMPUTE-UNAVAILABLE";
    return {};
}

std::shared_ptr<const OriginalBindlessGraphicsExecution>
BindlessCrossExtension::prepareOriginalGraphicsExecution(GpuDevice& device,
    const OriginalBindlessGraphicsExecutionInputs& inputs,
    const OriginalBindlessGraphicsExecutionBudget& budget,
    core::pmr::String& diagnostic) const
{
    diagnostic.clear();
    const auto fail =
        [&](const char* id) -> std::shared_ptr<const OriginalBindlessGraphicsExecution> {
        diagnostic = id;
        return {};
    };
    if (const auto* id = OriginalBindlessGraphicsExecutionContract::validateBudget(budget))
        return fail(id);
    if (const auto* id = inputs.initializedGraphics.diagnostic())
        return fail(id);
    if (const auto* id = OriginalBindlessInitializedGraphicsContract::validateExecutionBudget(
            device.backend(), inputs.initializedGraphics, budget.closure))
        return fail(id);
    const auto lowering = semantics::OriginalBindlessGraphicsExecutionLowering::lowering(
        device.backend(), budget.intent.contractVersion);
    if (!lowering.executionAvailable || !lowering.completionAvailable || lowering.diagnostic)
        return fail(lowering.diagnostic);
    if (device.queryInterface(kExtensionBindlessCross) != this)
        return fail("RHI-BINDLESS-GRAPHICS-EXECUTION-DEVICE-ISSUER");
    const auto executionVersion = budget.intent.contractVersion == 2u
        ? capabilities().originalGraphicsDepthExecutionContractVersion
        : capabilities().originalGraphicsExecutionContractVersion;
    if (executionVersion != budget.intent.contractVersion
        || !capabilities().faultReadbackContractVersion)
        return fail("RHI-BINDLESS-GRAPHICS-EXECUTION-CAPABILITY");
    if (const auto* id = OriginalCommandBindlessRootSource::validateOriginal(inputs.root))
        return fail(id);
    if (const auto* id = OriginalBindlessInitializedGraphicsContract::validateRootInput(
            inputs.root, inputs.initializedGraphics))
        return fail(id);
    if (!std::holds_alternative<std::shared_ptr<const BindlessPreparedGraphicsBinding>>(
            inputs.root->originalPrepared())
        || !inputs.root->authorization()->issuedBy(this, inputs.root->authorization())
        || !inputs.root->originalSnapshot()->plan().executable)
        return fail("RHI-BINDLESS-GRAPHICS-EXECUTION-ROOT");
    if (const auto* id =
            OriginalCommandBindlessRootSource::validateOriginalGraphicsBufferRanges(inputs.root))
        return fail(id);
    if (!inputs.transaction || !inputs.inventory || !inputs.readback || !inputs.closureQuota
        || !inputs.passQuota || !inputs.submissionQuota || !inputs.viewQuota || !inputs.passCapacity
        || inputs.viewQuota->limitBytes() != budget.maxCpuViewBytes)
        return fail("RHI-BINDLESS-GRAPHICS-EXECUTION-INPUTS");
    if (const auto* id = OriginalBindlessInitializedShaderContract::validatePublicInputs(
            budget.closure.initializedShader,
            inputs.initializedShader,
            inputs.initializedShaderCount))
        return fail(id);
    if (const auto* id =
            OriginalBindlessRootReadbackSequence::inspectInput(inputs.readback, inputs.readbacks))
        return fail(id);
    if (const auto* id = OriginalCommandStateTransaction::validateOriginal(inputs.transaction))
        return fail(id);
    const auto& quota = inputs.viewQuota;
    for (const auto& other : {inputs.closureQuota,
             inputs.passQuota,
             inputs.submissionQuota,
             inputs.root->originalMetadataQuota(),
             inputs.inventory->originalMetadataQuota(),
             inputs.transaction->originalMetadataQuota(),
             inputs.transaction->originalGraph()->originalMetadataQuota(),
             inputs.readback->originalMetadataQuota(),
             inputs.readback->originalProgram()->originalMetadataQuota(),
             inputs.readback->originalResult()->originalMetadataQuota()})
        if (core::SharedOwnerProjection::sameControlBlock(quota, other))
            return fail("RHI-BINDLESS-GRAPHICS-EXECUTION-QUOTA-DOMAIN");
    if ((inputs.geometryCount && !inputs.geometry)
        || (budget.closure.contractVersion == 3u) != bool(inputs.geometryCount)
        || inputs.geometryCount > budget.closure.maxInitializedGeometryActors)
        return fail("RHI-BINDLESS-GRAPHICS-EXECUTION-GEOMETRY");
    for (std::size_t i = 0u; i < inputs.geometryCount; ++i)
        if (!inputs.geometry[i]
            || !inputs.geometry[i]->hasQuotaBoundSharedOwner(inputs.geometry[i]))
            return fail("RHI-BINDLESS-GRAPHICS-EXECUTION-GEOMETRY-OWNER");
    if (const auto* id = OriginalBindlessRootSequenceContract::inspectOriginal(
            &inputs.root, 1u, inputs.inventory, inputs.readback->originalProgram()))
        return fail(id);
    OriginalBindlessWorkloadDeviceReport resources;
    if (const auto* id = OriginalBindlessWorkloadDevicePreflight::validate(
            inputs.inventory, device, resources, budget.requireWorkloadRetention))
        return fail(id);
    return prepareOriginalGraphicsExecutionPayload(device, inputs, budget, diagnostic);
}

std::shared_ptr<const OriginalBindlessGraphicsExecution>
BindlessCrossExtension::prepareOriginalGraphicsExecutionPayload(GpuDevice&,
    const OriginalBindlessGraphicsExecutionInputs&,
    const OriginalBindlessGraphicsExecutionBudget&,
    core::pmr::String& diagnostic) const
{
    diagnostic = "RHI-BINDLESS-GRAPHICS-EXECUTION-PAYLOAD-UNAVAILABLE";
    return {};
}

std::shared_ptr<const BindlessPreparedGraphicsBinding>
BindlessCrossExtension::prepareGraphicsBinding(std::shared_ptr<const BindlessGraphicsBindingOwners>,
    const BindlessGraphicsBindingBudget&,
    core::pmr::String& diagnostic) const
{
    diagnostic = bindlessBindingDiagnostic(
        BindlessBindingDomain::Graphics, BindlessBindingDiagnostic::Unavailable);
    return {};
}

std::shared_ptr<const OriginalBindlessRootExecution>
BindlessCrossExtension::prepareOriginalRootExecution(GpuDevice& device,
    const OriginalBindlessRootFenceExecutionInputs& inputs,
    const OriginalBindlessRootFenceExecutionBudget& budget,
    core::pmr::String& diagnostic) const
{
    diagnostic.clear();
    const auto fail = [&](const char* id) -> std::shared_ptr<const OriginalBindlessRootExecution> {
        diagnostic = id;
        return {};
    };
    if (const auto* id = budget.validate())
        return fail(id);
    const auto lowering = semantics::OriginalBindlessExecutionLowering::lowering(
        device.backend(), budget.intent.contractVersion);
    if (!lowering.executionAvailable || !lowering.completionAvailable || lowering.diagnostic)
        return fail(lowering.diagnostic);
    if (device.queryInterface(kExtensionBindlessCross) != this)
        return fail("RHI-BINDLESS-ROOT-EXECUTION-DEVICE-ISSUER");
    if (!semantics::OriginalBindlessExecutionLowering::capabilityAvailable(
            capabilities(), budget.intent.contractVersion)
        || capabilities().faultReadbackContractVersion != 1u)
        return fail("RHI-BINDLESS-ROOT-EXECUTION-CAPABILITY");
    if (const auto* id = OriginalCommandBindlessRootSource::validateOriginal(inputs.root))
        return fail(id);
    if (const auto* id = OriginalBindlessRootNativeExecutionContract::validateProfile(
            budget.intent, inputs.root->originalSnapshot()->plan(), budget.lifecycle))
        return fail(id);
    if (!std::holds_alternative<std::shared_ptr<const BindlessPreparedComputeBinding>>(
            inputs.root->originalPrepared())
        || !inputs.root->authorization()->issuedBy(this, inputs.root->authorization()))
        return fail("RHI-BINDLESS-ROOT-FENCE-EXECUTION-ROOT");
    if (!inputs.inventory || !inputs.transaction || !inputs.readback || !inputs.closureQuota
        || !inputs.submissionQuota || !inputs.viewQuota
        || inputs.viewQuota->limitBytes() != budget.maxCpuViewBytes)
        return fail("RHI-BINDLESS-ROOT-FENCE-EXECUTION-INPUTS");
    if (const auto* id = inputs.roots.validateInitializedSources(inputs.root,
            budget.closure,
            {nullptr, 0u, inputs.initializedShader, inputs.initializedShaderCount}))
        return fail(id);
    if (const auto* id =
            OriginalBindlessRootReadbackSequence::inspectInput(inputs.readback, inputs.readbacks))
        return fail(id);
    if (const auto* id = OriginalCommandStateTransaction::validateOriginal(inputs.transaction))
        return fail(id);
    for (const auto& other : {inputs.closureQuota,
             inputs.submissionQuota,
             inputs.root->originalMetadataQuota(),
             inputs.inventory->originalMetadataQuota(),
             inputs.transaction->originalMetadataQuota(),
             inputs.transaction->originalGraph()->originalMetadataQuota(),
             inputs.readback->originalMetadataQuota(),
             inputs.readback->originalProgram()->originalMetadataQuota(),
             inputs.readback->originalResult()->originalMetadataQuota()})
        if (core::SharedOwnerProjection::sameControlBlock(inputs.viewQuota, other))
            return fail("RHI-BINDLESS-ROOT-FENCE-EXECUTION-QUOTA-DOMAIN");
    const bool produced = budget.intent.contractVersion == 15u;
    if (const auto* id =
            inputs.producedGeometry.validatePublic(inputs.roots, inputs.transaction, produced))
        return fail(id);
    if (produced) {
        if (inputs.attachmentCapacity || !inputs.nextRoot || !inputs.finalRoot
            || inputs.producedPasses.empty())
            return fail("RHI-BINDLESS-PRODUCED-FENCE-EXECUTION-INPUTS");
    } else if (budget.intent.contractVersion == 11u) {
        const auto flow = OriginalBindlessMixedEntryFlowContract::inspect(
            {inputs.root, inputs.nextRoot, inputs.finalRoot},
            inputs.inventory,
            budget.mixedEntries);
        if (flow.diagnostic)
            return fail(flow.diagnostic);
        if (!inputs.attachmentCapacity
            || inputs.attachmentCapacity->capacity() != budget.closure.maxAttachmentViews)
            return fail("RHI-BINDLESS-ROOT-MIXED-ATTACHMENT-CAPACITY");
    } else if (inputs.finalRoot)
        return fail("RHI-BINDLESS-ROOT-FENCE-EXECUTION-INPUT-SCHEMA");
    else if (budget.intent.contractVersion == 9u) {
        if (const auto* id =
                OriginalCommandBindlessRootSource::validateOriginal(inputs.nextRoot, device))
            return fail(id);
        if (const auto* id =
                OriginalBindlessStorageExecutionContract::validateEntry(*inputs.root, true))
            return fail(id);
        if (const auto* id =
                OriginalBindlessStorageExecutionContract::validateEntry(*inputs.nextRoot, false))
            return fail(id);
        if (core::SharedOwnerProjection::sameOwner(inputs.root, inputs.nextRoot)
            || !core::SharedOwnerProjection::sameOwner(
                inputs.root->originalSnapshot(), inputs.nextRoot->originalSnapshot())
            || !core::SharedOwnerProjection::sameOwner(
                inputs.root->authorization(), inputs.nextRoot->authorization())
            || !inputs.root->matchesCanonicalSources(*inputs.inventory)
            || !inputs.nextRoot->matchesCanonicalSources(*inputs.inventory)
            || inputs.inventory->originalLeaseIndex(inputs.nextRoot) == SIZE_MAX)
            return fail("RHI-BINDLESS-ROOT-STORAGE-EXECUTION-CORRESPONDENCE");
        if (!inputs.attachmentCapacity
            || inputs.attachmentCapacity->capacity() != budget.closure.maxAttachmentViews)
            return fail("RHI-BINDLESS-ROOT-STORAGE-ATTACHMENT-CAPACITY");
    } else if (inputs.nextRoot || inputs.attachmentCapacity)
        return fail("RHI-BINDLESS-ROOT-FENCE-EXECUTION-INPUT-SCHEMA");
    const std::array roots{inputs.root, inputs.nextRoot, inputs.finalRoot};
    if (const auto* id = OriginalBindlessRootSequenceContract::inspectPublicInput(
            inputs.roots, roots, inputs.inventory, inputs.readback->originalProgram()))
        return fail(id);
    if (const auto* id = OriginalBindlessRootReadbackSequence::inspectRootCoverage(
            inputs.readback,
            inputs.readbacks,
            inputs.roots.count,
            [&](std::size_t i) noexcept -> const auto& {
                return inputs.roots.roots[i];
            },
            inputs.roots.budget.snapshotScope))
        return fail(id);
    OriginalBindlessWorkloadDeviceReport resources;
    if (const auto* id = OriginalBindlessWorkloadDevicePreflight::validate(
            inputs.inventory, device, resources, budget.requireWorkloadRetention))
        return fail(id);
    return prepareOriginalRootExecutionPayload(device, inputs, budget, diagnostic);
}

std::shared_ptr<const OriginalBindlessRootExecution>
BindlessCrossExtension::prepareOriginalRootExecutionPayload(GpuDevice&,
    const OriginalBindlessRootFenceExecutionInputs&,
    const OriginalBindlessRootFenceExecutionBudget&,
    core::pmr::String& diagnostic) const
{
    diagnostic = "RHI-BINDLESS-ROOT-FENCE-EXECUTION-PAYLOAD-UNAVAILABLE";
    return {};
}

core::UniquePtr<BindlessIndirectProcessorPool> BindlessCrossExtension::createIndirectProcessorPool(
    GpuDevice&, const BindlessIndirectProcessorBudget&, core::pmr::String& diagnostic) const
{
    diagnostic = "RHI-BINDLESS-INDIRECT-PROCESSOR-EXECUTION-UNAVAILABLE";
    return {};
}

std::uint64_t BindlessCrossExtension::queryOriginalMixedSnapshotAllocation(
    const BindlessShaderArtifact& artifact, std::uint32_t version, const char*& diagnostic) const
{
    diagnostic = BindlessSnapshotAllocationContract::validate(artifact, version);
    if (diagnostic)
        return 0u;
    diagnostic = "RHI-BINDLESS-SNAPSHOT-ALLOCATION-UNAVAILABLE";
    const auto& caps = capabilities();
    if ((version == 1u
            && !semantics::OriginalBindlessPreparationLowering::capabilityAvailable(caps, 9u))
        || (version == 2u && (!caps.limitsQueried || !caps.deviceIdentity)))
        return 0u;
    std::uint64_t total = 0u;
    for (const auto& desc : BindlessSnapshotAllocationContract::buffers(artifact)) {
        const auto bytes = queryOriginalSnapshotBufferAllocation(desc, diagnostic);
        if (diagnostic)
            return 0u;
        if (bytes < desc.sizeBytes || bytes > std::numeric_limits<std::uint64_t>::max() - total) {
            diagnostic = "RHI-BINDLESS-SNAPSHOT-ALLOCATION-ACCOUNTING";
            return 0u;
        }
        total += bytes;
    }
    return std::max(total, artifact.snapshotBytes);
}

} // namespace arp::rhi
