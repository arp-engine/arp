#pragma once
#include "rhi/gpu_common.h"
#include "rhi/semantics/owned_command_batch_validation.h"

namespace arp::rhi {
class OwnedTransferCommandBatchContract final {
public:
    static constexpr std::uint32_t version = 1u;

    struct Decision {
        bool executable = false;
        CapabilityMode mode = CapabilityMode::DiagnosticFailure;
        OwnedTransferCommandBatchBudget budget;
        const char* diagnostic = "RHI-OWNED-TRANSFER-UNAVAILABLE";
    };

    static const char* validate(const OwnedTransferCommandBatchBudget& b) noexcept
    {
        if (b.contractVersion != version)
            return "RHI-OWNED-TRANSFER-VERSION";
        if (b.domain != OwnedTransferBatchDomain::BufferCopy
            && b.domain != OwnedTransferBatchDomain::TextureRegionUpload)
            return "RHI-OWNED-TRANSFER-DOMAIN";
        return semantics::OwnedCommandBatchValidation::nonzeroLimits(b)
            ? nullptr
            : "RHI-OWNED-TRANSFER-BUDGET";
    }

    static const char* profileDiagnostic(const CommandEncoderDesc& d) noexcept
    {
        if (!d.ownedTransferBatch)
            return nullptr;
        if (d.ownedBatch || semantics::OwnedCommandBatchValidation::ordinaryConflict(d))
            return "RHI-OWNED-TRANSFER-PROFILE";
        return validate(*d.ownedTransferBatch);
    }

    static Decision lowering(Backend backend,
        const OwnedTransferCommandBatchBudget& b,
        const OwnedTransferCommandBatchCapabilities& c) noexcept
    {
        Decision d;
        d.budget = b;
        if (const auto* id = validate(b)) {
            d.diagnostic = id;
            return d;
        }
        switch (backend) {
        case Backend::WebGPU:
            break;
        case Backend::Null:
        case Backend::Vulkan:
        case Backend::Metal:
        case Backend::WebGL:
        default:
            return d;
        }
        if (c.contractVersion != version || c.mode != CapabilityMode::Native)
            return d;
        if (!c.ownedRecordingPayload || !c.nonblockingFinishSubmit || !c.nativeCompletion
            || !c.resourceIdentityAndSealValidation) {
            d.diagnostic = "RHI-OWNED-TRANSFER-CAPABILITY-INCOMPLETE";
            return d;
        }
        if (b.domain == OwnedTransferBatchDomain::BufferCopy ? !c.bufferCopies
                                                             : !c.ownedTextureStaging)
            return d;
        d.executable = true;
        d.mode = CapabilityMode::Native;
        d.diagnostic = nullptr;
        return d;
    }
};
} // namespace arp::rhi
