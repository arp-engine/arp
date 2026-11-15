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
#include "rhi/frontend/pipeline/pipeline_single_entry_input.h"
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

#include "../fixtures/original_accepted_compute_pipeline_factory_fixture.h"
#include "../fixtures/original_artifact_compute_consumption_fixture.h"
#include "../fixtures/original_artifact_compute_creation_fixture.h"
#include "../fixtures/original_pipeline_full_definition_fixture.h"
#include "../fixtures/original_shader_artifact_owner_fixture.h"
#include "../fixtures/original_single_entry_pipeline_input_fixture.h"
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
void WebGpuOrdinaryDeviceContractsFixture::verifyComputeArtifactCustody(
    const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice)
{
    auto* device = &originalDevice;
    {
        arp::test::SingleStorageContractFixture facts(arp::rhi::ShaderStage::Compute);
        const arp::shader::SingleEntryShaderLoadBudget loadBudget{
            1024u * 1024u, 4u * 1024u * 1024u, 1024u * 1024u, 4u};
        auto artifactQuota =
            arp::core::makeShared<arp::core::CpuMemoryQuota>(loadBudget.maxCpuMetadataBytes);
        arp::core::pmr::String diagnostic;
        auto artifact = arp::shader::SingleEntryShaderArtifact::load(
            "/ordinary-pipeline-fixture/ordinary_indirect_producer/ordinary_indirect_producer.computeMain.entry.yaml",
            loadBudget,
            artifactQuota,
            diagnostic);
        assert(artifact);
        arp::test::OriginalShaderArtifactOwnerFixture::entry(artifact);
        auto memoryInput = arp::test::OriginalSingleEntryPipelineInputFixture::verify(artifact);
        arp::rhi::ShaderPackageDesc interface;
        assert(arp::rhi::populateSingleEntryShaderInterface(*artifact, interface).success);
        auto package = arp::test::WebGpuOrdinaryPipelineFixture::generatedOrdinaryPackage(
            "ordinary_indirect_producer", interface.reflection);
        auto entry = interface.entrypoints[0];
        entry.modulePath = package.slangModulePath;
        assert(package.entrypoints.size() == 1u
            && package.entrypoints[0].entryPoint == entry.entryPoint);
        arp::test::OriginalSingleEntryPipelineInputFixture::verifyFileLowering(
            memoryInput, package);
        arp::test::OriginalPipelineFullDefinitionFixture::verifyCompute(
            [&]() {
                return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
            },
            std::move(package),
            facts.layout,
            entry);
        const char* originalFolder = "/ordinary-pipeline-fixture/ordinary_indirect_producer";
        EM_ASM(
            {
                // clang-format off
                    const path = UTF8ToString($0);
                    FS.rename(path, path + ".memory-input-hidden");
                // clang-format on
            },
            originalFolder);
        artifact.reset();
        arp::test::OriginalSingleEntryPipelineInputFixture::verifyMemoryLowering(memoryInput);
        auto memoryLayout =
            arp::core::shareUnique(arp::rhi_webgpu::createWebGpuRhiPipelineLayout(facts.layout));
        assert(memoryLayout);
        arp::test::OriginalArtifactComputeConsumptionFixture::verifyActual(
            memoryInput, *memoryLayout);
        arp::test::OriginalArtifactComputeCreationFixture::verifyActual(memoryInput, memoryLayout);
        arp::test::OriginalAcceptedComputePipelineFactoryFixture::verifyActual(
            [&]() {
                return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
            },
            memoryInput,
            facts.layout);
        arp::test::OriginalTypedNativeLossPipelineFixture::verifyActual<arp::rhi::ComputePipeline>(
            [&](bool overlap = false, std::uint32_t owners = 11u) {
                return arp::core::makeUnique<
                    arp::test::OriginalAcceptedComputePipelineFactoryFixture::PreparedContext>(
                    [&]() {
                        return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
                    },
                    memoryInput,
                    facts.layout,
                    owners,
                    7u,
                    1u,
                    0u,
                    0u,
                    overlap);
            });
        assert(!arp::rhi::OriginalSingleEntryPipelineInput::validateOriginal(memoryInput));
        EM_ASM(
            {
                // clang-format off
                    const path = UTF8ToString($0);
                    FS.rename(path + ".memory-input-hidden", path);
                // clang-format on
            },
            originalFolder);
        std::puts(
            "BINDLESS_RHI_ORIGINAL_ARTIFACT_MEMORY_FILES_ABSENT_OK caller-dropped complete-authored-folder-absent memory-lowering-passed");
    }
}
} // namespace arp::test
#endif
