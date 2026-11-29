#pragma once

#include "core/ownership/lifetime_epoch.h"
#include "rhi/frontend/model/command_recording_state.h"
#include "rhi/gpu_result.h"

#include <cstdint>
#include <optional>
#include <utility>

namespace arp::rhi {
class GpuDevice;
class DeviceRuntime;
struct Extent3D;
class RenderBundle;
class SecondaryCommandBuffer;

// RecordingLifecycle/1. Reservation changes no native state. A failed attempt
// may return to Recording only until an irreversible native operation begins.
// Backend pass wrappers can end a scope, but cannot write the lifecycle value.
class RecordingLifecycle final {
public:
    class PassEndAttempt final {
        friend class RecordingLifecycle;

        explicit PassEndAttempt(RecordingLifecycle* owner) noexcept : owner_(owner) {}

    public:
        PassEndAttempt() noexcept : owner_(nullptr) {}

        PassEndAttempt(const PassEndAttempt&) = delete;
        PassEndAttempt& operator=(const PassEndAttempt&) = delete;

        PassEndAttempt(PassEndAttempt&& other) noexcept
            : owner_(std::exchange(other.owner_, nullptr))
        {}

        ~PassEndAttempt()
        {
            if (owner_)
                owner_->fail();
        }

        explicit operator bool() const noexcept { return owner_ != nullptr; }

        void commit() noexcept
        {
            if (owner_) {
                owner_->endPass();
                owner_ = nullptr;
            }
        }

    private:
        RecordingLifecycle* owner_;
    };

    class PassReservation final {
        friend class RecordingLifecycle;

        explicit PassReservation(RecordingLifecycle* owner) noexcept : owner_(owner) {}

    public:
        PassReservation() noexcept : owner_(nullptr) {}

        PassReservation(const PassReservation&) = delete;
        PassReservation& operator=(const PassReservation&) = delete;

        PassReservation(PassReservation&& other) noexcept
            : owner_(std::exchange(other.owner_, nullptr))
        {}

        ~PassReservation()
        {
            if (owner_)
                owner_->cancelPass();
        }

        explicit operator bool() const noexcept { return owner_ != nullptr; }

        void nativeOperation() noexcept
        {
            if (owner_)
                owner_->irreversible_ = true;
        }

        bool commit() noexcept
        {
            if (!owner_ || !owner_->reserved_ || owner_->state_ != CommandRecordingState::Recording)
                return false;
            owner_->reserved_ = false;
            owner_->irreversible_ = false;
            owner_->commandCount_ = nullptr;
            owner_->state_ = CommandRecordingState::PassActive;
            owner_ = nullptr;
            return true;
        }

    private:
        RecordingLifecycle* owner_;
    };

    RecordingLifecycle() = default;
    RecordingLifecycle(const RecordingLifecycle&) = delete;
    RecordingLifecycle& operator=(const RecordingLifecycle&) = delete;

    CommandRecordingState state() const noexcept { return state_; }

    CommandValidationMode validationMode() const noexcept { return validationMode_; }

    bool active() const noexcept { return state_ == CommandRecordingState::PassActive; }

    bool terminal() const noexcept
    {
        return state_ == CommandRecordingState::Finished || state_ == CommandRecordingState::Failed;
    }

    bool reserved() const noexcept { return reserved_; }

    Status availability(std::uint32_t additionalCommands = 1u) const noexcept;

    // Called after pass admission, on paths governed by queried/validator
    // group-count facts. Profiles with independent finite proof keep that gate.
    Status validateDispatchGroups(const Extent3D& groups) const noexcept;
    Status validateConsumption(const RenderBundle&) const noexcept;
    Status validateConsumption(const SecondaryCommandBuffer&) const noexcept;

    // Observe the already-owned counter; no parallel command ledger or owner.
    void observeCommandCount(std::uint32_t& count) noexcept { recordedCommands_ = &count; }

    Status initializeGraphicsSection(
        RecordingLifecycle& section, std::uint32_t& count, std::uint32_t capacity) const noexcept
    {
        const auto status = availability(0u);
        if (!status)
            return status;
        if (!active() || section.state_ != CommandRecordingState::Recording || !capacity)
            return Status::failure("RHI-GRAPHICS-SECTION-LIFECYCLE");
        section.device_ = device_;
        section.deviceGeneration_ = deviceGeneration_;
        section.validationMode_ = validationMode_;
        section.observeCommandCount(count);
        section.maxRecordedCommands_ = capacity;
        section.state_ = CommandRecordingState::PassActive;
        return Status::success();
    }

    Status commandCapacity(std::uint32_t additionalCommands) const noexcept
    {
        const auto used = recordedCommands_ ? *recordedCommands_ : 0u;
        if (additionalCommands > UINT32_MAX - used)
            return Status::failure("RHI-RECORDING-COMMAND-COUNT-OVERFLOW");
        if (maxRecordedCommands_
            && (used > *maxRecordedCommands_ || additionalCommands > *maxRecordedCommands_ - used))
            return Status::failure("RHI-RECORDING-COMMAND-CAPACITY");
        return Status::success();
    }

