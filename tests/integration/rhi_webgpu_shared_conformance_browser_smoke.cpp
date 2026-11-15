#include "../fixtures/conformance_clear_fixture.h"
#include "../fixtures/conformance_sampled_native_negatives.h"
#include "../fixtures/conformance_storage_mrt_native_negatives.h"
#include "../fixtures/generated_shader_package_fixture.h"
#include "../fixtures/webgpu_original_device_fixture.h"
#include "core/io/file_io.h"
#include "core/math/unsigned_range.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "renderer/render_graph/render_graph.h"
#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/frontend/command/command_encoder_base.h"
#include "rhi/frontend/model/command_indirect_commands.h"
#include "rhi/frontend/resource/resource_device_validation.h"
#include "rhi/frontend/resource/resource_loss_validation.h"
#include "shader/graphics_shader_module_artifact.h"
#include "shader/single_entry_shader_artifact.h"
#include "tests/fixtures/conformance_graph_recorder.h"

#include <cassert>
#include <cstdio>
#include <emscripten/emscripten.h>
#include <utility>

EM_ASYNC_JS(void, nextCanvasFrame, (), {
    // clang-format off
    await new Promise(resolve => requestAnimationFrame(resolve));
    // clang-format on
});

EM_ASYNC_JS(int, awaitCapture, (), {
    // clang-format off
    if (new URLSearchParams(location.search).get('captureGate') !== '1') return 0;
    await fetch('/ready',{method:'POST'});
    while (!(await fetch('/armed')).ok)
        await new Promise(resolve => requestAnimationFrame(resolve));
    return 1;
    // clang-format on
});

EM_JS(void, report, (int success, const char* diagnostic), {
    // clang-format off
    Module.sharedResult = {success:!!success,diagnostic:UTF8ToString(diagnostic),
        nativeErrors:Module.webGpuUncapturedErrors||[],messages:Module.sharedMessages||[],
        shaderTrace:Module.sharedShaderTrace||null,
        canvasObservation:Module.sharedCanvasObservation||null,
        productionReady:false,readinessPromoted:false,nativeSyncPromoted:false};
    fetch('/result',{method:'POST',headers:{'Content-Type':'application/json'},
        body:JSON.stringify(Module.sharedResult)});
    // clang-format on
});

EM_JS(void,
    armCanvasObservation,
    (int width,
        int height,
        int red,
        int green,
        int blue,
        int alpha,
        int mismatch,
        int storeMismatch,
        int oracleNegative),
    {
        // clang-format off
    if(!window.arpArmCanvasObservation({width,height,rgba:[red,green,blue,alpha],
       expectMismatch:!!mismatch,expectStoreOpMismatch:!!storeMismatch,
       rejectRgba:oracleNegative?[red^255,green,blue,alpha]:null}))
      throw Error('CANVAS-OBSERVER-ADMISSION');
        // clang-format on
    });

EM_ASYNC_JS(int, finishCanvasObservation, (), {
    // clang-format off
    const diagnostic=await window.arpFinishCanvasObservation();
    if(diagnostic){console.error(diagnostic);return 0;}return 1;
    // clang-format on
});

namespace arp::test {
class WebGpuSharedClearNegatives final {
public:
    static rhi::CommandEncoderDesc profile()
    {
        rhi::CommandEncoderDesc desc{"ConformanceClear.PrototypeCommandBatch/3"};
        // Two transitions and one pass begin/end; these are caller budgets,
        // never an implicit change to ordinary WebGPU recording/submission.
        desc.prototypeBatch = rhi::PrototypeCommandBatchBudget{
            3u, true, 4u, 1024u * 1024u, 1024u * 1024u, 5000000000u};
        return desc;
    }

