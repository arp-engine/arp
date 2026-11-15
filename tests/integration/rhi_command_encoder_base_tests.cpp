// Validator-only tests; native/backend evidence is recorded separately.
#include "../fixtures/capability_override_device.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/command/command_encoder_base.h"
#include "rhi/frontend/device/device_runtime.h"

#include <array>
#include <cassert>
#include <new>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

namespace {
using namespace arp::rhi;
namespace core = arp::core;

class ValidatorCommands final : public CommandBuffer {
public:
    explicit ValidatorCommands(std::uint32_t count) : count_(count) {}

    std::uint32_t commandCount() const override { return count_; }

private:
    std::uint32_t count_;
};

class FakeEncoder final : public CommandEncoderBase {
public:
    FakeEncoder() = default;

    explicit FakeEncoder(const GpuDevice& device) { DeviceRuntime::bindRecording(*this, device); }

    using CommandEncoderBase::transition;
    bool failBegin = false, irreversibleBegin = false, allocationFailure = false,
         publishNull = false;
    bool* loseDuringPublication = nullptr;
    unsigned beginCount = 0u, finishCount = 0u;

    ResourceBarrierResult transition(GpuBuffer&, const ResourceBarrierDesc& d) override
    {
        markCommandOk();
        return {arp::rhi::Status::success(), d.resource, d.before, d.after, false, true};
    }

    ResourceBarrierResult transition(GpuTexture&, const ResourceBarrierDesc& d) override
    {
        markCommandOk();
        return {arp::rhi::Status::success(), d.resource, d.before, d.after, true, true};
    }

    Status pushDebugGroup(std::string_view) override { return Status::success(); }

    Status popDebugGroup() override { return Status::success(); }

    Status insertDebugMarker(std::string_view) override { return Status::success(); }

private:
    class Pass final : public ComputePassEncoder {
    public:
        explicit Pass(FakeEncoder& owner) : owner_(owner), scope_(owner.recordingLifecycle()) {}

        CommandValidationResult setPipeline(const ComputePipeline&) override { return record(); }

        CommandValidationResult bindDescriptorSet(
            std::uint32_t, const DescriptorSet&, const std::uint32_t*, std::uint32_t) override
        {
            return record();
        }

        CommandValidationResult bindDescriptorTable(std::uint32_t, const DescriptorTable&) override
        {
            return record();
        }

        CommandValidationResult pushConstants(
            ShaderStage, std::uint32_t, std::uint32_t, const void*) override
        {
            return record();
        }

        CommandValidationResult dispatch(std::uint32_t, std::uint32_t, std::uint32_t) override
        {
            return record();
        }

        CommandValidationResult dispatchIndirect(const GpuBuffer&, std::uint64_t) override
        {
            return record();
        }

        CommandValidationResult writeTimestamp(const QueryPool&, std::uint32_t) override
        {
            return record();
        }

        CommandValidationResult end() override
        {
            if (const auto status = scope_.validate("TEST-PASS-CLOSED"); !status)
                return CommandValidationResult::failure(status, owner_.recordedCommandCount());
            auto attempt = scope_.beginEnd();
            if (!attempt)
                return arp::rhi::CommandValidationResult::failure(
                    "TEST-PASS-CLOSED", owner_.recordedCommandCount());
            auto result = owner_.markCommandOk();
            attempt.commit();
            return result;
        }

    private:
        CommandValidationResult record()
        {
            if (const auto status = scope_.validate("TEST-PASS-CLOSED"); !status)
                return CommandValidationResult::failure(status, owner_.recordedCommandCount());
            return owner_.markCommandOk();
        }

        FakeEncoder& owner_;
        RecordingPassScope scope_;
    };

    Result<core::UniquePtr<RenderPassEncoder>> executeBeginRenderPass(
        const RenderPassDesc&) override
    {
        auto reservation = reservePass("FakeEncoder render pass already active");
        return Result<core::UniquePtr<RenderPassEncoder>>::failure(reservation
                ? Status::failure("TEST-RENDER-PASS-UNAVAILABLE")
                : lastValidation_.status());
    }

    Result<core::UniquePtr<TransferPassEncoder>> executeBeginTransferPass(
        const TransferPassDesc&) override
    {
        auto reservation = reservePass("FakeEncoder transfer pass already active");
        return Result<core::UniquePtr<TransferPassEncoder>>::failure(reservation
                ? Status::failure("TEST-TRANSFER-PASS-UNAVAILABLE")
                : lastValidation_.status());
    }

