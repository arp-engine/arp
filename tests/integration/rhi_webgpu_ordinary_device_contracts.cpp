#include "../fixtures/canonical_texture_content_creation_fixture.h"
#include "../fixtures/completion_admission_transaction_fixture.h"
#include "../fixtures/cpu_quota_factory_fixture.h"
#include "../fixtures/descriptor_slot_shape_fixture.h"
#include "../fixtures/descriptor_whole_buffer_binding_fixture.h"
#include "../fixtures/original_buffer_state_fixture.h"
#include "../fixtures/original_command_admission_contract_fixture.h"
#include "../fixtures/original_command_buffer_upload_inputs_fixture.h"
#include "../fixtures/original_command_descriptor_slots_fixture.h"
#include "../fixtures/original_command_inputs_fixture.h"
#include "../fixtures/original_command_lifecycle_reservation_fixture.h"
#include "../fixtures/original_command_native_lifecycle_fixture.h"
#include "../fixtures/original_command_recording_seal_fixture.h"
#include "../fixtures/original_command_render_pass_inputs_fixture.h"
#include "../fixtures/original_command_resource_lease_fixture.h"
#include "../fixtures/original_command_sampler_custody_fixture.h"
#include "../fixtures/original_command_state_admission_contract_fixture.h"
#include "../fixtures/original_command_stream_copy_fixture.h"
#include "../fixtures/original_command_texture_readback_inputs_fixture.h"
#include "../fixtures/original_command_texture_upload_inputs_fixture.h"
#include "../fixtures/original_command_texture_view_source_fixture.h"
#include "../fixtures/original_command_typed_source_contract_fixture.h"
#include "../fixtures/original_descriptor_buffer_binding_fixture.h"
#include "../fixtures/original_descriptor_depth_artifacts_fixture.h"
#include "../fixtures/original_device_lifetime_fixture.h"
#include "../fixtures/original_device_native_loss_observation_fixture.h"
#include "../fixtures/original_device_native_loss_observer_contract_fixture.h"
#include "../fixtures/original_general_shader_resources_projection_fixture.h"
#include "../fixtures/original_geometry_readback_composition_fixture.h"
#include "../fixtures/original_observed_native_loss_binding_fixture.h"
#include "../fixtures/original_resource_registration_fixture.h"
#include "../fixtures/original_runtime_length_native_interval_fixture.h"
#include "../fixtures/original_runtime_length_native_pipeline_fixture.h"
#include "../fixtures/original_target_memory_fixture.h"
#include "../fixtures/original_texture_state_fixture.h"
#include "../fixtures/original_typed_attachment_dependency_probe_fixture.h"
#include "../fixtures/original_typed_callback_custody_fixture.h"
#include "../fixtures/original_typed_cold_command_fixture.h"
#include "../fixtures/original_typed_native_cold_contract_fixture.h"
#include "../fixtures/original_typed_native_execution_fixture.h"
#include "../fixtures/original_typed_native_loss_pipeline_fixture.h"
#include "../fixtures/original_typed_native_loss_registration_fixture.h"
#include "../fixtures/original_typed_shader_dependency_probe_fixture.h"
#include "../fixtures/original_typed_usage_projection_fixture.h"
#include "../fixtures/render_pass_arguments_fixture.h"
#include "../fixtures/texture_readback_input_quota_fixture.h"
#include "../fixtures/texture_readback_ownership_quota_fixture.h"
#include "../fixtures/texture_upload_input_quota_fixture.h"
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
#include "../fixtures/webgpu_canonical_readback_joins_fixture.h"
#include "../fixtures/webgpu_canonical_scoped_recording_fixture.h"
#include "../fixtures/webgpu_canonical_submission_fixture.h"
#include "../fixtures/webgpu_canonical_texture_upload_source_fixture.h"
#include "../fixtures/webgpu_depth_stencil_attachment_input_fixture.h"
#include "../fixtures/webgpu_descriptor_dependency_retirement_fixture.h"
#include "../fixtures/webgpu_frozen_render_pass_binding_fixture.h"
#include "../fixtures/webgpu_generic_command_usage_fixture.h"
#include "../fixtures/webgpu_generic_queue_admission_fixture.h"
#include "../fixtures/webgpu_map_handoff_fixture.h"
#include "../fixtures/webgpu_ordinary_completion_fixture.h"
#include "../fixtures/webgpu_ordinary_device_contracts_fixture.h"
#include "../fixtures/webgpu_ordinary_pipeline_fixture.h"
#include "../fixtures/webgpu_ordinary_resource_fixture.h"
#include "../fixtures/webgpu_ordinary_transfer_execution_fixture.h"
#include "../fixtures/webgpu_original_buffer_upload_source_fixture.h"
#include "../fixtures/webgpu_original_l2_device_loss_fixture.h"
#include "../fixtures/webgpu_original_texture_upload_source_fixture.h"
#include "../fixtures/webgpu_owned_readback_advancement_fixture.h"
#include "../fixtures/webgpu_owned_readback_context_fixture.h"
#include "../fixtures/webgpu_queue_readback_wait_fixture.h"
#include "../fixtures/webgpu_timestamp_command_point_fixture.h"
#include "../fixtures/webgpu_transfer_retention_fixture.h"
#include "../fixtures/wgsl_buffer_minimum_native_fixture.h"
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
void WebGpuOrdinaryDeviceContractsFixture::verifyOriginalStreamGeometry(
    const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc)
{
    using Geometry = arp::test::OriginalVertexGeometryExecutionFixture;
    const int lifecycle = EM_ASM_INT({
        // clang-format off
            const mode = new URLSearchParams(location.search).get("geometry-lifecycle");
            if (mode === null)
                return 0;
            if (mode === "recording-cancel")
                return 1;
            if (mode === "submission-loss")
                return 2;
            if (mode === "map-loss")
                return 3;
            return -1;
        // clang-format on
    });
    assert(lifecycle >= 0 && lifecycle <= 3);
    const arp::shader::GraphicsShaderModuleLoadBudget loadBudget{
        1024u * 1024u, 16u * 1024u * 1024u, 4u * 1024u * 1024u, 4u, 4u, 256u, 2u};
    auto artifactQuota =
        arp::core::makeShared<arp::core::CpuMemoryQuota>(loadBudget.maxCpuMetadataBytes);
    auto inputQuota = arp::core::makeShared<arp::core::CpuMemoryQuota>(65536u);
    arp::core::pmr::String diagnostic;
    auto artifact = arp::test::OriginalTargetMemoryFixture::loadModuleWithTargetMemory(
        "/ordinary-pipeline-fixture/original_vertex_geometry_execution/original_vertex_geometry_execution.graphics.module.yaml",
        loadBudget,
        artifactQuota,
        diagnostic);
    assert(artifact);
    auto input = arp::rhi::OriginalGraphicsPipelineInput::prepare(
        artifact, {1u, 65536u}, inputQuota, diagnostic);
    assert(input);
    arp::test::SingleStorageContractFixture facts(
        arp::rhi::ShaderStage::Fragment, arp::rhi::DescriptorType::ReadOnlyStorageBuffer);
    auto state = arp::test::WebGpuOrdinaryPipelineFixture::graphicsState();
    state.shaderPackage = &input->package();
    state.vertexShader = input->package().entrypoints[0];
    state.fragmentShader = input->package().entrypoints[1];
    state.vertexBuffers = {
        {0u, 8u, arp::rhi::VertexInputRate::Vertex, {{0u, 0u, arp::rhi::VertexFormat::Float32x2}}},
        {1u,
            24u,
            arp::rhi::VertexInputRate::Instance,
            {{1u, 0u, arp::rhi::VertexFormat::Float32x2},
                {2u, 8u, arp::rhi::VertexFormat::Float32x4}}}};
    artifact.reset();
    arp::test::OriginalAcceptedGraphicsPipelineFactoryFixture::verifyStreamGeometryActual(
        [&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        },
        input,
        facts.layout,
        state,
        static_cast<Geometry::LifecycleCase>(lifecycle));
    input.reset();
    state.shaderPackage = nullptr;
    assert(!artifactQuota->liveBytes() && !inputQuota->liveBytes());
}

