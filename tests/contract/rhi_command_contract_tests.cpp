#include "core/memory/cpu_allocator.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/model/command_recording_state.h"
#include "rhi/frontend/model/indirect_sequence_range.h"
#include "rhi/gpu_commands.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/gpu_swapchain.h"
#include "rhi/semantics/native_backend_capabilities.h"
#include "rhi/semantics/native_command_lowering.h"
#include "rhi/semantics/push_constant_validation_values.h"
#include "rhi/semantics/subpass_input_lowering.h"
#include "rhi/semantics/vertex_input_validation.h"
#include "tests/fixtures/resource_identity_contract.h"
#include "tests/rhi_shader_package_test_helpers.h"

#include <array>
#include <cassert>
#include <string_view>

int main()
{
    using namespace arp::rhi;

    // The cached pass decision must be identical to the former per-command
    // decision for all four contracts, both scopes and unsupported capability.
    for (const auto backend : {Backend::Null, Backend::Vulkan, Backend::Metal, Backend::WebGPU}) {
        const auto semantic = backend == Backend::Null
            ? semantics::NativeCommandSemantic::NullTimestampQueryValidation
            : backend == Backend::Vulkan ? semantics::NativeCommandSemantic::VulkanTimestampQuery
            : backend == Backend::Metal  ? semantics::NativeCommandSemantic::MetalTimestampQuery
                                         : semantics::NativeCommandSemantic::WebGpuTimestampQuery;
        for (const bool render : {false, true}) {
            auto contract = semantics::nativeBackendCapabilityContract(backend);
            semantics::CommandWorkloadDesc workload;
            workload.label = "fixed-timestamp";
            workload.commandCount = 1u;
            workload.usesRenderPass = render;
            workload.usesTimestampQuery = true;
            const auto decision = semantics::lowerCommandWorkload(
                contract, workload, semantics::CommandRecordingIntent::PrimaryCommandBuffer);
            const auto expected = decision.success
                ? semantics::validateNativeCommandLoweringUse(
                      decision, semantic, FallbackMode::Native, "timestamp")
                : ValidationResult{false, decision.diagnostics};
            const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
            const auto cached = semantics::timestampCommandDiagnostic(contract);
            assert((cached == nullptr) == expected.success);
            if (cached)
                assert(std::string_view(cached) == expected.diagnostics);
            for (unsigned i = 0u; i != 1000u; ++i)
                assert(semantics::timestampCommandDiagnostic(contract) == cached);
            assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
        }
    }

    // A finished command's plan is consumed repeatedly without replanning.
    // A native payload must not execute the replay semantic (or vice versa).
    for (const auto backend : {Backend::Null, Backend::Vulkan, Backend::Metal, Backend::WebGPU})
        for (const auto intent : {semantics::CommandRecordingIntent::SoftSecondaryCommandBuffer,
                 semantics::CommandRecordingIntent::RenderBundle})
            for (const bool replay : {false, true}) {
                semantics::CommandWorkloadDesc workload;
                workload.commandCount = 2u;
                workload.allowCpuReplay = replay;
                workload.usesRenderPass = true;
                workload.usesRenderBundle =
                    intent == semantics::CommandRecordingIntent::RenderBundle;
                const auto plan = semantics::lowerCommandWorkload(
                    semantics::nativeBackendCapabilityContract(backend), workload, intent);
                if (!plan.success) {
                    assert(plan.fallbackMode == FallbackMode::DiagnosticFailure
                        && !plan.diagnostics.empty());
                    continue;
                }
                assert(plan.commandCount == workload.commandCount && plan.intent == intent
                    && plan.backend == backend && !plan.semantics.empty());
                const auto semantic = plan.semantics.back();
                const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
                for (unsigned repeat = 0u; repeat < 64u; ++repeat)
                    assert(semantics::validateNativeCommandLoweringUse(
                        plan, semantic, plan.fallbackMode, "finished command")
                            .success);
                assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
                const auto wrongMode = plan.fallbackMode == FallbackMode::Native
                    ? FallbackMode::CpuReplay
                    : FallbackMode::Native;
                assert(!semantics::validateNativeCommandLoweringUse(
                    plan, semantic, wrongMode, "finished command")
                        .success);
            }

    // Pipeline-fixed Metal topology/mask facts must retain the same deterministic
    // lowering for fixed and counted draws. No native execution is claimed here.
    {
        const auto contract = semantics::nativeBackendCapabilityContract(Backend::Metal);
        for (const bool patches : {false, true})
            for (const bool counted : {false, true})
                for (const bool mask : {false, true}) {
                    semantics::CommandWorkloadDesc workload;
                    workload.commandCount = 1u;
                    workload.usesRenderPass = true;
                    workload.usesIndirectDraw = true;
                    workload.usesPatchListIndirectDraw = patches;
                    workload.usesGpuCountedIndirectDraw = counted;
                    workload.usesMetalGpuCountedIndirectMaskAbi = mask;
                    const auto decision = semantics::lowerCommandWorkload(contract,
                        workload,
                        semantics::CommandRecordingIntent::PrimaryCommandBuffer);
                    if (patches) {
                        assert(!decision.success);
                        assert(decision.diagnostics
                            == "RHI-METAL-PATCH-INDIRECT-DRAW-LOWERING-UNAVAILABLE");
                    } else if (counted && !mask) {
                        assert(!decision.success);
                    } else {
                        assert(decision.success);
                        assert(semantics::validateNativeCommandLoweringUse(decision,
                            semantics::NativeCommandSemantic::MetalIndirectDrawCommand,
                            counted ? FallbackMode::Emulated : FallbackMode::Native,
                            "Metal indirect draw")
                                .success);
                        if (counted)
                            assert(semantics::validateNativeCommandLoweringUse(decision,
                                semantics::NativeCommandSemantic::MetalGpuCountedIndirectMask,
                                FallbackMode::Emulated,
                                "Metal counted mask")
                                    .success);
                    }
                }
    }

    // VulkanIndirectDrawAdmission/1 is independent of buffer address validation
    // and contents. A single draw does not enable native multi-draw or GPU count.
    {
        using semantics::vulkanIndirectDrawDiagnostic;
        semantics::VulkanIndirectDrawFacts facts;
        assert(std::string_view(vulkanIndirectDrawDiagnostic(facts, 1u, false))
            == "RHI-VULKAN-INDIRECT-LIMITS-UNAVAILABLE");
        facts.queried = true;
        facts.maxDrawCount = 4u;
        assert(!vulkanIndirectDrawDiagnostic(facts, 1u, false));
        assert(std::string_view(vulkanIndirectDrawDiagnostic(facts, 2u, false))
            == "RHI-VULKAN-INDIRECT-MULTIDRAW-NOT-ENABLED");
        assert(std::string_view(vulkanIndirectDrawDiagnostic(facts, 1u, true))
            == "RHI-VULKAN-INDIRECT-COUNT-NOT-ENABLED");
        facts.drawIndirectCountEnabled = true;
        assert(!vulkanIndirectDrawDiagnostic(facts, 1u, true));
        assert(std::string_view(vulkanIndirectDrawDiagnostic(facts, 2u, true))
            == "RHI-VULKAN-INDIRECT-MULTIDRAW-NOT-ENABLED");
        facts.multiDrawIndirectEnabled = true;
        assert(!vulkanIndirectDrawDiagnostic(facts, 4u, false));
        assert(!vulkanIndirectDrawDiagnostic(facts, 4u, true));
        for (const auto count : {0u, 5u, UINT32_MAX}) {
            assert(std::string_view(vulkanIndirectDrawDiagnostic(facts, count, false))
                == "RHI-VULKAN-INDIRECT-DRAW-COUNT-RANGE");
            assert(std::string_view(vulkanIndirectDrawDiagnostic(facts, count, true))
                == "RHI-VULKAN-INDIRECT-DRAW-COUNT-RANGE");
        }
    }

    // Every indirect record must fit before the first native operation. This
    // proves argument addresses, independently of their GPU-generated contents.
    {
        BufferDesc args;
        args.usage = ResourceUsage::IndirectBuffer;
        args.sizeBytes = 2u * sizeof(DrawIndexedIndirectCommand);
        const IndexedIndirectSequenceRange exact(args, 0u, 2u, sizeof(DrawIndexedIndirectCommand));
        assert(exact.valid());
        std::uint64_t address = 0u;
        assert(exact.offset(1u, address) && address == sizeof(DrawIndexedIndirectCommand));
        assert(!exact.offset(2u, address));
        --args.sizeBytes;
        assert(!IndexedIndirectSequenceRange(args, 0u, 2u, sizeof(DrawIndexedIndirectCommand))
                .valid());
        args.sizeBytes = 40u;
        for (const auto& shape : {std::array<std::uint32_t, 3u>{0u, 0u, 20u},
                 std::array<std::uint32_t, 3u>{1u, 1u, 20u},
                 std::array<std::uint32_t, 3u>{0u, 1u, 16u},
                 std::array<std::uint32_t, 3u>{0u, 1u, 21u},
                 std::array<std::uint32_t, 3u>{0u, UINT32_MAX, 20u}})
            assert(!IndexedIndirectSequenceRange(args, shape[0], shape[1], shape[2]).valid());
        args.usage = ResourceUsage::StorageBuffer;
        assert(!IndexedIndirectSequenceRange(args, 0u, 1u, 20u).valid());
        args.usage = ResourceUsage::IndirectBuffer;
        // Preserve the padded-address cases from the removed test-only public
        // sequence fixture on the value model used by actual indirect calls.
        args.sizeBytes = 72u;
        const IndexedIndirectSequenceRange padded(args, 4u, 3u, 24u);
        assert(padded.valid());
        for (std::uint32_t ordinal = 0u; ordinal < 3u; ++ordinal) {
            assert(padded.offset(ordinal, address));
            assert(address == 4u + ordinal * 24u);
        }
        assert(!padded.offset(3u, address));
        assert(!IndexedIndirectSequenceRange(args, 4u, 4u, 24u).valid());
        args.sizeBytes = 71u;
        assert(!IndexedIndirectSequenceRange(args, 4u, 3u, 24u).valid());
        args.sizeBytes = UINT64_MAX;
        assert(IndexedIndirectSequenceRange(args, UINT64_MAX - 23u, 1u, 20u).valid());
        assert(!IndexedIndirectSequenceRange(args, UINT64_MAX - 23u, 2u, 20u).valid());
    }

    // Pure compatibility rules: authored attachment numbering can differ;
    // consumer formats and depth roles must agree. These are not native evidence.
    {
        using Issue = semantics::RenderPassCompatibilityIssue;
        RenderPassCompatibilityDesc expected;
        arp::core::pmr::Vector<TextureFormat> colors{&arp::core::defaultCpuMemoryResource()};
        colors.push_back(TextureFormat::Rgba8Unorm);
        RenderPassDesc actual;
        actual.colorAttachments.resize(1u);
        actual.colorAttachments[0].format = TextureFormat::Rgba8Unorm;
        const auto inspect = [&] {
            return semantics::renderPassCompatibilityIssue(
                expected, colors, TextureFormat::Unknown, actual);
        };
        assert(inspect() == Issue::None);
        actual.colorAttachments[0].format = TextureFormat::Bgra8Unorm;
        assert(inspect() == Issue::ColorFormat);
        actual.colorAttachments[0].format = TextureFormat::Rgba8Unorm;
        actual.hasDepthStencilAttachment = true;
        actual.depthStencilAttachment.format = TextureFormat::D32Float;
        assert(inspect() == Issue::Attachment);
        actual.hasDepthStencilAttachment = false;
        expected.colorAttachmentFormats = {TextureFormat::Rgba16Float, TextureFormat::Rgba8Unorm};
        expected.subpasses.resize(2u);
        expected.subpasses[0].colorAttachmentIndices = {0u};
        expected.subpasses[1].colorAttachmentIndices = {1u};
        expected.subpasses[1].inputAttachmentIndices = {0u};
        assert(inspect() == Issue::SubpassGraph);
        actual.colorAttachments.resize(2u);
        actual.colorAttachments[1].format = TextureFormat::Rgba16Float;
        actual.subpasses.resize(2u);
        actual.subpasses[0].colorAttachmentIndices = {1u};
        actual.subpasses[1].colorAttachmentIndices = {0u};
        actual.subpasses[1].inputAttachmentIndices = {1u};
        assert(inspect() == Issue::None);
        actual.subpassDependencies.push_back({0u, 1u});
        actual.colorAttachments[0].loadOp = LoadOp::DontCare;
        actual.colorAttachments[0].storeOp = StoreOp::DontCare;
        assert(inspect() == Issue::None);
        actual.subpasses[1].inputAttachmentIndices[0] = 0u;
        assert(inspect() == Issue::SubpassGraph);
        actual.subpasses[1].inputAttachmentIndices[0] = 2u;
        assert(inspect() == Issue::SubpassGraph);
    }

    // L2 contract requires non-null push-constant data (AtomicFullBlockPush).
    // Provide a dummy buffer large enough for all test fixtures.
    static const std::uint8_t kDummyPushData[256] = {};

    // WebGPU soft-secondary commands use an explicit CPU-replay lowering. A
    // descriptor that has not authorized replay must still fail closed.
    {
        semantics::CommandWorkloadDesc workload;
        workload.label = "WebGpuSoftSecondaryContract";
        workload.commandCount = 1;
        const auto decision = semantics::lowerCommandWorkload(
            semantics::nativeBackendCapabilityContract(Backend::WebGPU),
            workload,
            semantics::CommandRecordingIntent::SoftSecondaryCommandBuffer);
        assert(!decision.success);
        assert(decision.fallbackMode == FallbackMode::DiagnosticFailure);
        assert(decision.diagnostics.find("explicit CPU replay authorization")
            != std::pmr::string::npos);
    }

    // WebGPU push-constant lowering is executable only after the browser
    // runtime has supplied the uniform-buffer limits consumed by the native
    // payload. A backend enum alone must not promote this command.
    {
        semantics::CommandWorkloadDesc workload;
        workload.label = "WebGpuPushConstantRuntimeGate";
        workload.commandCount = 1;
        workload.usesPushConstants = true;
        auto contract = semantics::nativeBackendCapabilityContract(Backend::WebGPU);
        const auto unqueried = semantics::lowerCommandWorkload(
            contract, workload, semantics::CommandRecordingIntent::PrimaryCommandBuffer);
        assert(!unqueried.success);
        assert(unqueried.diagnostics.find("[PC-E011]") != std::pmr::string::npos);

        contract.queriedFromNativeDevice = true;
        contract.queriedExtendedFeatures = true;
        contract.uniformBufferOffsetAlignmentBytes = 256;
        contract.maxUniformBufferBindingSizeBytes = 64u * 1024u;
        contract.pushConstantUploadRingBudgetBytes = 256;
        const auto queried = semantics::lowerCommandWorkload(
            contract, workload, semantics::CommandRecordingIntent::PrimaryCommandBuffer);
        assert(queried.success);
        assert(semantics::hasNativeCommandSemantic(
            queried, semantics::NativeCommandSemantic::WebGpuPushConstantUpload));
    }

    // P0-B1: pass termination only closes the encoder lifecycle.  It must
    // never be represented as a successful draw/dispatch consumption.
    {
        semantics::PushConstantConsumptionState consumption;
        consumption.onPush();
        assert(consumption.hasUnconsumedUpdate());
        consumption.onPassEnd();
        assert(!consumption.hasUnconsumedUpdate());
        consumption.onPush();
        consumption.onConsume();
        assert(!consumption.hasUnconsumedUpdate());
    }

    auto device = createNullDevice();
    const auto stagingReadinessBeforeSubmit = device->uploadStagingReadiness();
    assert(stagingReadinessBeforeSubmit.available());
    assert(
        stagingReadinessBeforeSubmit.status == semantics::UploadStagingReadinessStatus::Equivalent);
    PipelineLayoutDesc pipelineLayoutDesc;
    pipelineLayoutDesc.pushConstantRanges.push_back(
        {ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute, 0, 128});
    auto pipelineLayout = device->createPipelineLayout(pipelineLayoutDesc).takeValue();
    assert(pipelineLayout);

    auto shaderPackage = arp::rhi::test::makePushContractShaderPackage(true);
    assert(validateShaderPackage(shaderPackage).success);

    auto invalidContractReflection = shaderPackage.reflection;
    invalidContractReflection.pushConstantContractVersion = "1.0";
    const auto invalidContract = semantics::validatePushConstantBinding(pipelineLayout.get(),
        ShaderStage::Vertex | ShaderStage::Fragment,
        ShaderStage::Vertex,
        0,
        128,
        &invalidContractReflection);
    assert(!invalidContract.success);
    assert(invalidContract.diagnostics.find("[PC-E015]") != std::pmr::string::npos);

    auto invalidStageReflection = shaderPackage.reflection;
    invalidStageReflection.pushConstantStages = "CS";
    const auto invalidStages = semantics::validatePushConstantBinding(pipelineLayout.get(),
        ShaderStage::Vertex | ShaderStage::Fragment,
        ShaderStage::Vertex,
        0,
        128,
        &invalidStageReflection);
    assert(!invalidStages.success);
    assert(invalidStages.diagnostics.find("[PC-E016]") != std::pmr::string::npos);

    RenderPipelineDesc renderPipelineDesc;
    renderPipelineDesc.label = "CommandValidationRenderPipeline";
    renderPipelineDesc.layout = pipelineLayout.get();
    renderPipelineDesc.shaderPackage = &shaderPackage;
    renderPipelineDesc.vertexShader = {"rhi_push_contract.slang", "vsMain", ShaderStage::Vertex};
    renderPipelineDesc.fragmentShader = {
        "rhi_push_contract.slang", "fsMain", ShaderStage::Fragment};
    renderPipelineDesc.colorFormat = TextureFormat::Bgra8Unorm;
    auto renderPipeline = device->createRenderPipeline(renderPipelineDesc).takeValue();
    assert(renderPipeline);

    // Null checks index-input declarations; it does not execute their contents.
    const BufferDesc indexDesc{"CommandIndices",
        36u * sizeof(std::uint16_t),
        ResourceUsage::IndexBuffer,
        MemoryUsage::GpuOnly,
        ResourceState::ShaderRead};
    auto indices = device->createBuffer(indexDesc).takeValue();
    assert(indices);
    {
        auto foreign = createNullDevice();
        auto foreignIndices = foreign->createBuffer(indexDesc).takeValue();
        using BufferImpostor = arp::tests::BufferIdentityImpostor;
        BufferImpostor impostor(*indices);
        auto wrongDesc = indexDesc;
        wrongDesc.usage = ResourceUsage::VertexBuffer;
        auto wrongUsage = device->createBuffer(wrongDesc).takeValue();
        auto recording = device->createCommandEncoder({"IndexInput"}).takeValue();
        auto pass = recording->beginRenderPass({"IndexInputPass"}).takeValue();
        assert(pass->setPipeline(*renderPipeline));
        auto commands = pass->drawIndexed(3u, 1u, 0u, 0, 0u);
        assert(!commands
            && commands.status().diagnosticIdView()
                == "RHI-NULL-DRAW-INDEXED-REQUIRES-INDEX-BUFFER");
        const auto beforeBind = commands.recordedCommandCount();
        commands = pass->bindIndexBuffer(*foreignIndices, IndexFormat::Uint16);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-NULL-INDEX-BUFFER-IDENTITY"
            && commands.recordedCommandCount() == beforeBind);
        commands = pass->bindIndexBuffer(impostor, IndexFormat::Uint16);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-NULL-INDEX-BUFFER-IDENTITY"
            && commands.recordedCommandCount() == beforeBind);
        commands = pass->bindIndexBuffer(*wrongUsage, IndexFormat::Uint16);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-NULL-INDEX-BUFFER-USAGE"
            && commands.recordedCommandCount() == beforeBind);
        commands = pass->bindIndexBuffer(*indices, static_cast<IndexFormat>(255));
        assert(!commands && commands.status().diagnosticIdView() == "RHI-INDEX-INPUT-FORMAT-UNKNOWN"
            && commands.recordedCommandCount() == beforeBind);
        for (auto offset : {std::uint64_t{1u}, indexDesc.sizeBytes, UINT64_MAX}) {
            commands = pass->bindIndexBuffer(*indices, IndexFormat::Uint16, offset);
            assert(!commands
                && commands.status().diagnosticIdView() == "RHI-NULL-INDEX-BUFFER-OFFSET"
                && commands.recordedCommandCount() == beforeBind);
        }
        // An offset leaves exactly two elements. A failed rebind must not
        // discard this valid input.
        assert(pass->bindIndexBuffer(
            *indices, IndexFormat::Uint16, indexDesc.sizeBytes - 2u * sizeof(std::uint16_t)));
        assert(!pass->bindIndexBuffer(*foreignIndices, IndexFormat::Uint16));
        assert(pass->setPipeline(*renderPipeline));
        commands = pass->drawIndexed(2u, 1u, 0u, 0, 0u);
        assert(commands);
        const auto afterDraw = commands.recordedCommandCount();
        commands = pass->drawIndexed(3u, 1u, 0u, 0, 0u);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-NULL-INDEX-BUFFER-RANGE"
            && commands.recordedCommandCount() == afterDraw);
        commands = pass->drawIndexed(2u, 1u, 1u, 0, 0u);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-NULL-INDEX-BUFFER-RANGE");
        commands = pass->drawIndexed(1u, 1u, UINT32_MAX, 0, 0u);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-NULL-INDEX-BUFFER-RANGE");
        commands = pass->drawIndexed(0u, 1u, 0u, 0, 0u);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-INDEX-INPUT-DRAW-EMPTY");
        // A rejected consume leaves the push update pending.
        assert(pass->pushConstants(ShaderStage::Vertex, 0u, 128u, kDummyPushData));
        assert(!pass->drawIndexed(3u, 1u, 0u, 0, 0u));
        commands = pass->pushConstants(ShaderStage::Vertex, 0u, 128u, kDummyPushData);
        assert(!commands
            && commands.status().diagnosticIdView().find("[PC-E013]") != std::pmr::string::npos);
        assert(pass->drawIndexed(1u, 1u, 1u, 0, 0u));
        assert(pass->pushConstants(ShaderStage::Vertex, 0u, 128u, kDummyPushData));
        assert(pass->end());
        pass.reset();
        pass = recording->beginRenderPass({"FreshIndexInputPass"}).takeValue();
        // Index binding before the pipeline is legal.
        assert(pass->bindIndexBuffer(*indices, IndexFormat::Uint32));
        assert(pass->setPipeline(*renderPipeline));
        assert(pass->drawIndexed(18u, 1u, 0u, 0, 0u));
        assert(!pass->drawIndexed(19u, 1u, 0u, 0, 0u));
        auto replacement = device->createBuffer(indexDesc).takeValue();
        const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0; i < 64u; ++i) {
            assert(pass->bindIndexBuffer(i % 2u ? *indices : *replacement, IndexFormat::Uint32));
            assert(pass->drawIndexed(18u, 1u, 0u, 0, 0u));
        }
        assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
        assert(pass->end());
        pass.reset();
        pass = recording->beginRenderPass({"UnboundIndexInputPass"}).takeValue();
        assert(pass->setPipeline(*renderPipeline));
        commands = pass->drawIndexed(1u, 1u, 0u, 0, 0u);
        assert(!commands
            && commands.status().diagnosticIdView()
                == "RHI-NULL-DRAW-INDEXED-REQUIRES-INDEX-BUFFER");
        assert(pass->end());
        assert(recording->finish());

        // The logical slot reservation is independent of owners and layouts.
        // These are validator checks, not initialized-geometry execution proof.
        assert(VertexInputValidation::bindingCapacity(std::nullopt, 8u) == 8u);
        assert(VertexInputValidation::bindingCapacity(0u, 8u) == 0u);
        assert(VertexInputValidation::bindingCapacity(4u, 8u) == 4u);
        assert(VertexInputValidation::bindingCapacity(UINT32_MAX, 8u) == 8u);
        assert(VertexInputValidation::bindingCapacity(4u, 0u) == 0u);
        auto streamedDesc = renderPipelineDesc;
        streamedDesc.label = "VertexConsumption";
        streamedDesc.vertexBuffers.push_back(
            {0u, 16u, VertexInputRate::Vertex, {{0u, 0u, VertexFormat::Float32x3}}});
        streamedDesc.vertexBuffers.push_back(
            {3u, 8u, VertexInputRate::Instance, {{1u, 0u, VertexFormat::Float32x2}}});
        auto streamed = device->createRenderPipeline(streamedDesc).takeValue();
        assert(streamed);
        const BufferDesc vertexDesc{"VertexConsumptionInput",
            44u,
            ResourceUsage::VertexBuffer,
            MemoryUsage::GpuOnly,
            ResourceState::ShaderRead};
        auto vertices = device->createBuffer(vertexDesc).takeValue();
        auto replacementVertices = device->createBuffer(vertexDesc).takeValue();
        auto instances = device
                             ->createBuffer({"VertexConsumptionInstances",
                                 24u,
                                 ResourceUsage::VertexBuffer,
                                 MemoryUsage::GpuOnly,
                                 ResourceState::ShaderRead})
                             .takeValue();
        auto foreignVertices = foreign->createBuffer(vertexDesc).takeValue();
        BufferImpostor vertexImpostor(*vertices);

        for (bool explicitZero : {false, true}) {
            CommandEncoderDesc empty{"NoVertexSlots"};
            if (explicitZero)
                empty.maxVertexBufferSlots = 0u;
            auto noSlots = device->createCommandEncoder(empty).takeValue();
            auto noSlotsPass = noSlots->beginRenderPass({"NoVertexSlotsPass"}).takeValue();
            commands = noSlotsPass->bindVertexBuffer(0u, *vertices);
            assert(!commands
                && commands.status().diagnosticIdView() == "RHI-VERTEX-INPUT-SLOT-CAPACITY");
            commands = noSlotsPass->setPipeline(*streamed);
            assert(!commands
                && commands.status().diagnosticIdView() == "RHI-VERTEX-INPUT-SLOT-CAPACITY");
            assert(noSlotsPass->setPipeline(*renderPipeline));
            assert(noSlotsPass->draw(3u, 1u, 0u, 0u));
            assert(noSlotsPass->end());
            assert(noSlots->finish());
        }

        CommandEncoderDesc vertexRecordingDesc{"VertexConsumption"};
        vertexRecordingDesc.maxVertexBufferSlots = 4u; // slot 3, not four owners
        vertexRecordingDesc.maxIndexContentObservations = 2u;
        vertexRecordingDesc.maxIndexContentMetadataBytes = 65536u;
        auto vertexRecording = device->createCommandEncoder(vertexRecordingDesc).takeValue();
        auto vertexPass = vertexRecording->beginRenderPass({"VertexConsumptionPass"}).takeValue();
        // Binding before pipeline is legal and survives pipeline rebinding.
        assert(vertexPass->bindVertexBuffer(0u, *vertices));
        assert(vertexPass->setPipeline(*streamed));
        commands = vertexPass->draw(3u, 2u, 0u, 1u);
        assert(!commands
            && commands.status().diagnosticIdView() == "RHI-VERTEX-INPUT-BINDING-MISSING");
        assert(vertexPass->bindVertexBuffer(3u, *instances));
        assert(vertexPass->setPipeline(*streamed));
        commands = vertexPass->draw(3u, 2u, 0u, 1u);
        assert(commands); // 44 bytes includes the exact last 12-byte footprint
        const auto beforeRejectedBind = commands.recordedCommandCount();
        for (const GpuBuffer* invalid :
            std::array<const GpuBuffer*, 2u>{foreignVertices.get(), &vertexImpostor}) {
            commands = vertexPass->bindVertexBuffer(0u, *invalid);
            assert(!commands
                && commands.status().diagnosticIdView() == "RHI-NULL-VERTEX-BUFFER-IDENTITY"
                && commands.recordedCommandCount() == beforeRejectedBind);
        }
        commands = vertexPass->bindVertexBuffer(0u, *indices);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-NULL-VERTEX-BUFFER-USAGE"
            && commands.recordedCommandCount() == beforeRejectedBind);
        for (auto offset : {vertexDesc.sizeBytes, UINT64_MAX}) {
            commands = vertexPass->bindVertexBuffer(0u, *vertices, offset);
            assert(!commands
                && commands.status().diagnosticIdView() == "RHI-NULL-VERTEX-BUFFER-OFFSET"
                && commands.recordedCommandCount() == beforeRejectedBind);
        }
        commands = vertexPass->bindVertexBuffer(4u, *vertices);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-VERTEX-INPUT-SLOT-CAPACITY"
            && commands.recordedCommandCount() == beforeRejectedBind);
        assert(vertexPass->draw(3u, 2u, 0u, 1u)); // rejected rebinds preserve valid input
        for (const auto& range : {std::array<std::uint32_t, 4>{4u, 1u, 0u, 0u},
                 std::array<std::uint32_t, 4>{3u, 1u, 1u, 0u},
                 std::array<std::uint32_t, 4>{1u, 3u, 0u, 1u},
                 std::array<std::uint32_t, 4>{1u, 1u, UINT32_MAX, 0u},
                 std::array<std::uint32_t, 4>{1u, 1u, 0u, UINT32_MAX}}) {
            commands = vertexPass->draw(range[0], range[1], range[2], range[3]);
            assert(!commands
                && commands.status().diagnosticIdView() == "RHI-VERTEX-INPUT-FETCH-RANGE");
        }
        commands = vertexPass->draw(1u, 0u, 0u, 0u);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-VERTEX-INPUT-DRAW-EMPTY");
        assert(vertexPass->bindVertexBuffer(0u, *vertices, 40u));
        commands = vertexPass->draw(1u, 1u, 0u, 0u);
        assert(
            !commands && commands.status().diagnosticIdView() == "RHI-VERTEX-INPUT-BUFFER-RANGE");
        assert(vertexPass->bindVertexBuffer(0u, *vertices));
        assert(vertexPass->draw(1u, 1u, 2u, 2u));
        // A failed consume must not discard an unconsumed push update.
        assert(vertexPass->pushConstants(ShaderStage::Vertex, 0u, 128u, kDummyPushData));
        assert(!vertexPass->draw(4u, 1u, 0u, 0u));
        commands = vertexPass->pushConstants(ShaderStage::Vertex, 0u, 128u, kDummyPushData);
        assert(!commands
            && commands.status().diagnosticIdView().find("[PC-E013]") != std::pmr::string::npos);
        assert(vertexPass->draw(3u, 1u, 0u, 0u));
        assert(vertexPass->bindIndexBuffer(*indices, IndexFormat::Uint16));
        commands = vertexPass->drawIndexed(3u, 1u, 0u, 0, 0u);
        assert(!commands
            && commands.status().diagnosticIdView() == "RHI-NULL-INDEX-CONTENT-SOURCE-MISSING");
        auto initializedIndices = device
                                      ->createBuffer({"InitializedVertexIndices",
                                          6u,
                                          ResourceUsage::IndexBuffer,
                                          MemoryUsage::CpuToGpu,
                                          ResourceState::ShaderRead})
                                      .takeValue();
        const std::array<std::uint8_t, 6u> indexBytes{0, 0, 2, 0, 1, 0};
        assert(device->writeIndexBuffer(
            *initializedIndices, indexBytes.data(), indexBytes.size(), IndexFormat::Uint16, 3u));
        assert(vertexPass->bindIndexBuffer(*initializedIndices, IndexFormat::Uint16));
        commands = vertexPass->drawIndexed(3u, 2u, 0u, 0, 2u);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-VERTEX-INPUT-FETCH-RANGE");
        assert(vertexPass->drawIndexed(3u, 2u, 0u, 0, 1u));
        const auto beforeIndexedRefusals = vertexPass->drawIndexed(2u, 1u, 1u, 0, 0u);
        assert(beforeIndexedRefusals);
        commands = vertexPass->drawIndexed(3u, 1u, 0u, 1, 0u);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-VERTEX-INPUT-FETCH-RANGE"
            && commands.recordedCommandCount() == beforeIndexedRefusals.recordedCommandCount());
        commands = vertexPass->drawIndexed(3u, 1u, 0u, -1, 0u);
        assert(!commands
            && commands.status().diagnosticIdView() == "RHI-INDEX-INPUT-BASE-VERTEX-NEGATIVE");
        assert(device->writeBuffer(*initializedIndices, indexBytes.data(), 2u));
        commands = vertexPass->drawIndexed(3u, 1u, 0u, 0, 0u);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-INDEX-CONTENT-STALE");
        assert(device->writeIndexBuffer(
            *initializedIndices, indexBytes.data(), indexBytes.size(), IndexFormat::Uint16, 3u));
        // Reinitialization does not silently update a previously captured bind.
        commands = vertexPass->drawIndexed(3u, 1u, 0u, 0, 0u);
        assert(!commands && commands.status().diagnosticIdView() == "RHI-INDEX-CONTENT-STALE");
        assert(vertexPass->bindIndexBuffer(*initializedIndices, IndexFormat::Uint16));
        assert(vertexPass->drawIndexed(3u, 1u, 0u, 0, 0u));
        const auto vertexAllocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0; i < 64u; ++i) {
            assert(vertexPass->bindVertexBuffer(0u, i % 2u ? *vertices : *replacementVertices));
            assert(vertexPass->draw(3u, 2u, 0u, 1u));
        }
        assert(arp::core::defaultCpuAllocator().stats().allocationCount == vertexAllocations);
        assert(vertexPass->end());
        vertexPass.reset();
        vertexPass = vertexRecording->beginRenderPass({"FreshVertexConsumptionPass"}).takeValue();
        assert(vertexPass->setPipeline(*streamed));
        commands = vertexPass->draw(1u, 1u, 0u, 0u);
        assert(!commands
            && commands.status().diagnosticIdView() == "RHI-VERTEX-INPUT-BINDING-MISSING");
        assert(vertexPass->end());
        assert(vertexRecording->finish());
    }

    // Ordinary explicit attachment validation uses production factory/recording
    // APIs. Null verifies recording rules and makes no native-output claim.
    {
        TextureDesc colorDesc;
        colorDesc.label = "CompatibilityColor";
        colorDesc.extent = {8u, 8u, 1u};
        colorDesc.format = TextureFormat::Bgra8Unorm;
        colorDesc.usage = TextureUsage::RenderAttachment;
        auto color = device->createTexture(colorDesc).takeValue();
        auto recording = device->createCommandEncoder({"PassCompatibility"}).takeValue();
        assert(recording->transition(
            *color, ResourceState::Undefined, ResourceState::ColorAttachment));
        RenderPassDesc passDesc;
        passDesc.colorAttachments.resize(1u);
        passDesc.colorAttachments[0].target = color->id();
        passDesc.colorAttachments[0].format = colorDesc.format;
        passDesc.colorAttachments[0].loadOp = LoadOp::Clear;
        auto pass = recording->beginRenderPass(passDesc).takeValue();
        assert(pass->setPipeline(*renderPipeline));
        assert(pass->setPipeline(*renderPipeline));
        auto wrongDefinition = renderPipelineDesc;
        wrongDefinition.colorFormat = TextureFormat::Rgba8Unorm;
        auto wrongPipeline = device->createRenderPipeline(wrongDefinition).takeValue();
        const auto mismatch = pass->setPipeline(*wrongPipeline);
        assert(!mismatch
            && mismatch.status().diagnosticIdView()
                == "RHI-NULL-PIPELINE-RENDER-PASS-COLOR-FORMAT-MISMATCH");
        assert(pass->nextSubpass());
        assert(pass->currentSubpassIndex() == 0u);
        assert(pass->draw(3u, 1u, 0u, 0u));
        assert(pass->end());
        pass.reset();

        passDesc.subpasses.resize(2u);
        passDesc.subpasses[0].colorAttachmentIndices = {0u};
        passDesc.subpasses[1].colorAttachmentIndices = {0u};
        auto graphDefinition = renderPipelineDesc;
        graphDefinition.renderPassCompatibility.colorAttachmentFormats = {colorDesc.format};
        graphDefinition.renderPassCompatibility.subpasses = passDesc.subpasses;
        auto firstPipeline = device->createRenderPipeline(graphDefinition).takeValue();
        graphDefinition.subpassIndex = 1u;
        auto secondPipeline = device->createRenderPipeline(graphDefinition).takeValue();
        pass = recording->beginRenderPass(passDesc).takeValue();
        const auto missingGraph = pass->setPipeline(*renderPipeline);
        assert(!missingGraph
            && missingGraph.status().diagnosticIdView()
                == "RHI-NULL-PIPELINE-SUBPASS-COMPATIBILITY-MISMATCH");
        assert(pass->setPipeline(*firstPipeline));
        assert(pass->nextSubpass());
        assert(pass->currentSubpassIndex() == 1u);
        assert(!pass->draw(3u, 1u, 0u, 0u));
        const auto wrongSubpass = pass->setPipeline(*firstPipeline);
        assert(!wrongSubpass
            && wrongSubpass.status().diagnosticIdView()
                == "RHI-NULL-PIPELINE-SUBPASS-INDEX-MISMATCH");
        assert(pass->setPipeline(*secondPipeline));
        assert(!pass->nextSubpass());
        assert(pass->currentSubpassIndex() == 1u);
        assert(pass->end());
        pass.reset();
        assert(recording->finish());
    }

    ComputePipelineDesc computePipelineDesc;
    computePipelineDesc.label = "CommandValidationComputePipeline";
    computePipelineDesc.layout = pipelineLayout.get();
    computePipelineDesc.shaderPackage = &shaderPackage;
    computePipelineDesc.computeShader = {"rhi_push_contract.slang",
        "csMain",
        ShaderStage::Compute,
        ShaderSourceLanguage::Slang,
        1,
        1,
        1};
    auto computePipeline = device->createComputePipeline(computePipelineDesc).takeValue();
    assert(computePipeline);

    auto encoder = device->createCommandEncoder({"Frame"}).takeValue();
    auto sceneColor = device
                          ->createTexture({
                              "SceneColor",
                              {64, 64, 1},
                              TextureFormat::Bgra8Unorm,
                              TextureUsage::RenderAttachment | TextureUsage::Sampled,
                              MemoryUsage::GpuOnly,
                              ResourceState::Undefined,
                          })
                          .takeValue();
    assert(sceneColor);
    assert(sceneColor->state() == ResourceState::Undefined);
    const auto colorBarrier =
        encoder->transition(*sceneColor, ResourceState::Undefined, ResourceState::ColorAttachment);
    assert(colorBarrier.ok());
    assert(colorBarrier.resource == sceneColor->id());
    assert(sceneColor->state() == ResourceState::ColorAttachment);

    TextureDesc shadowAtlasDesc;
    shadowAtlasDesc.label = "ShadowAtlasDepth";
    shadowAtlasDesc.extent = {64, 64, 1};
    shadowAtlasDesc.format = TextureFormat::D32Float;
    shadowAtlasDesc.usage = TextureUsage::RenderAttachment | TextureUsage::Sampled;
    shadowAtlasDesc.memory = MemoryUsage::GpuOnly;
    shadowAtlasDesc.initialState = ResourceState::Undefined;
    shadowAtlasDesc.mipLevelCount = 4;
    shadowAtlasDesc.arrayLayerCount = 2;
    const auto d32DefaultRange = defaultTextureSubresourceRange(shadowAtlasDesc);
    assert(d32DefaultRange.aspect == TextureAspect::Depth);
    assert(d32DefaultRange.mipLevelCount == shadowAtlasDesc.mipLevelCount);
    assert(d32DefaultRange.arrayLayerCount == shadowAtlasDesc.arrayLayerCount);
    shadowAtlasDesc.format = TextureFormat::Depth24Stencil8;
    assert(defaultTextureSubresourceRange(shadowAtlasDesc).aspect == TextureAspect::Depth);
    shadowAtlasDesc.format = TextureFormat::Bgra8Unorm;
    assert(defaultTextureSubresourceRange(shadowAtlasDesc).aspect == TextureAspect::Color);

    const auto mismatchedBarrier =
        encoder->transition(*sceneColor, ResourceState::ShaderRead, ResourceState::Present);
    assert(!mismatchedBarrier.ok());
    assert(mismatchedBarrier.status().diagnosticIdView()
        == "RHI-ORIGINAL-TEXTURE-STATE-BEFORE-MISMATCH");
    assert(sceneColor->state() == ResourceState::ColorAttachment);
    auto pass = encoder->beginRenderPass({"MainColor"});
    pass.value()->setPipeline(*renderPipeline);
    const auto initialRenderPush =
        pass.value()->pushConstants(ShaderStage::Vertex, 0, 128, kDummyPushData);
    assert(initialRenderPush.ok());
    assert(pass.value()->bindIndexBuffer(*indices, IndexFormat::Uint16));
    assert(pass.value()->drawIndexed(36, 1, 0, 0, 0));
    pass.value()->end();
    auto commandBuffer = encoder->finish();
    assert(commandBuffer.value()->commandCount() == 7u);

    auto computeEncoder = device->createCommandEncoder({"ComputeFrame"}).takeValue();
    auto skinningBuffer = device
                              ->createBuffer({
                                  "SkinningBuffer",
                                  1024,
                                  ResourceUsage::StorageBuffer | ResourceUsage::CopyDst,
                                  MemoryUsage::GpuOnly,
                                  ResourceState::Undefined,
                              })
                              .takeValue();
    assert(skinningBuffer);
    const auto bufferBarrier = computeEncoder->transition(
        *skinningBuffer, ResourceState::Undefined, ResourceState::ShaderWrite);
    assert(bufferBarrier.ok());
    assert(skinningBuffer->state() == ResourceState::ShaderWrite);
    auto computePass = computeEncoder->beginComputePass({"SkinningCompute"});
    computePass.value()->setPipeline(*computePipeline);
    computePass.value()->pushConstants(ShaderStage::Compute, 0, 128, kDummyPushData);
    computePass.value()->dispatch(8, 1, 1);
    computePass.value()->end();
    auto computeCommands = computeEncoder->finish();
    assert(computeCommands.value()->commandCount() == 6u);

    // Access-only dependencies are distinct from state transitions: the
    // shader-write state stays in place while the next compute phase gains
    // read/write visibility. A no-op state transition remains invalid.
    auto memoryBarrierEncoder = device->createCommandEncoder({"MemoryBarrier"}).takeValue();
    const auto stateBeforeMemoryBarrier = skinningBuffer->state();
    const ResourceMemoryBarrierDesc memoryBarrier{
        skinningBuffer->id(),
        PipelineStage::ComputeShader,
        PipelineStage::ComputeShader,
        ResourceAccess::ShaderWrite,
        ResourceAccess::ShaderRead | ResourceAccess::ShaderWrite,
    };
    const auto memoryBarrierResult =
        memoryBarrierEncoder->memoryBarrier(*skinningBuffer, memoryBarrier);
    assert(memoryBarrierResult.ok());
    assert(memoryBarrierResult.stageAccessAware);
    assert(memoryBarrierResult.before == stateBeforeMemoryBarrier);
    assert(memoryBarrierResult.after == stateBeforeMemoryBarrier);
    assert(skinningBuffer->state() == stateBeforeMemoryBarrier);

    auto missingSourceAccess = memoryBarrier;
    missingSourceAccess.sourceAccess = ResourceAccess::None;
    const auto missingSourceAccessResult =
        memoryBarrierEncoder->memoryBarrier(*skinningBuffer, missingSourceAccess);
    assert(!missingSourceAccessResult.ok());
    assert(missingSourceAccessResult.status().diagnosticIdView()
        == "RHI-RESOURCE-MEMORY-BARRIER-SOURCE-ACCESS-MISSING");

    const ResourceBarrierDesc noOpBarrier{
        skinningBuffer->id(),
        {},
        ResourceState::ShaderWrite,
        ResourceState::ShaderWrite,
        PipelineStage::ComputeShader,
        PipelineStage::ComputeShader,
        ResourceAccess::ShaderWrite,
        ResourceAccess::ShaderRead,
    };
    const auto noOpBarrierResult = memoryBarrierEncoder->transition(*skinningBuffer, noOpBarrier);
    assert(!noOpBarrierResult.ok());
    assert(memoryBarrierEncoder->finish());

    auto storageImage = device
                            ->createTexture({"MemoryBarrierImage",
                                {8, 8, 1},
                                TextureFormat::Rgba8Unorm,
                                TextureUsage::Storage,
                                MemoryUsage::GpuOnly,
                                ResourceState::ShaderWrite})
                            .takeValue();
    assert(storageImage);
    auto textureBarrierEncoder = device->createCommandEncoder({"TextureMemoryBarrier"}).takeValue();
    auto textureDependency = memoryBarrier;
    textureDependency.resource = storageImage->id();
    textureDependency.destinationStages = PipelineStage::VertexShader;
    textureDependency.destinationAccess = ResourceAccess::ShaderRead;
    auto textureDependencyResult =
        textureBarrierEncoder->memoryBarrier(*storageImage, textureDependency);
    assert(textureDependencyResult.ok());
    assert(textureDependencyResult.sourceStages == PipelineStage::ComputeShader);
    assert(textureDependencyResult.destinationStages == PipelineStage::VertexShader);
    assert(storageImage->state() == ResourceState::ShaderWrite);
    auto foreignDevice = createNullDevice();
    auto foreignTexture = foreignDevice->createTexture(storageImage->desc()).takeValue();
    auto foreignDependency = textureDependency;
    foreignDependency.resource = foreignTexture->id();
    const auto foreignResult =
        textureBarrierEncoder->memoryBarrier(*foreignTexture, foreignDependency);
    assert(!foreignResult.ok());
    assert(foreignResult.status().diagnosticIdView()
        == "RHI-RESOURCE-MEMORY-BARRIER-FOREIGN-RESOURCE");
    auto wrongImageDependency = textureDependency;
    wrongImageDependency.resource = skinningBuffer->id();
    assert(!textureBarrierEncoder->memoryBarrier(*storageImage, wrongImageDependency).ok());
    auto openPass = textureBarrierEncoder->beginComputePass({"MemoryBarrierActivePass"});
    assert(openPass);
    assert(!textureBarrierEncoder->memoryBarrier(*storageImage, textureDependency).ok());
    openPass.value()->end();
    assert(textureBarrierEncoder->finish());
    assert(!textureBarrierEncoder->memoryBarrier(*storageImage, textureDependency).ok());

    // P0-B1 reference matrix: a successful consuming command permits the
    // next update, while two updates without an intervening consume fail with
    // the same stable E013 diagnostic.
    auto consumptionEncoder = device->createCommandEncoder({"PushConsumption"}).takeValue();
    auto consumptionPass = consumptionEncoder->beginRenderPass({"ConsumptionRender"});
    assert(consumptionPass.value()->setPipeline(*renderPipeline).ok());
    assert(consumptionPass.value()->bindIndexBuffer(*indices, IndexFormat::Uint16));
    assert(
        consumptionPass.value()->pushConstants(ShaderStage::Vertex, 0, 128, kDummyPushData).ok());
    assert(consumptionPass.value()->drawIndexed(3, 1, 0, 0, 0).ok());
    assert(
        consumptionPass.value()->pushConstants(ShaderStage::Vertex, 0, 128, kDummyPushData).ok());
    const auto duplicateRenderPush =
        consumptionPass.value()->pushConstants(ShaderStage::Vertex, 0, 128, kDummyPushData);
    assert(!duplicateRenderPush.ok());
    assert(duplicateRenderPush.status().diagnosticIdView().find("[PC-E013]")
        != std::pmr::string::npos);
    assert(consumptionPass.value()->end().ok());
    assert(consumptionEncoder->finish());

    auto consumptionComputeEncoder =
        device->createCommandEncoder({"PushConsumptionCompute"}).takeValue();
    auto consumptionComputePass =
        consumptionComputeEncoder->beginComputePass({"ConsumptionCompute"});
    assert(consumptionComputePass.value()->setPipeline(*computePipeline).ok());
    assert(consumptionComputePass.value()
            ->pushConstants(ShaderStage::Compute, 0, 128, kDummyPushData)
            .ok());
    assert(consumptionComputePass.value()->dispatch(1, 1, 1).ok());
    assert(consumptionComputePass.value()
            ->pushConstants(ShaderStage::Compute, 0, 128, kDummyPushData)
            .ok());
    const auto duplicateComputePush =
        consumptionComputePass.value()->pushConstants(ShaderStage::Compute, 0, 128, kDummyPushData);
    assert(!duplicateComputePush.ok());
    assert(duplicateComputePush.status().diagnosticIdView().find("[PC-E013]")
        != std::pmr::string::npos);
    assert(consumptionComputePass.value()->end().ok());
    assert(consumptionComputeEncoder->finish());

    // P0-B1 edge-case matrix: every successful consuming command (draw,
    // drawIndexed, drawIndexedIndirect, dispatch) must clear the pending
    // push-constant update so the next push succeeds.  Also verifies that
    // pass end resets the per-pass consumption state: a push left
    // unconsumed at end() must NOT leak into the next pass.
    {
        // draw (non-indexed) consumes a pending push.
        auto drawConsumeEncoder = device->createCommandEncoder({"DrawConsume"}).takeValue();
        auto drawConsumePass = drawConsumeEncoder->beginRenderPass({"DrawConsumeRender"});
        assert(drawConsumePass.value()->setPipeline(*renderPipeline).ok());
        assert(drawConsumePass.value()
                ->pushConstants(ShaderStage::Vertex, 0, 128, kDummyPushData)
                .ok());
        assert(drawConsumePass.value()->draw(3, 1, 0, 0).ok());
        // After draw consumes, the next push must succeed (not E013).
        assert(drawConsumePass.value()
                ->pushConstants(ShaderStage::Vertex, 0, 128, kDummyPushData)
                .ok());
        assert(drawConsumePass.value()->draw(3, 1, 0, 0).ok());
        assert(drawConsumePass.value()->end().ok());
        assert(drawConsumeEncoder->finish());
    }
    {
        // drawIndexedIndirect consumes a pending push.
        auto indirectEncoder = device->createCommandEncoder({"IndirectConsume"}).takeValue();
        // Indirect draw args buffer (5 uint32: indexCount, instanceCount,
        // firstIndex, vertexOffset, firstInstance). Null validates declarations
        // and consumption state; this supplies no initialized/native payload.
        auto indirectArgs = device
                                ->createBuffer({
                                    "IndirectArgs",
                                    32,
                                    ResourceUsage::IndirectBuffer | ResourceUsage::StorageBuffer
                                        | ResourceUsage::CopyDst,
                                    MemoryUsage::GpuOnly,
                                    ResourceState::Undefined,
                                })
                                .takeValue();
        assert(indirectArgs);
        auto indirectPass = indirectEncoder->beginRenderPass({"IndirectConsumeRender"});
        assert(indirectPass.value()->setPipeline(*renderPipeline).ok());
        constexpr auto recordBytes = sizeof(DrawIndexedIndirectCommand);
        auto indirectResult =
            indirectPass.value()->drawIndexedIndirect(*indirectArgs, 0u, 1u, recordBytes);
        assert(!indirectResult
            && indirectResult.status().diagnosticIdView()
                == "RHI-NULL-DRAW-INDEXED-REQUIRES-INDEX-BUFFER");
        assert(indirectPass.value()->bindIndexBuffer(*indices, IndexFormat::Uint16));
        const auto beforeIndirectFailure = indirectEncoder->recordedCommandCount();
        auto foreign = createNullDevice();
        auto foreignArgs = foreign->createBuffer(indirectArgs->desc()).takeValue();
        indirectResult =
            indirectPass.value()->drawIndexedIndirect(*foreignArgs, 0u, 1u, recordBytes);
        assert(!indirectResult
            && indirectResult.status().diagnosticIdView() == "RHI-NULL-INDIRECT-BUFFER-IDENTITY");
        indirectResult = indirectPass.value()->drawIndexedIndirect(*indices, 0u, 1u, recordBytes);
        assert(!indirectResult
            && indirectResult.status().diagnosticIdView() == "RHI-INDIRECT-SEQUENCE-RANGE-INVALID");
        for (const auto& range : {std::array<std::uint32_t, 3u>{0u, 0u, recordBytes},
                 std::array<std::uint32_t, 3u>{0u, 1u, 0u},
                 std::array<std::uint32_t, 3u>{0u, 1u, 16u},
                 std::array<std::uint32_t, 3u>{0u, 1u, 21u},
                 std::array<std::uint32_t, 3u>{1u, 1u, recordBytes},
                 std::array<std::uint32_t, 3u>{16u, 1u, recordBytes},
                 std::array<std::uint32_t, 3u>{0u, 2u, recordBytes}}) {
            indirectResult = indirectPass.value()->drawIndexedIndirect(
                *indirectArgs, range[0], range[1], range[2]);
            assert(!indirectResult
                && indirectResult.status().diagnosticIdView()
                    == "RHI-INDIRECT-SEQUENCE-RANGE-INVALID");
        }
        assert(indirectEncoder->recordedCommandCount() == beforeIndirectFailure);
        assert(
            indirectPass.value()->pushConstants(ShaderStage::Vertex, 0, 128, kDummyPushData).ok());
        assert(!indirectPass.value()->drawIndexedIndirect(*indirectArgs, 0u, 1u, 0u));
        assert(indirectPass.value()
                   ->pushConstants(ShaderStage::Vertex, 0u, 128u, kDummyPushData)
                   .status()
                   .diagnosticIdView()
                   .find("[PC-E013]")
            != std::pmr::string::npos);
        assert(indirectPass.value()->drawIndexedIndirect(*indirectArgs, 12u, 1u, recordBytes).ok());
        assert(
            indirectPass.value()->pushConstants(ShaderStage::Vertex, 0, 128, kDummyPushData).ok());
        for (auto offset : {std::uint64_t{1u}, std::uint64_t{32u}, UINT64_MAX}) {
            indirectResult = indirectPass.value()->drawIndexedIndirectCount(
                *indirectArgs, 0u, *indirectArgs, offset, 1u, recordBytes);
            assert(!indirectResult
                && indirectResult.status().diagnosticIdView() == "RHI-NULL-INDIRECT-COUNT-RANGE");
        }
        indirectResult = indirectPass.value()->drawIndexedIndirectCount(
            *indirectArgs, 0u, *foreignArgs, 0u, 1u, recordBytes);
        assert(!indirectResult
            && indirectResult.status().diagnosticIdView() == "RHI-NULL-INDIRECT-BUFFER-IDENTITY");
        indirectResult = indirectPass.value()->drawIndexedIndirectCount(
            *indirectArgs, 0u, *indices, 0u, 1u, recordBytes);
        assert(!indirectResult
            && indirectResult.status().diagnosticIdView() == "RHI-NULL-INDIRECT-COUNT-RANGE");
        assert(indirectPass.value()->drawIndexedIndirectCount(
            *indirectArgs, 12u, *indirectArgs, 28u, 1u, recordBytes));
        assert(indirectPass.value()->pushConstants(ShaderStage::Vertex, 0u, 128u, kDummyPushData));
        assert(indirectPass.value()->end().ok());
        assert(indirectEncoder->finish());
    }
    {
        // Pass end resets the per-pass consumption state: a push left
        // unconsumed at end() must NOT leak into the next pass on the same
        // encoder. The second pass must be able to push without E013.
        auto leakCheckEncoder = device->createCommandEncoder({"LeakCheck"}).takeValue();
        auto firstPass = leakCheckEncoder->beginRenderPass({"LeakCheckFirst"});
        assert(firstPass.value()->setPipeline(*renderPipeline).ok());
        // Push without an intervening consume - end() must reset state.
        assert(firstPass.value()->pushConstants(ShaderStage::Vertex, 0, 128, kDummyPushData).ok());
        assert(firstPass.value()->end().ok());
        // New pass on the same encoder: push must succeed (no leaked E013).
        auto secondPass = leakCheckEncoder->beginRenderPass({"LeakCheckSecond"});
        assert(secondPass.value()->setPipeline(*renderPipeline).ok());
        assert(secondPass.value()->bindIndexBuffer(*indices, IndexFormat::Uint16));
        assert(secondPass.value()->pushConstants(ShaderStage::Vertex, 0, 128, kDummyPushData).ok());
        assert(secondPass.value()->drawIndexed(3, 1, 0, 0, 0).ok());
        assert(secondPass.value()->end().ok());
        assert(leakCheckEncoder->finish());
    }

    auto transferEncoder = device->createCommandEncoder({"TransferFrame"}).takeValue();
    auto transferPass = transferEncoder->beginTransferPass({"UploadPass"});
    transferPass.value()->copyBufferToBuffer(128);
    transferPass.value()->end();
    auto transferCommands = transferEncoder->finish();
    assert(transferCommands.value()->commandCount() == 3u);

    auto bundleEncoder = device->createRenderBundleEncoder({"StaticMeshBundle"}).takeValue();
    bundleEncoder->drawIndexed(12, 1, 0, 0, 0);
    auto bundle = bundleEncoder->finish();
    assert(bundle.value()->commandCount() == 1u);
    auto secondBundle = bundleEncoder->finish();
    assert(!secondBundle);
    const auto bundleDrawAfterFinish = bundleEncoder->drawIndexed(12, 1, 0, 0, 0);
    assert(!bundleDrawAfterFinish.ok());
    assert(bundleDrawAfterFinish.status().diagnosticIdView().find("finished")
        != std::pmr::string::npos);
    assert(bundleDrawAfterFinish.recordedCommandCount() == 1u);

    auto secondaryEncoder =
        device->createSecondaryCommandEncoder({"StaticMeshSecondary", true}).takeValue();
    // A-04: secondary push-constant recording is rejected in this profile.
    const auto secondaryPush =
        secondaryEncoder->pushConstants(ShaderStage::Vertex, 0, 32, kDummyPushData);
    assert(!secondaryPush.ok());
    assert(secondaryPush.status().diagnosticIdView().find("[PC-E014]") != std::pmr::string::npos);
    secondaryEncoder->drawIndexed(24, 1, 0, 0, 0);
    auto secondaryCommands = secondaryEncoder->finish();
    assert(secondaryCommands);
    assert(secondaryCommands.value()->commandCount() == 1u);
    assert(secondaryCommands.value()->softSecondary());
    auto secondSecondary = secondaryEncoder->finish();
    assert(!secondSecondary);
    const auto secondaryPushAfterFinish =
        secondaryEncoder->pushConstants(ShaderStage::Vertex, 0, 32, kDummyPushData);
    assert(!secondaryPushAfterFinish.ok());
    assert(secondaryPushAfterFinish.status().diagnosticIdView().find("finished")
        != std::pmr::string::npos);
    assert(secondaryPushAfterFinish.recordedCommandCount() == 1u);

    // One execute call must admit the whole appended count, not one command.
    // Null proves the counted-command rule only, not native bundle execution.
    auto pairEncoder = device->createSecondaryCommandEncoder({"CountedPair", true}).takeValue();
    assert(pairEncoder->draw(3u, 1u, 0u, 0u).ok());
    assert(pairEncoder->draw(3u, 1u, 0u, 0u).ok());
    auto pair = pairEncoder->finish().takeValue();
    auto pairBundleEncoder = device->createRenderBundleEncoder({"CountedPairBundle"}).takeValue();
    assert(pairBundleEncoder->draw(3u, 1u, 0u, 0u).ok());
    assert(pairBundleEncoder->draw(3u, 1u, 0u, 0u).ok());
    auto pairBundle = pairBundleEncoder->finish().takeValue();
    assert(pair->commandCount() == 2u && pairBundle->commandCount() == 2u);
    for (const bool useBundle : {false, true}) {
        for (const auto capacity : {3u, 5u}) {
            CommandEncoderDesc desc{"WholeAppendedCount"};
            desc.maxRecordedCommandCount = capacity;
            auto encoder = device->createCommandEncoder(desc).takeValue();
            auto pass = encoder->beginRenderPass({"Backbuffer"}).takeValue();
            assert(pass->setPipeline(*renderPipeline).ok());
            const auto used = encoder->recordedCommandCount();
            const auto recorded =
                useBundle ? pass->executeRenderBundle(*pairBundle) : pass->executeSecondary(*pair);
            if (capacity == 3u) {
                assert(!recorded.ok()
                    && recorded.status().diagnosticIdView() == "RHI-RECORDING-COMMAND-CAPACITY");
                assert(encoder->recordedCommandCount() == used);
            } else {
                assert(recorded.ok() && encoder->recordedCommandCount() == used + 2u);
            }
            assert(pass->end().ok());
            auto commands = encoder->finish();
            assert(commands && commands.value()->commandCount() == capacity);
        }
    }

    {
        auto foreign = createNullDevice();
        auto foreignSecondaryEncoder =
            foreign->createSecondaryCommandEncoder({"ForeignReplay", true}).takeValue();
        assert(foreignSecondaryEncoder->draw(3u, 1u, 0u, 0u));
        auto foreignSecondary = foreignSecondaryEncoder->finish().takeValue();
        auto foreignBundleEncoder =
            foreign->createRenderBundleEncoder({"ForeignBundle"}).takeValue();
        assert(foreignBundleEncoder->draw(3u, 1u, 0u, 0u));
        auto foreignBundle = foreignBundleEncoder->finish().takeValue();
        auto encoder = device->createCommandEncoder({"ReplayDeviceIdentity"}).takeValue();
        auto pass = encoder->beginRenderPass({"ReplayDeviceIdentity"}).takeValue();
        assert(pass->setPipeline(*renderPipeline));
        const auto before = encoder->recordedCommandCount();
        const auto secondaryRejected = pass->executeSecondary(*foreignSecondary);
        const auto bundleRejected = pass->executeRenderBundle(*foreignBundle);
        assert(
            secondaryRejected.status().diagnosticIdView() == "RHI-RECORDING-FOREIGN-DEVICE-DOMAIN");
        assert(bundleRejected.status().diagnosticIdView() == "RHI-RECORDING-FOREIGN-DEVICE-DOMAIN");
        assert(encoder->recordedCommandCount() == before);
    }

    auto swapchain = device
                         ->createSwapchain({
                             "SmokeSurface",
                             {320, 180},
                             TextureFormat::Bgra8Unorm,
                             2u,
                         })
                         .takeValue();
    auto frame = swapchain->acquireNextFrame();
    assert(frame.success);
    auto frameEncoder = device->createCommandEncoder({"NullSmokeFrame"}).takeValue();
    auto framePass = frameEncoder->beginRenderPass({"Backbuffer"});
    framePass.value()->setPipeline(*renderPipeline);
    framePass.value()->pushConstants(ShaderStage::Fragment, 0, 128, kDummyPushData);
    framePass.value()->executeSecondary(*secondaryCommands.value());
    assert(framePass.value()->bindIndexBuffer(*indices, IndexFormat::Uint16));
    assert(framePass.value()->drawIndexed(3, 1, 0, 0, 0));
    framePass.value()->end();
    auto frameCommands = frameEncoder->finish();
    const auto submitted = device->queue().submit(*frameCommands.value());
    assert(submitted.success);
    assert(submitted.submittedCommandCount == frameCommands.value()->commandCount());
    const auto stagingReadinessAfterSubmit = device->uploadStagingReadiness();
    assert(stagingReadinessAfterSubmit.advancedSince(stagingReadinessBeforeSubmit));
    const auto presented = swapchain->present(frame);
    assert(presented.success);
    assert(device->queue().submitCount() == 1u);

    auto reacquired = swapchain->acquireNextFrame();
    assert(reacquired.success);
    // After present the slot is freed; the next acquire yields a valid free
    // slot. The exact index depends on the backend's slot-rotation policy
    // (linear-scan vs round-robin), so only assert that a free slot was found
    // and the serial advanced.
    assert(reacquired.frameIndex < 2u);
    assert(reacquired.frameSerial > frame.frameSerial);

    auto missingPipelineEncoder = device->createCommandEncoder({"MissingPipeline"}).takeValue();
    auto missingPipelinePass = missingPipelineEncoder->beginRenderPass({"Backbuffer"});
    const auto pushWithoutPipeline =
        missingPipelinePass.value()->pushConstants(ShaderStage::Vertex, 0, 16, kDummyPushData);
    assert(!pushWithoutPipeline.ok());
    assert(pushWithoutPipeline.status().diagnosticIdView().find("[PC-E005]")
        != std::pmr::string::npos);
    assert(pushWithoutPipeline.recordedCommandCount() == 1u);
    const auto drawWithoutPipeline = missingPipelinePass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(!drawWithoutPipeline.ok());
    assert(
        drawWithoutPipeline.status().diagnosticIdView().find("pipeline") != std::pmr::string::npos);
    const auto setMissingPipeline = missingPipelinePass.value()->setPipeline(*renderPipeline);
    assert(setMissingPipeline.ok());
    const auto pushWithoutStages =
        missingPipelinePass.value()->pushConstants(ShaderStage::None, 0, 16, kDummyPushData);
    assert(!pushWithoutStages.ok());
    assert(
        pushWithoutStages.status().diagnosticIdView().find("[PC-E001]") != std::pmr::string::npos);
    assert(pushWithoutStages.recordedCommandCount() == 2u);
    const auto pushOutsideRange =
        missingPipelinePass.value()->pushConstants(ShaderStage::Vertex, 96, 64, kDummyPushData);
    assert(!pushOutsideRange.ok());
    assert(
        pushOutsideRange.status().diagnosticIdView().find("[PC-E002]") != std::pmr::string::npos);
    assert(pushOutsideRange.recordedCommandCount() == 2u);
    const auto overflowingPushUpdate = missingPipelinePass.value()->pushConstants(
        ShaderStage::Vertex, 0xfffffff0u, 32, kDummyPushData);
    assert(!overflowingPushUpdate.ok());
    assert(overflowingPushUpdate.status().diagnosticIdView().find("[PC-E012]")
        != std::pmr::string::npos);
    assert(overflowingPushUpdate.recordedCommandCount() == 2u);

    // Size-mismatch negative matrix: pipeline layout declares 128 bytes.
    // AtomicFullBlockPush requires exact range.sizeBytes == push.sizeBytes.
    {
        const auto mismatch64 =
            missingPipelinePass.value()->pushConstants(ShaderStage::Vertex, 0, 64, kDummyPushData);
        assert(!mismatch64.ok());
        assert(mismatch64.status().diagnosticIdView().find("[PC-E009]") != std::pmr::string::npos);
        assert(mismatch64.recordedCommandCount() == 2u);

        const auto mismatch32 =
            missingPipelinePass.value()->pushConstants(ShaderStage::Vertex, 0, 32, kDummyPushData);
        assert(!mismatch32.ok());
        assert(mismatch32.status().diagnosticIdView().find("[PC-E009]") != std::pmr::string::npos);
        assert(mismatch32.recordedCommandCount() == 2u);
    }

    assert(missingPipelinePass.value()->bindIndexBuffer(*indices, IndexFormat::Uint16));
    const auto drawAfterPipeline = missingPipelinePass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(drawAfterPipeline.ok());
    const auto firstEnd = missingPipelinePass.value()->end();
    assert(firstEnd.ok());
    const auto secondEnd = missingPipelinePass.value()->end();
    assert(!secondEnd.ok());
    assert(secondEnd.status().diagnosticIdView().find("ended") != std::pmr::string::npos);
    auto validAfterPipelineCommands = missingPipelineEncoder->finish();
    assert(validAfterPipelineCommands);
    assert(validAfterPipelineCommands.value()->commandCount() == 5u);

    auto missingComputePipelineEncoder =
        device->createCommandEncoder({"MissingComputePipeline"}).takeValue();
    auto missingComputePipelinePass =
        missingComputePipelineEncoder->beginComputePass({"MissingComputePipelinePass"});
    const auto computePushWithoutPipeline = missingComputePipelinePass.value()->pushConstants(
        ShaderStage::Compute, 0, 16, kDummyPushData);
    assert(!computePushWithoutPipeline.ok());
    assert(computePushWithoutPipeline.status().diagnosticIdView().find("[PC-E005]")
        != std::pmr::string::npos);
    assert(computePushWithoutPipeline.recordedCommandCount() == 1u);
    const auto dispatchWithoutPipeline = missingComputePipelinePass.value()->dispatch(1, 1, 1);
    assert(!dispatchWithoutPipeline.ok());
    assert(dispatchWithoutPipeline.status().diagnosticIdView().find("pipeline")
        != std::pmr::string::npos);
    missingComputePipelinePass.value()->setPipeline(*computePipeline);
    const auto computePushOutsideRange = missingComputePipelinePass.value()->pushConstants(
        ShaderStage::Compute, 120, 16, kDummyPushData);
    assert(!computePushOutsideRange.ok());
    assert(computePushOutsideRange.status().diagnosticIdView().find("[PC-E002]")
        != std::pmr::string::npos);
    assert(computePushOutsideRange.recordedCommandCount() == 2u);
    const auto dispatchAfterPipeline = missingComputePipelinePass.value()->dispatch(1, 1, 1);
    assert(dispatchAfterPipeline.ok());
    missingComputePipelinePass.value()->end();
    assert(missingComputePipelineEncoder->finish());

    auto activeScopeEncoder = device->createCommandEncoder({"ActivePassScope"}).takeValue();
    auto activeScopeTexture = device
                                  ->createTexture({
                                      "ActiveScopeColor",
                                      {16, 16, 1},
                                      TextureFormat::Bgra8Unorm,
                                      TextureUsage::RenderAttachment,
                                      MemoryUsage::GpuOnly,
                                      ResourceState::Undefined,
                                  })
                                  .takeValue();
    assert(activeScopeTexture);
    auto activeScopePass = activeScopeEncoder->beginRenderPass({"ActiveScopePass"});
    const auto barrierDuringPass = activeScopeEncoder->transition(
        *activeScopeTexture, ResourceState::Undefined, ResourceState::ColorAttachment);
    assert(!barrierDuringPass.ok());
    assert(barrierDuringPass.status().diagnosticIdView().find("active pass")
        != std::pmr::string::npos);
    auto unfinishedCommands = activeScopeEncoder->finish();
    assert(!unfinishedCommands);
    assert(!unfinishedCommands.status());
    assert(unfinishedCommands.status().diagnosticIdView().find("active pass")
        != std::string_view::npos);
    activeScopePass.value()->end();
    const auto barrierAfterPass = activeScopeEncoder->transition(
        *activeScopeTexture, ResourceState::Undefined, ResourceState::ColorAttachment);
    assert(barrierAfterPass.ok());
    assert(activeScopeEncoder->finish());
    return 0;
}
