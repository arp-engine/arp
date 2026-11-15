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

#include "../fixtures/original_command_buffer_upload_inputs_fixture.h"
#include "../fixtures/original_command_inputs_fixture.h"
#include "../fixtures/original_command_render_pass_inputs_fixture.h"
#include "../fixtures/original_command_resource_lease_fixture.h"
#include "../fixtures/original_command_texture_readback_inputs_fixture.h"
#include "../fixtures/original_command_texture_upload_inputs_fixture.h"
#include "../fixtures/original_command_texture_view_source_fixture.h"
#include "../fixtures/texture_readback_input_quota_fixture.h"
#include "../fixtures/texture_readback_ownership_quota_fixture.h"
#include "../fixtures/texture_upload_input_quota_fixture.h"
#include "../fixtures/webgpu_canonical_readback_joins_fixture.h"
#include "../fixtures/webgpu_generic_queue_admission_fixture.h"
#include "../fixtures/webgpu_ordinary_device_contracts_fixture.h"
#include "../fixtures/webgpu_owned_readback_advancement_fixture.h"
#include "../fixtures/webgpu_owned_readback_context_fixture.h"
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
void WebGpuOrdinaryDeviceContractsFixture::verifyReadbackAndQueue(
    const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice)
{
    auto* device = &originalDevice;
    arp::test::OriginalCommandResourceLeaseFixture::verify(*device);
    arp::test::OriginalCommandInputsFixture::verify(*device);
    arp::test::OriginalCommandTextureViewSourceFixture::verify(*device);
    arp::test::OriginalCommandRenderPassInputsFixture::verify(*device);
    arp::test::OriginalCommandTextureUploadInputsFixture::verify(*device);
    arp::test::OriginalCommandBufferUploadInputsFixture::verify(*device);
    arp::test::TextureReadbackOwnershipQuotaFixture::verify(*device);
    arp::test::OriginalCommandTextureReadbackInputsFixture::verify(*device);
    arp::test::WebGpuCanonicalReadbackJoinsFixture::verify(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        mapRead);
    arp::test::WebGpuCanonicalReadbackJoinsFixture::verifyMapCold([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::WebGpuCanonicalReadbackJoinsFixture::verifyMapReceipts(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue);
    arp::test::WebGpuCanonicalReadbackJoinsFixture::verifySnapshotPublication(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue);
    arp::test::WebGpuCanonicalReadbackJoinsFixture::verifyMapExecution(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue);
    arp::test::WebGpuCanonicalReadbackJoinsFixture::verifyRetainedMapping(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue);
    arp::test::WebGpuCanonicalReadbackJoinsFixture::verifyResultStorage([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::WebGpuCanonicalReadbackJoinsFixture::verifyOrdered(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        waitForQueue,
        mapRead);
    arp::test::WebGpuCanonicalReadbackJoinsFixture::prepareOrderedLoss([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::TextureUploadInputQuotaFixture::verify();
    arp::test::TextureReadbackInputQuotaFixture::verify();
    arp::test::WebGpuOwnedReadbackContextFixture::verifyActual(*device, desc);
    arp::test::WebGpuOwnedReadbackAdvancementFixture::verifyActual(desc);
    arp::test::WebGpuGenericQueueAdmissionFixture::verifyActual(*device);
}
} // namespace arp::test
#endif
