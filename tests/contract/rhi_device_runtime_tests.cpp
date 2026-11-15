#include "../fixtures/capability_override_device.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/frontend/resource/resource_device_validation.h"

#include <cassert>
#include <string_view>
#include <type_traits>

namespace {
using namespace arp;
using namespace arp::rhi;

static_assert(std::is_same_v<decltype(std::declval<const GpuDevice&>().capabilities()),
    const DeviceCapabilities&>);
static_assert(noexcept(std::declval<const GpuDevice&>().capabilities()));
static_assert(noexcept(std::declval<const GpuDevice&>().availability()));

void coldPublication()
{
    DeviceRuntime runtime;
    assert(runtime.availability().generation);
    assert(!runtime.availability().active());
    assert(runtime.availability().state == DeviceAvailabilityState::Initializing);
    DeviceCapabilities caps;
    caps.deviceName = "immutable capability publication";
    caps.features.timestampQueries = true;
    runtime.publish(std::move(caps));
    const auto* snapshot = &runtime.capabilities();
    assert(runtime.availability().active());
    bool rejected = false;
    try {
        runtime.publish(DeviceCapabilities{});
    } catch (const core::DiagnosticError& error) {
        rejected = std::string_view(error.what()) == "RHI-DEVICE-CAPABILITIES-ALREADY-PUBLISHED";
    }
    assert(rejected);
    assert(&runtime.capabilities() == snapshot);
    assert(snapshot->deviceName == "immutable capability publication");
    assert(snapshot->features.timestampQueries);
    runtime.lose();
    runtime.retire();
    assert(runtime.availability().state == DeviceAvailabilityState::Lost);
    assert(std::string_view(runtime.availability().diagnosticId) == "RHI-DEVICE-LOST");
    assert(snapshot->features.timestampQueries);

    DeviceRuntime retired;
    retired.publish(DeviceCapabilities{});
    retired.retire();
    retired.lose();
    assert(retired.availability().state == DeviceAvailabilityState::Retired);
    assert(retired.availability().generation != runtime.availability().generation);
}

void facadeObservation()
{
    auto device = createNullDevice();
    auto other = createNullDevice();
    const auto initial = device->availability();
    assert(initial.active());
    assert(other->availability().generation != initial.generation);
    const auto* snapshot = &device->capabilities();
    assert(snapshot->backend == Backend::Null);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0; i < 10000u; ++i) {
        assert(&device->capabilities() == snapshot);
        assert(device->availability().generation == initial.generation);
        assert(device->availability().active());
        assert(!device->timestampQueriesSupported());
        assert(!device->transientAliasingSupported());
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    device->retireOriginalDeviceLifetime();
    assert(!device->availability().active());
    assert(device->availability().state == DeviceAvailabilityState::Retired);
    assert(device->availability().generation == initial.generation);
    assert(&device->capabilities() == snapshot);
    assert(snapshot->core.graphics && snapshot->core.compute);
    assert(other->availability().active());
}

void acceptedPublicationAvailability()
{
    class LossProbe final : public tests::CapabilityOverrideDevice {
    public:
        explicit LossProbe(GpuDevice& inner) : CapabilityOverrideDevice(inner, nullptr) {}

        bool lost = false;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }
    };

    auto inner = createNullDevice();
    LossProbe device(*inner);
    constexpr std::uint64_t bytes = 65536u;
    auto domain = core::makeShared<core::CpuMemoryQuota>(bytes);
    auto metadata = core::makeShared<core::CpuMemoryQuota>(bytes);
    auto wrapper = core::makeShared<core::CpuMemoryQuota>(bytes);
    assert(device.prepareOriginalDeviceLifetime({1u, true, 1u, 2u, bytes}, domain));
    OriginalResourceRegistrationBudget registry;
    registry.contractVersion = 6u;
    registry.prototypeOptIn = true;
    registry.maxPipelineLayouts = registry.maxComputePipelines = registry.maxGraphicsPipelines = 1u;
    registry.maxRetainedOwners = OriginalResourceRegistrationContract::fixedOwnerCount
        + OriginalResourceRegistrationContract::perResourceOwnerCount
        + 2u * (OriginalResourceRegistrationContract::perFullDefinitionPipelineOwnerCount + 1u);
    registry.maxCpuMetadataBytes = bytes;
    assert(device.prepareOriginalResourceRegistration(registry, metadata));
    device.lost = true;
    const auto generation = device.availability().generation;
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (int restored = 0; restored < 2; ++restored) {
        auto compute = device.createOriginalArtifactComputePipeline({}, {1u, true, bytes}, wrapper);
        auto graphics =
            device.createOriginalArtifactGraphicsPipeline({}, {1u, true, bytes}, wrapper);
        assert(!compute && compute.status().diagnosticIdView() == "RHI-DEVICE-LOST");
        assert(!graphics && graphics.status().diagnosticIdView() == "RHI-DEVICE-LOST");
        assert(compute.status().contextCount() == 1u
            && compute.status().context()[0].value == generation);
        assert(graphics.status().contextCount() == 1u
            && graphics.status().context()[0].value == generation);
        device.lost = false;
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations
        && !wrapper->liveBytes());
}

void publicationIdentityAndProxyLoss()
{
    auto device = createNullDevice();
    bool rejected = false;
    try {
        arp::tests::CapabilityOverrideDevice invalid(*device, [](DeviceCapabilities& caps) {
            caps.backend = Backend::Vulkan;
        });
    } catch (const core::DiagnosticError& error) {
        rejected = std::string_view(error.what()) == "RHI-DEVICE-CAPABILITIES-BACKEND-IDENTITY";
    }
    assert(rejected);
    arp::tests::CapabilityOverrideDevice proxy(*device, nullptr);
    const auto generation = proxy.availability().generation;
    const auto* snapshot = &proxy.capabilities();
    assert(proxy.availability().active());
    device->retireOriginalDeviceLifetime();
    assert(proxy.availability().state == DeviceAvailabilityState::Lost);
    proxy.retireOriginalDeviceLifetime();
    assert(proxy.availability().state == DeviceAvailabilityState::Lost);
    assert(proxy.availability().generation == generation);
    assert(&proxy.capabilities() == snapshot);
}
} // namespace

int main()
{
    coldPublication();
    facadeObservation();
    publicationIdentityAndProxyLoss();
    acceptedPublicationAvailability();
}
