#pragma once

#include "core/diagnostics/diagnostic_error.h"
#include "core/ownership/lifetime_epoch.h"
#include "core/ownership/monotonic_id_sequence.h"
#include "rhi/frontend/command/ordered_graphics_execution.h"
#include "rhi/frontend/diagnostics/device_diagnostic_channel.h"
#include "rhi/frontend/model/command_recording_state.h"
#include "rhi/frontend/model/device_availability.h"
#include "rhi/frontend/resource/resource_loss_validation.h"
#include "rhi/frontend/resource/resource_registration_runtime.h"
#include "rhi/gpu_capabilities.h"
#include "rhi/gpu_common.h"

#include <atomic>
#include <optional>

namespace arp::rhi_webgpu {
class WebGpuCanonicalCallbackCustody;
}

namespace arp::rhi::webgl {
class WebGlDevice;
}

namespace arp::rhi {

class GpuDevice;
class CommandEncoder;
class SecondaryCommandEncoder;
class RenderBundleEncoder;

// Device-owned cold publication and terminal lifecycle. No registry/native
// authority is exposed. Publication precedes external visibility of the facade.
class DeviceRuntime final {
    friend class GpuDevice;
    friend class arp::rhi_webgpu::WebGpuCanonicalCallbackCustody;
    friend class webgl::WebGlDevice;

public:
    // Internal publication binding. Observation grants no native/resource authority.
    static Status bindRecording(CommandEncoder&,
        const GpuDevice&,
        std::optional<std::uint32_t> maxRecordedCommands = {},
        std::optional<CommandValidationMode> validationMode = {});
    static void bindRecording(SecondaryCommandEncoder&, const GpuDevice&);
    static void bindRecording(RenderBundleEncoder&, const GpuDevice&);

    explicit DeviceRuntime(std::shared_ptr<const DiagnosticSink> sink = {})
        : generation_(generations_.tryAcquire()),
          diagnostics_(sink
                  ? core::makeShared<DeviceDiagnosticChannel>(generation_, std::move(sink))
                  : nullptr)
    {
        if (!generation_)
            throw core::DiagnosticError("RHI-DEVICE-GENERATION-EXHAUSTED");
    }

    void publish(DeviceCapabilities capabilities)
    {
        if (state_.load(std::memory_order_relaxed) != DeviceAvailabilityState::Initializing)
            throw core::DiagnosticError("RHI-DEVICE-CAPABILITIES-ALREADY-PUBLISHED");
        core::replaceCpuObjectByMove(capabilities_, capabilities);
        state_.store(DeviceAvailabilityState::Active, std::memory_order_release);
    }

    const DeviceCapabilities& capabilities() const noexcept { return capabilities_; }

    std::uint64_t generation() const noexcept { return generation_; }

    DeviceAvailability availability() const noexcept
    {
        const auto state = state_.load(std::memory_order_acquire);
        const auto* diagnostic = state == DeviceAvailabilityState::Active ? nullptr
            : state == DeviceAvailabilityState::Lost                      ? "RHI-DEVICE-LOST"
            : state == DeviceAvailabilityState::Retired                   ? "RHI-DEVICE-RETIRED"
                                                        : "RHI-DEVICE-NOT-PUBLISHED";
        return {generation_, state, diagnostic};
    }

    const std::shared_ptr<const DeviceDiagnosticChannel>& diagnosticLease() const noexcept
    {
        return diagnostics_;
    }

    void lose() const noexcept { terminate(DeviceAvailabilityState::Lost); }

    void retire() const noexcept { terminate(DeviceAvailabilityState::Retired); }

private:
    // Construction is restricted to the original WebGL device after its
    // existing profile, quota and native ownership admission. No public issuer.
    static OriginalOrderedGraphicsExecution::ConstructionKey orderedGraphicsKey() noexcept
    {
        return {};
    }

    // Read-only access to the already issued subscription for native callback
    // custody. It cannot replace the binding, issue an observation or deliver loss.
    static const std::shared_ptr<const OriginalDeviceNativeLossBinding>& nativeLossBinding(
        const OriginalDeviceNativeLossObservation& observation) noexcept
    {
        return observation.binding_;
    }

    template <class Encoder> static void bindRecordingDevice(Encoder&, const GpuDevice&);

    void terminate(DeviceAvailabilityState terminal) const noexcept
    {
        auto expected = DeviceAvailabilityState::Active;
        state_.compare_exchange_strong(
            expected, terminal, std::memory_order_acq_rel, std::memory_order_acquire);
    }

    std::shared_ptr<OriginalDeviceLifetime> lifetime_;
    std::shared_ptr<OriginalDeviceNativeLossBinding> lossBinding_;
    std::shared_ptr<OriginalResourceRegistrationRegistry> registry_;
    core::LifetimeEpoch facadeLifetime_;
    inline static core::MonotonicIdSequence generations_;
    const std::uint64_t generation_;
    DeviceCapabilities capabilities_;
    const std::shared_ptr<const DeviceDiagnosticChannel> diagnostics_;
    mutable std::atomic<DeviceAvailabilityState> state_{DeviceAvailabilityState::Initializing};
};
} // namespace arp::rhi
