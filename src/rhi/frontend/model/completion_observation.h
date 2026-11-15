#pragma once

#include "rhi/gpu_result.h"

namespace arp::rhi {
enum class GpuCompletionState { Pending, Completed, Failed };
enum class GpuCompletionKind { Validator, Native, Prototype };

struct GpuCompletionObservation final {
    GpuCompletionState state = GpuCompletionState::Pending;
    Status status = Status::success();
};

enum class SubmissionDisposition { Rejected, Accepted };
} // namespace arp::rhi