    static void verifyForeignResource(const rhi_webgpu::WebGpuRhiDeviceDesc& desc)
    {
        // Two real facades over the queried native device still own distinct
        // resource registries. Matching descriptors cannot transfer ownership.
        auto owner = rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        auto foreign = rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        assert(owner && foreign);
        auto texture = owner
                           ->createTexture({"Clear.CrossDevice",
                               {8u, 8u, 1u},
                               rhi::TextureFormat::Rgba8Unorm,
                               rhi::TextureUsage::RenderAttachment,
                               rhi::MemoryUsage::GpuOnly,
                               rhi::ResourceState::Undefined})
                           .takeValue();
        const auto before = foreign->queue().submitCount();
        auto encoder = foreign->createCommandEncoder(profile()).takeValue();
        const auto denied = encoder->transition(
            *texture, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
        assert(denied.status().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-ORIGINAL-RESOURCE");
        assert(!encoder->finish());
        encoder.reset();
        assert(texture->state() == rhi::ResourceState::Undefined
            && foreign->queue().submitCount() == before);
        std::puts(
            "WebGpuSharedConformance/2 crossDeviceResource rejectedBeforeSubmit stateRestored");
    }

    static void verifyRetiredRenderEnd(
        const rhi_webgpu::WebGpuRhiDeviceDesc& desc, const rhi::ConformanceClearWorkload& workload)
    {
        constexpr std::uint64_t domainBytes = 65536u;
        auto device = rhi_webgpu::createWebGpuRhiDevice(desc).takeValue();
        assert(device);
        auto domain = core::makeShared<core::CpuMemoryQuota>(domainBytes);
        device->prepareOriginalDeviceLifetime({1u, true, 1u, 2u, domainBytes}, domain)
            .requireSuccess();
        const auto& expected = workload.frames()[0];
        auto surface =
            device->createSwapchain(
                      {"#canvas", expected.extent, rhi::TextureFormat::Bgra8Unorm, 2u})
                .takeValue();
        const auto acquired = surface->acquireNextFrame();
        assert(acquired.success);
        auto image = surface->acquiredImage(acquired);
        assert(image.success && image.texture);
        auto encoder = device->createCommandEncoder(profile()).takeValue();
        encoder
            ->transition(
                *image.texture, image.texture->state(), rhi::ResourceState::ColorAttachment)
            .status()
            .requireSuccess();
        auto render = encoder
                          ->beginRenderPass(tests::ConformanceClearFixture::passDescription(
                              *image.texture, expected))
                          .takeValue();
        const auto before = rhi_webgpu::inspectWebGpuRhiNativeCommandStats(*device);
        const auto commands = encoder->recordedCommandCount();
        device->retireOriginalDeviceLifetime();
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 1000u; ++i)
            assert(render->end().status().diagnosticIdView() == "RHI-DEVICE-RETIRED");
        assert(encoder->finish().status().diagnosticIdView() == "RHI-DEVICE-RETIRED");
        const auto after = rhi_webgpu::inspectWebGpuRhiNativeCommandStats(*device);
        assert(after.nativeRenderPassBeginRecordCount == before.nativeRenderPassBeginRecordCount
            && after.nativeRenderPassEndRecordCount == before.nativeRenderPassEndRecordCount
            && after.nativeCommandBufferCreateCount == before.nativeCommandBufferCreateCount
            && after.nativeQueueSubmitCount == before.nativeQueueSubmitCount
            && encoder->recordedCommandCount() == commands
            && core::defaultCpuAllocator().stats().allocationCount == allocations);
        render.reset();
        encoder.reset();
        assert(surface->discardFrame(acquired).success);
        std::puts("WebGpuSharedConformance/2 retiredNativeRenderEnd record0 finish0 allocation0");
    }

    static void verify(rhi::GpuDevice& device,
        const rhi::ConformanceClearWorkload& workload,
        bool physicalLoss = false,
        bool captureWarmup = false)
    {
        const auto& frame = workload.frames()[0];
        if (!physicalLoss && !captureWarmup) {
            for (const bool overwrite : {false, true}) {
                auto missing =
                    device
                        .createSwapchain(
                            {"#canvas", frame.extent, rhi::TextureFormat::Bgra8Unorm, 2u})
                        .takeValue();
                const auto acquired = missing->acquireNextFrame();
                auto image = missing->acquiredImage(acquired);
                assert(image.success && image.texture);
                auto authoring = profile();
                // One entry transition, one pass and optionally two exit transitions.
                authoring.prototypeBatch->maxCommands = overwrite ? 5u : 3u;
                auto encoder = device.createCommandEncoder(authoring).takeValue();
                encoder
                    ->transition(*image.texture,
                        rhi::ResourceState::Undefined,
                        rhi::ResourceState::ColorAttachment)
                    .status()
                    .requireSuccess();
                auto render = encoder
                                  ->beginRenderPass(tests::ConformanceClearFixture::passDescription(
                                      *image.texture, frame))
                                  .takeValue();
                render->end().status().requireSuccess();
                if (overwrite) {
                    encoder
                        ->transition(*image.texture,
                            rhi::ResourceState::ColorAttachment,
                            rhi::ResourceState::Present)
                        .status()
                        .requireSuccess();
                    encoder
                        ->transition(*image.texture,
                            rhi::ResourceState::Present,
                            rhi::ResourceState::ColorAttachment)
                        .status()
                        .requireSuccess();
                }
                auto commands = encoder->finish().takeValue();
                const auto before = rhi_webgpu::inspectWebGpuRhiNativeSwapchainStats(device)
                                        .browserManagedPresentCount;
                const auto submitted = device.queue().submit(*commands);
                assert(submitted.accepted() && submitted.completion());
                submitted.status().requireSuccess();
                image.texture.reset();
                const auto rejected = missing->present(acquired, {submitted.completion()});
                assert(!rejected.success && rejected.diagnostics == "RHI-FRAME-PRESENT-STATE");
                assert(
                    missing->isFrameAcquired(acquired) && !missing->discardFrame(acquired).success);
                assert(rhi_webgpu::inspectWebGpuRhiNativeSwapchainStats(device)
                           .browserManagedPresentCount
                    == before);
                submitted.completion()->wait().requireSuccess();
                assert(!missing->resize(frame.extent).success);
                commands.reset();
                encoder.reset();
                missing.reset();
                nextCanvasFrame();
            }
            std::puts(
                "WebGpuSharedConformance/2 missingPresent overwrittenPresent retainedAcceptedFrame nativePresent0");
        }
        auto surface =
            device.createSwapchain({"#canvas", frame.extent, rhi::TextureFormat::Bgra8Unorm, 2u})
                .takeValue();
        auto recording = profile();
        if (!physicalLoss && !captureWarmup) {
            auto invalid = recording;
            invalid.prototypeBatch->optIn = false;
            assert(device.createCommandEncoder(invalid).status().diagnosticIdView()
                == "RHI-PROTOTYPE-BATCH-OPT-IN");
            invalid = recording;
            invalid.prototypeBatch->maxCpuBytes = 1u;
            assert(!device.createCommandEncoder(invalid));
            invalid = recording;
            invalid.prototypeBatch->maxCommands = 1u;
            {
                auto encoder = device.createCommandEncoder(invalid).takeValue();
                encoder->insertDebugMarker("within budget");
                encoder->insertDebugMarker("exceeds budget");
                assert(!encoder->finish());
            }
            tests::ConformanceClearFixture::verify(device, *surface, workload, recording);
            nextCanvasFrame();
            const auto acquired = surface->acquireNextFrame();
            assert(acquired.success);
            auto image = surface->acquiredImage(acquired);
            assert(image.success && image.texture);
            auto owned = device
                             .createTexture({"Prototype.GpuBudget.Owned",
                                 {frame.extent.width, frame.extent.height, 1u},
                                 rhi::TextureFormat::Rgba8Unorm,
                                 rhi::TextureUsage::RenderAttachment,
                                 rhi::MemoryUsage::GpuOnly,
                                 rhi::ResourceState::Undefined})
                             .takeValue();
            auto tiny = recording;
            tiny.prototypeBatch->maxRetainedGpuBytes = 1u;
            auto encoder = device.createCommandEncoder(tiny).takeValue();
            const auto denied =
                encoder->transition(*owned, owned->state(), rhi::ResourceState::ColorAttachment);
            if (denied.status().diagnosticIdView() != "RHI-PROTOTYPE-BATCH-GPU-BUDGET")
                std::fprintf(stderr, "canvas budget denial: %s\n", denied.status().diagnosticId());
            assert(denied.status().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-GPU-BUDGET");
            assert(!encoder->finish());
            encoder.reset();
            assert(surface->discardFrame(acquired).success);
            nextCanvasFrame();
        }
        // A genuine accepted clear also warms up the native canvas before a
        // RenderDoc capture gate; it uses exactly the explicit production profile.
        if (!physicalLoss) {
            const auto acquired = surface->acquireNextFrame();
            assert(acquired.success);
            auto image = surface->acquiredImage(acquired);
            assert(image.success && image.texture);
            auto command =
                tests::ConformanceClearFixture::record(device, *image.texture, frame, recording);
            const auto before = device.queue().submitCount();
            const auto submitted = device.queue().submit(*command);
            submitted.status().requireSuccess();
            assert(submitted.accepted() && submitted.completion()
                && submitted.completion()->kind() == rhi::GpuCompletionKind::Native);
            submitted.completion()->wait().requireSuccess();
            assert(device.queue().submitCount() == before + 1u);
            const auto duplicate = device.queue().submit(*command);
            assert(!duplicate.accepted() && !duplicate.completion()
                && device.queue().submitCount() == before + 1u);
            auto wrong = acquired;
            ++wrong.frameSerial;
            assert(!surface->present(wrong, {submitted.completion()}).success);
            assert(surface->present(acquired, {submitted.completion()}).success);
            command.reset();
            nextCanvasFrame();
        }
        if (captureWarmup)
            return;

        // Deterministic deadline delivery fault around the real native promise.
        // This is test instrumentation, not a fake completion or queue success.
        EM_ASM({
            // clang-format off
            const q=Module.preinitializedWebGPUDevice.queue;
            Module.clearOriginalQueueDone=q.onSubmittedWorkDone;
            q.onSubmittedWorkDone=function(){return Module.clearOriginalQueueDone.call(this)
              .then(()=>new Promise(resolve=>setTimeout(resolve,50)));};
            // clang-format on
        });
        recording.prototypeBatch->timeoutNanoseconds = 1u;
        const auto acquired = surface->acquireNextFrame();
        assert(acquired.success);
        auto image = surface->acquiredImage(acquired);
        assert(image.success && image.texture);
        auto command =
            tests::ConformanceClearFixture::record(device, *image.texture, frame, recording);
        std::weak_ptr<rhi_webgpu::WebGpuNativeCommandPayload> retained =
            rhi_webgpu::webGpuNativePayloadFor(*command);
        const auto before = device.queue().submitCount();
        const auto submitted = device.queue().submit(*command);
        assert(submitted.accepted() && !submitted.ok() && submitted.completion()
            && device.queue().submitCount() == before + 1u);
        assert(submitted.diagnostics == "RHI-PROTOTYPE-BATCH-DEADLINE");
        EM_ASM({
            // clang-format off
            Module.preinitializedWebGPUDevice.queue.onSubmittedWorkDone=Module.clearOriginalQueueDone;
            delete Module.clearOriginalQueueDone;
            // clang-format on
        });
        command.reset();
        assert(!retained.expired());
        if (physicalLoss)
            EM_ASM({
                // clang-format off
                Module.preinitializedWebGPUDevice.destroy();
                // clang-format on
            });
        for (unsigned attempt = 0u; !retained.expired() && attempt < 120u; ++attempt)
            nextCanvasFrame();
        assert(retained.expired());
        assert(submitted.completion()->poll().state == rhi::GpuCompletionState::Failed);
        assert(!submitted.completion()->wait().ok());
        assert(surface->discardFrame(acquired).success);
        if (physicalLoss) {
            assert(device.originalDeviceNativeLossDiagnostic());
            assert(!device.availability().active() && !device.createCommandEncoder(profile()));
            std::puts(
                "WebGpuSharedConformance/2 actualDeviceLoss acceptedDeadlineRetained callbacksDrained completionFailed");
        } else {
            std::puts(
                "WebGpuSharedConformance/2 productionNegatives explicitProfile hostFence oneShot acceptedDeadlineRetained callbacksDrained completionFailed");
        }
    }
};
} // namespace arp::test

namespace {
void runStorage(arp::rhi::GpuDevice& device, bool capturing, bool physicalLoss = false)
{
    using namespace arp;
    using Recorder = ::arp::tests::ConformanceStorageMrtRecorder;
    constexpr std::uint64_t metadata = 4 * 1024 * 1024;
    const auto source = core::readTextFile("/conformance-storage.yaml", 16384);
    assert(source.success);
    const char* id = nullptr;
    auto workload = rhi::ConformanceStorageMrtWorkload::parse(source.text, {16384, 4096, 3}, id);
    assert(workload && !id);
    const auto* authored = workload.get();
    core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
    const shader::GraphicsShaderModuleLoadBudget load{
        4 * metadata, 8 * metadata, 8 * metadata, 32, 32, 4096, 32};
    const shader::SingleEntryShaderLoadBudget computeLoad{
        4 * metadata, 8 * metadata, 8 * metadata, 32};
    auto graphicsQuota = core::makeShared<core::CpuMemoryQuota>(load.maxCpuMetadataBytes);
    auto computeQuota = core::makeShared<core::CpuMemoryQuota>(computeLoad.maxCpuMetadataBytes);
    auto graphics = shader::GraphicsShaderModuleArtifact::load(
        "/shared-storage/conformance_storage_mrt.graphics.module.yaml",
        load,
        graphicsQuota,
        diagnostic);
    if (!graphics)
        throw core::DiagnosticError(diagnostic.c_str());
    auto compute = shader::SingleEntryShaderArtifact::load(
        "/shared-storage/Compute/conformance_storage_fill.computeMain.entry.yaml",
        computeLoad,
        computeQuota,
        diagnostic);
    if (!compute)
        throw core::DiagnosticError(diagnostic.c_str());
    rhi::ShaderPackageDesc graphicsPackage, computePackage;
    core::requireSuccessfulResult(
        rhi::populateGraphicsModuleShaderInterface(*graphics, graphicsPackage),
        "STORAGE-GRAPHICS-INTERFACE");
    core::requireSuccessfulResult(rhi::populateSingleEntryShaderInterface(*compute, computePackage),
        "STORAGE-COMPUTE-INTERFACE");
    rhi::test::GeneratedShaderPackageFixture::prepareInDirectory(graphicsPackage,
        "/shared-storage/",
        "/shared-storage/conformance_storage_mrt.artifact-set.yaml");
    rhi::test::GeneratedShaderPackageFixture::prepareInDirectory(computePackage,
        "/shared-storage/Compute/",
        "/shared-storage/Compute/conformance_storage_fill.artifact-set.yaml");
    // Capture the native layout descriptors before their bind groups exist.
    // Physical-loss runs make no output claim and install no output observer.
    if (!physicalLoss) {
        EM_ASM({
            // clang-format off
            window.arpInstallCanvasObservation(3,1024*1024);
            // Each role alone fits; all three aligned readbacks exceed the
            // observer budget. Admission must sum the actual output roles.
            if(window.arpArmCanvasObservation({width:128,height:513,rgba:[0,0,0,255],
                color1:[0,0,0,255],storage:[0,0,0,1]}))
              throw Error('STORAGE-OBSERVER-EXPECTED-AGGREGATE-REFUSAL');
            // clang-format on
        });
    }
    auto layout =
        device.createPipelineLayout(Recorder::layoutDefinition(graphicsPackage)).takeValue();
    auto computeLayout =
        device.createPipelineLayout(Recorder::layoutDefinition(computePackage)).takeValue();
    assert(layout && computeLayout);
    auto state =
        Recorder::pipelineDefinition(*layout, graphicsPackage, rhi::TextureFormat::Bgra8Unorm);
    auto computeState =
        tests::ConformanceStorageMrtRecorder::computeDefinition(*computeLayout, computePackage);
    if (!capturing) {
        EM_ASM(
            {
                // clang-format off
            Module.storageNegativePhysicalLoss=!!$0;
                // clang-format on
            },
            physicalLoss);
        auto surface =
            device
                .createSwapchain(
                    {"#canvas", authored->frames()[0].extent, rhi::TextureFormat::Bgra8Unorm, 2u})
                .takeValue();
        tests::ConformanceStorageMrtNativeNegatives::verify(
            device,
            *surface,
            *authored,
            state,
            computeState,
            &nextCanvasFrame,
            +[]() {
                EM_ASM({
                    // clang-format off
                    const queue=Module.preinitializedWebGPUDevice.queue;
                    const done=Module.storageNegativeQueueDone=queue.onSubmittedWorkDone;
                    const gate=new Promise(resolve=>Module.releaseStorageNegativeCompletion=resolve);
                    queue.onSubmittedWorkDone=function(){return done.call(this).then(
                        value=>gate.then(()=>value),error=>gate.then(()=>{throw error;}));};
                    // clang-format on
                });
            },
            +[]() {
                EM_ASM({
                    // clang-format off
                    const queue=Module.preinitializedWebGPUDevice.queue;
                    queue.onSubmittedWorkDone=Module.storageNegativeQueueDone;
                    delete Module.storageNegativeQueueDone;
                    if(Module.storageNegativePhysicalLoss)Module.preinitializedWebGPUDevice.destroy();
                    Module.releaseStorageNegativeCompletion();
                    delete Module.releaseStorageNegativeCompletion;
                    // clang-format on
                });
            },
            physicalLoss);
        if (physicalLoss) {
            assert(device.originalDeviceNativeLossDiagnostic());
            assert(!device.availability().active());
            std::puts(
                "WebGpuSharedConformance/2 storageActualDeviceLoss acceptedDeadlineRetained callbacksDrained completionFailed");
            return;
        }
    }
    // Observer-owned copies bypass the application shader/submission trace.
    EM_ASM(
        {
            // clang-format off
        Module.sharedCanvasObservation.workloadSha256=UTF8ToString($0);
        window.arpBeginSharedShaderTrace(2,2,6,Number($1));
            // clang-format on
        },
        authored->sourceSha256().data(),
        load.maxFileBytes);
    auto pipeline = core::shareUnique(device.createRenderPipeline(state).takeValue());
    auto computePipeline =
        core::shareUnique(device.createComputePipeline(computeState).takeValue());
    auto recorderQuota = core::makeShared<core::CpuMemoryQuota>(metadata);
    auto recorder = Recorder::prepare(device,
        pipeline,
        computePipeline,
        *authored,
        {1, 3, true, metadata, recorderQuota},
        diagnostic);
    if (!recorder)
        throw core::DiagnosticError(diagnostic.c_str());
    auto surface =
        device
            .createSwapchain(
                {"#canvas", authored->frames()[0].extent, rhi::TextureFormat::Bgra8Unorm, 2u})
            .takeValue();
    if (capturing)
        assert(awaitCapture());
    std::size_t index = 0;
    for (const auto& frame : authored->frames()) {
        nextCanvasFrame();
        assert(surface->resize(frame.extent).success);
        EM_ASM(
            {
                // clang-format off
            const rgba=Array.from(HEAPU8.subarray($2,$2+4));
            if(!window.arpArmCanvasObservation({width:$0,height:$1,rgba,
              color1:Array.from(HEAPU8.subarray($3,$3+4)),
              storage:Array.from(HEAPF32.subarray($4>>>2,($4>>>2)+4)),
              rejectRgba:$5?[rgba[0]^255,...rgba.slice(1)]:null,rejectOutputs:!!$5}))
              throw Error('STORAGE-OBSERVER-ADMISSION');
                // clang-format on
            },
            frame.extent.width,
            frame.extent.height,
            frame.expectedColor0.data(),
            frame.expectedColor1.data(),
            frame.expectedStorage.data(),
            index == 0u);
        const auto acquired = surface->acquireNextFrame();
        auto image = surface->acquiredImage(acquired);
        assert(image.success && image.texture);
        render_graph::FrameGraph graph(device);
        const auto target = graph.importSwapchainTexture(std::move(image.texture), image.ref);
        recorder->record(
            index, graph, target, tests::ConformanceStorageMrtNativeNegatives::profile(device));
        graph.execute();
        assert(surface->present(acquired).success);
        assert(finishCanvasObservation());
        std::printf("sharedStorageFrame%zu=%ux%u outputs3 externalBytes=%u\n",
            index,
            frame.extent.width,
            frame.extent.height,
            frame.extent.width * frame.extent.height * 16u);
        ++index;
        if (capturing)
            for (int f = 0; f < 4; ++f)
                nextCanvasFrame();
    }
    EM_ASM({
        // clang-format off
        const result=Module.sharedCanvasObservation;
        if(result.frames.length!==3 || result.testOracleRejected!==3)
          throw Error('STORAGE-OBSERVER-COVERAGE');
        window.arpRestoreCanvasObservation();
        // clang-format on
    });
    device.retireOriginalDeviceLifetime();
    assert(
        !device.createCommandEncoder(tests::ConformanceStorageMrtNativeNegatives::profile(device)));
    std::puts(
        "WebGpuSharedConformance/2 StorageMrt frames3 dispatch3 draw3 outputs9 externalBytes155648 explicitPrototypeBatch3 deviceRetirement noSealedReceipt");
}

void runSampled(
    arp::rhi::GpuDevice& device, bool pingpong, bool capturing, bool physicalLoss = false)
{
    using namespace arp;
    constexpr std::uint64_t metadata = 4 * 1024 * 1024;
    const auto source = core::readTextFile(
        pingpong ? "/conformance-pingpong.yaml" : "/conformance-sampled.yaml", 16384);
    assert(source.success);
    const char* id = nullptr;
    auto workload = rhi::ConformanceSampledWorkload::parse(source.text, {16384, 4096, 3, 4}, id);
    assert(workload && !id);
    const auto* authored = workload.get();
    const shader::GraphicsShaderModuleLoadBudget load{
        4 * metadata, 8 * metadata, 8 * metadata, 32, 32, 4096, 32};
    auto artifactQuota = core::makeShared<core::CpuMemoryQuota>(load.maxCpuMetadataBytes);
    core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
    auto artifact = shader::GraphicsShaderModuleArtifact::load(
        "/shared-graphics/webgl1_graphics.graphics.module.yaml", load, artifactQuota, diagnostic);
    if (!artifact)
        throw core::DiagnosticError(diagnostic.c_str());
    rhi::ShaderPackageDesc package;
    core::requireSuccessfulResult(
        rhi::populateGraphicsModuleShaderInterface(*artifact, package), "SAMPLED-INTERFACE");
    rhi::test::GeneratedShaderPackageFixture::prepareInDirectory(
        package, "/shared-graphics/", "/shared-graphics/webgl1_graphics.artifact-set.yaml");
    auto definition = rhi::buildPipelineLayoutDescFromShaderReflection(package.reflection);
    if (!definition.pushConstantRanges.empty())
        definition.pushConstantRanges[0].stages =
            *rhi::parseShaderReflectionPushConstantStages(package.reflection.pushConstantStages);
    auto layout = device.createPipelineLayout(definition).takeValue();
    assert(layout);
    auto state = ::arp::tests::ConformanceSampledRecorder::pipelineDefinition(
        *layout, package, rhi::TextureFormat::Bgra8Unorm);
    if (!pingpong && !capturing) {
        EM_ASM(
            {
                // clang-format off
            Module.sampledNegativePhysicalLoss=!!$0;
                // clang-format on
            },
            physicalLoss);
        auto surface =
            device
                .createSwapchain(
                    {"#canvas", authored->frames()[0].extent, rhi::TextureFormat::Bgra8Unorm, 2u})
                .takeValue();
        tests::ConformanceSampledNativeNegatives::verify(
            device,
            *surface,
            *authored,
            state,
            &nextCanvasFrame,
            +[]() {
                EM_ASM({
                    // clang-format off
                    const queue=Module.preinitializedWebGPUDevice.queue;
                    const done=Module.sampledNegativeQueueDone=queue.onSubmittedWorkDone;
                    const gate=new Promise(resolve=>Module.releaseSampledNegativeCompletion=resolve);
                    queue.onSubmittedWorkDone=function(){return done.call(this).then(
                        value=>gate.then(()=>value),error=>gate.then(()=>{throw error;}));};
                    // clang-format on
                });
            },
            +[]() {
                EM_ASM({
                    // clang-format off
                    const queue=Module.preinitializedWebGPUDevice.queue;
                    queue.onSubmittedWorkDone=Module.sampledNegativeQueueDone;
                    delete Module.sampledNegativeQueueDone;
                    if(Module.sampledNegativePhysicalLoss)Module.preinitializedWebGPUDevice.destroy();
                    Module.releaseSampledNegativeCompletion();
                    delete Module.releaseSampledNegativeCompletion;
                    // clang-format on
                });
            },
            physicalLoss);
        if (physicalLoss) {
            assert(device.originalDeviceNativeLossDiagnostic());
            assert(!device.availability().active());
            std::puts(
                "WebGpuSharedConformance/2 sampledActualDeviceLoss acceptedDeadlineRetained callbacksDrained completionFailed");
            return;
        }
    }
    // Install output observation before shader tracing so observer-owned copies
    // bypass the workload trace rather than masquerading as application submits.
    EM_ASM({
        // clang-format off
        window.arpInstallCanvasObservation(3,1024*1024);
        // clang-format on
    });
    EM_ASM(
        {
            // clang-format off
        Module.sharedCanvasObservation.workloadSha256=UTF8ToString($0);
        window.arpBeginSharedShaderTrace(Number($1),Number($1),Number($2),Number($3));
            // clang-format on
        },
        authored->sourceSha256().data(),
        pingpong ? 2 : 1,
        pingpong ? 12 : 3,
        load.maxFileBytes);
    auto pipeline = core::shareUnique(device.createRenderPipeline(state).takeValue());
    auto rgba = tests::ConformanceSampledRecorder::pipelineDefinition(
        *layout, package, rhi::TextureFormat::Rgba8Unorm);
    std::shared_ptr<rhi::RenderPipeline> intermediate;
    if (pingpong)
        intermediate = core::shareUnique(device.createRenderPipeline(rgba).takeValue());
    auto recorderQuota = core::makeShared<core::CpuMemoryQuota>(metadata);
    auto recorder = tests::ConformanceSampledRecorder::prepare(device,
        pipeline,
        *authored,
        {1, 3, true, metadata, recorderQuota},
        diagnostic,
        intermediate);
    if (!recorder)
        throw core::DiagnosticError(diagnostic.c_str());
    auto surface =
        device
            .createSwapchain(
                {"#canvas", authored->frames()[0].extent, rhi::TextureFormat::Bgra8Unorm, 2u})
            .takeValue();
    if (capturing)
        assert(awaitCapture());
    std::size_t index = 0;
    for (const auto& frame : authored->frames()) {
        nextCanvasFrame();
        assert(surface->resize(frame.extent).success);
        armCanvasObservation(frame.extent.width,
            frame.extent.height,
            frame.expected[0],
            frame.expected[1],
            frame.expected[2],
            frame.expected[3],
            0,
            0,
            index == 0u);
        const auto acquired = surface->acquireNextFrame();
        auto image = surface->acquiredImage(acquired);
        assert(image.success && image.texture);
        render_graph::FrameGraph graph(device);
        const auto target = graph.importSwapchainTexture(std::move(image.texture), image.ref);
        recorder->record(
            index, graph, target, tests::ConformanceSampledNativeNegatives::profile(device));
        graph.execute();
        assert(surface->present(acquired).success);
        assert(finishCanvasObservation());
        std::printf("shared%sFrame%zu=%ux%u externalPixels=%u\n",
            pingpong ? "PingPong" : "Sampled",
            index,
            frame.extent.width,
            frame.extent.height,
            frame.extent.width * frame.extent.height);
        ++index;
        if (capturing)
            for (int f = 0; f < 4; ++f)
                nextCanvasFrame();
    }
    EM_ASM({
        // clang-format off
        const result=Module.sharedCanvasObservation;
        if(result.frames.length!==3 || result.testOracleRejected!==1)
          throw Error('SAMPLED-OBSERVER-COVERAGE');
        window.arpRestoreCanvasObservation();
        // clang-format on
    });
    device.retireOriginalDeviceLifetime();
    assert(!device.createCommandEncoder(tests::ConformanceSampledNativeNegatives::profile(device)));
    std::printf(
        "WebGpuSharedConformance/2 %s frames3 externalPixels9728 explicitPrototypeBatch3 deviceRetirement noSealedReceipt\n",
        pingpong ? "PingPong" : "Sampled");
}
} // namespace

int main()
{
    using namespace arp;
    try {
        constexpr std::uint64_t metadata = 1024 * 1024;
        constexpr rhi::ConformanceWorkloadBudget budget{8192, 4096, 3};
        const auto source = core::readTextFile("/conformance-clear.yaml", budget.maxYamlBytes);
        assert(source.success);
        const char* id = nullptr;
        auto original = rhi::ConformanceClearWorkload::parse(source.text, budget, id);
        assert(original && !id);
        const auto* workload = original.get();
        auto deviceDesc = test::WebGpuOriginalDeviceFixture::describe("WebGpuSharedConformance/1",
            8 * metadata,
            rhi::kL2AtomicPushConstantLimitBytes,
            metadata);
        const auto pingpongSource = core::readTextFile("/conformance-pingpong.yaml", 16384);
        assert(pingpongSource.success);
        const auto pingpongBudget =
            rhi::ConformanceSampledWorkload::parse(pingpongSource.text, {16384, 4096, 3, 4}, id);
        assert(pingpongBudget && !id);
        std::uint64_t alignedPushBytes = 0, pushBudget = 0;
        assert(
            core::roundUpUnsigned(std::uint64_t(sizeof(pingpongBudget->frames()[0].draws[0].push)),
                std::uint64_t(deviceDesc.runtimeProfile.limits.uniformBufferOffsetAlignment),
                alignedPushBytes));
        for (const auto& frame : pingpongBudget->frames())
            pushBudget = std::max(pushBudget, alignedPushBytes * frame.draws.size());
        assert(pushBudget && pushBudget <= UINT32_MAX);
        deviceDesc.pushConstantDeclaredWorkloadByteBudget = std::uint32_t(pushBudget);
        auto device = rhi_webgpu::createWebGpuRhiDevice(deviceDesc).takeValue();
        assert(device);
        auto domainQuota = core::makeShared<core::CpuMemoryQuota>(65536);
        auto lossQuota = core::makeShared<core::CpuMemoryQuota>(65536);
        assert(device->prepareOriginalDeviceLifetime({1, true, 1, 2, 65536}, domainQuota).ok());
        assert(
            device->prepareOriginalDeviceNativeLoss({{1, true, 1, 1, 65536}, 1}, lossQuota).ok());
        const bool physicalLoss = EM_ASM_INT({
            // clang-format off
            return new URLSearchParams(location.search).get('nativeLoss') === '1';
            // clang-format on
        });
        const int sampled = EM_ASM_INT({
            // clang-format off
            const p = new URLSearchParams(location.search);
            return p.get('conformanceSampledOnly') === '1' ? Number(p.get('conformanceSampledVersion')||1) : 0;
            // clang-format on
        });
        const bool storage = EM_ASM_INT({
            // clang-format off
            return new URLSearchParams(location.search).get('conformanceStorageOnly') === '1';
            // clang-format on
        });
        if (storage || sampled) {
            using Registration = rhi::OriginalResourceRegistrationContract;
            const auto maxLayouts = storage
                ? 3u
                : 2u; // Two workload layouts plus one foreign negative, or two formats.
            rhi::OriginalResourceRegistrationBudget registry;
            registry.contractVersion =
                rhi::OriginalTypedNativeLossJoinContract::registrationVersion;
            registry.prototypeOptIn = true;
            registry.maxPipelineLayouts = maxLayouts;
            registry.maxGraphicsPipelines = sampled == 2 ? 2u : 1u;
            registry.maxComputePipelines = storage ? 1u : 0u;
            // Three frames: one storage input or one uniform per frame, plus
            // sampled geometry. Ping-pong adds two intermediate textures per frame.
            constexpr std::uint32_t frames = 3u;
            registry.maxBuffers = frames + (storage ? 0u : 2u);
            registry.maxTextures = frames * (sampled == 2 ? 4u : 2u);
            registry.maxTextureViews = registry.maxTextures;
            registry.maxRetainedOwners = Registration::fixedOwnerCount
                + (maxLayouts + registry.maxBuffers + registry.maxTextures
                      + registry.maxTextureViews)
                    * Registration::perResourceOwnerCount;
            registry.maxCpuMetadataBytes = metadata;
            auto registryQuota =
                core::makeShared<core::CpuMemoryQuota>(registry.maxCpuMetadataBytes);
            const auto loss = device->observeOriginalDeviceNativeLoss();
            loss.status().requireSuccess();
            device
                ->prepareOriginalTypedNativeLossRegistration(
                    {1u, true}, registry, registryQuota, loss.value())
                .requireSuccess();
        }
        if (physicalLoss) {
            if (storage)
                runStorage(*device, false, true);
            else if (sampled)
                runSampled(*device, false, false, true);
            else
                test::WebGpuSharedClearNegatives::verify(*device, *workload, true);
            report(1, "");
            return 0;
        }
        const bool capturing = EM_ASM_INT({
            // clang-format off
            return new URLSearchParams(location.search).get('captureGate') === '1';
            // clang-format on
        });
        // Run the same real negative paths before the capture gate. Dawn's
        // RenderDoc integration registers its native canvas at first present;
        // registration must precede the armed three-frame authored workload.
        if (!capturing) {
            test::WebGpuSharedClearNegatives::verifyForeignResource(deviceDesc);
            test::WebGpuSharedClearNegatives::verifyRetiredRenderEnd(deviceDesc, *workload);
        }
        test::WebGpuSharedClearNegatives::verify(*device, *workload, false, capturing);
        if (storage) {
            runStorage(*device, capturing);
            report(1, "");
            return 0;
        }
        if (sampled) {
            runSampled(*device, sampled == 2, capturing);
            report(1, "");
            return 0;
        }
        rhi::SwapchainDesc swap;
        swap.surfaceName = "#canvas";
        swap.extent = workload->frames()[0].extent;
        swap.format = rhi::TextureFormat::Bgra8Unorm;
        swap.imageCount = 2;
        auto surface = device->createSwapchain(swap).takeValue();
        assert(surface);
        EM_ASM({
            // clang-format off
            // StoreOp and output negatives precede the three authored frames.
            window.arpInstallCanvasObservation(5,1024*1024);
            if(window.arpArmCanvasObservation({width:65536,height:65536,rgba:[0,0,0,255]}))
              throw Error('CANVAS-OBSERVER-EXPECTED-BUDGET-REFUSAL');
            // clang-format on
        });
        EM_ASM(
            {
                // clang-format off
            Module.sharedCanvasObservation.workloadSha256=UTF8ToString($0);
                // clang-format on
            },
            workload->sourceSha256().data());
        {
            nextCanvasFrame();
            const auto& expected = workload->frames()[0];
            armCanvasObservation(expected.extent.width,
                expected.extent.height,
                expected.rgba8[0],
                expected.rgba8[1],
                expected.rgba8[2],
                expected.rgba8[3],
                0,
                1,
                0);
            const auto acquired = surface->acquireNextFrame();
            auto image = surface->acquiredImage(acquired);
            assert(image.success && image.texture);
            auto command = tests::ConformanceClearFixture::record(*device,
                *image.texture,
                workload->frames()[0],
                test::WebGpuSharedClearNegatives::profile(),
                rhi::StoreOp::DontCare);
            const auto submitted = device->queue().submit(*command);
            submitted.status().requireSuccess();
            assert(submitted.accepted() && submitted.completion());
            submitted.completion()->wait().requireSuccess();
            assert(surface->discardFrame(acquired).success);
            assert(finishCanvasObservation());
        }
        const auto render = [&](const rhi::ConformanceClearFrame& expected, bool mismatch) {
            nextCanvasFrame();
            assert(surface->resize(expected.extent).success);
            armCanvasObservation(expected.extent.width,
                expected.extent.height,
                expected.rgba8[0],
                expected.rgba8[1],
                expected.rgba8[2],
                expected.rgba8[3],
                mismatch,
                0,
                0);
            const auto acquired = surface->acquireNextFrame();
            assert(acquired.success);
            auto image = surface->acquiredImage(acquired);
            assert(image.success && image.texture);
            auto actual = expected;
            if (mismatch)
                actual.rgba8[0] ^= 255u;
            auto command = tests::ConformanceClearFixture::record(
                *device, *image.texture, actual, test::WebGpuSharedClearNegatives::profile());
            const auto submitted = device->queue().submit(*command);
            submitted.status().requireSuccess();
            assert(submitted.accepted() && submitted.completion());
            submitted.completion()->wait().requireSuccess();
            assert(surface->present(acquired, {submitted.completion()}).success);
            assert(finishCanvasObservation());
        };
        render(workload->frames()[0], true);
        if (capturing)
            assert(awaitCapture());
        for (const auto& frame : workload->frames())
            render(frame, false);
        EM_ASM({
            // clang-format off
            const result=Module.sharedCanvasObservation;
            if(result.frames.length!==3 || result.testMismatchRejected!==1
               || result.testAdmissionRejected!==1 || result.testStoreOpRejected!==1)
              throw Error('CANVAS-OBSERVER-COVERAGE');
            window.arpRestoreCanvasObservation();
            // clang-format on
        });
        device->retireOriginalDeviceLifetime();
        assert(!device->createCommandEncoder(test::WebGpuSharedClearNegatives::profile()));
        std::puts(
            "WebGpuSharedConformance/2 ClearResize frames3 externalPixels9728 explicitPrototypeBatch3 deviceRetirement noSealedReceipt");
        report(1, "");
    } catch (const std::exception& error) {
        report(0, error.what());
        return 1;
    }
}
