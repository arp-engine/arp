#pragma once
#include "rhi/frontend/command/command_batch_validation.h"

#include <string_view>

namespace arp::rhi::semantics {
// Preserve the legacy profile's diagnostics while reusing domain validation.
inline const char* prototypeBatchDiagnostic(const char* id) noexcept
{
    if (!id)
        return nullptr;
    const std::string_view value(id);
    if (value == "RHI-COMMAND-BATCH-RENDER-PASS-DOMAIN")
        return "RHI-PROTOTYPE-BATCH-RENDER-PASS-DOMAIN";
    if (value == "RHI-COMMAND-BATCH-BARRIER-NO-OP")
        return "RHI-PROTOTYPE-BATCH-BARRIER-NO-OP";
    if (value == "RHI-COMMAND-BATCH-BARRIER-DOMAIN")
        return "RHI-PROTOTYPE-BATCH-BARRIER-DOMAIN";
    return id;
}

class PrototypeCommandBatchPassContract final {
public:
    static const char* validate(const RenderPassDesc& desc) noexcept
    {
        return prototypeBatchDiagnostic(CommandBatchPassContract::validate(desc));
    }
};

class PrototypeCommandBatchBarrierLowering final {
public:
    static CommandBatchDomain domain(std::uint32_t version) noexcept
    {
        return version == 3 ? CommandBatchDomain::Graphics
            : version == 4  ? CommandBatchDomain::BufferTransfer
            : version == 5  ? CommandBatchDomain::TextureUpload
                            : CommandBatchDomain::Shader;
    }

    static const char* transition(
        const ResourceBarrierDesc& desc, bool texture, std::uint32_t version = 2) noexcept
    {
        return prototypeBatchDiagnostic(
            CommandBatchBarrierLowering::transition(desc, texture, domain(version)));
    }

    static const char* memory(const ResourceMemoryBarrierDesc& desc,
        ResourceState state,
        bool texture = false,
        std::uint32_t version = 2) noexcept
    {
        return prototypeBatchDiagnostic(
            CommandBatchBarrierLowering::memory(desc, state, texture, domain(version)));
    }
};
} // namespace arp::rhi::semantics
