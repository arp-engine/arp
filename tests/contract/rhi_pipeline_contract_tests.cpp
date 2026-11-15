#include "core/memory/cpu_allocator.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/gpu_device.h"
#include "rhi/gpu_pipeline.h"
#include "shader/shader_compiler.h"
#include "tests/rhi_shader_package_test_helpers.h"

#include <cassert>

namespace {
void frozenPushContract()
{
    using namespace arp::rhi;
    const auto stages = ShaderStage::Vertex | ShaderStage::Fragment;
    PipelineLayoutDesc layout;
    layout.pushConstantRanges.push_back({stages, 0u, 64u});
    ShaderReflectionDesc reflection;
    reflection.pushConstantContractVersion = "AtomicFullBlockPush/1";
    reflection.pushConstantStages = "VS|FS";
    reflection.pushConstantByteCount = 64u;
    const auto frozen =
        semantics::PushConstantBindingFacts::prepare(layout.pushConstantRanges, &reflection);
    const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0u; i < 1000u; ++i)
        assert(!frozen.diagnostic(stages, stages, 0u, 64u));
    assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
    for (const auto selected :
        {ShaderStage::None, ShaderStage::Compute, ShaderStage::Vertex, stages})
        for (const auto offset : {0u, 4u, UINT32_MAX})
            for (const auto bytes : {0u, 32u, 64u, UINT32_MAX}) {
                const auto* expected = semantics::pushConstantBindingDiagnostic(
                    layout.pushConstantRanges, stages, selected, offset, bytes, &reflection);
                const auto* actual = frozen.diagnostic(stages, selected, offset, bytes);
                assert((!expected && !actual)
                    || (expected && actual && std::string_view(expected) == actual));
            }
    // The snapshot survives source changes/destruction. Full checks still audit
    // malformed current sources rather than inheriting cached acceptance.
    reflection.pushConstantStages = "VS|INVALID";
    assert(!frozen.diagnostic(stages, stages, 0u, 64u));
    assert(semantics::pushConstantBindingDiagnostic(
        layout.pushConstantRanges, stages, stages, 0u, 64u, &reflection));
    for (unsigned fault = 0u; fault != 7u; ++fault) {
        auto ranges = layout.pushConstantRanges;
        auto bad = reflection;
        bad.pushConstantStages = "VS|FS";
        switch (fault) {
        case 0:
            ranges.clear();
            break;
        case 1:
            ranges.push_back(ranges[0]);
            break;
        case 2:
            ranges[0].offsetBytes = 4u;
            break;
        case 3:
            bad.pushConstantContractVersion = "invalid";
            break;
        case 4:
            bad.pushConstantByteCount = 32u;
            break;
        case 5:
            bad.pushConstantStages = "VS|VS";
            break;
        case 6:
            bad.pushConstantStages = "CS";
            break;
        }
        const auto candidate = semantics::PushConstantBindingFacts::prepare(ranges, &bad);
        assert(candidate.diagnostic(stages, stages, 0u, 64u));
    }
    assert(semantics::PushConstantBindingFacts{}.diagnostic(stages, stages, 0u, 64u));
}
} // namespace

