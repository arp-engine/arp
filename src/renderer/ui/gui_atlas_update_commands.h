#pragma once
#include "rhi/gpu_commands.h"
#include "rhi/semantics/owned_transfer_command_batch.h"

namespace arp::renderer::detail {
// Select one recording language; ordinary reservation fields grant no
// Prototype custody and cannot be combined with an owning frozen batch.
inline const char* configureGuiAtlasUpdateCommands(rhi::CommandEncoderDesc& commands,
    std::uint32_t regionCount,
    bool ordinaryOwners,
    const std::optional<rhi::PrototypeCommandBatchBudget>& prototype,
    const std::optional<rhi::OwnedTransferCommandBatchBudget>& owned = {})
{
    constexpr std::uint32_t scopeCommands = 4u;
    if (!regionCount || regionCount > UINT32_MAX - scopeCommands)
        return "GUI-ATLAS-COMMAND-BUDGET-RANGE";
    commands.maxVertexBufferSlots = 0u;
    if (owned) {
        if (prototype)
            return "RHI-OWNED-TRANSFER-PROFILE";
        if (const auto* id = rhi::OwnedTransferCommandBatchContract::validate(*owned))
            return id;
        if (owned->domain != rhi::OwnedTransferBatchDomain::TextureRegionUpload)
            return "GUI-ATLAS-OWNED-DOMAIN";
        if (owned->maxCommands < scopeCommands + regionCount
            || owned->maxResourceReferences < std::uint64_t(regionCount) * 2u + 2u)
            return "GUI-ATLAS-OWNED-BUDGET";
        commands.ownedTransferBatch = owned;
    } else if (prototype) {
        if (prototype->contractVersion != 5u
            || prototype->maxCommands < scopeCommands + regionCount)
            return "GUI-ATLAS-PROTOTYPE-BUDGET";
        commands.prototypeBatch = prototype;
    } else {
        if (ordinaryOwners)
            commands.maxResourceOwners = 1u + regionCount;
        commands.maxDescriptorStorageBytes = 0u;
        commands.maxRecordedCommandCount = scopeCommands + regionCount;
        commands.maxStagingUploads = regionCount;
        commands.maxStagingUploadMetadataBytes =
            rhi::CommandEncoderDesc::stagingUploadMetadataBytesRequired(regionCount);
    }
    return nullptr;
}
} // namespace arp::renderer::detail
