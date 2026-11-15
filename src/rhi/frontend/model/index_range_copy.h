#pragma once

#include <cstdint>

namespace arp::rhi {

struct IndexRangeCopyBudget {
    std::uint32_t contractVersion = 0u;
    std::uint32_t maxSources = 0u, maxRanges = 0u, maxCopyCommands = 0u;
    std::uint64_t maxDestinationBytes = 0u, maxCopyBytes = 0u;
    std::uint64_t maxContentCpuBytes = 0u, maxPreparationCpuBytes = 0u;
    std::uint64_t maxRecordingCpuBytes = 0u;
};

} // namespace arp::rhi