int main()
{
    frozenPushContract();
    using namespace arp::rhi;
    // Unrepresentable compiler metadata must not become a valid L2 binding or
    // an absent stage that can accidentally match authored metadata.
    assert(!descriptorTypeFromShaderBinding(static_cast<arp::shader::BindingType>(-1)));
    assert(!shaderStageFromCompilerStage(static_cast<arp::shader::ShaderStage>(-1)));
    static const std::uint8_t kPushData[256] = {};

    auto device = createNullDevice();
    assert(device);

    DescriptorLayoutDesc frameLayout;
    frameLayout.name = "FrameDescriptors";
    frameLayout.bindings.push_back({0, DescriptorType::UniformBuffer, ShaderStage::Vertex});

    PipelineLayoutDesc layoutDesc;
    layoutDesc.descriptorLayouts.push_back(frameLayout);
    layoutDesc.descriptorSets.push_back({0, frameLayout.name});
    layoutDesc.descriptorTables.push_back({1,
        "MaterialTextureTable",
        DescriptorType::SampledTexture,
        ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute,
        4});
    layoutDesc.pushConstantRanges.push_back(
        {ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute, 0, 128});
    auto duplicateTableSlot = layoutDesc;
    duplicateTableSlot.descriptorTables.push_back({0,
        "DuplicateMaterialTextureTable",
        DescriptorType::SampledTexture,
        ShaderStage::Fragment,
        4});
    assert(!validatePipelineLayout(duplicateTableSlot).success);

    auto pipelineLayout = device->createPipelineLayout(layoutDesc).takeValue();
    assert(pipelineLayout);
    assert(pipelineLayout->descriptorSetCount() == 1u);
    assert(pipelineLayout->descriptorTableCount() == 1u);
    assert(pipelineLayout->pushConstantByteCount() == 128u);
    assert(pipelineLayout->backendFallbacksHiddenFromUpperLayer());
    assert(!pipelineLayout->nativeHandleExposedToUpperLayer());

    ShaderPackageDesc shaderPackage;
    shaderPackage.label = "SceneShaderPackage";
    shaderPackage.slangModulePath = "rhi_pipeline_contract.slang";
    shaderPackage.entrypoints.push_back(
        {"rhi_pipeline_contract.slang", "vsMain", ShaderStage::Vertex});
    shaderPackage.entrypoints.push_back(
        {"rhi_pipeline_contract.slang", "fsMain", ShaderStage::Fragment});
    shaderPackage.entrypoints.push_back({"rhi_pipeline_contract.slang",
        "csMain",
        ShaderStage::Compute,
        ShaderSourceLanguage::Slang,
        1,
        1,
        1});
    shaderPackage.artifacts.spirvPath = "rhi_pipeline_contract.spv";
    shaderPackage.artifacts.mslPath = "rhi_pipeline_contract.metal";
    shaderPackage.artifacts.wgslPath = "rhi_pipeline_contract.wgsl";
    shaderPackage.artifacts.reflectionPath = "rhi_pipeline_contract.reflection.yaml";
    shaderPackage.reflection.pushConstantByteCount = 128;
    shaderPackage.reflection.pushConstantContractVersion = "AtomicFullBlockPush/1";
    shaderPackage.reflection.pushConstantStages = "CS|FS|VS";
    shaderPackage.reflection.pushConstantWebGpuBindingGroup = 2;
    shaderPackage.reflection.pushConstantWebGpuBindingIndex = 0;
    shaderPackage.reflection.pushConstantMetalBufferIndex = 1;
    shaderPackage.reflection.computeWorkgroupSizeX = 1;
    shaderPackage.reflection.computeWorkgroupSizeY = 1;
    shaderPackage.reflection.computeWorkgroupSizeZ = 1;
    shaderPackage.reflection.metalGpuCountedIndirectStatus = "Unavailable";
    shaderPackage.reflection.metalTessellationStatus = "Unavailable";
    arp::rhi::test::addFloat4PushConstantMembers(shaderPackage.reflection, 8u);
    shaderPackage.reflection.descriptorBindings.push_back(
        {0, 0, DescriptorType::UniformBuffer, ShaderStage::Vertex});
    shaderPackage.reflection.descriptorBindings.push_back(
        {1, 0, DescriptorType::SampledTexture, ShaderStage::Fragment});
    test::GeneratedShaderPackageFixture::prepare(
        shaderPackage, "rhi_pipeline_contract.artifact-set.yaml");
    assert(validateShaderPackage(shaderPackage).success);

    // InputAttachment reflection must carry the logical FrameGraph attachment
    // index. A missing index is not a valid package and cannot be repaired by
    // a backend descriptor implementation.
    auto missingInputAttachmentIndex = shaderPackage;
    missingInputAttachmentIndex.reflection.descriptorBindings.push_back(
        {3, 0, DescriptorType::InputAttachment, ShaderStage::Fragment});
    assert(!validateShaderPackage(missingInputAttachmentIndex).success);
    auto reflectedInputAttachment = shaderPackage;
    reflectedInputAttachment.reflection.descriptorBindings.push_back(
        {3, 0, DescriptorType::InputAttachment, ShaderStage::Fragment, 1, 4});
    assert(validateShaderPackage(reflectedInputAttachment).success);

    semantics::SubpassInputBindingReference inputRoute{
        3,
        0,
        4,
        semantics::SubpassInputPhysicalBinding::NativeInputAttachment,
    };
    assert(validateSubpassInputBindingAgainstReflection(
        reflectedInputAttachment.reflection, inputRoute)
            .success);
    auto wrongInputRoute = inputRoute;
    wrongInputRoute.logicalAttachmentIndex = 5;
    assert(!validateSubpassInputBindingAgainstReflection(
        reflectedInputAttachment.reflection, wrongInputRoute)
            .success);
    wrongInputRoute = inputRoute;
    wrongInputRoute.binding = 1;
    assert(!validateSubpassInputBindingAgainstReflection(
        reflectedInputAttachment.reflection, wrongInputRoute)
            .success);
    wrongInputRoute = inputRoute;
    wrongInputRoute.physicalBinding = semantics::SubpassInputPhysicalBinding::Unsupported;
    assert(!validateSubpassInputBindingAgainstReflection(
        reflectedInputAttachment.reflection, wrongInputRoute)
            .success);

    auto missingMslArtifact = shaderPackage;
    missingMslArtifact.artifacts.mslPath.clear();
    assert(!validateShaderPackage(missingMslArtifact).success);

    auto nonSlangPackage = shaderPackage;
    nonSlangPackage.slangModulePath = "scene.glsl";
    assert(!validateShaderPackage(nonSlangPackage).success);

    // L2 semantics: a single Slang module may legitimately expose multiple
    // entry points at the same stage. The canonical case is a post-process
    // module with several fragment mains (bloomDownsample / bloomComposite /
    // tonemap / grade), where each RenderPipeline selects its fragment entry
    // point via RenderPipelineDesc::fragmentShader. Backends resolve entry
    // points by (modulePath, entryPoint, stage) exact match, so multiple
    // same-stage entries are well-defined and MUST validate. A package that
    // declares a true duplicate (same name + stage + module) still fails.
    ShaderPackageDesc postShaderPackage;
    postShaderPackage.label = "PostShaderPackage";
    postShaderPackage.slangModulePath = "post.slang";
    postShaderPackage.entrypoints.push_back({"post.slang", "vertexMain", ShaderStage::Vertex});
    postShaderPackage.entrypoints.push_back(
        {"post.slang", "bloomDownsampleFragmentMain", ShaderStage::Fragment});
    postShaderPackage.entrypoints.push_back(
        {"post.slang", "bloomCompositeFragmentMain", ShaderStage::Fragment});
    postShaderPackage.entrypoints.push_back(
        {"post.slang", "toneMappingFragmentMain", ShaderStage::Fragment});
    postShaderPackage.entrypoints.push_back(
        {"post.slang", "gradeFragmentMain", ShaderStage::Fragment});
    postShaderPackage.artifacts.spirvPath = "post.spv";
    postShaderPackage.artifacts.mslPath = "post.metal";
    postShaderPackage.artifacts.reflectionPath = "post.reflection.yaml";
    postShaderPackage.reflection.pushConstantByteCount = 112;
    postShaderPackage.reflection.pushConstantContractVersion = "AtomicFullBlockPush/1";
    postShaderPackage.reflection.pushConstantStages = "FS";
    arp::rhi::test::addAtomicFullBlockPushMember(postShaderPackage.reflection, 112u);
    postShaderPackage.reflection.descriptorBindings.push_back(
        {0, 0, DescriptorType::SampledTexture, ShaderStage::Fragment});
    postShaderPackage.reflection.descriptorBindings.push_back(
        {0, 1, DescriptorType::Sampler, ShaderStage::Fragment});
    postShaderPackage.reflection.descriptorBindings.push_back(
        {0, 2, DescriptorType::SampledTexture, ShaderStage::Fragment});
    assert(validateShaderPackage(postShaderPackage).success);

    // A true duplicate entry point (same name + stage + module) is rejected.
    auto duplicateEntrypointPackage = postShaderPackage;
    duplicateEntrypointPackage.entrypoints.push_back(
        {"post.slang", "gradeFragmentMain", ShaderStage::Fragment});
    assert(!validateShaderPackage(duplicateEntrypointPackage).success);

    RenderPipelineDesc renderPipelineDesc;
    renderPipelineDesc.label = "ScenePipeline";
    renderPipelineDesc.layout = pipelineLayout.get();
    renderPipelineDesc.shaderPackage = &shaderPackage;
    renderPipelineDesc.vertexShader = {
        "rhi_pipeline_contract.slang", "vsMain", ShaderStage::Vertex};
    renderPipelineDesc.fragmentShader = {
        "rhi_pipeline_contract.slang", "fsMain", ShaderStage::Fragment};
    renderPipelineDesc.colorFormat = TextureFormat::Bgra8Unorm;
    renderPipelineDesc.depthFormat = TextureFormat::D32Float;
    const auto renderPipelineReport = device->validateRenderPipeline(renderPipelineDesc);
    assert(renderPipelineReport.success);
    assert(renderPipelineReport.shaderPackageValidated);
    assert(renderPipelineReport.reflectionMatched);
    assert(renderPipelineReport.entrypointCount == 2u);
    assert(renderPipelineReport.descriptorBindingCount == 2u);
    assert(renderPipelineReport.descriptorLayoutCount == 1u);
    assert(renderPipelineReport.descriptorSetCount == 1u);
    assert(renderPipelineReport.descriptorTableCount == 1u);
    assert(renderPipelineReport.pushConstantBytes == 128u);
    assert(renderPipelineReport.backendFallbacksHiddenFromUpperLayer);
    assert(!renderPipelineReport.nativeHandleExposedToUpperLayer);
    {
        auto missingEntry = renderPipelineDesc;
        missingEntry.fragmentShader.entryPoint = "missingFragmentMain";
        const auto validation = device->validateRenderPipeline(missingEntry);
        assert(!validation.success);
        const auto refused = device->createRenderPipeline(missingEntry);
        assert(!refused && refused.status().diagnosticIdView() == validation.diagnostics);
    }
    auto renderPipeline = device->createRenderPipeline(renderPipelineDesc).takeValue();
    assert(renderPipeline);
    assert(renderPipeline->layout() == pipelineLayout.get());
    assert(renderPipeline->shaderSourceLanguage() == ShaderSourceLanguage::Slang);
    assert(renderPipeline->backendFallbacksHiddenFromUpperLayer());
    assert(!renderPipeline->nativeHandleExposedToUpperLayer());
    const auto& renderPipelineMetadata = renderPipeline->validationReport();
    assert(renderPipelineMetadata.colorFormats
        == validateRenderPipelineState(renderPipelineDesc).colorFormats);
    assert(renderPipelineMetadata.depthStencilFormat
        == validateRenderPipelineState(renderPipelineDesc).depthStencilFormat);
    assert(renderPipelineMetadata.success);
    assert(renderPipelineMetadata.entrypointCount == renderPipelineReport.entrypointCount);
    assert(renderPipelineMetadata.descriptorBindingCount
        == renderPipelineReport.descriptorBindingCount);
    assert(renderPipelineMetadata.descriptorSetCount == 1u);
    assert(renderPipelineMetadata.descriptorTableCount == 1u);
    assert(renderPipelineMetadata.pushConstantBytes == 128u);
    assert(renderPipelineMetadata.shaderPackageValidated);
    assert(renderPipelineMetadata.reflectionMatched);
    assert(!renderPipelineMetadata.nativeHandleExposedToUpperLayer);
    const auto& renderReflection = renderPipeline->shaderReflection();
    assert(renderReflection.descriptorBindings.size() == 2u);
    assert(renderReflection.pushConstantByteCount == 128u);

    auto arena = device->createDescriptorArena({"PipelineDescriptorArena", 2, 5}).takeValue();
    assert(arena);
    DescriptorSetDesc setDesc;
    setDesc.label = "FrameSet";
    setDesc.layout = frameLayout;
    auto frameSet = arena->allocateDescriptorSet(setDesc).takeValue();
    assert(frameSet);
    auto materialTable = arena
                             ->allocateDescriptorTable({
                                 "MaterialTextureTable",
                                 DescriptorType::SampledTexture,
                                 ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute,
                                 4,
                             })
                             .takeValue();
    assert(materialTable);

    auto frameBuffer = device
                           ->createBuffer({
                               "FrameConstants",
                               256,
                               ResourceUsage::UniformBuffer | ResourceUsage::CopyDst,
                               MemoryUsage::CpuToGpu,
                               ResourceState::Undefined,
                           })
                           .takeValue();
    assert(frameBuffer);
    auto materialTexture = device
                               ->createTexture({
                                   "MaterialTexture",
                                   {32, 32, 1},
                                   TextureFormat::Bgra8Unorm,
                                   TextureUsage::Sampled | TextureUsage::CopyDst,
                                   MemoryUsage::GpuOnly,
                                   ResourceState::Undefined,
                               })
                               .takeValue();
    assert(materialTexture);
    auto materialTextureView = device
                                   ->createTextureView(*materialTexture,
                                       {"MaterialTextureView", TextureFormat::Bgra8Unorm})
                                   .takeValue();
    assert(materialTextureView);

    auto emptyDescriptorContentEncoder =
        device->createCommandEncoder({"EmptyDescriptorContent"}).takeValue();
    auto emptyDescriptorContentPass =
        emptyDescriptorContentEncoder->beginRenderPass({"Backbuffer"});
    emptyDescriptorContentPass.value()->setPipeline(*renderPipeline);
    emptyDescriptorContentPass.value()->bindDescriptorSet(0, *frameSet);
    emptyDescriptorContentPass.value()->bindDescriptorTable(1, *materialTable);
    const auto drawWithEmptyDescriptorSet =
        emptyDescriptorContentPass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(!drawWithEmptyDescriptorSet.ok());
    assert(drawWithEmptyDescriptorSet.status().diagnosticIdView().find("written")
        != std::pmr::string::npos);
    assert(drawWithEmptyDescriptorSet.recordedCommandCount() == 4u);
    emptyDescriptorContentPass.value()->end();
    auto emptyDescriptorContentCommands = emptyDescriptorContentEncoder->finish();
    assert(emptyDescriptorContentCommands.value()->commandCount() == 5u);

    const auto frameSetWrite = frameSet->write({
        0,
        DescriptorType::UniformBuffer,
        frameBuffer->id(),
        DescriptorResourceKind::Buffer,
    });
    assert(frameSetWrite.success);
    assert(frameSet->hasWrittenBinding(0));

    auto emptyTableContentEncoder =
        device->createCommandEncoder({"EmptyDescriptorTableContent"}).takeValue();
    auto emptyTableContentPass = emptyTableContentEncoder->beginRenderPass({"Backbuffer"});
    emptyTableContentPass.value()->setPipeline(*renderPipeline);
    emptyTableContentPass.value()->bindDescriptorSet(0, *frameSet);
    emptyTableContentPass.value()->bindDescriptorTable(1, *materialTable);
    const auto drawWithEmptyDescriptorTable =
        emptyTableContentPass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(!drawWithEmptyDescriptorTable.ok());
    assert(drawWithEmptyDescriptorTable.status().diagnosticIdView().find("descriptor table")
        != std::pmr::string::npos);
    assert(drawWithEmptyDescriptorTable.recordedCommandCount() == 4u);
    emptyTableContentPass.value()->end();
    auto emptyTableContentCommands = emptyTableContentEncoder->finish();
    assert(emptyTableContentCommands.value()->commandCount() == 5u);

    const auto materialTableWrite = materialTable->write({
        0,
        DescriptorType::SampledTexture,
        materialTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(materialTableWrite.success);
    assert(materialTable->hasWrittenDescriptor(0));

    DescriptorLayoutDesc unusedSetLayout;
    unusedSetLayout.name = "UnusedPassDescriptors";
    unusedSetLayout.bindings.push_back({0, DescriptorType::StorageBuffer, ShaderStage::Fragment});

    PipelineLayoutDesc layoutWithUnusedSlots = layoutDesc;
    layoutWithUnusedSlots.descriptorLayouts.push_back(unusedSetLayout);
    layoutWithUnusedSlots.descriptorSets.push_back({2, unusedSetLayout.name});
    layoutWithUnusedSlots.descriptorTables.push_back(
        {3, "UnusedTextureTable", DescriptorType::SampledTexture, ShaderStage::Fragment, 2});
    auto layoutWithUnusedDescriptors =
        device->createPipelineLayout(layoutWithUnusedSlots).takeValue();
    assert(layoutWithUnusedDescriptors);

    RenderPipelineDesc renderPipelineWithUnusedSlotsDesc = renderPipelineDesc;
    renderPipelineWithUnusedSlotsDesc.layout = layoutWithUnusedDescriptors.get();
    const auto renderPipelineWithUnusedSlotsReport =
        device->validateRenderPipeline(renderPipelineWithUnusedSlotsDesc);
    assert(renderPipelineWithUnusedSlotsReport.success);
    assert(renderPipelineWithUnusedSlotsReport.descriptorBindingCount == 2u);
    assert(renderPipelineWithUnusedSlotsReport.descriptorSetCount == 2u);
    assert(renderPipelineWithUnusedSlotsReport.descriptorTableCount == 2u);
    auto renderPipelineWithUnusedSlots =
        device->createRenderPipeline(renderPipelineWithUnusedSlotsDesc).takeValue();
    assert(renderPipelineWithUnusedSlots);

    auto unusedSlotEncoder =
        device->createCommandEncoder({"PipelineUnusedDescriptors"}).takeValue();
    auto indices = device
                       ->createBuffer({"PipelineIndices",
                           3u * sizeof(std::uint16_t),
                           ResourceUsage::IndexBuffer,
                           MemoryUsage::GpuOnly,
                           ResourceState::ShaderRead})
                       .takeValue();
    assert(indices);
    auto unusedSlotPass = unusedSlotEncoder->beginRenderPass({"Backbuffer"});
    unusedSlotPass.value()->setPipeline(*renderPipelineWithUnusedSlots);
    unusedSlotPass.value()->bindDescriptorSet(0, *frameSet);
    unusedSlotPass.value()->bindDescriptorTable(1, *materialTable);
    assert(unusedSlotPass.value()->bindIndexBuffer(*indices, IndexFormat::Uint16));
    const auto drawWithOnlyReflectedDescriptors =
        unusedSlotPass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(drawWithOnlyReflectedDescriptors.ok());
    unusedSlotPass.value()->end();
    auto unusedSlotCommands = unusedSlotEncoder->finish();
    assert(unusedSlotCommands.value()->commandCount() == 7u);

    auto missingDescriptorEncoder =
        device->createCommandEncoder({"MissingPipelineDescriptors"}).takeValue();
    auto missingDescriptorPass = missingDescriptorEncoder->beginRenderPass({"Backbuffer"});
    missingDescriptorPass.value()->setPipeline(*renderPipeline);
    const auto drawWithoutDescriptors = missingDescriptorPass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(!drawWithoutDescriptors.ok());
    assert(drawWithoutDescriptors.status().diagnosticIdView().find("descriptor")
        != std::pmr::string::npos);
    assert(drawWithoutDescriptors.recordedCommandCount() == 2u);
    missingDescriptorPass.value()->bindDescriptorSet(0, *frameSet);
    const auto drawWithoutTable = missingDescriptorPass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(!drawWithoutTable.ok());
    assert(drawWithoutTable.status().diagnosticIdView().find("descriptor table")
        != std::pmr::string::npos);
    assert(drawWithoutTable.recordedCommandCount() == 3u);
    missingDescriptorPass.value()->bindDescriptorTable(1, *materialTable);
    assert(missingDescriptorPass.value()->bindIndexBuffer(*indices, IndexFormat::Uint16));
    const auto drawAfterDescriptors = missingDescriptorPass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(drawAfterDescriptors.ok());
    missingDescriptorPass.value()->end();
    auto missingDescriptorCommands = missingDescriptorEncoder->finish();
    assert(missingDescriptorCommands.value()->commandCount() == 7u);

    ComputePipelineDesc computePipelineDesc;
    computePipelineDesc.label = "SkinningPipeline";
    computePipelineDesc.layout = pipelineLayout.get();
    computePipelineDesc.shaderPackage = &shaderPackage;
    computePipelineDesc.computeShader = {"rhi_pipeline_contract.slang",
        "csMain",
        ShaderStage::Compute,
        ShaderSourceLanguage::Slang,
        1,
        1,
        1};
    const auto computePipelineReport = device->validateComputePipeline(computePipelineDesc);
    assert(computePipelineReport.success);
    assert(computePipelineReport.shaderPackageValidated);
    assert(computePipelineReport.reflectionMatched);
    assert(computePipelineReport.entrypointCount == 1u);
    assert(computePipelineReport.descriptorBindingCount == 0u);
    assert(computePipelineReport.descriptorLayoutCount == 1u);
    assert(computePipelineReport.descriptorSetCount == 1u);
    assert(computePipelineReport.descriptorTableCount == 1u);
    {
        auto missingEntry = computePipelineDesc;
        missingEntry.computeShader.entryPoint = "missingComputeMain";
        const auto validation = device->validateComputePipeline(missingEntry);
        assert(!validation.success
            && validation.diagnostics == "shader package does not contain compute entrypoint");
        const auto refused = device->createComputePipeline(missingEntry);
        assert(!refused && refused.status().diagnosticIdView() == validation.diagnostics);
    }
    auto computePipeline = device->createComputePipeline(computePipelineDesc).takeValue();
    assert(computePipeline);
    assert(computePipeline->layout() == pipelineLayout.get());
    assert(computePipeline->shaderSourceLanguage() == ShaderSourceLanguage::Slang);
    const auto& computePipelineMetadata = computePipeline->validationReport();
    assert(computePipelineMetadata.success);
    assert(computePipelineMetadata.entrypointCount == computePipelineReport.entrypointCount);
    assert(computePipelineMetadata.descriptorBindingCount
        == computePipelineReport.descriptorBindingCount);
    assert(computePipelineMetadata.descriptorSetCount == 1u);
    assert(computePipelineMetadata.descriptorTableCount == 1u);
    assert(computePipelineMetadata.pushConstantBytes == 128u);
    assert(computePipelineMetadata.shaderPackageValidated);
    assert(computePipelineMetadata.reflectionMatched);
    assert(!computePipelineMetadata.nativeHandleExposedToUpperLayer);
    const auto& computeReflection = computePipeline->shaderReflection();
    assert(computeReflection.descriptorBindings.empty());
    assert(computeReflection.pushConstantByteCount == 128u);

    // Ordinary owner reservations use exact Null pipeline identities and the
    // actual written descriptor resources, including a texture view's parent.
    // These are validator observations, not native storage-retention evidence.
    {
        auto replacement = device->createComputePipeline(computePipelineDesc).takeValue();
        CommandEncoderDesc ownerDesc{"PipelineOwnerCapacity"};
        ownerDesc.maxResourceOwners = 1u;
        auto ownerEncoder = device->createCommandEncoder(ownerDesc).takeValue();
        auto ownerPass = ownerEncoder->beginComputePass({}).takeValue();
        assert(ownerPass->setPipeline(*computePipeline).ok());
        assert(ownerPass->setPipeline(*computePipeline).ok());
        const auto before = ownerEncoder->recordedCommandCount();
        const auto full = ownerPass->setPipeline(*replacement);
        assert(!full.ok()
            && full.status().diagnosticIdView() == "RHI-RECORDING-RESOURCE-OWNER-CAPACITY");
        assert(ownerEncoder->recordedCommandCount() == before && !ownerEncoder->finish());

        auto foreignDevice = createNullDevice();
        auto foreignLayout = foreignDevice->createPipelineLayout(layoutDesc).takeValue();
        auto foreignDesc = computePipelineDesc;
        foreignDesc.layout = foreignLayout.get();
        auto foreignPipeline = foreignDevice->createComputePipeline(foreignDesc).takeValue();
        auto identityEncoder = device->createCommandEncoder(ownerDesc).takeValue();
        auto identityPass = identityEncoder->beginComputePass({}).takeValue();
        const auto foreign = identityPass->setPipeline(*foreignPipeline);
        assert(!foreign.ok()
            && foreign.status().diagnosticIdView() == "RHI-NULL-RESOURCE-OWNER-IDENTITY");
        assert(identityEncoder->recordedCommandCount() == 1u && !identityEncoder->finish());
    }
    for (const auto capacity : {2u, 3u, 4u}) {
        CommandEncoderDesc ownerDesc{"DescriptorDependencyCapacity"};
        ownerDesc.maxResourceOwners = capacity;
        auto ownerEncoder = device->createCommandEncoder(ownerDesc).takeValue();
        auto ownerPass = ownerEncoder->beginComputePass({}).takeValue();
        assert(ownerPass->setPipeline(*computePipeline).ok());
        assert(ownerPass->bindDescriptorSet(0u, *frameSet).ok());
        const auto before = ownerEncoder->recordedCommandCount();
        const auto table = ownerPass->bindDescriptorTable(1u, *materialTable);
        if (capacity < 4u) {
            assert(!table.ok()
                && table.status().diagnosticIdView() == "RHI-RECORDING-RESOURCE-OWNER-CAPACITY");
            assert(ownerEncoder->recordedCommandCount() == before && !ownerEncoder->finish());
            continue;
        }
        assert(table.ok());
        auto pressure = arp::core::makeShared<arp::core::CpuMemoryQuota>(1u);
        const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        {
            arp::core::CpuMemoryQuotaScope scope(pressure);
            assert(ownerPass->bindDescriptorSet(0u, *frameSet).ok());
            assert(ownerPass->bindDescriptorTable(1u, *materialTable).ok());
        }
        assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
        assert(ownerPass->end().ok());
        auto commands = ownerEncoder->finish();
        assert(commands && device->queue().submit(*commands.value()).accepted());
    }

    PipelineLayoutDesc computeOnlyLayoutDesc = layoutDesc;
    computeOnlyLayoutDesc.descriptorLayouts.clear();
    computeOnlyLayoutDesc.descriptorSets.clear();
    auto computeOnlyLayout = device->createPipelineLayout(computeOnlyLayoutDesc).takeValue();
    assert(computeOnlyLayout);
    ComputePipelineDesc computeOnlyPipelineDesc = computePipelineDesc;
    computeOnlyPipelineDesc.layout = computeOnlyLayout.get();
    const auto computeOnlyPipelineReport = device->validateComputePipeline(computeOnlyPipelineDesc);
    assert(computeOnlyPipelineReport.success);
    assert(computeOnlyPipelineReport.descriptorBindingCount == 0u);
    assert(computeOnlyPipelineReport.descriptorSetCount == 0u);
    assert(computeOnlyPipelineReport.descriptorTableCount == 1u);
    auto computeOnlyPipeline = device->createComputePipeline(computeOnlyPipelineDesc).takeValue();
    assert(computeOnlyPipeline);
    assert(computeOnlyPipeline->shaderReflection().descriptorBindings.empty());

    RenderPipelineDesc renderPipelineWithComputeOnlyLayoutDesc = renderPipelineDesc;
    renderPipelineWithComputeOnlyLayoutDesc.layout = computeOnlyLayout.get();
    const auto renderPipelineWithComputeOnlyLayoutReport =
        device->validateRenderPipeline(renderPipelineWithComputeOnlyLayoutDesc);
    assert(!renderPipelineWithComputeOnlyLayoutReport.success);
    assert(renderPipelineWithComputeOnlyLayoutReport.diagnostics.find("descriptor layout")
        != std::pmr::string::npos);

    auto computeOnlyEncoder = device->createCommandEncoder({"ComputeOnlyReflection"}).takeValue();
    auto computeOnlyPass = computeOnlyEncoder->beginComputePass({"ComputeOnlyReflection"});
    computeOnlyPass.value()->setPipeline(*computeOnlyPipeline);
    computeOnlyPass.value()->bindDescriptorTable(1, *materialTable);
    const auto computeOnlyDispatch = computeOnlyPass.value()->dispatch(1, 1, 1);
    assert(computeOnlyDispatch.ok());
    computeOnlyPass.value()->end();
    auto computeOnlyCommands = computeOnlyEncoder->finish();
    assert(computeOnlyCommands.value()->commandCount() == 5u);

    ComputePipelineDesc computePipelineWithUnusedSlotsDesc = computePipelineDesc;
    computePipelineWithUnusedSlotsDesc.layout = layoutWithUnusedDescriptors.get();
    const auto computePipelineWithUnusedSlotsReport =
        device->validateComputePipeline(computePipelineWithUnusedSlotsDesc);
    assert(computePipelineWithUnusedSlotsReport.success);
    assert(computePipelineWithUnusedSlotsReport.descriptorBindingCount == 0u);
    assert(computePipelineWithUnusedSlotsReport.descriptorSetCount == 2u);
    assert(computePipelineWithUnusedSlotsReport.descriptorTableCount == 2u);
    auto computePipelineWithUnusedSlots =
        device->createComputePipeline(computePipelineWithUnusedSlotsDesc).takeValue();
    assert(computePipelineWithUnusedSlots);

    auto unusedComputeSlotEncoder =
        device->createCommandEncoder({"PipelineUnusedComputeDescriptors"}).takeValue();
    auto unusedComputeSlotPass =
        unusedComputeSlotEncoder->beginComputePass({"PipelineUnusedComputeDescriptors"});
    unusedComputeSlotPass.value()->setPipeline(*computePipelineWithUnusedSlots);
    unusedComputeSlotPass.value()->bindDescriptorTable(1, *materialTable);
    const auto dispatchWithOnlyReflectedComputeDescriptors =
        unusedComputeSlotPass.value()->dispatch(1, 1, 1);
    assert(dispatchWithOnlyReflectedComputeDescriptors.ok());
    unusedComputeSlotPass.value()->end();
    auto unusedComputeSlotCommands = unusedComputeSlotEncoder->finish();
    assert(unusedComputeSlotCommands.value()->commandCount() == 5u);

    auto missingComputeDescriptorEncoder =
        device->createCommandEncoder({"MissingComputePipelineDescriptors"}).takeValue();
    auto missingComputeDescriptorPass =
        missingComputeDescriptorEncoder->beginComputePass({"MissingComputePipelineDescriptors"});
    missingComputeDescriptorPass.value()->setPipeline(*computePipeline);
    missingComputeDescriptorPass.value()->bindDescriptorSet(0, *frameSet);
    const auto dispatchWithoutTable = missingComputeDescriptorPass.value()->dispatch(1, 1, 1);
    assert(dispatchWithoutTable.ok());
    missingComputeDescriptorPass.value()->bindDescriptorTable(1, *materialTable);
    const auto dispatchAfterDescriptors = missingComputeDescriptorPass.value()->dispatch(1, 1, 1);
    assert(dispatchAfterDescriptors.ok());
    missingComputeDescriptorPass.value()->end();
    auto missingComputeDescriptorCommands = missingComputeDescriptorEncoder->finish();
    assert(missingComputeDescriptorCommands.value()->commandCount() == 7u);

    auto encoder = device->createCommandEncoder({"PipelineCommandFrame"}).takeValue();
    auto pass = encoder->beginRenderPass({"Backbuffer"});
    pass.value()->setPipeline(*renderPipeline);
    pass.value()->bindDescriptorSet(0, *frameSet);
    pass.value()->bindDescriptorTable(1, *materialTable);
    pass.value()->pushConstants(ShaderStage::Vertex, 0, 128, kPushData);
    assert(pass.value()->bindIndexBuffer(*indices, IndexFormat::Uint16));
    assert(pass.value()->drawIndexed(3, 1, 0, 0, 0));
    pass.value()->end();
    auto commands = encoder->finish();
    assert(commands.value()->commandCount() == 8u);

    auto invalidArena =
        device->createDescriptorArena({"InvalidPipelineDescriptorArena", 4, 8}).takeValue();
    assert(invalidArena);
    DescriptorLayoutDesc mismatchedFrameLayoutForBinding = frameLayout;
    mismatchedFrameLayoutForBinding.bindings[0].type = DescriptorType::StorageBuffer;
    auto wrongFrameSet = invalidArena
                             ->allocateDescriptorSet({
                                 "WrongFrameSet",
                                 mismatchedFrameLayoutForBinding,
                             })
                             .takeValue();
    assert(wrongFrameSet);
    auto wrongMaterialTable =
        invalidArena
            ->allocateDescriptorTable({
                "MaterialTextureTable",
                DescriptorType::StorageBuffer,
                ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute,
                4,
            })
            .takeValue();
    assert(wrongMaterialTable);

    auto bindBeforePipelineEncoder =
        device->createCommandEncoder({"BindBeforePipeline"}).takeValue();
    auto bindBeforePipelinePass = bindBeforePipelineEncoder->beginRenderPass({"Backbuffer"});
    const auto bindSetBeforePipeline =
        bindBeforePipelinePass.value()->bindDescriptorSet(0, *frameSet);
    assert(!bindSetBeforePipeline.ok());
    assert(bindSetBeforePipeline.status().diagnosticIdView().find("pipeline")
        != std::pmr::string::npos);
    assert(bindSetBeforePipeline.recordedCommandCount() == 1u);
    bindBeforePipelinePass.value()->setPipeline(*renderPipeline);
    bindBeforePipelinePass.value()->end();
    assert(bindBeforePipelineEncoder->finish());

    auto invalidBindingEncoder =
        device->createCommandEncoder({"InvalidDescriptorBinding"}).takeValue();
    auto invalidBindingPass = invalidBindingEncoder->beginRenderPass({"Backbuffer"});
    invalidBindingPass.value()->setPipeline(*renderPipeline);
    const auto wrongSetBind = invalidBindingPass.value()->bindDescriptorSet(0, *wrongFrameSet);
    assert(!wrongSetBind.ok());
    assert(
        wrongSetBind.status().diagnosticIdView().find("descriptor set") != std::pmr::string::npos);
    assert(wrongSetBind.recordedCommandCount() == 2u);
    const auto missingSetBind = invalidBindingPass.value()->bindDescriptorSet(7, *frameSet);
    assert(!missingSetBind.ok());
    assert(missingSetBind.status().diagnosticIdView().find("descriptor set slot")
        != std::pmr::string::npos);
    const auto wrongTableBind =
        invalidBindingPass.value()->bindDescriptorTable(1, *wrongMaterialTable);
    assert(!wrongTableBind.ok());
    assert(wrongTableBind.status().diagnosticIdView().find("descriptor table")
        != std::pmr::string::npos);
    invalidBindingPass.value()->end();
    assert(invalidBindingEncoder->finish());

    auto wrongNamedTableArena = device
                                    ->createDescriptorArena({
                                        "WrongNamedTableDescriptorArena",
                                        1,
                                        4,
                                    })
                                    .takeValue();
    assert(wrongNamedTableArena);
    auto wrongNamedMaterialTable =
        wrongNamedTableArena
            ->allocateDescriptorTable({
                "WrongNamedMaterialTextureTable",
                DescriptorType::SampledTexture,
                ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute,
                4,
            })
            .takeValue();
    assert(wrongNamedMaterialTable);
    auto wrongNamedTableEncoder =
        device->createCommandEncoder({"WrongNamedDescriptorTable"}).takeValue();
    auto wrongNamedTablePass = wrongNamedTableEncoder->beginRenderPass({"Backbuffer"});
    wrongNamedTablePass.value()->setPipeline(*renderPipeline);
    const auto wrongNamedTableBind =
        wrongNamedTablePass.value()->bindDescriptorTable(1, *wrongNamedMaterialTable);
    assert(!wrongNamedTableBind.ok());
    assert(wrongNamedTableBind.status().diagnosticIdView().find("descriptor table name")
        != std::pmr::string::npos);
    assert(wrongNamedTableBind.recordedCommandCount() == 2u);
    wrongNamedTablePass.value()->end();
    assert(wrongNamedTableEncoder->finish());

    auto staleArena =
        device->createDescriptorArena({"StalePipelineDescriptorArena", 2, 5}).takeValue();
    assert(staleArena);
    auto staleFrameSet = staleArena
                             ->allocateDescriptorSet({
                                 "StaleFrameSet",
                                 frameLayout,
                             })
                             .takeValue();
    assert(staleFrameSet);
    auto staleMaterialTable =
        staleArena
            ->allocateDescriptorTable({
                "MaterialTextureTable",
                DescriptorType::SampledTexture,
                ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute,
                4,
            })
            .takeValue();
    assert(staleMaterialTable);
    assert(staleFrameSet
            ->write({
                0,
                DescriptorType::UniformBuffer,
                frameBuffer->id(),
                DescriptorResourceKind::Buffer,
            })
            .success);
    assert(staleMaterialTable
            ->write({
                0,
                DescriptorType::SampledTexture,
                materialTextureView->id(),
                DescriptorResourceKind::TextureView,
            })
            .success);
    staleArena->reset();

    auto staleSetBindEncoder = device->createCommandEncoder({"StaleDescriptorSetBind"}).takeValue();
    auto staleSetBindPass = staleSetBindEncoder->beginRenderPass({"Backbuffer"});
    staleSetBindPass.value()->setPipeline(*renderPipeline);
    const auto staleSetBind = staleSetBindPass.value()->bindDescriptorSet(0, *staleFrameSet);
    assert(!staleSetBind.ok());
    assert(staleSetBind.status().diagnosticIdView().find("reset") != std::pmr::string::npos);
    assert(staleSetBind.recordedCommandCount() == 2u);
    staleSetBindPass.value()->end();
    assert(staleSetBindEncoder->finish());

    auto staleTableBindEncoder =
        device->createCommandEncoder({"StaleDescriptorTableBind"}).takeValue();
    auto staleTableBindPass = staleTableBindEncoder->beginRenderPass({"Backbuffer"});
    staleTableBindPass.value()->setPipeline(*renderPipeline);
    const auto staleTableBind =
        staleTableBindPass.value()->bindDescriptorTable(1, *staleMaterialTable);
    assert(!staleTableBind.ok());
    assert(staleTableBind.status().diagnosticIdView().find("reset") != std::pmr::string::npos);
    assert(staleTableBind.recordedCommandCount() == 2u);
    staleTableBindPass.value()->end();
    assert(staleTableBindEncoder->finish());

    auto danglingSetArena = device
                                ->createDescriptorArena({
                                    "DanglingSetResourceDescriptorArena",
                                    2,
                                    5,
                                })
                                .takeValue();
    assert(danglingSetArena);
    auto danglingFrameSet = danglingSetArena
                                ->allocateDescriptorSet({
                                    "DanglingFrameSet",
                                    frameLayout,
                                })
                                .takeValue();
    assert(danglingFrameSet);
    auto danglingMaterialTable =
        danglingSetArena
            ->allocateDescriptorTable({
                "MaterialTextureTable",
                DescriptorType::SampledTexture,
                ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute,
                4,
            })
            .takeValue();
    assert(danglingMaterialTable);
    auto destroyedFrameBuffer = device
                                    ->createBuffer({
                                        "DestroyedFrameConstants",
                                        256,
                                        ResourceUsage::UniformBuffer | ResourceUsage::CopyDst,
                                        MemoryUsage::CpuToGpu,
                                        ResourceState::Undefined,
                                    })
                                    .takeValue();
    assert(destroyedFrameBuffer);
    assert(danglingFrameSet
            ->write({
                0,
                DescriptorType::UniformBuffer,
                destroyedFrameBuffer->id(),
                DescriptorResourceKind::Buffer,
            })
            .success);
    assert(danglingMaterialTable
            ->write({
                0,
                DescriptorType::SampledTexture,
                materialTextureView->id(),
                DescriptorResourceKind::TextureView,
            })
            .success);
    auto danglingSetEncoder =
        device->createCommandEncoder({"DanglingDescriptorSetResource"}).takeValue();
    auto danglingSetPass = danglingSetEncoder->beginRenderPass({"Backbuffer"});
    danglingSetPass.value()->setPipeline(*renderPipeline);
    assert(danglingSetPass.value()->bindDescriptorSet(0, *danglingFrameSet).ok());
    assert(danglingSetPass.value()->bindDescriptorTable(1, *danglingMaterialTable).ok());
    destroyedFrameBuffer.reset();
    const auto staleSetRebind = danglingSetPass.value()->bindDescriptorSet(0, *danglingFrameSet);
    assert(!staleSetRebind.ok());
    assert(staleSetRebind.status().diagnosticIdView().find("RHI-DESCRIPTOR-RESOURCE-NOT-LIVE")
        != std::pmr::string::npos);
    assert(staleSetRebind.recordedCommandCount() == 4u);
    const auto drawWithDestroyedSetResource = danglingSetPass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(!drawWithDestroyedSetResource.ok());
    assert(drawWithDestroyedSetResource.status().diagnosticIdView().find("resource")
        != std::pmr::string::npos);
    assert(drawWithDestroyedSetResource.recordedCommandCount() == 4u);
    danglingSetPass.value()->end();
    assert(danglingSetEncoder->finish());

    auto danglingTableArena = device
                                  ->createDescriptorArena({
                                      "DanglingTableResourceDescriptorArena",
                                      2,
                                      5,
                                  })
                                  .takeValue();
    assert(danglingTableArena);
    auto liveFrameSet = danglingTableArena
                            ->allocateDescriptorSet({
                                "LiveFrameSetForDanglingTable",
                                frameLayout,
                            })
                            .takeValue();
    assert(liveFrameSet);
    auto danglingParentTable =
        danglingTableArena
            ->allocateDescriptorTable({
                "MaterialTextureTable",
                DescriptorType::SampledTexture,
                ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute,
                4,
            })
            .takeValue();
    assert(danglingParentTable);
    auto destroyedMaterialTexture = device
                                        ->createTexture({
                                            "DestroyedMaterialTexture",
                                            {32, 32, 1},
                                            TextureFormat::Bgra8Unorm,
                                            TextureUsage::Sampled | TextureUsage::CopyDst,
                                            MemoryUsage::GpuOnly,
                                            ResourceState::Undefined,
                                        })
                                        .takeValue();
    assert(destroyedMaterialTexture);
    auto danglingMaterialView = device
                                    ->createTextureView(*destroyedMaterialTexture,
                                        {"DanglingMaterialView", TextureFormat::Bgra8Unorm})
                                    .takeValue();
    assert(danglingMaterialView);
    assert(liveFrameSet
            ->write({
                0,
                DescriptorType::UniformBuffer,
                frameBuffer->id(),
                DescriptorResourceKind::Buffer,
            })
            .success);
    assert(danglingParentTable
            ->write({
                0,
                DescriptorType::SampledTexture,
                danglingMaterialView->id(),
                DescriptorResourceKind::TextureView,
            })
            .success);
    auto danglingTableEncoder =
        device->createCommandEncoder({"DanglingDescriptorTableResource"}).takeValue();
    auto danglingTablePass = danglingTableEncoder->beginRenderPass({"Backbuffer"});
    danglingTablePass.value()->setPipeline(*renderPipeline);
    assert(danglingTablePass.value()->bindDescriptorSet(0, *liveFrameSet).ok());
    assert(danglingTablePass.value()->bindDescriptorTable(1, *danglingParentTable).ok());
    destroyedMaterialTexture.reset();
    const auto staleTableRebind =
        danglingTablePass.value()->bindDescriptorTable(1, *danglingParentTable);
    assert(!staleTableRebind.ok());
    assert(staleTableRebind.status().diagnosticIdView().find("parent texture")
        != std::pmr::string::npos);
    assert(staleTableRebind.recordedCommandCount() == 4u);
    const auto drawWithDestroyedTableParent = danglingTablePass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(!drawWithDestroyedTableParent.ok());
    assert(drawWithDestroyedTableParent.status().diagnosticIdView().find("parent texture")
        != std::pmr::string::npos);
    assert(drawWithDestroyedTableParent.recordedCommandCount() == 4u);
    danglingTablePass.value()->end();
    assert(danglingTableEncoder->finish());

    auto staleComputeEncoder =
        device->createCommandEncoder({"StaleComputeDescriptors"}).takeValue();
    auto staleComputePass = staleComputeEncoder->beginComputePass({"StaleComputeDescriptors"});
    assert(staleComputePass && staleComputePass.value()->setPipeline(*computePipeline).ok());
    const auto staleComputeSet = staleComputePass.value()->bindDescriptorSet(0u, *danglingFrameSet);
    assert(!staleComputeSet.ok() && staleComputeSet.recordedCommandCount() == 2u);
    assert(staleComputeSet.status().diagnosticIdView().find("RHI-DESCRIPTOR-RESOURCE-NOT-LIVE")
        != std::pmr::string::npos);
    const auto staleComputeTable =
        staleComputePass.value()->bindDescriptorTable(1u, *danglingParentTable);
    assert(!staleComputeTable.ok() && staleComputeTable.recordedCommandCount() == 2u);
    assert(staleComputeTable.status().diagnosticIdView().find("parent texture")
        != std::pmr::string::npos);
    assert(staleComputePass.value()->bindDescriptorSet(0u, *frameSet).ok());
    assert(staleComputePass.value()->end().ok());
    assert(staleComputeEncoder->finish());

    auto objectArena =
        device->createDescriptorArena({"DescriptorObjectLifetime", 2u, 5u}).takeValue();
    auto objectSet = objectArena->allocateDescriptorSet({"ObjectSet", frameLayout}).takeValue();
    auto objectTable = objectArena
                           ->allocateDescriptorTable({"MaterialTextureTable",
                               DescriptorType::SampledTexture,
                               ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute,
                               4u})
                           .takeValue();
    assert(objectSet && objectTable);
    assert(objectSet
            ->write({0u,
                DescriptorType::UniformBuffer,
                frameBuffer->id(),
                DescriptorResourceKind::Buffer})
            .success);
    assert(objectTable
            ->write({0u,
                DescriptorType::SampledTexture,
                materialTextureView->id(),
                DescriptorResourceKind::TextureView})
            .success);
    auto objectEncoder = device->createCommandEncoder({"DestroyedSetBeforeDraw"}).takeValue();
    auto objectPass = objectEncoder->beginRenderPass({"Backbuffer"});
    assert(objectPass && objectPass.value()->setPipeline(*renderPipeline).ok());
    assert(objectPass.value()->bindDescriptorSet(0u, *objectSet).ok());
    assert(objectPass.value()->bindDescriptorTable(1u, *objectTable).ok());
    objectSet.reset();
    const auto objectDraw = objectPass.value()->drawIndexed(3u, 1u, 0u, 0, 0u);
    assert(!objectDraw.ok() && objectDraw.recordedCommandCount() == 4u);
    assert(objectDraw.status().diagnosticIdView().find("RHI-DESCRIPTOR-OBJECT-NOT-LIVE") == 0u);
    auto indirectArguments = device
                                 ->createBuffer({"DescriptorLifetimeIndirect",
                                     32u,
                                     ResourceUsage::IndirectBuffer,
                                     MemoryUsage::CpuToGpu,
                                     ResourceState::ShaderRead})
                                 .takeValue();
    assert(indirectArguments);
    const auto objectIndirect =
        objectPass.value()->drawIndexedIndirect(*indirectArguments, 0u, 1u, 20u);
    assert(!objectIndirect.ok() && objectIndirect.recordedCommandCount() == 4u);
    assert(objectIndirect.status().diagnosticIdView().find("RHI-DESCRIPTOR-OBJECT-NOT-LIVE") == 0u);
    const auto objectCounted = objectPass.value()->drawIndexedIndirectCount(
        *indirectArguments, 0u, *indirectArguments, 24u, 1u, 20u);
    assert(!objectCounted.ok() && objectCounted.recordedCommandCount() == 4u);
    assert(objectCounted.status().diagnosticIdView().find("RHI-DESCRIPTOR-OBJECT-NOT-LIVE") == 0u);
    assert(objectPass.value()->end().ok() && objectEncoder->finish());
    auto objectComputeEncoder =
        device->createCommandEncoder({"DestroyedTableBeforeDispatch"}).takeValue();
    auto objectCompute = objectComputeEncoder->beginComputePass({"DestroyedTableBeforeDispatch"});
    assert(objectCompute && objectCompute.value()->setPipeline(*computePipeline).ok());
    assert(objectCompute.value()->bindDescriptorTable(1u, *objectTable).ok());
    objectTable.reset();
    const auto objectDispatch = objectCompute.value()->dispatch(1u, 1u, 1u);
    assert(!objectDispatch.ok() && objectDispatch.recordedCommandCount() == 3u);
    assert(objectDispatch.status().diagnosticIdView().find("RHI-DESCRIPTOR-OBJECT-NOT-LIVE") == 0u);
    const auto objectIndirectDispatch =
        objectCompute.value()->dispatchIndirect(*indirectArguments, 0u);
    assert(!objectIndirectDispatch.ok() && objectIndirectDispatch.recordedCommandCount() == 3u);
    assert(objectIndirectDispatch.status().diagnosticIdView().find("RHI-DESCRIPTOR-OBJECT-NOT-LIVE")
        == 0u);
    assert(objectCompute.value()->end().ok() && objectComputeEncoder->finish());

    auto revisionEncoder = device->createCommandEncoder({"ChangedTableBeforeDispatch"}).takeValue();
    auto revisionPass = revisionEncoder->beginComputePass({"ChangedTableBeforeDispatch"});
    assert(revisionPass && revisionPass.value()->setPipeline(*computePipeline).ok());
    assert(revisionPass.value()->bindDescriptorSet(0u, *frameSet).ok());
    const auto tableBound = revisionPass.value()->bindDescriptorTable(1u, *materialTable);
    assert(tableBound.ok());
    assert(materialTable
            ->write({0u,
                DescriptorType::SampledTexture,
                materialTextureView->id(),
                DescriptorResourceKind::TextureView})
            .success);
    const auto changedDispatch = revisionPass.value()->dispatch(1u, 1u, 1u);
    const auto changedIndirect = revisionPass.value()->dispatchIndirect(*indirectArguments, 0u);
    for (const auto* failure : {&changedDispatch, &changedIndirect}) {
        assert(
            !failure->ok() && failure->recordedCommandCount() == tableBound.recordedCommandCount());
        assert(failure->status().diagnosticIdView().find("RHI-DESCRIPTOR-CONTENT-CHANGED") == 0u);
    }
    assert(revisionPass.value()->bindDescriptorTable(1u, *materialTable).ok());
    assert(revisionPass.value()->dispatch(1u, 1u, 1u).ok());
    const auto beforeUnproven = revisionEncoder->recordedCommandCount();
    const auto unprovenDispatch = revisionPass.value()->dispatchIndirect(*indirectArguments, 0u);
    assert(!unprovenDispatch
        && unprovenDispatch.status().diagnosticIdView()
            == "RHI-INDIRECT-DISPATCH-CONTENT-UNPROVEN");
    assert(revisionEncoder->recordedCommandCount() == beforeUnproven);
    assert(revisionPass.value()->end().ok() && revisionEncoder->finish());

    auto computeEncoder = device->createCommandEncoder({"PipelineComputeFrame"}).takeValue();
    auto computePass = computeEncoder->beginComputePass({"PipelineComputePass"});
    computePass.value()->setPipeline(*computePipeline);
    computePass.value()->bindDescriptorSet(0, *frameSet);
    computePass.value()->bindDescriptorTable(1, *materialTable);
    computePass.value()->dispatch(1, 1, 1);
    computePass.value()->end();
    auto computeCommands = computeEncoder->finish();
    assert(computeCommands.value()->commandCount() == 6u);

    auto invalidComputeBindingEncoder =
        device->createCommandEncoder({"InvalidComputeDescriptorBinding"}).takeValue();
    auto invalidComputeBindingPass =
        invalidComputeBindingEncoder->beginComputePass({"InvalidComputeDescriptorBindingPass"});
    invalidComputeBindingPass.value()->setPipeline(*computePipeline);
    const auto wrongComputeTableBind =
        invalidComputeBindingPass.value()->bindDescriptorTable(1, *wrongMaterialTable);
    assert(!wrongComputeTableBind.ok());
    assert(wrongComputeTableBind.status().diagnosticIdView().find("descriptor table")
        != std::pmr::string::npos);
    invalidComputeBindingPass.value()->end();
    assert(invalidComputeBindingEncoder->finish());

    RenderPipelineDesc invalidShaderDesc = renderPipelineDesc;
    invalidShaderDesc.vertexShader = {"legacy.spv", "vsMain", ShaderStage::Vertex};
    const auto invalidShaderReport = device->validateRenderPipeline(invalidShaderDesc);
    assert(!invalidShaderReport.success);
    assert(invalidShaderReport.diagnostics.find("Slang") != std::pmr::string::npos);
    auto invalidPipeline = device->createRenderPipeline(invalidShaderDesc);
    assert(!invalidPipeline);

    RenderPipelineDesc missingMslPipelineDesc = renderPipelineDesc;
    missingMslPipelineDesc.shaderPackage = &missingMslArtifact;
    const auto missingMslReport = device->validateRenderPipeline(missingMslPipelineDesc);
    assert(!missingMslReport.success);
    // Prepared packages reject a changed role before backend MSL admission.
    assert(missingMslReport.diagnostics == "RHI-GENERATED-PACKAGE-ROLE-BINDING");

    auto oversizedShaderPackage = shaderPackage;
    oversizedShaderPackage.reflection.pushConstantByteCount = 4096;
    RenderPipelineDesc oversizedShaderPipelineDesc = renderPipelineDesc;
    oversizedShaderPipelineDesc.shaderPackage = &oversizedShaderPackage;
    const auto oversizedShaderReport = device->validateRenderPipeline(oversizedShaderPipelineDesc);
    assert(!oversizedShaderReport.success);
    assert(oversizedShaderReport.diagnostics == "RHI-GENERATED-PACKAGE-REFLECTION-MISMATCH");

    DescriptorLayoutDesc mismatchedFrameLayout = frameLayout;
    mismatchedFrameLayout.bindings[0].type = DescriptorType::StorageBuffer;
    PipelineLayoutDesc mismatchedDescriptorLayoutDesc = layoutDesc;
    mismatchedDescriptorLayoutDesc.descriptorLayouts.clear();
    mismatchedDescriptorLayoutDesc.descriptorLayouts.push_back(mismatchedFrameLayout);
    auto mismatchedDescriptorPipelineLayout =
        device->createPipelineLayout(mismatchedDescriptorLayoutDesc).takeValue();
    assert(mismatchedDescriptorPipelineLayout);
    RenderPipelineDesc mismatchedDescriptorPipelineDesc = renderPipelineDesc;
    mismatchedDescriptorPipelineDesc.layout = mismatchedDescriptorPipelineLayout.get();
    const auto mismatchedDescriptorReport =
        device->validateRenderPipeline(mismatchedDescriptorPipelineDesc);
    assert(!mismatchedDescriptorReport.success);
    assert(
        mismatchedDescriptorReport.diagnostics.find("descriptor layout") != std::pmr::string::npos);

    auto tableIndexOutOfRangePackage = shaderPackage;
    tableIndexOutOfRangePackage.reflection.descriptorBindings[1].binding = 4;
    RenderPipelineDesc tableIndexOutOfRangePipelineDesc = renderPipelineDesc;
    tableIndexOutOfRangePipelineDesc.shaderPackage = &tableIndexOutOfRangePackage;
    const auto tableIndexOutOfRangeReport =
        device->validateRenderPipeline(tableIndexOutOfRangePipelineDesc);
    assert(!tableIndexOutOfRangeReport.success);
    assert(tableIndexOutOfRangeReport.diagnostics.find("descriptor") != std::pmr::string::npos);

    PipelineLayoutDesc oversizedPushConstant = layoutDesc;
    oversizedPushConstant.pushConstantRanges[0].sizeBytes = 4096;
    assert(!device->createPipelineLayout(oversizedPushConstant));

    // --- Instanced vertex input (VertexInputRate::Instance) ----------------
    // A pipeline with an Instance-rate vertex buffer must validate successfully
    // and mark vertexInputStateValidated. This is the L2 contract for hardware
    // instancing: an Instance-rate buffer advances once per draw instance.
    {
        RenderPipelineDesc instancedPipelineDesc = renderPipelineDesc;
        VertexBufferLayoutDesc perVertexLayout;
        perVertexLayout.slot = 0;
        perVertexLayout.strideBytes = sizeof(float) * 7;
        perVertexLayout.inputRate = VertexInputRate::Vertex;
        perVertexLayout.attributes.push_back({0, 0, VertexFormat::Float32x3});
        perVertexLayout.attributes.push_back({1, sizeof(float) * 3, VertexFormat::Float32x4});
        VertexBufferLayoutDesc perInstanceLayout;
        perInstanceLayout.slot = 1;
        perInstanceLayout.strideBytes = sizeof(float) * 17;
        perInstanceLayout.inputRate = VertexInputRate::Instance;
        perInstanceLayout.attributes.push_back({2, 0, VertexFormat::Float32x4});
        perInstanceLayout.attributes.push_back({3, sizeof(float) * 16, VertexFormat::Float32x1});
        instancedPipelineDesc.vertexBuffers.push_back(perVertexLayout);
        instancedPipelineDesc.vertexBuffers.push_back(perInstanceLayout);
        const auto instancedReport = device->validateRenderPipeline(instancedPipelineDesc);
        assert(instancedReport.success);
        const auto stateValidation = validateRenderPipelineState(instancedPipelineDesc);
        assert(stateValidation.success);
        assert(stateValidation.vertexInputStateValidated);
        auto instancedPipeline = device->createRenderPipeline(instancedPipelineDesc).takeValue();
        assert(instancedPipeline);
        const auto& instancedMetadata = instancedPipeline->validationReport();
        assert(instancedMetadata.success);
    }

    // A pipeline with an out-of-range inputRate must fail validation with an
    // unsupported-state diagnostic (deterministic failure, no silent fallback).
    {
        RenderPipelineDesc badRatePipelineDesc = renderPipelineDesc;
        VertexBufferLayoutDesc badRateLayout;
        badRateLayout.slot = 0;
        badRateLayout.strideBytes = sizeof(float) * 3;
        badRateLayout.inputRate = static_cast<VertexInputRate>(999);
        badRateLayout.attributes.push_back({0, 0, VertexFormat::Float32x3});
        badRatePipelineDesc.vertexBuffers.push_back(badRateLayout);
        const auto badStateValidation = validateRenderPipelineState(badRatePipelineDesc);
        assert(!badStateValidation.success);
        assert(badStateValidation.unsupportedStateDiagnosed);
        assert(badStateValidation.diagnostics.find("input rate") != std::pmr::string::npos);
        const auto badReport = device->validateRenderPipeline(badRatePipelineDesc);
        assert(!badReport.success);
    }

    return 0;
}
