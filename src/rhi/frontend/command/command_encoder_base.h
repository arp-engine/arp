#pragma once

// Shared L2 recording admission, validation and state-journal custody.

#include "rhi/frontend/command/command_recorded_state.h"
#include "rhi/frontend/command/recording_lifecycle.h"
#include "rhi/gpu_commands.h"
#include "rhi/gpu_resources.h"

#include <cstdint>
#include <utility>

namespace arp::rhi {

class CommandEncoderBase : public CommandEncoder {
public:
    // Bring the two ResourceBarrierDesc overloads from the base interface into
    // this class's scope so the three final overloads below can dispatch to the
    // backend's desc-overriding implementation via virtual resolution. Without
    // this using-declaration the final overloads would shadow the pure-virtual
    // desc overloads and fail to compile.
    CommandEncoderBase() noexcept
    {
        lifecycle_.observeCommandCount(commandCount_);
        attachRecordingLifecycle(lifecycle_);
    }

    explicit CommandEncoderBase(RecordingLifecycle& lifecycle) noexcept : lifecycle_(lifecycle)
    {
        // A shared external lifecycle owns its own counter's lifetime.
        attachRecordingLifecycle(lifecycle_);
    }

    using CommandEncoder::transition;

    std::uint32_t recordedCommandCount() const noexcept override final { return commandCount_; }

    ResourceBarrierResult transition(
        GpuBuffer& buffer, ResourceState before, ResourceState after) override final
    {
        return transition(buffer, makeInferredResourceBarrier(buffer.id(), {}, before, after));
    }

    ResourceBarrierResult transition(
        GpuTexture& texture, ResourceState before, ResourceState after) override final
    {
        return transition(texture,
            makeInferredResourceBarrier(
                texture.id(), defaultTextureSubresourceRange(texture.desc()), before, after));
    }

    ResourceBarrierResult transition(GpuTexture& texture,
        const TextureSubresourceRange& range,
        ResourceState before,
        ResourceState after) override final
    {
        return transition(texture, makeInferredResourceBarrier(texture.id(), range, before, after));
    }

protected:
    core::UniquePtr<core::MutationJournal> recordedStates_ =
        core::makeUnique<core::MutationJournal>();
    std::uint32_t commandCount_ = 0;
    CommandValidationResult lastValidation_ = arp::rhi::CommandValidationResult::recorded(0);

    std::uint32_t commandCount() const noexcept { return commandCount_; }

    bool hasActivePass() const noexcept { return lifecycle_.active(); }

    bool isFinished() const noexcept { return lifecycle_.terminal(); }

    RecordingLifecycle& recordingLifecycle() noexcept { return lifecycle_; }

    void failRecording() noexcept { lifecycle_.fail(); }

    void finishSucceeded() noexcept { lifecycle_.finish(); }

    // ---- Shared helpers ---------------------------------------------------

    // Records a successful command: increments the counter and stamps the
    // validation result. Returns the new validation state.
    CommandValidationResult markCommandOk() noexcept
    {
        ++commandCount_;
        lastValidation_ = arp::rhi::CommandValidationResult::recorded(commandCount_);
        return lastValidation_;
    }

    // Records a failed command: stamps the diagnostics without advancing the
    // counter. Returns the new validation state. Backends call this when a
    // native record call fails.
    CommandValidationResult markCommandFail(std::string_view diagnosticId);

    RecordingLifecycle::PassReservation reservePass(std::string_view activeDiagnostic);

    bool finishGuard(std::string_view unclosedPassDiagnostic);

private:
    RecordingLifecycle ownedLifecycle_;
    RecordingLifecycle& lifecycle_ = ownedLifecycle_;
};

} // namespace arp::rhi