    Result<core::UniquePtr<ComputePassEncoder>> executeBeginComputePass(
        const ComputePassDesc&) override
    {
        using Output = Result<core::UniquePtr<ComputePassEncoder>>;
        auto reservation = reservePass("FakeEncoder compute pass already active");
        if (!reservation)
            return Output::failure(lastValidation_.status());
        if (irreversibleBegin)
            reservation.nativeOperation();
        if (allocationFailure)
            throw std::bad_alloc();
        if (failBegin)
            return Output::failure("TEST-NATIVE-BEGIN-FAILED");
        auto pass = core::makeUnique<Pass>(*this);
        ++beginCount;
        markCommandOk();
        reservation.commit();
        if (loseDuringPublication)
            *loseDuringPublication = true;
        return Output::success(std::move(pass));
    }

    Result<core::UniquePtr<CommandBuffer>> executeFinish() override
    {
        using Output = Result<core::UniquePtr<CommandBuffer>>;
        if (!finishGuard("FakeEncoder has unclosed pass"))
            return Output::failure(lastValidation_.status());
        if (allocationFailure)
            throw std::bad_alloc();
        core::UniquePtr<CommandBuffer> commands;
        if (!publishNull)
            commands = core::makeUnique<ValidatorCommands>(recordedCommandCount());
        ++finishCount;
        finishSucceeded();
        if (loseDuringPublication)
            *loseDuringPublication = true;
        return Output::success(std::move(commands));
    }
};

void sharedPassStateAndOwnedFailures()
{
    auto device = createNullDevice();
    FakeEncoder e(*device);
    assert(e.recordedCommandCount() == 0u);
    auto first = e.beginComputePass({});
    assert(first && e.beginCount == 1u);
    auto nested = e.beginComputePass({});
    assert(!nested && e.beginCount == 1u && e.recordedCommandCount() == 1u);
    assert(nested.status().diagnosticIdView().find("already active") != std::string_view::npos);
    auto transfer = e.beginTransferPass({});
    assert(!transfer
        && transfer.status().diagnosticIdView().find("already active") != std::string_view::npos);
    auto render = e.beginRenderPass({});
    assert(!render
        && render.status().diagnosticIdView().find("already active") != std::string_view::npos);
    auto blocked = e.finish();
    assert(!blocked && e.finishCount == 0u
        && blocked.status().diagnosticIdView().find("unclosed pass") != std::string_view::npos);
    assert(first.value()->end().ok());
    auto next = e.beginComputePass({});
    assert(next && !first.value()->end().ok() && next.value()->end().ok());
    auto finished = e.finish();
    assert(finished && finished.value()->commandCount() == e.recordedCommandCount());
    assert(!e.finish() && e.finishCount == 1u && !e.beginComputePass({}));
    assert(nested.status().diagnosticIdView().find("already active") != std::string_view::npos);
}

void rollbackAndTerminalNativeFailure()
{
    auto device = createNullDevice();
    FakeEncoder e(*device);
    e.failBegin = true;
    auto failed = e.beginComputePass({});
    assert(!failed && failed.status().diagnosticIdView() == "TEST-NATIVE-BEGIN-FAILED"
        && !e.recordedCommandCount());
    e.failBegin = false;
    auto retry = e.beginComputePass({});
    assert(retry && retry.value()->end().ok());
    e.failBegin = true;
    e.irreversibleBegin = true;
    auto terminal = e.beginComputePass({});
    assert(!terminal && terminal.status().diagnosticIdView() == "TEST-NATIVE-BEGIN-FAILED");
    e.failBegin = false;
    auto refused = e.beginComputePass({});
    assert(!refused && refused.status().diagnosticIdView() == "RHI-COMMAND-ENCODER-FAILED"
        && !e.finish());
}

void allocationAndPublication()
{
    auto device = createNullDevice();
    std::optional<Result<core::UniquePtr<ComputePassEncoder>>> retained;
    {
        FakeEncoder e(*device);
        e.allocationFailure = true;
        retained.emplace(e.beginComputePass({}));
        assert(
            !*retained && retained->status().diagnosticIdView() == "RHI-RECORDING-CPU-ALLOCATION");
        e.allocationFailure = false;
        auto retry = e.beginComputePass({});
        assert(retry && retry.value()->end().ok());
        e.allocationFailure = true;
        assert(!e.finish());
        e.allocationFailure = false;
        assert(!e.finish());
    }
    assert(retained->status().diagnosticIdView() == "RHI-RECORDING-CPU-ALLOCATION");
    FakeEncoder invalid(*device);
    invalid.publishNull = true;
    bool caught = false;
    try {
        invalid.finish();
    } catch (const core::DiagnosticError& error) {
        caught = std::string_view(error.what()) == "RHI-RECORDING-SUCCESS-OWNER-REQUIRED";
    }
    assert(caught);
}

void recordingDeviceAdmissionAndPublication()
{
    // Ordinary recording has neither DiagnosticSink nor an Original opt-in.
    // This fixture proves shared admission/call order, not native execution.
    class Device final : public arp::tests::CapabilityOverrideDevice {
    public:
        explicit Device(GpuDevice& inner) : CapabilityOverrideDevice(inner, nullptr) {}

        bool lost = false;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }
    };

