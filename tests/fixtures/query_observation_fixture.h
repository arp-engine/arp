#pragma once

#include "rhi/gpu_device.h"

#include <cassert>

namespace arp::tests {

inline rhi::QueryExecutionState observedQueryState(const rhi::QueryPool& pool)
{
    const auto observation = pool.executionStatus();
    assert(observation);
    return observation.value().state;
}

} // namespace arp::tests
