#pragma once

#include "rhi/frontend/model/command_encoder_desc.h"
#include "rhi/gpu_capabilities.h"
#include "rhi/semantics/command_lowering.h"
#include "rhi/semantics/owned_graphics_command_batch.h"
#include "rhi/semantics/owned_transfer_command_batch.h"

namespace arp::rhi::semantics {

struct CommandRetentionLoweringPlan {
    bool success = false;
    bool executable = false;
    CapabilityMode mode = CapabilityMode::DiagnosticFailure;
    CommandRetentionBudget budget;
    const char* diagnosticId = "RHI-COMMAND-RETENTION-UNSUPPORTED";
};

// Value-only planning never allocates or grants device authorization. Backend
// factories consume the actual approved capability/payload facts separately.
class CommandRetentionBudgetLowering final {
public:
    // Ordinary owner/storage ceilings are independent of the general
    // retention/query profile and grant no extra execution capability.
    static const char* ordinaryReservationDiagnostic(
        const CommandEncoderDesc& desc, Backend backend) noexcept
    {
        if (bool(desc.maxStagingUploads) != bool(desc.maxStagingUploadMetadataBytes))
            return "RHI-STAGING-JOURNAL-BUDGET";
        if (desc.maxStagingUploads
            && (desc.retentionBudget || desc.prototypeBatch || desc.maxBindlessPipelines
                || desc.maxBindlessSnapshots || desc.maxBindlessIndirectAccesses
                || desc.maxBindlessIndirectProcessors || desc.maxBindlessGraphicsAccesses))
            return "RHI-STAGING-JOURNAL-ORDINARY-PROFILE";
        if (desc.maxStagingUploads && backend == Backend::WebGL)
            return "RHI-WEBGL1-DEVICE-COMMAND-RESERVATIONS-UNSUPPORTED";
        if (!desc.maxResourceOwners && !desc.maxDescriptorStorageBytes)
            return nullptr;
        if (desc.retentionBudget || desc.prototypeBatch || desc.maxBindlessPipelines
            || desc.maxBindlessSnapshots || desc.maxBindlessIndirectAccesses
            || desc.maxBindlessIndirectProcessors || desc.maxBindlessGraphicsAccesses)
            return desc.maxResourceOwners ? "RHI-RECORDING-RESOURCE-OWNER-PROFILE"
                                          : "RHI-RECORDING-DESCRIPTOR-STORAGE-PROFILE";
        switch (backend) {
        case Backend::Null:
        case Backend::Vulkan:
        case Backend::Metal:
            return nullptr;
        case Backend::WebGPU:
            return desc.maxResourceOwners ? "RHI-WEBGPU-RESOURCE-OWNER-RESERVATION-UNSUPPORTED"
                                          : nullptr;
        case Backend::WebGL:
            return "RHI-WEBGL1-DEVICE-COMMAND-RESERVATIONS-UNSUPPORTED";
        }
        return desc.maxResourceOwners ? "RHI-RECORDING-RESOURCE-OWNER-RESERVATION-UNSUPPORTED"
                                      : "RHI-RECORDING-DESCRIPTOR-STORAGE-RESERVATION-UNSUPPORTED";
    }

    static const char* indexContentDiagnostic(const CommandEncoderDesc& desc) noexcept
    {
        if (!desc.maxIndexContentObservations && !desc.maxIndexContentMetadataBytes)
            return nullptr;
        if (!desc.maxIndexContentObservations || !desc.maxIndexContentMetadataBytes)
            return "RHI-INDEX-CONTENT-RETENTION-BUDGET";
        return desc.retentionBudget || desc.prototypeBatch ? "RHI-INDEX-CONTENT-RETENTION-PROFILE"
                                                           : nullptr;
    }

    static const char* validateIntent(const CommandRetentionBudget& budget) noexcept
    {
        if (budget.contractVersion != kCommandRetentionBudgetContractVersion)
            return "RHI-COMMAND-RETENTION-VERSION";
        if (!budget.optIn)
            return "RHI-COMMAND-RETENTION-OPT-IN-REQUIRED";
        if (!budget.maxCpuMetadataBytes)
            return "RHI-COMMAND-RETENTION-CPU-BUDGET";
        if ((budget.maxTimestampWrites || budget.maxPipelineStatisticsWrites)
            && !budget.maxQueryPools)
            return "RHI-COMMAND-RETENTION-QUERY-POOL-BUDGET";
        return nullptr;
    }

    static CommandRetentionLoweringPlan plan(
        const CommandRetentionBudget& budget, const CommandRetentionCapabilities& caps) noexcept
    {
        CommandRetentionLoweringPlan result;
        result.budget = budget;
        if (const auto diagnostic = validateIntent(budget))
            return fail(result, diagnostic);
        if (caps.contractVersion != kCommandRetentionBudgetContractVersion
            || (caps.mode != CapabilityMode::Native && caps.mode != CapabilityMode::Equivalent)
            || (caps.validatorOnly && caps.mode != CapabilityMode::Equivalent))
            return fail(result, "RHI-COMMAND-RETENTION-UNSUPPORTED");
        if (!caps.boundedRecordingPayload)
            return fail(result, "RHI-COMMAND-RETENTION-PAYLOAD-MISSING");
        if (!caps.validatorOnly && !caps.completionRetiresOwners)
            return fail(result, "RHI-COMMAND-RETENTION-COMPLETION-MISSING");
        result.success = true;
        result.executable = !caps.validatorOnly;
        result.mode = caps.mode;
        result.diagnosticId = nullptr;
        return result;
    }

private:
    static CommandRetentionLoweringPlan fail(
        CommandRetentionLoweringPlan result, const char* id) noexcept
    {
        result.diagnosticId = id;
        return result;
    }
};

// General retention remains unavailable independently of index metadata.
// This gate runs before native allocation or staging submission mutation.
inline const char* commandRetentionRequestDiagnostic(const CommandEncoderDesc& desc,
    const CommandRetentionCapabilities& caps,
    Backend backend = Backend::Null) noexcept
{
    if (desc.ownedTransferBatch) {
        if (const auto* id = OwnedTransferCommandBatchContract::profileDiagnostic(desc))
            return id;
        return OwnedTransferCommandBatchContract::lowering(backend, *desc.ownedTransferBatch, {})
            .diagnostic;
    }
    if (desc.ownedBatch) {
        if (const auto* id = OwnedGraphicsCommandBatchContract::profileDiagnostic(desc))
            return id;
        return OwnedGraphicsCommandBatchContract::lowering(backend, *desc.ownedBatch, {})
            .diagnostic;
    }
    if (const auto* id =
            CommandRetentionBudgetLowering::ordinaryReservationDiagnostic(desc, backend))
        return id;
    if (desc.prototypeBatch)
        return PrototypeCommandBatchContract::lowering(backend, *desc.prototypeBatch, {})
            .diagnostic;
    if (!desc.retentionBudget)
        return nullptr;
    return CommandRetentionBudgetLowering::plan(*desc.retentionBudget, caps).diagnosticId;
}

} // namespace arp::rhi::semantics