    auto inner = createNullDevice();
    FakeEncoder unbound;
    assert(unbound.beginComputePass({}).status().diagnosticIdView()
        == "RHI-RECORDING-DEVICE-DOMAIN-REQUIRED");
    assert(unbound.finish().status().diagnosticIdView() == "RHI-RECORDING-DEVICE-DOMAIN-REQUIRED");
    assert(!unbound.beginCount && !unbound.finishCount);

    for (bool duringFinish : {false, true}) {
        Device device(*inner);
        FakeEncoder encoder(device);
        encoder.loseDuringPublication = &device.lost;
        const auto generation = device.availability().generation;
        const auto status =
            duringFinish ? encoder.finish().status() : encoder.beginComputePass({}).status();
        assert(status.diagnosticIdView() == "RHI-DEVICE-LOST" && status.contextCount() == 1u
            && status.context()[0].value == generation);
        assert(encoder.beginCount == (duringFinish ? 0u : 1u)
            && encoder.finishCount == (duringFinish ? 1u : 0u));
        device.lost = false; // Terminal loss cannot revive this generation.
        assert(encoder.beginComputePass({}).status().diagnosticIdView() == "RHI-DEVICE-LOST");
        assert(encoder.finish().status().diagnosticIdView() == "RHI-DEVICE-LOST");
        assert(encoder.beginCount == (duringFinish ? 0u : 1u)
            && encoder.finishCount == (duringFinish ? 1u : 0u));
    }
    {
        Device device(*inner);
        FakeEncoder live(device);
        auto pass = live.beginComputePass({});
        assert(pass);
        const auto count = live.recordedCommandCount();
        device.lost = true;
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 1000u; ++i) {
            const auto dispatch = pass.value()->dispatch(1u, 1u, 1u);
            const auto end = pass.value()->end();
            assert(dispatch.status().diagnosticIdView() == "RHI-DEVICE-LOST"
                && end.status().diagnosticIdView() == "RHI-DEVICE-LOST");
            assert(dispatch.recordedCommandCount() == count && end.recordedCommandCount() == count
                && live.recordedCommandCount() == count);
        }
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        assert(live.finish().status().diagnosticIdView() == "RHI-DEVICE-LOST" && !live.finishCount);
    }
    Device device(*inner);
    FakeEncoder lost(device);
    device.lost = true; // No intervening availability() call latches this loss.
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(lost.beginComputePass({}).status().diagnosticIdView() == "RHI-DEVICE-LOST");
    assert(lost.finish().status().diagnosticIdView() == "RHI-DEVICE-LOST");
    assert(!lost.beginCount && !lost.finishCount);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
}

void recordingDeviceTeardownAndIdentity()
{
    auto device = createNullDevice();
    auto foreign = createNullDevice();
    FakeEncoder encoder(*device);
    DeviceRuntime::bindRecording(encoder, *device); // Idempotent, no new authority.
    bool rejected = false;
    try {
        DeviceRuntime::bindRecording(encoder, *foreign);
    } catch (const core::DiagnosticError& error) {
        rejected = std::string_view(error.what()) == "RHI-RECORDING-FOREIGN-DEVICE-DOMAIN";
    }
    assert(rejected);
    FakeEncoder active(*device);
    auto pass = active.beginComputePass({});
    assert(pass);
    const auto commands = active.recordedCommandCount();
    auto secondary = device->createSecondaryCommandEncoder({}).takeValue();
    auto bundle = device->createRenderBundleEncoder({}).takeValue();
    const auto generation = device->availability().generation;
    device.reset();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    const auto begun = encoder.beginComputePass({});
    const auto finished = encoder.finish();
    const auto second = secondary->finish();
    const auto bundled = bundle->finish();
    const auto dispatch = pass.value()->dispatch(1u, 1u, 1u);
    const auto ended = pass.value()->end();
    assert(dispatch.status().diagnosticIdView() == "RHI-DEVICE-RETIRED"
        && ended.status().diagnosticIdView() == "RHI-DEVICE-RETIRED"
        && active.recordedCommandCount() == commands && !active.finishCount);
    for (const auto* status :
        {&begun.status(), &finished.status(), &second.status(), &bundled.status()}) {
        assert(status->diagnosticIdView() == "RHI-DEVICE-RETIRED" && status->contextCount() == 1u
            && status->context()[0].value == generation);
    }
    assert(!encoder.beginCount && !encoder.finishCount);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    rejected = false;
    try {
        DeviceRuntime::bindRecording(encoder, *foreign);
    } catch (const core::DiagnosticError& error) {
        rejected = std::string_view(error.what()) == "RHI-RECORDING-FOREIGN-DEVICE-DOMAIN";
    }
    assert(rejected); // An expired original binding cannot be replaced either.
}

