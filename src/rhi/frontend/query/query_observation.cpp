#include "rhi/gpu_device.h"

#include <new>

namespace arp::rhi {

Status QueryPool::reset()
{
    if (const auto* diagnostic = originalFactoryLifetimeDiagnostic())
        return Status::failure(diagnostic);
    try {
        return executeReset();
    } catch (const std::bad_alloc&) {
        return Status::failure("RHI-QUERY-RESET-CPU-ALLOCATION");
    }
}

Status QueryPool::executeReset()
{
    return Status::failure("RHI query-pool reset is unavailable");
}

Result<QueryExecutionStatus> QueryPool::executionStatus() const
{
    if (const auto* diagnostic = originalFactoryLifetimeDiagnostic())
        return Result<QueryExecutionStatus>::failure(diagnostic);
    try {
        return executeStatusObservation();
    } catch (const std::bad_alloc&) {
        return Result<QueryExecutionStatus>::failure("RHI-QUERY-OBSERVATION-CPU-ALLOCATION");
    }
}

Result<QueryExecutionStatus> QueryPool::executeStatusObservation() const
{
    return Result<QueryExecutionStatus>::failure(
        "RHI query-pool execution status is not exposed by this backend");
}

} // namespace arp::rhi
