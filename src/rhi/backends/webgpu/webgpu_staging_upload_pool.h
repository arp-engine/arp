#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/backends/webgpu/webgpu_allocator.h"
#include "rhi/frontend/memory/memory_upload_staging_budget.h"
#include "rhi/gpu_result.h"

#include <cstdint>
#include <memory>
#include <string>

namespace arp::rhi_webgpu {
class WebGpuOriginalBufferUploadSource;
struct WebGpuNativeBufferPayload;
struct WebGpuNativeBufferInitializer;

struct WebGpuRhiStagingUploadPoolDesc {
    std::pmr::string label;
    // Zero means no workload-owned staging budget was supplied.
    std::uint64_t byteCapacity = 0u;
    std::uint64_t alignmentBytes = 256;
    bool preferQueueWrite = true;
    std::uint32_t originalSourceContractVersion = 0u;
    bool originalSourcePrototypeOptIn = false;
    std::uint32_t maxOriginalSourceBuffers = 0u;
    std::uint64_t maxOriginalSourceGpuBytes = 0u;
    rhi::semantics::UploadStagingMetadataBudget metadata;
};

struct WebGpuRhiStagingUploadPoolStats {
    std::uint32_t writeCount = 0;
    std::uint32_t liveWriteCount = 0;
    std::uint32_t releasedWriteCount = 0;
    std::uint32_t failedWriteCount = 0;
    std::uint64_t liveBytes = 0;
    std::uint64_t peakBytes = 0;
    rhi::semantics::UploadStagingMetadataStorage metadataStorage =
        rhi::semantics::UploadStagingMetadataStorage::ImmediateCopy;
    std::uint64_t retainedSliceMetadataBytes = 0;
};

class WebGpuRhiStagingUploadPool : public core::SharedObjectIdentity {
public:
    explicit WebGpuRhiStagingUploadPool(WebGpuRhiStagingUploadPoolDesc desc);

    // Queue-write uploads have no persistent GPU staging allocation. Reserve
    // the temporary CPU/JS copy explicitly so the immediate path still obeys
    // the backend upload budget, then release it after the queue API returns.
    // The serialized caller releases the returned aligned byte count once,
    // on both normal and exceptional exit from the synchronous copy API.
    rhi::Result<std::uint64_t> reserveImmediateQueueWrite(
        std::uint64_t sizeBytes, std::uint64_t alignmentBytes);
    void releaseImmediateQueueWrite(std::uint64_t accountedBytes) noexcept;

    rhi::Result<std::shared_ptr<WebGpuNativeBufferPayload>> prepareMappedUpload(
        std::uint64_t, const WebGpuNativeBufferInitializer&);

    bool prefersQueueWrite() const noexcept { return desc_.preferQueueWrite; }

    WebGpuRhiStagingUploadPoolStats stats() const;

    std::uint32_t originalSourceCount() const
    {
        return originalSourceAllocator_.memoryStats().liveResourceCount;
    }

    rhi::MemoryStats originalSourceMemoryStats() const
    {
        return originalSourceAllocator_.memoryStats();
    }

private:
    friend class WebGpuOriginalBufferUploadSource;

    WebGpuRhiStagingUploadPoolDesc desc_;
    rhi::semantics::UploadStagingMetadataLowering metadataLowering_;
    WebGpuRhiAllocator originalSourceAllocator_;
    WebGpuRhiAllocator mappedUploadAllocator_;
    std::uint32_t writeCount_ = 0;
    std::uint32_t liveWriteCount_ = 0;
    std::uint32_t releasedWriteCount_ = 0;
    std::uint32_t failedWriteCount_ = 0;
    std::uint64_t immediateQueueWriteLiveBytes_ = 0;
    std::uint64_t peakLiveBytes_ = 0;
};

} // namespace arp::rhi_webgpu
