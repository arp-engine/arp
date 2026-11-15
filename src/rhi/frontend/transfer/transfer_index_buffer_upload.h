#pragma once

#include "rhi/frontend/model/index_buffer_upload.h"
#include "rhi/frontend/submission/submit_result.h"
#include "rhi/gpu_commands.h"
#include "rhi/gpu_resources.h"

namespace arp::rhi {

// A successful factory result can contain an accepted submit error. Preserve
// its completion and owned destination; inspect submission.success before use.
// Neither the descriptor nor this envelope can manufacture content authority.
struct IndexBufferUpload {
    core::UniquePtr<GpuBuffer> buffer;
    SubmitResult submission;
};

} // namespace arp::rhi
