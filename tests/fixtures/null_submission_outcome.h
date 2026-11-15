#pragma once
#include "rhi/gpu_device.h"

#include <cstdlib>

namespace arp::tests {
using namespace rhi;

// Null-only adversarial submit outcomes. These are never native evidence.
class ObservedCompletion final : public GpuCompletion {
public:
    GpuCompletionState state = GpuCompletionState::Pending;
    GpuCompletionKind mode = GpuCompletionKind::Validator;

    GpuCompletionKind kind() const noexcept override { return mode; }

    GpuCompletionObservation poll() const noexcept override { return {state, Status::success()}; }

    Status wait() const override { std::abort(); }
};

class OutcomeQueue final : public GpuQueue {
public:
    std::shared_ptr<ObservedCompletion> completion = core::makeShared<ObservedCompletion>();
    bool reject = false, acceptedError = false;
    std::uint32_t rejectAt = 0u, acceptedErrorAt = 0u;
    std::shared_ptr<ObservedCompletion> secondCompletion;

    GpuQueueRole role() const override { return GpuQueueRole::Graphics; }

    std::uint32_t submitCount() const override { return count; }

protected:
    SubmitResult executeSubmit(const CommandBuffer&) override
    {
        ++count;
        return (reject || count == rejectAt)
            ? SubmitResult::rejected(Status::failure("TEST-INDEX-UPLOAD-REJECTED"))
            : SubmitResult::accepted(
                  count == 2u && secondCompletion ? secondCompletion : completion,
                  1u,
                  (acceptedError || count == acceptedErrorAt)
                      ? Status::failure("TEST-INDEX-UPLOAD-ACCEPTED-ERROR")
                      : Status::success());
    }

    SubmitResult executeSubmit(const CommandBuffer& command, GpuFence*) override
    {
        return executeSubmit(command);
    }

    SubmitResult executeSubmit(const CommandBuffer& command,
        GpuTimelineSemaphore*,
        std::uint64_t,
        GpuTimelineSemaphore*,
        std::uint64_t,
        GpuFence*) override
    {
        return executeSubmit(command);
    }

private:
    std::uint32_t count = 0u;
};

} // namespace arp::tests
