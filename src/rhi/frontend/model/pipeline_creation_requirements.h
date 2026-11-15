#pragma once
#include <cstdint>

namespace arp::rhi {
// Lowering-provided cold creation requirements. This value grants no execution authority.
struct PipelineCreationRequirements {
    std::uint32_t contractVersion = 0u;
    std::uint32_t completionCallbackCount = 0u;
};

// Independent selected profiles retain distinct budget types. Values grant no creation authority.
struct OriginalSynchronousComputeCreationBudget {
    std::uint32_t contractVersion = 0u;
    bool prototypeOptIn = false;
    std::uint64_t maxTargetBytes = 0u, maxLabelBytes = 0u, maxCpuOwnerBytes = 0u,
                  maxCpuNativeBytes = 0u;
};

struct OriginalSynchronousGraphicsCreationBudget {
    std::uint32_t contractVersion = 0u;
    bool prototypeOptIn = false;
    std::uint64_t maxTargetBytes = 0u, maxLabelBytes = 0u, maxCpuOwnerBytes = 0u,
                  maxCpuNativeBytes = 0u;
};

struct OriginalAcceptedPipelineFactoryBudget {
    std::uint32_t contractVersion = 0u;
    bool prototypeOptIn = false;
    std::uint64_t maxCpuWrapperBytes = 0u;
};

struct OriginalAcceptedTableExpansionPipelineBudget {
    std::uint32_t contractVersion = 0u;
    bool prototypeOptIn = false;
    std::uint64_t maxCpuWrapperBytes = 0u;
};

} // namespace arp::rhi
