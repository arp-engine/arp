#include "core/diagnostics/diagnostic_error.h"
#include "core/ownership/monotonic_id_sequence.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/memory/allocation_lifetime.h"
#include "rhi/gpu_completion.h"
#include "rhi/gpu_resources.h"

namespace arp::rhi {

bool GpuBuffer::originalPoolAllocationCharged() const noexcept
{
    return originalAllocationLifetime_ && originalAllocationLifetime_->hasPoolCharge();
}

bool GpuTexture::originalPoolAllocationCharged() const noexcept
{
    return originalAllocationLifetime_ && originalAllocationLifetime_->hasPoolCharge();
}

GpuBuffer::InitializedIndexContent::InitializedIndexContent(
    std::shared_ptr<const IndexInputConsumptionContract> indices,
    std::shared_ptr<const GpuBufferWriteSealState> state,
    std::uint64_t revision,
    std::uint64_t maxAnalysisIndices,
    std::shared_ptr<const GpuCompletion> uploadCompletion) noexcept
    : indices_(std::move(indices)), state_(std::move(state)), revision_(revision),
      maxAnalysisIndices_(maxAnalysisIndices), uploadCompletion_(std::move(uploadCompletion))
{}

const char* GpuBuffer::InitializedIndexContent::diagnostic() const noexcept
{
    if (uploadCompletion_) {
        switch (uploadCompletion_->poll().state) {
        case GpuCompletionState::Pending:
            return "RHI-INDEX-CONTENT-UPLOAD-PENDING";
        case GpuCompletionState::Failed:
            return "RHI-INDEX-CONTENT-UPLOAD-FAILED";
        case GpuCompletionState::Completed:
            break;
        }
    }
    if (state_->indexContentAccess_.load(std::memory_order_acquire) == UINT64_MAX)
        return "RHI-INDEX-CONTENT-WRITE-IN-PROGRESS";
    return state_->indexContentRevision() == revision_ ? nullptr : "RHI-INDEX-CONTENT-STALE";
}

const char* GpuBuffer::InitializedIndexContent::analyze(IndexFormat format,
    std::uint64_t bindingOffset,
    std::uint64_t firstIndex,
    std::uint64_t count,
    std::int32_t baseVertex,
    IndexDrawRange& output,
    CommandValidationMode validationMode) const noexcept
{
    output = {};
    if (const auto* id = diagnostic())
        return id;
    if (format != indices_->format())
        return "RHI-INDEX-CONTENT-FORMAT";
    return indices_->analyzeBoundDraw(
        bindingOffset, firstIndex, count, baseVertex, maxAnalysisIndices_, output, validationMode);
}

GpuResourceId allocateGpuResourceId()
{
    static core::MonotonicIdSequence identities;
    const auto value = identities.tryAcquire();
    if (value == 0u) {
        throw core::DiagnosticError("RHI-RESOURCE-ID-EXHAUSTED");
    }
    return {value};
}

} // namespace arp::rhi
