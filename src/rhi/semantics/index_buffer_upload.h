#pragma once

#include "rhi/frontend/model/completion_observation.h"
#include "rhi/frontend/model/index_buffer_upload.h"
#include "rhi/semantics/command_lowering.h"
#include "rhi/semantics/owned_transfer_command_batch.h"

namespace arp::rhi::semantics {

class IndexBufferUploadContract final {
public:
    struct Lowering {
        bool available = false;
        GpuCompletionKind completion = GpuCompletionKind::Native;
        const char* diagnostic = "RHI-INDEX-UPLOAD-BACKEND";
    };

    static Lowering lowering(Backend backend,
        const PrototypeCommandBatchBudget* prototype = nullptr,
        const PrototypeCommandBatchCapabilities& capabilities = {},
        const OwnedTransferCommandBatchBudget* owned = nullptr,
        const OwnedTransferCommandBatchCapabilities& ownedCapabilities = {}) noexcept
    {
        if (owned) {
            if (prototype)
                return {false, GpuCompletionKind::Native, "RHI-OWNED-TRANSFER-PROFILE"};
            if (owned->domain != OwnedTransferBatchDomain::BufferCopy)
                return {false, GpuCompletionKind::Native, "RHI-BUFFER-UPLOAD-OWNED-DOMAIN"};
            const auto decision =
                OwnedTransferCommandBatchContract::lowering(backend, *owned, ownedCapabilities);
            return {decision.executable, GpuCompletionKind::Native, decision.diagnostic};
        }
        if (prototype) {
            if (prototype->contractVersion != 4u)
                return {false, GpuCompletionKind::Native, "RHI-BUFFER-UPLOAD-PROTOTYPE-VERSION"};
            const auto decision =
                PrototypeCommandBatchContract::lowering(backend, *prototype, capabilities);
            return {decision.executable, GpuCompletionKind::Native, decision.diagnostic};
        }
        switch (backend) {
        case Backend::Null:
            return {true, GpuCompletionKind::Validator, nullptr};
        case Backend::Vulkan:
        case Backend::Metal:
            return {true, GpuCompletionKind::Native, nullptr};
        case Backend::WebGPU:
            return {false,
                GpuCompletionKind::Native,
                "RHI-WEBGPU-RESOURCE-OWNER-RESERVATION-UNSUPPORTED"};
        case Backend::WebGL:
            return {false, GpuCompletionKind::Native, "RHI-WEBGL1-INDEX-UPLOAD-UNAVAILABLE"};
        }
        return {};
    }

    static const char* inspect(const IndexBufferUploadDesc& desc,
        const IndexBufferUploadBudget& budget,
        std::uint64_t quotaBytes,
        std::uint32_t& copies) noexcept
    {
        copies = 0u;
        if (budget.contractVersion != 1u)
            return "RHI-INDEX-UPLOAD-VERSION";
        if (!budget.maxBufferBytes || !budget.maxContentCpuBytes || !budget.maxCopyBytes
            || !budget.maxCopyCommands || budget.maxCopyCommands > UINT32_MAX - 3u
            || !budget.maxRecordingCpuBytes)
            return "RHI-INDEX-UPLOAD-BUDGET";
        if (quotaBytes != budget.maxContentCpuBytes)
            return "RHI-INDEX-UPLOAD-CONTENT-QUOTA";
        if (desc.format != IndexFormat::Uint16 && desc.format != IndexFormat::Uint32)
            return "RHI-INDEX-INPUT-FORMAT-UNKNOWN";
        if (!desc.littleEndianBytes.data() || desc.littleEndianBytes.empty())
            return "RHI-INDEX-UPLOAD-SOURCE";
        if ((!desc.vertexBytes.empty() && !desc.vertexBytes.data())
            || desc.littleEndianBytes.size() % 4u || desc.vertexBytes.size() % 4u
            || budget.maxCopyBytes % 4u)
            return "RHI-INDEX-UPLOAD-COPY-ALIGNMENT";
        if (desc.littleEndianBytes.size() > budget.maxBufferBytes
            || desc.vertexBytes.size() > budget.maxBufferBytes - desc.littleEndianBytes.size())
            return "RHI-INDEX-UPLOAD-PAYLOAD-CAPACITY";
        if (!desc.maxAnalysisIndices)
            return "RHI-INDEX-INPUT-ANALYSIS-CAPACITY";
        const auto copyCount = [&](std::uint64_t bytes) {
            return bytes / budget.maxCopyBytes + (bytes % budget.maxCopyBytes != 0u);
        };
        const auto indexCopies = copyCount(desc.littleEndianBytes.size());
        const auto vertexCopies = copyCount(desc.vertexBytes.size());
        if (indexCopies > budget.maxCopyCommands
            || vertexCopies > budget.maxCopyCommands - indexCopies)
            return "RHI-INDEX-UPLOAD-COPY-CAPACITY";
        copies = static_cast<std::uint32_t>(indexCopies + vertexCopies);
        return nullptr;
    }
};

} // namespace arp::rhi::semantics
