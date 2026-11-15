#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_binding_space_lowering.h"
#include "rhi/backends/webgpu/webgpu_device.h"
#include "rhi/backends/webgpu/webgpu_native_command_payload_impl.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/backends/webgpu/webgpu_native_runtime.h"
#include "rhi/backends/webgpu/webgpu_native_string_view.h"
#include "rhi/frontend/bindless/bindless_indirect_packet.h"
#include "rhi/frontend/bindless/bindless_shader_package.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/frontend/bindless/bindless_snapshot_metadata.h"
#include "rhi/frontend/model/command_indirect_commands.h"
#include "rhi/gpu_bindless.h"
#include "rhi/gpu_extensions.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/semantics/indirect_instance_lowering.h"
#include "rhi/semantics/webgpu_runtime_capability_bridge.h"
#include "rhi/semantics/webgpu_runtime_profile.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#include <webgpu/webgpu.h>
#endif

#include "../fixtures/original_command_descriptor_slots_fixture.h"
#include "../fixtures/original_device_lifetime_fixture.h"
#include "../fixtures/original_device_native_loss_observer_contract_fixture.h"
#include "../fixtures/original_observed_native_loss_binding_fixture.h"
#include "../fixtures/original_pipeline_factory_registration_fixture.h"
#include "../fixtures/original_resource_registration_fixture.h"
#include "../fixtures/original_runtime_length_native_interval_fixture.h"
#include "../fixtures/original_runtime_length_native_pipeline_fixture.h"
#include "../fixtures/original_typed_attachment_dependency_probe_fixture.h"
#include "../fixtures/original_typed_callback_custody_fixture.h"
#include "../fixtures/original_typed_cold_admission_fixture.h"
#include "../fixtures/original_typed_cold_command_fixture.h"
#include "../fixtures/original_typed_dependency_decision_fixture.h"
#include "../fixtures/original_typed_issuer_preparation_fixture.h"
#include "../fixtures/original_typed_native_payload_fixture.h"
#include "../fixtures/original_typed_shader_dependency_probe_fixture.h"
#include "../fixtures/original_whole_descriptor_write_fixture.h"
#include "../fixtures/webgpu_ordinary_device_contracts_fixture.h"
#include "../fixtures/webgpu_original_l2_device_loss_fixture.h"
#include "../fixtures/webgpu_queue_readback_wait_fixture.h"

#if defined(__EMSCRIPTEN__)
namespace {
bool waitForQueue(WGPUQueue queue)
{
    return arp::test::WebGpuQueueReadbackWaitFixture::queue(queue);
}

bool mapRead(WGPUBuffer buffer, std::size_t bytes)
{
    return arp::test::WebGpuQueueReadbackWaitFixture::map(buffer, bytes);
}
} // namespace

namespace arp::test {
void WebGpuOrdinaryDeviceContractsFixture::verifyLifetimeAndRegistration(
    const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice)
{
    auto* device = &originalDevice;
    arp::test::OriginalDeviceLifetimeFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalRuntimeLengthNativePipelineFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalRuntimeLengthNativeIntervalFixture::verify(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue,
        mapRead);
    arp::test::OriginalWholeDescriptorWriteFixture::verifyContract();
    arp::test::OriginalCommandDescriptorSlotsFixture::verify(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue,
        mapRead);
    arp::test::OriginalTypedDependencyDecisionFixture::verifyContract();
    arp::test::OriginalTypedNativePayloadFixture::verifyContract();
    arp::test::OriginalTypedColdAdmissionFixture::verifyContract();
    arp::test::OriginalTypedColdCommandFixture::verifyContract();
    arp::test::OriginalDeviceNativeLossObserverContractFixture::verify();
    arp::test::OriginalObservedNativeLossBindingFixture::verifyContract();
    arp::test::OriginalTypedCallbackCustodyFixture::verifyContract();
    arp::test::OriginalTypedIssuerPreparationFixture::verifyContract();
    arp::test::OriginalObservedNativeLossBindingFixture::prepare([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalTypedAttachmentDependencyProbeFixture::verifyContract();
    arp::test::OriginalTypedAttachmentDependencyProbeFixture::verify(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue,
        mapRead);
    arp::test::OriginalTypedCallbackCustodyFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalTypedShaderDependencyProbeFixture::verify(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue,
        mapRead);
    arp::test::WebGpuOriginalL2DeviceLossFixture::prepare([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalResourceRegistrationFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalPipelineFactoryRegistrationFixture::verifyWebGpuFacadeAndLossGate([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalPipelineFactoryRegistrationFixture::verifyWebGpuFacadeAndLossGate(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        4u);
}
} // namespace arp::test
#endif