void commandResultOwnsDiagnostic()
{
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    auto retained = CommandValidationResult::recorded(7u);
    {
        std::array<char, 32> transient{"TEST-COMMAND-RESULT-OWNED"};
        retained = CommandValidationResult::failure(
            Status::failure(transient.data(), {{DiagnosticContextField::RequestedBytes, 48u}}), 7u);
        transient.fill('x');
    }
    for (unsigned i = 0; i < 1000u; ++i) {
        auto copied = retained;
        auto moved = std::move(copied);
        assert(!moved.ok() && !moved.isDeferred() && moved.recordedCommandCount() == 7u);
        assert(moved.status().diagnosticIdView() == "TEST-COMMAND-RESULT-OWNED");
        assert(moved.status().contextCount() == 1u && moved.status().context()[0].value == 48u);
        const auto deferred = CommandValidationResult::deferred(moved.status(), 7u);
        assert(!deferred && deferred.isDeferred() && deferred.recordedCommandCount() == 7u);
        assert(deferred.status().diagnosticIdView() == moved.status().diagnosticIdView());
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    const auto recorded = CommandValidationResult::recorded(8u);
    assert(recorded && !recorded.isDeferred() && recorded.recordedCommandCount() == 8u);
    bool invalid = false;
    try {
        CommandValidationResult::deferred(Status::success(), 7u);
    } catch (const core::DiagnosticError& error) {
        invalid = std::string_view(error.what()) == "RHI-COMMAND-FAILURE-STATUS-REQUIRED";
    }
    assert(invalid);
    // The retained failure remains owned even after copies and later operations.
    assert(retained.status().diagnosticIdView() == "TEST-COMMAND-RESULT-OWNED");
}

void barrierResultOwnsFailureAndMetadata()
{
    static_assert(!std::is_default_constructible_v<ResourceBarrierResult>);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    const ResourceBarrierResult applied{Status::success(),
        GpuResourceId{42u},
        ResourceState::CopyDst,
        ResourceState::ShaderRead,
        true,
        true,
        PipelineStage::Transfer,
        PipelineStage::FragmentShader,
        ResourceAccess::TransferWrite,
        ResourceAccess::ShaderRead};
    auto retained = applied;
    {
        std::array<char, 32> diagnostic{"TEST-BARRIER-RESULT-OWNED"};
        retained = applied.withFailure(
            Status::failure(diagnostic.data(), {{DiagnosticContextField::ResourceIdentity, 42u}}));
        diagnostic.fill('x');
    }
    for (unsigned i = 0u; i < 1000u; ++i) {
        auto copied = retained;
        const auto moved = std::move(copied);
        assert(!moved && moved.status().diagnosticIdView() == "TEST-BARRIER-RESULT-OWNED");
        assert(moved.status().contextCount() == 1u && moved.status().context()[0].value == 42u);
        assert(moved.resource == applied.resource && moved.before == applied.before
            && moved.after == applied.after && moved.subresourceAware && moved.stageAccessAware);
        assert(moved.sourceStages == applied.sourceStages
            && moved.destinationStages == applied.destinationStages
            && moved.sourceAccess == applied.sourceAccess
            && moved.destinationAccess == applied.destinationAccess);
    }
    assert(applied && applied.status().diagnosticIdView().empty());
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    bool rejected = false;
    try {
        applied.withFailure(Status::success());
    } catch (const core::DiagnosticError& error) {
        rejected = std::string_view(error.what()) == "RHI-BARRIER-FAILURE-STATUS-REQUIRED";
    }
    assert(rejected);
}
} // namespace

int main()
{
    sharedPassStateAndOwnedFailures();
    rollbackAndTerminalNativeFailure();
    allocationAndPublication();
    recordingDeviceAdmissionAndPublication();
    recordingDeviceTeardownAndIdentity();
    commandResultOwnsDiagnostic();
    barrierResultOwnsFailureAndMetadata();
}
