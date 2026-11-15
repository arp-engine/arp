#pragma once

#include "core/container/array_view.h"
#include "rhi/frontend/model/index_range_copy.h"
#include "rhi/frontend/submission/submit_result.h"
#include "rhi/gpu_resources.h"

#include <optional>

namespace arp::rhi {

struct IndexRangeCopyRange {
    core::SharedPtr<GpuBuffer> source;
    std::uint64_t firstIndex = 0u, indexCount = 0u;
};

struct IndexRangeCopyDesc {
    core::ArrayView<IndexRangeCopyRange> ranges;
    std::uint64_t maxAnalysisIndices = 0u;
    bool copySource = false;
};

enum class IndexRangeCopyState { PendingSources, Submitted };

// PendingSources owns neither a destination nor a submission. Submitted owns
// both, including on an accepted error; only exact completion permits analysis.
struct IndexRangeCopy {
    IndexRangeCopyState state = IndexRangeCopyState::PendingSources;
    core::UniquePtr<GpuBuffer> buffer;
    std::optional<SubmitResult> submission;
};

} // namespace arp::rhi
