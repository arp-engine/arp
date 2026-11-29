#pragma once

#include "core/container/array_view.h"
#include "rhi/frontend/command/command_retention_budget.h"
#include "rhi/frontend/model/command_scalar_types.h"

#include <optional>

namespace arp::rhi {

struct IndexBufferUploadBudget {
    std::uint32_t contractVersion = 0u;
    std::uint64_t maxBufferBytes = 0u;
    std::uint64_t maxContentCpuBytes = 0u;
    std::uint64_t maxCopyBytes = 0u;
    std::uint32_t maxCopyCommands = 0u;
    std::uint64_t maxRecordingCpuBytes = 0u;
    std::optional<PrototypeCommandBatchBudget> prototypeBatch;
    std::optional<OwnedTransferCommandBatchBudget> ownedTransferBatch;
};

// Synchronous host work; excludes asynchronous GPU execution and completion.
struct BufferUploadCpuTimings {
    std::uint64_t prepareNs = 0, createBuffersNs = 0, writeStagingNs = 0, recordNs = 0,
                  submitNs = 0;
};

struct IndexBufferUploadDesc {
    core::ArrayView<std::uint8_t> littleEndianBytes;
    IndexFormat format = IndexFormat::Uint32;
    std::uint64_t maxAnalysisIndices = 0u;
    bool readbackSource = false;
    BufferUploadCpuTimings* cpuTimings = nullptr;
    core::ArrayView<std::uint8_t> vertexBytes{};
};

} // namespace arp::rhi
