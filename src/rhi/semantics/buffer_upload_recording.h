#pragma once

#include "rhi/frontend/model/command_encoder_desc.h"
#include "rhi/semantics/command_lowering.h"
#include "rhi/semantics/owned_transfer_command_batch.h"

namespace arp::rhi::semantics {

// Shared cold vertex/index upload composition. An explicit Prototype request
// never enables the ordinary resource-owner reservation capability.
class BufferUploadRecordingContract final {
public:
    static const char* inspect(Backend backend,
        const std::optional<PrototypeCommandBatchBudget>& prototype,
        const PrototypeCommandBatchCapabilities& capabilities,
        std::uint32_t copies,
        std::uint64_t recordingBytes,
        const std::optional<OwnedTransferCommandBatchBudget>& owned = {},
        const OwnedTransferCommandBatchCapabilities& ownedCapabilities = {},
        bool paired = false) noexcept
    {
        const auto barriers = paired ? 2u : 1u;
        const auto overhead = 2u + barriers;
        if (copies > UINT32_MAX - overhead)
            return "RHI-BUFFER-UPLOAD-COMMAND-CAPACITY";
        if (owned) {
            if (prototype)
                return "RHI-OWNED-TRANSFER-PROFILE";
            if (owned->domain != OwnedTransferBatchDomain::BufferCopy)
                return "RHI-BUFFER-UPLOAD-OWNED-DOMAIN";
            const auto decision =
                OwnedTransferCommandBatchContract::lowering(backend, *owned, ownedCapabilities);
            if (!decision.executable)
                return decision.diagnostic;
            if (owned->maxCommands < copies + overhead || owned->maxCpuBytes != recordingBytes
                || owned->maxResourceReferences < std::uint64_t(copies) * 2u + barriers)
                return "RHI-BUFFER-UPLOAD-OWNED-BUDGET";
            return nullptr;
        }
        if (!prototype)
            return backend == Backend::WebGPU ? "RHI-WEBGPU-RESOURCE-OWNER-RESERVATION-UNSUPPORTED"
                                              : nullptr;
        if (prototype->contractVersion != 4u)
            return "RHI-BUFFER-UPLOAD-PROTOTYPE-VERSION";
        const auto decision =
            PrototypeCommandBatchContract::lowering(backend, *prototype, capabilities);
        if (!decision.executable)
            return decision.diagnostic;
        if (prototype->maxCommands < copies + overhead || prototype->maxCpuBytes != recordingBytes)
            return "RHI-BUFFER-UPLOAD-PROTOTYPE-BUDGET";
        return nullptr;
    }

    static void configure(CommandEncoderDesc& desc,
        const std::optional<PrototypeCommandBatchBudget>& prototype,
        std::uint32_t copies,
        const std::optional<OwnedTransferCommandBatchBudget>& owned = {},
        bool paired = false)
    {
        if (owned)
            desc.ownedTransferBatch = owned;
        else if (prototype)
            desc.prototypeBatch = prototype;
        else {
            desc.maxResourceOwners = paired ? 4u : 2u;
            desc.maxRecordedCommandCount = copies + (paired ? 4u : 3u);
        }
    }
};

} // namespace arp::rhi::semantics
