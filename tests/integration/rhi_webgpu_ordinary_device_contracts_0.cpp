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

#include "../fixtures/canonical_texture_content_creation_fixture.h"
#include "../fixtures/original_command_lifecycle_reservation_fixture.h"
#include "../fixtures/original_command_native_lifecycle_fixture.h"
#include "../fixtures/original_command_ordered_upload_contract_fixture.h"
#include "../fixtures/original_command_recording_seal_fixture.h"
#include "../fixtures/original_command_stream_copy_fixture.h"
#include "../fixtures/original_descriptor_buffer_binding_fixture.h"
#include "../fixtures/original_device_native_loss_observation_fixture.h"
#include "../fixtures/original_typed_native_cold_contract_fixture.h"
#include "../fixtures/original_typed_native_loss_registration_fixture.h"
#include "../fixtures/original_typed_usage_projection_fixture.h"
#include "../fixtures/typed_shader_usage_scope_contract_fixture.h"
#include "../fixtures/webgpu_canonical_buffer_upload_source_fixture.h"
#include "../fixtures/webgpu_canonical_callback_custody_fixture.h"
#include "../fixtures/webgpu_canonical_cold_admission_fixture.h"
#include "../fixtures/webgpu_canonical_cold_command_fixture.h"
#include "../fixtures/webgpu_canonical_copy_pass_lowering_fixture.h"
#include "../fixtures/webgpu_canonical_issuer_preparation_fixture.h"
#include "../fixtures/webgpu_canonical_loss_bound_closure_fixture.h"
#include "../fixtures/webgpu_canonical_native_closure_fixture.h"
#include "../fixtures/webgpu_canonical_ordered_copy_attachment_fixture.h"
#include "../fixtures/webgpu_canonical_scoped_recording_fixture.h"
#include "../fixtures/webgpu_canonical_submission_fixture.h"
#include "../fixtures/webgpu_canonical_texture_upload_source_fixture.h"
#include "../fixtures/webgpu_ordinary_device_contracts_fixture.h"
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
void WebGpuOrdinaryDeviceContractsFixture::verifyRecordingAndTransfers(
    const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice)
{
    auto* device = &originalDevice;
    arp::test::OriginalDescriptorBufferBindingFixture::verifyNoHotQueries([] {
        arp::test::OriginalTypedNativeColdContractFixture::verifyContract();
    });
    arp::test::OriginalDescriptorBufferBindingFixture::verifyNoHotQueries([] {
        arp::test::TypedShaderUsageScopeContractFixture::verifyContract();
    });
    arp::test::OriginalDescriptorBufferBindingFixture::verifyNoHotQueries([] {
        arp::test::OriginalTypedUsageProjectionFixture::verifyContract();
    });
    arp::test::OriginalTypedNativeLossRegistrationFixture::verifyNative([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalCommandStreamCopyFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalDeviceNativeLossObservationFixture::verifyMissing([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalDeviceNativeLossObservationFixture::verifyNative([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalCommandLifecycleReservationFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalCommandRecordingSealFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalCommandNativeLifecycleFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::WebGpuCanonicalCopyPassLoweringFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::WebGpuCanonicalIssuerPreparationFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::WebGpuCanonicalScopedRecordingFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::WebGpuCanonicalSubmissionFixture::verify(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue,
        mapRead);
    arp::test::WebGpuCanonicalOrderedCopyAttachmentFixture::verifyNative(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue,
        mapRead);
    arp::test::WebGpuCanonicalBufferUploadSourceFixture::verify(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue,
        mapRead);
    arp::test::WebGpuCanonicalTextureUploadSourceFixture::verify(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue,
        mapRead);
    arp::test::CanonicalTextureContentCreationFixture::verifyNative([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalCommandOrderedUploadContractFixture::verifyContract();
    arp::test::WebGpuCanonicalCallbackCustodyFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::WebGpuCanonicalColdCommandFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::WebGpuCanonicalColdAdmissionFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::WebGpuCanonicalLossBoundClosureFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::WebGpuCanonicalNativeClosureFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
}
} // namespace arp::test
#endif