bool validateWebGpuDeviceContracts()
{
    const auto limits = arp::rhi_webgpu::webGpuNativeDeviceLimits();
    if (!arp::rhi_webgpu::webGpuNativeDeviceAvailable() || !limits.maxDescriptorBindings
        || !limits.maxBindGroups || !limits.maxSampledTexturesPerShaderStage
        || !limits.maxSamplersPerShaderStage || !limits.maxStorageTexturesPerShaderStage
        || !limits.maxUniformBuffersPerShaderStage || !limits.maxStorageBuffersPerShaderStage
        || !limits.maxUniformBufferBindingSize || !limits.maxStorageBufferBindingSize)
        return false;

    arp::rhi::WebGpuRuntimeProbe probe;
    probe.browserRuntime = true;
    probe.canvasSurface = true;
    probe.nativeDevice = true;
    probe.computeDispatch = arp::rhi_webgpu::webGpuNativeDeviceSupportsComputeDispatch();
    probe.storageTextureBinding =
        arp::rhi_webgpu::webGpuNativeDeviceSupportsStorageTextureBinding();
    probe.rgba16FloatStorage = arp::rhi_webgpu::webGpuNativeDeviceSupportsStorageTexture(
        arp::rhi::TextureFormat::Rgba16Float);
    probe.storageBuffer = arp::rhi_webgpu::webGpuNativeDeviceSupportsStorageBuffer();
    probe.maxTexture2DSize = limits.maxTexture2DSize;
    probe.maxColorAttachments = limits.maxColorAttachments;
    probe.maxDescriptorBindings = limits.maxDescriptorBindings;
    probe.maxSampledTexturesPerShaderStage = limits.maxSampledTexturesPerShaderStage;
    probe.maxSamplersPerShaderStage = limits.maxSamplersPerShaderStage;
    probe.maxUniformBuffersPerShaderStage = limits.maxUniformBuffersPerShaderStage;
    probe.maxStorageTexturesPerShaderStage = limits.maxStorageTexturesPerShaderStage;
    probe.maxStorageBuffersPerShaderStage = limits.maxStorageBuffersPerShaderStage;
    probe.maxBindGroups = limits.maxBindGroups;
    probe.uniformBufferOffsetAlignment = limits.uniformBufferOffsetAlignment;
    probe.storageBufferOffsetAlignment = limits.storageBufferOffsetAlignment;
    probe.maxUniformBufferBindingSize = limits.maxUniformBufferBindingSize;
    probe.maxStorageBufferBindingSize = limits.maxStorageBufferBindingSize;
    probe.maxComputeInvocationsPerWorkgroup = limits.maxComputeInvocationsPerWorkgroup;
    probe.maxComputeWorkgroupSizeX = limits.maxComputeWorkgroupSizeX;
    probe.maxComputeWorkgroupSizeY = limits.maxComputeWorkgroupSizeY;
    probe.maxComputeWorkgroupSizeZ = limits.maxComputeWorkgroupSizeZ;
    probe.maxComputeWorkgroupsPerDimension = limits.maxComputeWorkgroupsPerDimension;
    probe.maxComputeWorkgroupStorageSize = limits.maxComputeWorkgroupStorageSize;
    const auto profile = arp::rhi::buildWebGpuRuntimeProfile(probe);
    const auto contract = arp::rhi::semantics::buildWebGpuRuntimeCapabilityContract(profile);
    if (!contract.success)
        return false;

    arp::rhi_webgpu::WebGpuRhiDeviceDesc desc;
    desc.label = "WebGPU ordinary device contracts fixture";
    desc.runtimeProfile = profile;
    desc.capabilityContract = contract.contract;
    desc.memoryBudgetBytes = 64u * 1024u * 1024u;
    desc.pushConstantDeclaredWorkloadByteBudget = 4096u;
    desc.pushConstantUploadRingByteCapacity = 4096u;
    desc.uploadStagingByteCapacity = 4u * 1024u * 1024u;
    desc.requireComputeStorageRuntimePromotion =
        probe.computeDispatch && probe.storageTextureBinding && probe.storageBuffer;
    auto deviceCreation = arp::rhi_webgpu::createWebGpuRhiDevice(desc);
    if (!deviceCreation)
        return false;
    auto device = std::move(deviceCreation).takeValue();
    if (EM_ASM_INT({
            // clang-format off
            return new URLSearchParams(location.search).has("shader-texture-input");
            // clang-format on
        })) {
        arp::test::WebGpuCanonicalTextureUploadSourceFixture::verifyCompletedShaderTextureInput(
            [&]() {
                return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
            },
            waitForQueue,
            mapRead);
        return true;
    }
    if (EM_ASM_INT({
            // clang-format off
                    return new URLSearchParams(location.search).has("general-resource-projection");
            // clang-format on
        })) {
        arp::test::OriginalCommandSamplerCustodyFixture::verify([&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        });
        arp::test::OriginalCommandSamplerCustodyFixture::verifyNativeLossJoin([&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        });
        arp::test::OriginalGeneralShaderResourcesProjectionFixture::verifyActual([&]() {
            return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        });
        return true;
    }
    if (EM_ASM_INT({
            // clang-format off
            return new URLSearchParams(location.search).has("stream-geometry");
            // clang-format on
        })) {
        WebGpuOrdinaryDeviceContractsFixture::verifyOriginalStreamGeometry(desc);
        return true;
    }
    if (EM_ASM_INT({
            // clang-format off
            return new URLSearchParams(location.search).has("typed-execution");
            // clang-format on
        })) {
        arp::test::OriginalTypedNativeExecutionFixture::verify(
            [&]() {
                return arp::rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
            },
            waitForQueue,
            mapRead);
        return true;
    }
    const int part = EM_ASM_INT({
        // clang-format off
        const value = new URLSearchParams(location.search).get('ordinaryContractPart');
        return value === null ? -1 : Number(value);
        // clang-format on
    });
    if (part < -1 || part > 6)
        return false;
    if (part == 0)
        arp::test::OriginalDescriptorBufferBindingFixture::verifyNoHotQueries([] {
            arp::test::OriginalGeometryReadbackCompositionFixture::verifyContract();
        });
    if (part == 1)
        WebGpuOrdinaryDeviceContractsFixture::verifyRecordingAndTransfers(desc, *device);
    if (part == 2)
        WebGpuOrdinaryDeviceContractsFixture::verifyLifetimeAndRegistration(desc, *device);
    if (part == 3)
        WebGpuOrdinaryDeviceContractsFixture::verifyComputeArtifactCustody(desc, *device);
    if (part == 4)
        WebGpuOrdinaryDeviceContractsFixture::verifyGraphicsArtifactCustody(desc, *device);
    if (part == 5)
        WebGpuOrdinaryDeviceContractsFixture::verifyDescriptorAndResourceState(desc, *device);
    if (part == 6)
        WebGpuOrdinaryDeviceContractsFixture::verifyReadbackAndQueue(desc, *device);
    return !device->queryInterface(arp::rhi::kExtensionBindlessCross);
}

} // namespace arp::test
#endif
