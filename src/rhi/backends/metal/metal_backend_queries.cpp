#include "rhi/backends/metal/metal_backend_queries.h"

#include "core/memory/cpu_allocator.h"

#include <limits>

namespace arp::rhi_metal {

rhi::Result<core::UniquePtr<rhi::QueryPool>> createMetalRhiQueryPool(const rhi::QueryPoolDesc& desc,
    const rhi::semantics::NativeBackendCapabilityContract& capabilityContract)
{
    using QueryResult = rhi::Result<core::UniquePtr<rhi::QueryPool>>;
    const auto descriptorValidation = rhi::validateQueryPoolDesc(desc);
    if (!descriptorValidation.success) {
        return QueryResult::failure(descriptorValidation.diagnostics);
    }
    const bool timestamp = desc.type == rhi::QueryType::Timestamp;
    const bool pipelineStatistics = desc.type == rhi::QueryType::PipelineStatistics;
    if (timestamp
        && (!rhi::semantics::hasExecutableOptionalNativeFeature(
                capabilityContract, rhi::semantics::NativeBackendFeature::TimestampQueries)
            || !metalRhiNativeTimestampQueriesAvailable())) {
        return QueryResult::failure("RHI-METAL-TIMESTAMP-QUERY-API-UNAVAILABLE");
    }
    if (pipelineStatistics
        && (!rhi::semantics::hasExecutableOptionalNativeFeature(
                capabilityContract, rhi::semantics::NativeBackendFeature::PipelineStatisticsQueries)
            || !metalRhiNativePipelineStatisticsQueriesAvailable())) {
        return QueryResult::failure("RHI-METAL-PIPELINE-STATISTICS-QUERY-API-UNAVAILABLE");
    }
    auto payload = createMetalRhiNativeQueryPoolPayload(desc);
    if (!payload || !payload->nativeRuntimeBacked) {
        return QueryResult::failure("RHI-METAL-QUERY-POOL-NATIVE-RUNTIME-UNAVAILABLE");
    }
    return QueryResult::success(arp::core::makeUnique<MetalRhiQueryPool>(std::move(payload), desc));
}

const MetalRhiQueryPool* asMetalRhiQueryPool(const rhi::QueryPool& pool)
{
    return dynamic_cast<const MetalRhiQueryPool*>(&pool);
}

} // namespace arp::rhi_metal
