#pragma once
#include "rhi/frontend/model/command_encoder_desc.h"

namespace arp::rhi::semantics {
// Shared finite owning-language profile constraints; no execution authority.
class OwnedCommandBatchValidation final {
public:
    static bool ordinaryConflict(const CommandEncoderDesc& d) noexcept
    {
        return d.prototypeBatch || d.retentionBudget || d.maxBindlessPipelines
            || d.maxBindlessSnapshots || d.maxBindlessIndirectAccesses
            || d.maxBindlessIndirectProcessors || d.maxBindlessGraphicsAccesses
            || d.maxRecordedCommandCount || d.maxResourceOwners || d.maxDescriptorStorageBytes
            || d.maxIndexContentObservations || d.maxIndexContentMetadataBytes
            || d.maxStagingUploads || d.maxStagingUploadMetadataBytes;
    }

    template <class Budget> static bool nonzeroLimits(const Budget& b) noexcept
    {
        return b.maxCommands && b.maxCpuBytes && b.maxResourceReferences
            && b.maxRetainedResourceBytes;
    }
};
} // namespace arp::rhi::semantics
