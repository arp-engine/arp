#pragma once

#include <cstdint>

namespace arp::rhi {

inline constexpr std::uint32_t kCommandRetentionBudgetContractVersion = 1u;

// CommandRetentionBudget/1: independent caller-owned limits. Counts are
// retained ownership/record units; only the allocator measures CPU bytes.
struct CommandRetentionBudget {
    std::uint32_t contractVersion = kCommandRetentionBudgetContractVersion;
    bool optIn = false;
    std::uint32_t maxResourceOwners = 0u;
    std::uint32_t maxQueryPools = 0u;
    std::uint32_t maxTimestampWrites = 0u;
    std::uint32_t maxPipelineStatisticsWrites = 0u;
    std::uint64_t maxCpuMetadataBytes = 0u;
};

// Explicit diagnostic/validation profile. It may block at finish/submit and
// allocate recording scratch; it never promotes ordinary recording or NativeSync.
struct PrototypeCommandBatchBudget {
    std::uint32_t contractVersion = 0;
    bool optIn = false;
    std::uint32_t maxCommands = 0;
    std::uint64_t maxCpuBytes = 0;
    std::uint64_t maxRetainedGpuBytes = 0;
    std::uint64_t timeoutNanoseconds = 0;
};

// OwnedGraphicsCommandBatch/1. Version 2 additionally admits buffer copies between
// render/compute passes. Independent limits; repeated registered resource
// references are charged repeatedly. This never opts into Prototype semantics.
struct OwnedGraphicsCommandBatchBudget {
    std::uint32_t contractVersion = 1u;
    std::uint32_t maxCommands = 0u;
    std::uint64_t maxCpuBytes = 0u;
    std::uint64_t maxResourceReferences = 0u;
    std::uint64_t maxRetainedResourceBytes = 0u;
    bool renderBundles = false;
};

enum class OwnedTransferBatchDomain : std::uint8_t { BufferCopy, TextureRegionUpload };

struct OwnedTransferCommandBatchBudget {
    std::uint32_t contractVersion = 1u;
    OwnedTransferBatchDomain domain = OwnedTransferBatchDomain::BufferCopy;
    std::uint32_t maxCommands = 0u;
    std::uint64_t maxCpuBytes = 0u;
    std::uint64_t maxResourceReferences = 0u;
    std::uint64_t maxRetainedResourceBytes = 0u;
};

} // namespace arp::rhi
