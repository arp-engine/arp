#pragma once

#include "rhi/frontend/model/index_buffer_upload.h"
#include "rhi/frontend/submission/submit_result.h"
#include "rhi/gpu_commands.h"
#include "rhi/gpu_resources.h"

#include <chrono>

namespace arp::rhi {

// A synchronous, opt-in timer shared by the vertex and index upload paths.
class BufferUploadCpuTimer final {
public:
    explicit BufferUploadCpuTimer(BufferUploadCpuTimings* timings) noexcept : timings_(timings)
    {
        if (timings_) {
            *timings_ = {};
            previous_ = Clock::now();
        }
    }

    void mark(std::uint64_t BufferUploadCpuTimings::* phase) noexcept
    {
        if (timings_) {
            const auto now = Clock::now();
            timings_->*phase =
                std::chrono::duration_cast<std::chrono::nanoseconds>(now - previous_).count();
            previous_ = now;
        }
    }

private:
    using Clock = std::chrono::steady_clock;
    BufferUploadCpuTimings* timings_;
    Clock::time_point previous_{};
};

// A successful factory result can contain an accepted submit error. Preserve
// its completion and owned destination; inspect submission.success before use.
// Neither the descriptor nor this envelope can manufacture content authority.
struct IndexBufferUpload {
    core::UniquePtr<GpuBuffer> buffer;
    SubmitResult submission;
    core::UniquePtr<GpuBuffer> vertexBuffer{};
};

} // namespace arp::rhi
