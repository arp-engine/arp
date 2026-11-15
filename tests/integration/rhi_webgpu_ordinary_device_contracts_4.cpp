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

#include "../fixtures/original_buffer_state_fixture.h"
#include "../fixtures/original_command_typed_source_contract_fixture.h"
#include "../fixtures/original_descriptor_factory_content_fixture.h"
#include "../fixtures/original_texture_state_fixture.h"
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
void WebGpuOrdinaryDeviceContractsFixture::verifyDescriptorAndResourceState(
    const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice)
{
    auto* device = &originalDevice;
    arp::test::OriginalDescriptorFactoryContentFixture::verify([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    arp::test::OriginalDescriptorFactoryContentFixture::verifyNativeLossGate([&]() {
        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
    });
    verifyOriginalStreamGeometry(desc);
    arp::test::OriginalCommandTypedSourceContractFixture::verifyOriginalResources(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        true,
        true);
    arp::test::OriginalCommandTypedSourceContractFixture::verifyOriginalResources(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        true,
        true,
        true);
    arp::test::OriginalBufferStateFixture::verify(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        [](arp::rhi::GpuBuffer& buffer,
            arp::rhi::ResourceState before,
            arp::rhi::ResourceState after,
            arp::core::MutationJournal* journal) {
            return arp::rhi_webgpu::transitionWebGpuRhiBuffer(
                buffer, {buffer.id(), {}, before, after}, journal);
        });
    arp::test::OriginalTextureStateFixture::verify(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        [](arp::rhi::GpuTexture& texture,
            const arp::rhi::TextureSubresourceRange& range,
            arp::rhi::ResourceState before,
            arp::rhi::ResourceState after,
            arp::core::MutationJournal* journal) {
            return arp::rhi_webgpu::transitionWebGpuRhiTexture(
                texture, {texture.id(), range, before, after}, journal);
        },
        true);
}
} // namespace arp::test
#endif
