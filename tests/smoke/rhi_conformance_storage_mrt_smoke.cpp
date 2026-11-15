#include "../fixtures/capability_override_device.h"
#include "../fixtures/conformance_storage_mrt_native_negatives.h"
#include "../fixtures/generated_shader_package_fixture.h"
#include "../fixtures/renderdoc_capture.h"
#include "core/diagnostics/diagnostic_error.h"
#include "core/io/file_io.h"
#include "platform/render_system.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "shader/graphics_shader_module_artifact.h"
#include "shader/single_entry_shader_artifact.h"
#include "tests/fixtures/conformance_graph_recorder.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>

int main(int argc, char** argv)
{
    using namespace arp;
    using Recorder = ::arp::tests::ConformanceStorageMrtRecorder;
    assert(argc == 5);
    const bool validator = std::strcmp(argv[1], "--null") == 0;
    const bool negative = std::strcmp(argv[1], "--vulkan-negative") == 0;
    assert(validator || negative || std::strcmp(argv[1], "--vulkan") == 0);
    constexpr rhi::ConformanceWorkloadBudget budget{16384, 4096, 3};
    const auto source = core::readTextFile(argv[2], budget.maxYamlBytes);
    assert(source.success);
    const char* id = nullptr;
    const auto workload = rhi::ConformanceStorageMrtWorkload::parse(source.text, budget, id);
    assert(workload && !id);
    core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
    const shader::GraphicsShaderModuleLoadBudget load{
        4 * 1024 * 1024, 32 * 1024 * 1024, 32 * 1024 * 1024, 32, 32, 4096, 32};
    auto artifactQuota = core::makeShared<core::CpuMemoryQuota>(load.maxCpuMetadataBytes);
    const auto artifact =
        shader::GraphicsShaderModuleArtifact::load(argv[3], load, artifactQuota, diagnostic);
    if (!artifact) {
        std::fprintf(stderr, "%s\n", diagnostic.c_str());
        return 1;
    }
    rhi::ShaderPackageDesc package;
    core::requireSuccessfulResult(rhi::populateGraphicsModuleShaderInterface(*artifact, package),
        "CONFORMANCE-SHADER-INTERFACE");
    const auto artifactDirectory = std::filesystem::path(argv[3]).parent_path();
    for (auto* path : {&package.slangModulePath,
             &package.artifacts.spirvPath,
             &package.artifacts.mslPath,
             &package.artifacts.wgslPath,
             &package.artifacts.reflectionPath})
        *path = (artifactDirectory / path->c_str()).generic_string().c_str();
    for (auto& entry : package.entrypoints)
        entry.modulePath = package.slangModulePath;
    const auto publication = std::filesystem::path(package.slangModulePath.c_str())
                                 .replace_extension(".artifact-set.yaml")
                                 .generic_string();
    rhi::test::GeneratedShaderPackageFixture::prepare(package, publication.c_str());
    const shader::SingleEntryShaderLoadBudget computeBudget{
        4 * 1024 * 1024, 32 * 1024 * 1024, 32 * 1024 * 1024, 32};
    auto computeQuota = core::makeShared<core::CpuMemoryQuota>(computeBudget.maxCpuMetadataBytes);
    const auto computeArtifact =
        shader::SingleEntryShaderArtifact::load(argv[4], computeBudget, computeQuota, diagnostic);
    if (!computeArtifact) {
        std::fprintf(stderr, "%s\n", diagnostic.c_str());
        return 1;
    }
    rhi::ShaderPackageDesc computePackage;
    core::requireSuccessfulResult(
        rhi::populateSingleEntryShaderInterface(*computeArtifact, computePackage),
        "CONFORMANCE-COMPUTE-INTERFACE");
    const auto computeDirectory = std::filesystem::path(argv[4]).parent_path();
    for (auto* path : {&computePackage.slangModulePath,
             &computePackage.artifacts.spirvPath,
             &computePackage.artifacts.mslPath,
             &computePackage.artifacts.wgslPath,
             &computePackage.artifacts.reflectionPath})
        *path = (computeDirectory / path->c_str()).generic_string().c_str();
    for (auto& entry : computePackage.entrypoints)
        entry.modulePath = computePackage.slangModulePath;
    const auto computePublication = std::filesystem::path(computePackage.slangModulePath.c_str())
                                        .replace_extension(".artifact-set.yaml")
                                        .generic_string();
    rhi::test::GeneratedShaderPackageFixture::prepare(computePackage, computePublication.c_str());
    auto definition = Recorder::layoutDefinition(package);
    if (!definition.pushConstantRanges.empty())
        definition.pushConstantRanges[0].stages =
            *rhi::parseShaderReflectionPushConstantStages(package.reflection.pushConstantStages);
    platform::WindowSystem windows;
    platform::PlatformWindow window;
    platform::RenderSystem system;
    core::UniquePtr<rhi::GpuDevice> nullDevice;
    if (validator)
        nullDevice = rhi::createNullDevice();
    else {
        if (!windows.initialize().success)
            return 77;
        const auto first = workload->frames()[0].extent;
        window = windows.createWindow({"ConformanceStorageMrtWorkload/1",
            int(first.width),
            int(first.height),
            true,
            true,
            true,
            false});
        if (!window.valid())
            return 77;
        system =
            platform::createDefaultRenderSystem(windows, window, "ConformanceStorageMrtWorkload/1");
        if (!system.valid() || system.backend() != rhi::Backend::Vulkan)
            return 77;
    }
    auto& device = validator ? *nullDevice : *system.gpuDevice();
    if (const auto* unavailable = workload->executionDiagnostic(device.capabilities())) {
        std::fprintf(stderr, "%s\n", unavailable);
        return 1;
    }
    auto layout = device.createPipelineLayout(definition).takeValue();
    assert(layout);
    const auto state = Recorder::pipelineDefinition(
        *layout, package, validator ? rhi::TextureFormat::Rgba8Unorm : system.colorFormat());
    const auto validation = device.validateRenderPipeline(state);
    if (!validation.success) {
        std::fprintf(stderr, "%s\n", validation.diagnostics.c_str());
        return 1;
    }
    if (negative) {
        auto computeLayout =
            device.createPipelineLayout(Recorder::layoutDefinition(computePackage)).takeValue();
        const auto computeState = Recorder::computeDefinition(*computeLayout, computePackage);
        tests::ConformanceStorageMrtNativeNegatives::verify(
            device, *system.swapchain(), *workload, state, computeState);
        std::puts("storageMrtProductionNegatives: true");
        return 0;
    }
    auto pipeline = core::shareUnique(device.createRenderPipeline(state).takeValue());
    assert(pipeline);
    assert(pipeline->shaderReflection().sourceSha256 == package.reflection.sourceSha256);
    assert(pipeline->shaderReflection().reflectionContractVersion
        == package.reflection.reflectionContractVersion);
    const auto computeDefinition = Recorder::layoutDefinition(computePackage);
    auto computeLayout = device.createPipelineLayout(computeDefinition).takeValue();
    assert(computeLayout && computePackage.entrypoints.size() == 1);
    const auto computeState = Recorder::computeDefinition(*computeLayout, computePackage);
    auto compute = core::shareUnique(device.createComputePipeline(computeState).takeValue());
    assert(compute);
    ::arp::tests::ConformanceRecorderDesc config{1, budget.maxFrames, true, 1024 * 1024};
    config.quota = core::makeShared<core::CpuMemoryQuota>(config.maxCpuMetadataBytes);
    auto invalid = config;
    invalid.prototypeOptIn = false;
    assert(!Recorder::prepare(device, pipeline, compute, *workload, invalid, diagnostic));
    invalid = config;
    invalid.maxPreparedFrames = 2;
    assert(!Recorder::prepare(device, pipeline, compute, *workload, invalid, diagnostic));
    invalid = config;
    invalid.maxCpuMetadataBytes = 1;
    invalid.quota = core::makeShared<core::CpuMemoryQuota>(1);
    assert(!Recorder::prepare(device, pipeline, compute, *workload, invalid, diagnostic));
    auto changedSource = source.text;
    const auto hashOffset =
        changedSource.find("shaderSourceSha256: ") + std::strlen("shaderSourceSha256: ");
    changedSource[hashOffset] = changedSource[hashOffset] == '0' ? '1' : '0';
    const auto changed = rhi::ConformanceStorageMrtWorkload::parse(changedSource, budget, id);
    assert(changed && !Recorder::prepare(device, pipeline, compute, *changed, config, diagnostic));
    assert(diagnostic == "RHI-CONFORMANCE-STORAGE-MRT-SHADER-IDENTITY");
    auto aliasSource = source.text;
    const auto aliasOffset = aliasSource.find("requireTransientAliasing: false");
    aliasSource.replace(aliasOffset,
        std::strlen("requireTransientAliasing: false"),
        "requireTransientAliasing: true");
    const auto alias = rhi::ConformanceStorageMrtWorkload::parse(aliasSource, budget, id);
    assert(alias && !Recorder::prepare(device, pipeline, compute, *alias, config, diagnostic));
    assert(diagnostic == "RHI-CONFORMANCE-STORAGE-MRT-ALIAS-CAPABILITY");
    assert(config.quota->liveBytes() == 0);
    if (validator) {
        tests::CapabilityOverrideDevice proxy(device, nullptr);
        proxy.observeDescriptorWrites();
        const auto prepareCandidate = [&] {
            auto candidateConfig = config;
            candidateConfig.quota =
                core::makeShared<core::CpuMemoryQuota>(config.maxCpuMetadataBytes);
            return Recorder::prepare(
                proxy, pipeline, compute, *workload, candidateConfig, diagnostic);
        };
        const auto checkRefusal = [&](const char* expected) {
            const auto before = device.memoryStats();
            const auto submits = device.queue().submitCount();
            assert(!prepareCandidate() && diagnostic == expected);
            assert(device.memoryStats().allocatedBytes == before.allocatedBytes
                && device.memoryStats().liveResourceCount == before.liveResourceCount);
            assert(device.queue().submitCount() == submits);
        };
        for (const auto* label : {"Conformance.StorageInput",
                 "Conformance.MrtColor1",
                 "Conformance.StorageOutput",
                 "Conformance.StorageMrtDescriptors"}) {
            proxy.failObjectCreation(label);
            checkRefusal("TEST-OBJECT-CREATE-FAILED");
            assert(proxy.objectCreationsAfterFailure() == 0u);
            proxy.failObjectCreation({});
            assert(prepareCandidate() && diagnostic.empty());
        }
        for (std::uint32_t attempt : {0u, 1u}) {
            proxy.failTextureViewCreation(attempt);
            checkRefusal("TEST-TEXTURE-VIEW-CREATE-FAILED");
            assert(proxy.textureViewCreateAttempts() == attempt + 1u);
            proxy.failTextureViewCreation();
            assert(prepareCandidate() && diagnostic.empty());
            proxy.failDescriptorSetAllocation(attempt);
            checkRefusal("TEST-DESCRIPTOR-SET-ALLOCATION-FAILED");
            assert(proxy.descriptorSetAllocationAttempts() == attempt + 1u);
            proxy.failDescriptorSetAllocation();
            assert(prepareCandidate() && diagnostic.empty());
        }
        for (std::uint32_t binding : {0u, 1u}) {
            proxy.failDescriptorWrites(binding);
            checkRefusal("TEST-DESCRIPTOR-WRITE-FAILED");
            assert(proxy.descriptorWriteMask() == (std::uint64_t{1u} << binding) - 1u);
            proxy.failDescriptorWrites();
            assert(prepareCandidate() && diagnostic.empty());
            assert(proxy.descriptorWriteMask() == 3u);
        }
        auto prepared = prepareCandidate();
        assert(prepared && diagnostic.empty());
        auto targetTexture = core::shareUnique(device
                .createTexture({"StorageMrt.FaultTarget",
                    {workload->frames()[0].extent.width, workload->frames()[0].extent.height, 1u},
                    rhi::TextureFormat::Rgba8Unorm,
                    rhi::TextureUsage::RenderAttachment,
                    rhi::MemoryUsage::GpuOnly,
                    rhi::ResourceState::Undefined})
                .takeValue());
        const auto submits = device.queue().submitCount();
        using Point = tests::CommandRecordFailure::Point;
        for (const auto point :
            {Point::Begin, Point::Pipeline, Point::Descriptor, Point::Dispatch, Point::End}) {
            proxy.failComputeRecording("Conformance.StorageFill", point);
            render_graph::FrameGraph graph(proxy);
            const auto target = graph.importTextureRef(targetTexture);
            prepared->record(0, graph, target);
            graph.compile();
            bool refused = false;
            try {
                graph.execute();
            } catch (const core::DiagnosticError& error) {
                refused = std::strcmp(error.what(), "TEST-COMPUTE-RECORD-FIRST-FAILURE") == 0;
            }
            assert(refused && proxy.computeRecordingFailureStats().failed
                && proxy.computeRecordingFailureStats().targetMatched);
            const auto expected = point == Point::Begin ? 1u
                : point == Point::Pipeline              ? 2u
                : point == Point::Descriptor            ? 3u
                : point == Point::Dispatch              ? 4u
                                                        : 5u;
            assert(proxy.computeRecordingFailureStats().attempts == expected);
            assert(device.queue().submitCount() == submits);
        }
        proxy.clearComputeRecordingFailure();
        render_graph::FrameGraph retry(proxy);
        const auto target = retry.importTextureRef(targetTexture);
        prepared->record(0, retry, target);
        retry.compile();
        retry.execute();
        assert(device.queue().submitCount() == submits + 1u);
    }
    auto recorder = Recorder::prepare(device, pipeline, compute, *workload, config, diagnostic);
    if (!recorder) {
        std::fprintf(stderr, "%s\n", diagnostic.c_str());
        return 1;
    }
    tests::RenderDocCaptureScope capture;
    for (std::size_t i = 0; i < workload->frames().size(); ++i) {
        const auto& frame = workload->frames()[i];
        core::UniquePtr<rhi::Swapchain> nullSurface;
        if (validator)
            nullSurface =
                device
                    .createSwapchain(
                        {"Conformance.Sampled", frame.extent, rhi::TextureFormat::Rgba8Unorm, 2})
                    .takeValue();
        else {
            window.resize(int(frame.extent.width), int(frame.extent.height));
            assert(system.resize(frame.extent).success);
        }
        auto& surface = validator ? *nullSurface : *system.swapchain();
        const auto acquired = surface.acquireNextFrame();
        assert(acquired.success);
        auto image = surface.acquiredImage(acquired);
        assert(image.success && image.texture);
        render_graph::FrameGraph graph(device);
        const auto target = graph.importSwapchainTexture(std::move(image.texture), image.ref);
        recorder->record(i, graph, target);
        if (i + 1 == workload->frames().size())
            recorder.reset(); // The graph must retain every original resource until execution ends.
        const auto& compiled = graph.compile();
        assert(compiled.executablePassCount() == 2 && compiled.aliasPlan().empty());
        assert(std::any_of(
            compiled.barrierPlan().begin(), compiled.barrierPlan().end(), [](const auto& barrier) {
                return barrier.resourceName == "Conformance.StorageOutput"
                    && barrier.before == rhi::ResourceState::ShaderWrite
                    && barrier.after == rhi::ResourceState::ShaderRead
                    && barrier.srcStage == rhi::PipelineStage::ComputeShader
                    && barrier.dstStage == rhi::PipelineStage::FragmentShader
                    && barrier.srcAccess == rhi::ResourceAccess::ShaderWrite
                    && barrier.dstAccess == rhi::ResourceAccess::ShaderRead;
            }));
        try {
            graph.execute();
        } catch (const core::DiagnosticError& error) {
            std::fprintf(stderr, "[storage-execution] %s\n", error.what());
            return 1;
        }
        assert(surface.present(acquired).success);
        if (!validator) {
            rhi::semantics::ShutdownDrainRequest drain;
            drain.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            assert(system.drainGpuForShutdown(drain).completed());
        }
    }
    // Backend registries retain weak bookkeeping/control blocks until their
    // owner is destroyed. The native drain above proves completion separately;
    // verify all CPU charges after retiring the actual metadata owners too.
    compute.reset();
    pipeline.reset();
    computeLayout.reset();
    layout.reset();
    const auto retainedMetadataBytes = config.quota->liveBytes();
    if (validator)
        nullDevice.reset();
    else
        system = platform::RenderSystem{};
    std::printf("metadataBeforeDeviceTeardown: %llu\n",
        static_cast<unsigned long long>(retainedMetadataBytes));
    assert(config.quota->liveBytes() == 0);
    std::printf(
        "type: ConformanceStorageMrtExecution\ncontractVersion: 2\nworkloadSha256: %.*s\nframes: 3\nvalidatorOnly: %s\noutputEvidenceClaimed: false\nsealedNativeReceipt: false\nreadinessPromoted: false\n",
        int(workload->sourceSha256().size()),
        workload->sourceSha256().data(),
        validator ? "true" : "false");
}
