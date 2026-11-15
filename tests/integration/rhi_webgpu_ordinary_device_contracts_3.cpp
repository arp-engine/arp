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
#include "rhi/frontend/pipeline/pipeline_graphics_input.h"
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

#include "../fixtures/original_accepted_graphics_pipeline_factory_fixture.h"
#include "../fixtures/original_artifact_graphics_consumption_fixture.h"
#include "../fixtures/original_artifact_graphics_creation_fixture.h"
#include "../fixtures/original_graphics_pipeline_input_fixture.h"
#include "../fixtures/original_target_memory_fixture.h"
#include "../fixtures/original_typed_native_loss_pipeline_fixture.h"
#include "../fixtures/single_storage_contract_fixture.h"
#include "../fixtures/webgpu_ordinary_device_contracts_fixture.h"
#include "../fixtures/webgpu_ordinary_pipeline_fixture.h"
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
void WebGpuOrdinaryDeviceContractsFixture::verifyGraphicsArtifactCustody(
    const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice)
{
    auto* device = &originalDevice;
    {
        const arp::shader::GraphicsShaderModuleLoadBudget loadBudget{
            1024u * 1024u, 16u * 1024u * 1024u, 4u * 1024u * 1024u, 4u, 4u, 256u, 2u};
        auto artifactQuota =
            arp::core::makeShared<arp::core::CpuMemoryQuota>(loadBudget.maxCpuMetadataBytes);
        arp::core::pmr::String diagnostic;
        auto artifact = arp::shader::GraphicsShaderModuleArtifact::load(
            "/ordinary-pipeline-fixture/ordinary_graphics_storage_read/ordinary_graphics_storage_read.graphics.module.yaml",
            loadBudget,
            artifactQuota,
            diagnostic);
        assert(artifact);
        auto input = arp::test::OriginalGraphicsPipelineInputFixture::verify(artifact);
        const auto inputQuota = input->quota();
        std::weak_ptr<const arp::shader::GraphicsShaderModuleArtifact> observer = artifact;
        auto filePackage = arp::test::WebGpuOrdinaryPipelineFixture::generatedOrdinaryPackage(
            "ordinary_graphics_storage_read", input->package().reflection);
        arp::test::OriginalGraphicsPipelineInputFixture::verifyFileLowering(input, filePackage);
        const char* folder = "/ordinary-pipeline-fixture/ordinary_graphics_storage_read";
        EM_ASM(
            {
                // clang-format off
                    const path = UTF8ToString($0);
                    FS.rename(path, path + ".memory-input-hidden");
                // clang-format on
            },
            folder);
        artifact.reset();
        assert(!observer.expired());
        arp::test::OriginalGraphicsPipelineInputFixture::verifyMemoryLowering(input);
        assert(!arp::rhi::OriginalGraphicsPipelineInput::validateOriginal(input));
        input.reset();
        observer.reset();
        assert(!artifactQuota->liveBytes() && !inputQuota->liveBytes());
        EM_ASM(
            {
                // clang-format off
                    const path = UTF8ToString($0);
                    FS.rename(path + ".memory-input-hidden", path);
                // clang-format on
            },
            folder);
        std::puts(
            "BINDLESS_RHI_ORIGINAL_GRAPHICS_MEMORY_FILES_ABSENT_OK caller-dropped complete-authored-folder-absent quotas2-zero");
    }
    {
        const arp::shader::GraphicsShaderModuleLoadBudget loadBudget{
            1024u * 1024u, 16u * 1024u * 1024u, 4u * 1024u * 1024u, 4u, 4u, 256u, 2u};
        auto artifactQuota =
            arp::core::makeShared<arp::core::CpuMemoryQuota>(loadBudget.maxCpuMetadataBytes);
        auto inputQuota = arp::core::makeShared<arp::core::CpuMemoryQuota>(65536u);
        arp::core::pmr::String diagnostic;
        auto artifact = arp::test::OriginalTargetMemoryFixture::loadModuleWithTargetMemory(
            "/ordinary-pipeline-fixture/ordinary_graphics_storage_read/ordinary_graphics_storage_read.graphics.module.yaml",
            loadBudget,
            artifactQuota,
            diagnostic);
        assert(artifact);
        auto input = arp::rhi::OriginalGraphicsPipelineInput::prepare(
            artifact, {1u, 65536u}, inputQuota, diagnostic);
        assert(input);
        arp::test::SingleStorageContractFixture facts(
            arp::rhi::ShaderStage::Fragment, arp::rhi::DescriptorType::ReadOnlyStorageBuffer);
        auto layout =
            arp::core::shareUnique(arp::rhi_webgpu::createWebGpuRhiPipelineLayout(facts.layout));
        assert(layout);
        auto state = arp::test::WebGpuOrdinaryPipelineFixture::graphicsState();
        state.layout = layout.get();
        state.shaderPackage = &input->package();
        state.vertexShader = input->package().entrypoints[0];
        state.fragmentShader = input->package().entrypoints[1];
        const char* folder = "/ordinary-pipeline-fixture/ordinary_graphics_storage_read";
        EM_ASM(
            {
                // clang-format off
                    const path = UTF8ToString($0);
                    FS.rename(path, path + ".native-consumption-hidden");
                // clang-format on
            },
            folder);
        artifact.reset();
        arp::test::OriginalArtifactGraphicsConsumptionFixture::verifyActual(input, state);
        arp::test::OriginalArtifactGraphicsCreationFixture::verifyActual(input, layout, state);
        arp::test::OriginalAcceptedGraphicsPipelineFactoryFixture::verifyActual(
            [&]() {
                return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
            },
            input,
            facts.layout,
            state);
        arp::test::OriginalAcceptedGraphicsPipelineFactoryFixture::verifyGeometryActual(
            [&]() {
                return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
            },
            input,
            facts.layout,
            state);
        arp::test::OriginalTypedNativeLossPipelineFixture::verifyActual<arp::rhi::RenderPipeline>(
            [&](bool overlap = false, std::uint32_t owners = 11u) {
                return arp::core::makeUnique<
                    arp::test::OriginalAcceptedGraphicsPipelineFactoryFixture::PreparedContext>(
                    [&]() {
                        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
                    },
                    input,
                    facts.layout,
                    state,
                    owners,
                    7u,
                    1u,
                    false,
                    0u,
                    0u,
                    overlap);
            });
        input.reset();
        assert(artifactQuota->liveBytes() && inputQuota->liveBytes());
        EM_ASM(
            {
                // clang-format off
                    const path = UTF8ToString($0);
                    FS.rename(path + ".native-consumption-hidden", path);
                // clang-format on
            },
            folder);
        std::puts(
            "BINDLESS_RHI_ORIGINAL_GRAPHICS_NATIVE_FILES_ABSENT_OK caller-dropped complete-authored-folder-absent original-native-custody");
    }
}
} // namespace arp::test
#endif