    PassEndAttempt beginEnd() noexcept { return PassEndAttempt(active() ? this : nullptr); }

    PassReservation reservePass(std::uint32_t* commandCount = nullptr) noexcept
    {
        if (state_ != CommandRecordingState::Recording || reserved_)
            return PassReservation(nullptr);
        reserved_ = true;
        irreversible_ = false;
        commandCount_ = commandCount;
        initialCommandCount_ = commandCount ? *commandCount : 0u;
        return PassReservation(this);
    }

    void nativeOperation() noexcept
    {
        if (reserved_)
            irreversible_ = true;
    }

    bool endPass() noexcept
    {
        if (!active())
            return false;
        state_ = CommandRecordingState::Recording;
        return true;
    }

    bool beginFinish() noexcept
    {
        if (state_ != CommandRecordingState::Recording || reserved_)
            return false;
        // Failure or unwinding during native finalization is terminal.
        finishing_ = true;
        state_ = CommandRecordingState::Failed;
        return true;
    }

    bool finish() noexcept
    {
        if (!finishing_)
            return false;
        finishing_ = false;
        state_ = CommandRecordingState::Finished;
        return true;
    }

    void fail() noexcept
    {
        finishing_ = false;
        state_ = CommandRecordingState::Failed;
    }

private:
    friend class DeviceRuntime;
    CommandValidationMode validationMode_ = CommandValidationMode::Runtime;
    core::LifetimeObserver<const GpuDevice> device_;
    std::uint64_t deviceGeneration_ = 0u;
    const std::uint32_t* recordedCommands_ = nullptr;
    std::optional<std::uint32_t> maxRecordedCommands_;

    void cancelPass() noexcept
    {
        if (reserved_) {
            reserved_ = false;
            if (irreversible_)
                fail();
            else if (commandCount_)
                *commandCount_ = initialCommandCount_;
            commandCount_ = nullptr;
            irreversible_ = false;
        }
    }

    CommandRecordingState state_ = CommandRecordingState::Recording;
    bool reserved_ = false;
    bool irreversible_ = false;
    bool finishing_ = false;
    std::uint32_t* commandCount_ = nullptr;
    std::uint32_t initialCommandCount_ = 0u;
};

// One-shot wrapper custody. An ended wrapper cannot observe or end a later
// scope on the same encoder. Cold wrappers may be built before reservation.
class RecordingPassScope final {
public:
    explicit RecordingPassScope(RecordingLifecycle& owner) noexcept : owner_(owner) {}

    bool active() const noexcept { return !closed_ && owner_.active(); }

    CommandValidationMode validationMode() const noexcept { return owner_.validationMode(); }

    Status initializeGraphicsSection(
        RecordingLifecycle& section, std::uint32_t& count, std::uint32_t capacity) const noexcept
    {
        return active() ? owner_.initializeGraphicsSection(section, count, capacity)
                        : Status::failure("RHI-GRAPHICS-SECTION-LIFECYCLE");
    }

    Status commandCapacity(std::uint32_t count) const noexcept
    {
        return owner_.commandCapacity(count);
    }

    Status validate(std::string_view inactiveDiagnostic = "RHI-COMMAND-PASS-NOT-ACTIVE",
        std::uint32_t additionalCommands = 1u) const noexcept
    {
        return active() ? owner_.availability(additionalCommands)
                        : Status::failure(inactiveDiagnostic);
    }

    Status validateDispatchGroups(const Extent3D& groups) const noexcept
    {
        return owner_.validateDispatchGroups(groups);
    }

    class EndAttempt final {
    public:
        EndAttempt(RecordingPassScope* scope, RecordingLifecycle::PassEndAttempt attempt) noexcept
            : scope_(scope), attempt_(std::move(attempt))
        {}

        EndAttempt(const EndAttempt&) = delete;
        EndAttempt& operator=(const EndAttempt&) = delete;

        ~EndAttempt()
        {
            if (scope_)
                scope_->closed_ = true;
        }

        explicit operator bool() const noexcept { return bool(attempt_); }

        void commit() noexcept
        {
            if (scope_) {
                attempt_.commit();
                scope_->closed_ = true;
                scope_ = nullptr;
            }
        }

    private:
        RecordingPassScope* scope_;
        RecordingLifecycle::PassEndAttempt attempt_;
    };

    template <class Recorded> Status validateConsumption(const Recorded& recorded) const noexcept
    {
        if (const auto status = validate("RHI-COMMAND-PASS-NOT-ACTIVE", recorded.commandCount());
            !status)
            return status;
        return owner_.validateConsumption(recorded);
    }

    void fail() noexcept
    {
        closed_ = true;
        owner_.fail();
    }

    EndAttempt beginEnd() noexcept
    {
        if (!active())
            return EndAttempt(nullptr, {});
        return EndAttempt(this, owner_.beginEnd());
    }

private:
    RecordingLifecycle& owner_;
    bool closed_ = false;
};
} // namespace arp::rhi
