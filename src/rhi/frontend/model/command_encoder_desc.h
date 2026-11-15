#pragma once

#include "core/api.h"
#include "core/memory/cpu_allocator.h"
#include "rhi/frontend/command/command_retention_budget.h"
#include "rhi/frontend/model/command_recording_state.h"

#include <optional>

namespace arp::rhi {

struct CommandEncoderDesc {
    std::pmr::string label;
    // Preparation-time reservations. Zero disables indexed command retention.
    std::uint32_t maxBindlessPipelines = 0;
    std::uint32_t maxBindlessSnapshots = 0;
    // Number of indirect access declarations retained by an indexed render pass.
    std::uint32_t maxBindlessIndirectAccesses = 0;
    // Prepared closed processors and their distinct fault reports per command.
    std::uint32_t maxBindlessIndirectProcessors = 0;
    // Complete retained intent for PreparedGraphicsPassFaultScope/1.
    std::uint32_t maxBindlessGraphicsAccesses = 0;
    // Explicit optional contract. Absence grants no ordinary retention bound.
    std::optional<CommandRetentionBudget> retentionBudget;
    std::optional<PrototypeCommandBatchBudget> prototypeBatch;
    std::optional<OwnedGraphicsCommandBatchBudget> ownedBatch;
    std::optional<OwnedTransferCommandBatchBudget> ownedTransferBatch;
    // Ordinary logical vertex slots [0, capacity). Absence uses the native
    // backend limit; Null has no implicit capacity. Zero disables bindings.
    // This reserves metadata only, not resource retention or profile authority.
    std::optional<std::uint32_t> maxVertexBufferSlots;
    // Paired ordinary CPU metadata limits. Zero reserves no consumed index
    // observations. This grants no execution or general retention capability.
    std::uint32_t maxIndexContentObservations = 0u;
    std::uint64_t maxIndexContentMetadataBytes = 0u;
    // Optional bound on recordedCommandCount() units, checked before recording.
    // Zero disables counted commands; finish/debug labels do not add units.
    // Independent of resource-owner/CPU-byte budgets and execution profiles.
    std::optional<std::uint32_t> maxRecordedCommandCount;
    // Ordinary immutable resource/staging owner slots, reserved at creation.
    // Exact reused owners consume no new slot. Zero permits no resource owner.
    // Absence reserves no ordinary owner slots on native backends.
    // Independent of command counts and GPU/CPU byte budgets.
    std::optional<std::uint32_t> maxResourceOwners;
    // GPU descriptor backing storage created by ordinary command recording.
    // Actual allocation bytes are charged once per immutable encoding; cached
    // reuse costs nothing. Zero or absence permits no ordinary backing storage.
    // Independent of descriptor arenas, resource/staging and CPU metadata.
    std::optional<std::uint64_t> maxDescriptorStorageBytes;

    // Ordinary uploads retained until this command's actual completion.
    // Zero reserves no slices. Count and CPU entry-storage bytes are paired;
    // these ceilings grant neither pool capacity nor a recording profile.
    // Backends with immediate source-copy lowering need no retained journal.
    std::uint32_t maxStagingUploads = 0u;
    std::uint64_t maxStagingUploadMetadataBytes = 0u;

    CommandValidationMode validationMode = CommandValidationMode::Runtime;

    // Shared metadata quota requirement for an explicit observation count.
    // Zero needs no storage. No allocation, native query or execution opt-in.
    static ARP_API std::uint64_t indexContentMetadataBytesRequired(std::uint32_t count) noexcept;
    static ARP_API std::uint64_t stagingUploadMetadataBytesRequired(std::uint32_t count) noexcept;
};

} // namespace arp::rhi
