#pragma once

#include "rhi/frontend/model/command_encoder_desc.h"
#include "rhi/gpu_common.h"
#include "rhi/semantics/owned_command_batch_validation.h"

namespace arp::rhi {

class OwnedGraphicsCommandBatchContract final {
public:
    static constexpr std::uint32_t version = 1u;

    struct Decision {
        bool executable = false;
        CapabilityMode mode = CapabilityMode::DiagnosticFailure;
        OwnedGraphicsCommandBatchBudget budget;
        const char* diagnostic = "RHI-OWNED-BATCH-UNAVAILABLE";
    };

    static const char* validate(const OwnedGraphicsCommandBatchBudget& b) noexcept
    {
        if (b.contractVersion != version)
            return "RHI-OWNED-BATCH-VERSION";
        return semantics::OwnedCommandBatchValidation::nonzeroLimits(b) ? nullptr
                                                                        : "RHI-OWNED-BATCH-BUDGET";
    }

    static const char* profileDiagnostic(const CommandEncoderDesc& desc) noexcept
    {
        if (!desc.ownedBatch)
            return nullptr;
        if (desc.ownedTransferBatch
            || semantics::OwnedCommandBatchValidation::ordinaryConflict(desc))
            return "RHI-OWNED-BATCH-PROFILE";
        return validate(*desc.ownedBatch);
    }

    // A value plan is not execution authority. Only the original device factory
    // can install its native owning payload against the published capability.
    static Decision lowering(Backend backend,
        const OwnedGraphicsCommandBatchBudget& budget,
        const OwnedGraphicsCommandBatchCapabilities& caps) noexcept
    {
        Decision r;
        r.budget = budget;
        if (const auto* id = validate(budget)) {
            r.diagnostic = id;
            return r;
        }
        switch (backend) {
        case Backend::WebGPU:
            break;
        case Backend::Null:
        case Backend::Vulkan:
        case Backend::Metal:
        case Backend::WebGL:
        default:
            return r;
        }
        if (caps.contractVersion != version || caps.mode != CapabilityMode::Native)
            return r;
        if (!caps.ownedRecordingPayload || !caps.immutableDescriptorCapture
            || !caps.initializedIndexValidation || !caps.nonblockingFinishSubmit
            || !caps.nativeCompletion || !caps.acquiredImageLeaseValidation) {
            r.diagnostic = "RHI-OWNED-BATCH-CAPABILITY-INCOMPLETE";
            return r;
        }
        r.executable = true;
        r.mode = CapabilityMode::Native;
        r.diagnostic = nullptr;
        return r;
    }
};

} // namespace arp::rhi
