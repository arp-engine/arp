#include "../../tests/fixtures/cloud/cloud_fixture.h"
#include "../../tests/fixtures/cloud/cloud_reference_cases.h"
#include "3d/cloud_render_capture.h"
#include "3d/scene_3d.h"
#include "core/diagnostics/frame_time_statistics.h"
#include "core/io/file_io.h"
#include "platform/render_system.h"
#include "platform/renderdoc_capture_scope.h"
#include "prepared_offscreen.h"
#include "renderer/raster_viewport.h"
#include "renderer/renderer_common.h"
#include "renderer/volumetric_cloud/cloud_quality.h"
#include "renderer/volumetric_cloud/cloud_scene_binding.h"
#include "renderer/volumetric_cloud/volumetric_cloud_feature.h"
#include "resource/cloud_asset_cooked.h"
#include "resource/cloud_asset_resource.h"
#include "resource/resource_contract.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/memory/memory_physical_budget_ledger.h"
#include "rhi/semantics/command_lowering.h"
#include "rhi/semantics/render_target_coordinates.h"

#include <charconv>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

using namespace arp;
namespace cloud = renderer::cloud;

namespace {
void require(const rhi::CommandValidationResult& result)
{
    result.status().requireSuccess();
}

template <class T> void require(const T& result)
{
    if (!result.success)
        throw std::runtime_error(core::toStdString(result.diagnostics));
}

void requireCloud(const cloud::CloudResult& result)
{
    if (!result.success)
        throw std::runtime_error(result.diagnostic);
}

struct Options {
    core::pmr::String asset, capture, quality, sceneResourceMode, backend = "native",
                                                                  camera = "below";
    unsigned frames = 40u, captureFrame = 20u, divisor = 1u;
    unsigned width = 640u, height = 360u, warmup = 8u;
    std::uint64_t densityEvaluationBudget = 2000000000u;
    float coverage = 1.0f, extinction = .004f;
    bool hidden = false, temporal = false, timings = false;
    bool preparedOffscreen = false, reconstruction = false;
    bool hostDeviceBuffers = false;
    bool compactHistory = false;
    bool prototypeBatch = false;
    const tests::cloud::ReferenceCase* referenceCase = nullptr;
};

Options parse(int argc, char** argv)
{
    Options o;
    bool samplingOverride = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view key = argv[i];
        const auto value = [&]() -> std::string_view {
            if (++i >= argc)
                throw std::runtime_error("missing option value");
            return argv[i];
        };
        const auto integer = [&]() {
            const auto text = value();
            unsigned result = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                throw std::runtime_error("invalid integer");
            return result;
        };
        const auto scalar = [&]() {
            const auto text = value();
            float result = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                throw std::runtime_error("invalid scalar");
            return result;
        };
        if (key == "--reference-case") {
            o.referenceCase = tests::cloud::ReferenceCases::find(value());
            if (!o.referenceCase)
                throw std::runtime_error("CLOUD-DEMO-REFERENCE-CASE");
        } else if (key == "--asset")
            o.asset = value();
        else if (key == "--scene-resource-mode")
            o.sceneResourceMode = value();
        else if (key == "--capture")
            o.capture = value();
        else if (key == "--backend")
            o.backend = value();
        else if (key == "--camera")
            o.camera = value();
        else if (key == "--quality")
            o.quality = value();
        else if (key == "--frames")
            o.frames = integer();
        else if (key == "--capture-frame")
            o.captureFrame = integer();
        else if (key == "--divisor") {
            o.divisor = integer();
            samplingOverride = true;
        } else if (key == "--width")
            o.width = integer();
        else if (key == "--height")
            o.height = integer();
        else if (key == "--warmup")
            o.warmup = integer();
        else if (key == "--density-evaluation-budget") {
            const auto text = value();
            const auto parsed =
                std::from_chars(text.data(), text.data() + text.size(), o.densityEvaluationBudget);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()
                || !o.densityEvaluationBudget)
                throw std::runtime_error("CLOUD-DEMO-WORK-BUDGET");
        } else if (key == "--coverage")
            o.coverage = scalar();
        else if (key == "--extinction")
            o.extinction = scalar();
        else if (key == "--hidden")
            o.hidden = true;
        else if (key == "--prepared-offscreen")
            o.preparedOffscreen = true;
        else if (key == "--host-device-buffers")
            o.hostDeviceBuffers = true;
        else if (key == "--reconstruction")
            o.reconstruction = true;
        else if (key == "--compact-history")
            o.compactHistory = true;
        else if (key == "--temporal") {
            o.temporal = true;
            samplingOverride = true;
        } else if (key == "--prototype-frozen-batch")
            o.prototypeBatch = true;
        else if (key == "--timings")
            o.timings = true;
        else
            throw std::runtime_error("unknown cloud example option");
    }
    if (o.preparedOffscreen && (o.prototypeBatch || o.referenceCase))
        throw std::runtime_error("CLOUD-DEMO-REFERENCE-PROFILE-CONFLICT");
    if (o.referenceCase && !o.quality.empty() && o.quality != "reference")
        throw std::runtime_error("CLOUD-DEMO-REFERENCE-QUALITY-CONFLICT");
    if (o.referenceCase) {
        o.width = tests::cloud::ReferenceCases::width;
        o.height = tests::cloud::ReferenceCases::height;
        o.quality = "reference";
    }
    if (!o.quality.empty() && samplingOverride)
        throw std::runtime_error("CLOUD-DEMO-QUALITY-SAMPLING-CONFLICT");
    if (!o.sceneResourceMode.empty() && o.sceneResourceMode != "id"
        && o.sceneResourceMode != "alias")
        throw std::runtime_error("CLOUD-DEMO-SCENE-REFERENCE-MODE");
    if (!o.sceneResourceMode.empty() && !o.preparedOffscreen)
        throw std::runtime_error("CLOUD-DEMO-SCENE-REQUIRES-PREPARED");
    if (o.reconstruction && !o.preparedOffscreen)
        throw std::runtime_error("CLOUD-DEMO-RECONSTRUCTION-REQUIRES-PREPARED");
    if (o.compactHistory && !o.reconstruction)
        throw std::runtime_error("CLOUD-DEMO-COMPACT-REQUIRES-RECONSTRUCTION");
    if (o.hostDeviceBuffers && !o.preparedOffscreen)
        throw std::runtime_error("CLOUD-DEMO-PLACEMENT-REQUIRES-PREPARED");
    if (o.preparedOffscreen && !o.hidden)
        throw std::runtime_error("CLOUD-DEMO-PREPARED-OFFSCREEN-PROFILE");
    if (o.timings && o.warmup >= o.frames)
        throw std::runtime_error("CLOUD-DEMO-TIMING-WARMUP");
    if (!o.quality.empty() && o.quality != "reference" && o.quality != "high"
        && o.quality != "medium")
        throw std::runtime_error("CLOUD-DEMO-QUALITY-TIER");
    if (o.asset.empty() || !o.frames || !o.divisor || !o.width || !o.height
        || (o.camera != "below" && o.camera != "inside" && o.camera != "above"))
        throw std::runtime_error(
            "requires --asset cooked.yaml; camera below|inside|above; positive frames/divisor");
    return o;
}

struct Flight final : render_graph::PassSubmissionObserver {
    core::UniquePtr<render_graph::FrameGraph> graph;
    std::shared_ptr<const rhi::GpuCompletion> completion;
    core::UniquePtr<rhi::GpuTextureView> view;
    core::UniquePtr<rhi::DescriptorSet> set;

    void onSubmitted(render_graph::PassSubmissionToken,
        const std::shared_ptr<const rhi::GpuCompletion>& value) noexcept override
    {
        completion = value;
    }

    bool ready() const { return !completion || completion->completed(); }
};

// Declared after graphs, so exception unwinding drains before graph destruction.
// This is teardown only, never a frame recording or admission operation.
class DeviceDrain final {
public:
    explicit DeviceDrain(rhi::GpuDevice& device) : device_(&device) {}

    ~DeviceDrain() { complete(); }

    void complete()
    {
        if (device_) {
            device_->waitIdle();
            device_ = nullptr;
        }
    }

private:
    rhi::GpuDevice* device_;
};

int run(const Options& o)
{
    constexpr std::uint64_t maxDocument = 4u * 1024u * 1024u;
    constexpr std::uint64_t maxPayload = 1u * 1024u * 1024u;
    assets::cloud::CloudAsset decodedAsset;
    core::UniquePtr<resource::ResourceManager> sceneResources;
    std::shared_ptr<const assets::cloud::CloudAsset> sceneAsset;
    resource::CloudAssetResourceDesc sceneResource;
    if (!o.sceneResourceMode.empty()) {
        sceneResources = core::makeUnique<resource::ResourceManager>();
        // Explicit sample registration metadata; --asset is only the cooked
        // loader path, never inferred from the component's reference text.
        sceneResource.reference = {resource::deriveResourceUuid("cloud-demo", "density"),
            "CloudAssetResource",
            "cloud.demo",
            "Prototype Complete",
            "Cloud demo density"};
        sceneResource.cookedPath = o.asset;
        sceneResource.maxDocumentBytes = maxDocument;
        sceneResource.maxPayloadBytes = maxPayload;
        require(sceneResources->load<resource::CloudAssetResource>({}, sceneResource));
        const auto ready =
            sceneResources->find<resource::CloudAssetResource>(sceneResource.reference.id);
        if (!ready.ready())
            throw std::runtime_error("CLOUD-DEMO-SCENE-RESOURCE-NOT-READY");
        sceneAsset = ready.get()->asset();
    } else {
        const auto file = core::readTextFile(o.asset.c_str(), maxDocument);
        if (!file.success)
            throw std::runtime_error(core::toStdString(file.diagnostics));
        const auto decoded = resource::CloudAssetCookedCodec::decode(
            file.text, maxDocument, maxPayload, decodedAsset);
        if (!decoded.success)
            throw std::runtime_error(decoded.diagnostic);
    }
    const auto& asset = sceneAsset ? *sceneAsset : decodedAsset;
    platform::WindowSystem windows;
    platform::PlatformWindow window;
    core::UniquePtr<platform::RenderSystem> system;
    core::UniquePtr<rhi::GpuDevice> nullDevice;
    rhi::GpuDevice* device = nullptr;
    rhi::Swapchain* swapchain = nullptr;
    rhi::Extent2D extent{o.width, o.height};
    constexpr std::uint32_t frameSlots = 3u;
    // The prepared offscreen caller keeps one graph/arena in flight. The
    // legacy present caller retains one descriptor set per frame slot.
    const rhi::semantics::DirectObjectBudget directBudget{
        rhi::semantics::kDirectObjectBudgetContractVersion,
        o.preparedOffscreen ? "Cloud.DemoPreparedDirectObjects/1" : "Cloud.DemoDirectObjects/1",
        cloud::kCloudDirectPipelineEntries + (o.preparedOffscreen ? 0u : 2u)
            + (o.referenceCase && o.referenceCase->foreground ? 2u : 0u),
        o.preparedOffscreen ? (o.reconstruction ? 15u : 12u)
                            : frameSlots * (cloud::kCloudDescriptorElementsPerSlot + 1u)};
    // Explicit demo allowance: at most one maximum-size cooked payload per
    // frame slot. This workload currently uses mapped uploads, so actual
    // staging usage may be zero; the ceiling remains authored and observable.
    const rhi::semantics::UploadStagingBudgetV1 stagingBudget{
        rhi::semantics::kUploadStagingBudgetVersion,
        maxPayload,
        maxPayload,
        frameSlots,
        maxPayload * frameSlots,
        rhi::kTextureUploadRowPitchAlignment};
    if (o.backend == "null") {
        nullDevice = rhi::createNullDevice();
        device = nullDevice.get();
    } else {
        require(windows.initialize());
        platform::WindowDesc d;
        d.title = "ARP Volumetric Cloud";
        d.width = int(extent.width);
        d.height = int(extent.height);
        d.hidden = o.hidden;
        window = windows.createWindow(d);
        if (!window.valid())
            throw std::runtime_error("CLOUD-DEMO-WINDOW");
        system =
            core::makeUnique<platform::RenderSystem>(platform::createDefaultRenderSystem(windows,
                window,
                "ARP Volumetric Cloud",
                rhi::PresentationMode::Auto,
                o.prototypeBatch || o.referenceCase ? nullptr : &stagingBudget,
                o.prototypeBatch || o.referenceCase ? nullptr : &directBudget));
        if (!system->valid())
            throw std::runtime_error(core::toStdString(system->diagnostics()));
        device = system->gpuDevice();
        swapchain = system->swapchain();
        extent = system->extent();
        const auto backend = device->backend();
        if ((o.backend == "vulkan" && backend != rhi::Backend::Vulkan)
            || (o.backend == "metal" && backend != rhi::Backend::Metal)
            || (o.backend == "webgpu" && backend != rhi::Backend::WebGPU)
            || (o.backend != "native" && o.backend != "vulkan" && o.backend != "metal"
                && o.backend != "webgpu"))
            throw std::runtime_error("CLOUD-DEMO-REQUESTED-BACKEND-UNAVAILABLE");
    }
    cloud::CloudRenderConfig config;
    if (o.timings && !device->capabilities().features.timestampQueries)
        throw std::runtime_error("CLOUD-DEMO-TIMESTAMP-QUERIES-UNAVAILABLE");
    config.resolutionDivisor = o.divisor;
    config.viewSteps = 64u;
    config.lightSteps = 8u;
    config.framesInFlight = frameSlots;
    config.gpuBudgetBytes = 128u * 1024u * 1024u;
    config.maxDensityEvaluations = o.densityEvaluationBudget;
    config.maxDistance = 60000;
    config.historyWeight = .9f;
    config.historyDepthTolerance = 50;
    config.temporal = o.temporal;
    if (!o.quality.empty()) {
        const auto tier = o.quality == "reference" ? cloud::CloudQualityTier::Reference
            : o.quality == "high"                  ? cloud::CloudQualityTier::High
                                                   : cloud::CloudQualityTier::Medium;
        requireCloud(cloud::CloudQuality::apply(1u, tier, config));
        std::cout << "CloudQuality/1 candidate=" << o.quality
                  << " divisor=" << config.resolutionDivisor << " viewSteps=" << config.viewSteps
                  << " lightSteps=" << config.lightSteps << " temporal=" << config.temporal << '\n';
    }
    scene3d::CloudLayerDesc layer;
    layer.planetCenter = {0, -6371000, 0};
    layer.planetRadius = 6371000;
    layer.baseAltitude = 1500;
    layer.thickness = 2000;
    layer.extinction = o.extinction;
    layer.scatteringAlbedo = {1, .97f, .93f};
    layer.anisotropy = .55f;
    layer.windVelocity = {15, 0, 4};
    layer.weatherPeriod = 28000;
    layer.shapePeriod = 7000;
    layer.detailPeriod = 900;
    layer.coverage = o.coverage;
    layer.erosion = .12f;
    if (o.referenceCase) {
        config.maxDistance = 10000.f;
        layer = tests::cloud::layer();
        layer.coverage = o.referenceCase->coverage;
        layer.extinction = o.referenceCase->extinction;
    }
    if (o.preparedOffscreen) {
        cloud_demo::PreparedOffscreenRequest request{*device,
            asset,
            config,
            extent,
            layer,
            o.camera,
            o.capture,
            o.frames,
            o.captureFrame,
            o.reconstruction,
            o.timings,
            o.warmup,
            o.hostDeviceBuffers,
            o.compactHistory};
        scene3d::Scene3DRenderQueue visibleQueue;
        if (sceneResources) {
            scene::Scene scene;
            auto& component =
                scene.createObject("cloud").addComponent<scene3d::VolumetricCloudComponent>();
            scene3d::CloudDesc desc;
            desc.layer = layer;
            desc.densityResource = o.sceneResourceMode == "id" ? sceneResource.reference.id
                                                               : sceneResource.reference.alias;
            if (!component.set_cloud(desc))
                throw std::runtime_error("CLOUD-DEMO-SCENE-COMPONENT");
            const auto extracted = scene3d::Scene3DRenderExtractor{}.extract(
                scene, scene.extractTraversalSnapshot({}));
            if (!extracted.ok())
                throw std::runtime_error("CLOUD-DEMO-SCENE-EXTRACTION");
            auto visible = scene3d::Scene3DVisibilitySystem{}.filterVisible(extracted.queue(), {});
            if (!visible.ok())
                throw std::runtime_error("CLOUD-DEMO-SCENE-VISIBILITY");
            visibleQueue = visible.queue();
            cloud::CloudSceneBindingDesc binding;
            binding.contractVersion = 1u;
            binding.prototypeOptIn = true;
            binding.referenceMode = o.sceneResourceMode == "id"
                ? cloud::CloudSceneReferenceMode::ResourceId
                : cloud::CloudSceneReferenceMode::Alias;
            binding.maxReferenceBytes = 128u;
            binding.maxCpuBytes = 64u * 1024u;
            binding.quota = core::makeShared<core::CpuMemoryQuota>(binding.maxCpuBytes);
            cloud::CloudResourceRequest source;
            requireCloud(scene3d::CloudRenderCapture::captureRequest(
                visibleQueue, binding.maxReferenceBytes, source));
            std::shared_ptr<const cloud::CloudSceneBinding> snapshot;
            requireCloud(
                cloud::CloudSceneBinding::create(source, *sceneResources, binding, snapshot));
            renderer::RenderResourceRegistry renderResources({1, 1, snapshot->ownedBytes(), 0});
            const auto published = renderResources.publish({0, 1, 1}, snapshot);
            if (published.status != renderer::RenderResourceStatus::Success)
                throw std::runtime_error("CLOUD-DEMO-RENDER-RESOURCE");
            renderer::RenderScene renderScene(1, &renderResources);
            renderer::RenderSceneUpdateBatch batch(0);
            batch.revision = 1;
            batch.environment = renderer::RenderEnvironment{
                renderer::RenderCloudState{source.layer, published.lease}};
            if (renderScene.apply(batch) != renderer::RenderSceneStatus::Success
                || renderScene.buildDrawPacket({}, request.scenePacket)
                    != renderer::RenderSceneStatus::Success)
                throw std::runtime_error("CLOUD-DEMO-RENDER-ENVIRONMENT");
        }
        return cloud_demo::runPreparedOffscreen(request);
    }
    cloud::VolumetricCloudFeature feature;
    requireCloud(feature.create({*device, extent, config, asset, ARP_CLOUD_SHADER_DIR}));
    rhi::DescriptorLayoutDesc bindings;
    bindings.name = "Cloud.DemoPresent";
    bindings.bindings = {{0u, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment}};
    auto package = renderer::detail::makeGraphicsShaderPackage("Cloud.DemoPresent",
        core::pmr::String(ARP_CLOUD_SHADER_DIR) + "/cloud_demo_present.slang",
        0);
    if (!renderer::hydrateShaderPackageReflectionFromArtifact(package))
        throw std::runtime_error("CLOUD-DEMO-REFLECTION");
    package.reflection.descriptorBindings.push_back(
        rhi::makeShaderReflectionBinding(0u, bindings.bindings[0]));
    rhi::PipelineLayoutDesc ld;
    ld.descriptorLayouts.push_back(bindings);
    ld.descriptorSets.push_back({0u, bindings.name});
    auto objectCreation0 = device->createPipelineLayout(ld);
    auto layout = (objectCreation0 ? std::move(objectCreation0).takeValue()
                                   : decltype(std::move(objectCreation0).takeValue()){});
    if (!layout)
        throw std::runtime_error("CLOUD-DEMO-PIPELINE-LAYOUT");
    auto pd = renderer::detail::makeRenderPipelineDesc("Cloud.DemoPresent",
        *layout,
        package,
        swapchain ? system->colorFormat() : rhi::TextureFormat::Bgra8Unorm,
        extent);
    renderer::useDynamicRasterViewport(pd);
    auto objectCreation1 = device->createRenderPipeline(pd);
    auto present = (objectCreation1 ? std::move(objectCreation1).takeValue()
                                    : decltype(std::move(objectCreation1).takeValue()){});
    auto objectCreation2 =
        device->createDescriptorArena({"Cloud.DemoDescriptors", frameSlots, frameSlots});
    auto arena = (objectCreation2 ? std::move(objectCreation2).takeValue()
                                  : decltype(std::move(objectCreation2).takeValue()){});
    if (!present || !arena)
        throw std::runtime_error("CLOUD-DEMO-PIPELINE");
    core::UniquePtr<rhi::PipelineLayout> foregroundLayout;
    core::UniquePtr<rhi::RenderPipeline> foregroundPipeline;
    core::UniquePtr<rhi::GpuBuffer> foregroundConstants;
    core::UniquePtr<rhi::DescriptorArena> foregroundArena;
    core::UniquePtr<rhi::DescriptorSet> foregroundSet;
    rhi::ShaderPackageDesc foregroundPackage;
    if (o.referenceCase && o.referenceCase->foreground) {
        rhi::DescriptorLayoutDesc binding;
        binding.name = "Cloud.ReferenceForeground";
        binding.bindings = {{0u, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment}};
        foregroundPackage = renderer::detail::makeGraphicsShaderPackage(
            binding.name, core::pmr::String(ARP_CLOUD_SHADER_DIR) + "/cloud_foreground.slang", 0u);
        if (!renderer::hydrateShaderPackageReflectionFromArtifact(foregroundPackage))
            throw std::runtime_error("CLOUD-REFERENCE-FOREGROUND-REFLECTION");
        foregroundPackage.reflection.descriptorBindings.push_back(
            rhi::makeShaderReflectionBinding(0u, binding.bindings[0]));
        rhi::PipelineLayoutDesc layoutDesc;
        layoutDesc.descriptorLayouts.push_back(binding);
        layoutDesc.descriptorSets.push_back({0u, binding.name});
        auto objectCreation3 = device->createPipelineLayout(layoutDesc);
        foregroundLayout = (objectCreation3 ? std::move(objectCreation3).takeValue()
                                            : decltype(std::move(objectCreation3).takeValue()){});
        if (!foregroundLayout)
            throw std::runtime_error("CLOUD-REFERENCE-FOREGROUND-LAYOUT");
        auto pipeline = renderer::detail::makeRenderPipelineDesc(binding.name,
            *foregroundLayout,
            foregroundPackage,
            rhi::TextureFormat::Rgba16Float,
            extent);
        pipeline.depthFormat = rhi::TextureFormat::D32Float;
        pipeline.depthStencil.depthTestEnabled = pipeline.depthStencil.depthWriteEnabled = true;
        pipeline.depthStencil.depthCompare = rhi::CompareOp::Less;
        renderer::useDynamicRasterViewport(pipeline);
        auto objectCreation4 = device->createRenderPipeline(pipeline);
        foregroundPipeline = (objectCreation4 ? std::move(objectCreation4).takeValue()
                                              : decltype(std::move(objectCreation4).takeValue()){});
        rhi::BufferDesc buffer;
        buffer.label = binding.name;
        buffer.sizeBytes = 16u;
        buffer.usage = rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst;
        buffer.memory = rhi::MemoryUsage::CpuToGpu;
        buffer.initialState = rhi::ResourceState::ShaderRead;
        auto bufferCreation0 = device->createBuffer(buffer);
        foregroundConstants =
            (bufferCreation0 ? std::move(bufferCreation0).takeValue()
                             : decltype(std::move(bufferCreation0).takeValue()){});
        auto objectCreation5 = device->createDescriptorArena({binding.name, 1u, 1u});
        foregroundArena = (objectCreation5 ? std::move(objectCreation5).takeValue()
                                           : decltype(std::move(objectCreation5).takeValue()){});
        if (!foregroundPipeline || !foregroundConstants || !foregroundArena)
            throw std::runtime_error("CLOUD-REFERENCE-FOREGROUND-RESOURCE");
        const std::array<float, 4u> color{.125f, .375f, .75f, .625f};
        device->writeBuffer(*foregroundConstants, color.data(), sizeof(color)).requireSuccess();
        auto descriptorCreation0 = foregroundArena->allocateDescriptorSet({binding.name, binding});
        foregroundSet =
            (descriptorCreation0 ? std::move(descriptorCreation0).takeValue()
                                 : decltype(std::move(descriptorCreation0).takeValue()){});
        if (!foregroundSet)
            throw std::runtime_error("CLOUD-REFERENCE-FOREGROUND-SET");
        require(foregroundSet->write({0u,
            rhi::DescriptorType::UniformBuffer,
            foregroundConstants->id(),
            rhi::DescriptorResourceKind::Buffer}));
    }
    std::array<Flight, frameSlots> flights;
    DeviceDrain drain(*device);
    for (auto& f : flights) {
        auto descriptorCreation1 = arena->allocateDescriptorSet({bindings.name, bindings});
        f.set = (descriptorCreation1 ? std::move(descriptorCreation1).takeValue()
                                     : decltype(std::move(descriptorCreation1).takeValue()){});
        if (!f.set)
            throw std::runtime_error("CLOUD-DEMO-DESCRIPTOR");
    }
    platform::RenderDocCaptureScope capture;
    core::FrameTimeStatistics gpuTimes(o.timings ? o.frames : 0);
    std::uint64_t lastTimingSerial = 0;
    const auto collectTiming = [&](unsigned frame) {
        if (!o.timings || frame < o.warmup)
            return;
        const auto sample = device->latestGpuTiming();
        if (sample.availability != rhi::GpuTimingAvailability::Available
            || sample.completedFrameSerial == lastTimingSerial)
            return;
        lastTimingSerial = sample.completedFrameSerial;
        double total = 0;
        unsigned mask = 0;
        for (unsigned i = 0; i < sample.scopeCount; ++i)
            if (sample.scopes[i].scopeId >= 1 && sample.scopes[i].scopeId <= 3) {
                mask |= 1u << (sample.scopes[i].scopeId - 1u);
                total += sample.scopes[i].elapsedMs;
            }
        if (mask == 7u && !gpuTimes.add(total))
            throw std::runtime_error("CLOUD-DEMO-TIMING-SAMPLE-BUDGET");
    };
    unsigned historyFrames = 0;
    for (unsigned frame = 0; frame < o.frames;) {
        platform::WindowEventBatch events;
        if (swapchain)
            windows.pumpEvents(events);
        bool closing = false;
        for (const auto& event : events.windowEvents)
            if (event.type == platform::WindowEventType::CloseRequested)
                closing = true;
        if (closing)
            break;
        auto& flight = flights[frame % flights.size()];
        if (!flight.ready() || !feature.frameReady()) {
#if defined(__EMSCRIPTEN__)
            emscripten_sleep(1);
#else
            std::this_thread::yield();
#endif
            continue;
        }
        flight.view.reset();
        flight.graph = core::makeUnique<render_graph::FrameGraph>(*device);
        auto& graph = *flight.graph;
        if (o.prototypeBatch) {
            rhi::CommandEncoderDesc recording{"CloudPrototypeFrozenBatch"};
            recording.prototypeBatch =
                rhi::PrototypeCommandBatchBudget{rhi::PrototypeCommandBatchContract::version,
                    true,
                    512u,
                    8u * 1024u * 1024u,
                    256u * 1024u * 1024u,
                    10000000000ull};
            graph.setCommandEncoderDesc(std::move(recording));
        }
        if (o.timings)
            graph.setGpuTimingPassScopes({{"Cloud.Raymarch", 1u, true},
                {"Cloud.Temporal", 2u, true},
                {"Cloud.Composite", 3u}});
        const auto color = graph.createTransientTexture({"Cloud.DemoBackground",
            {extent.width, extent.height, 1},
            rhi::TextureFormat::Rgba16Float,
            rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled});
        const auto depth = graph.createTransientTexture({"Cloud.DemoDepth",
            {extent.width, extent.height, 1},
            rhi::TextureFormat::D32Float,
            rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled});
        graph.addPass("Cloud.DemoClear")
            .writeAttachment(color,
                rhi::ResourceState::ColorAttachment,
                rhi::LoadOp::Clear,
                rhi::StoreOp::Store,
                {},
                o.referenceCase ? rhi::Color{0, 0, 0, 1} : rhi::Color{.15f, .35f, .65f, 1})
            .writeAttachment(
                depth, rhi::ResourceState::DepthAttachment, rhi::LoadOp::Clear, rhi::StoreOp::Store)
            .executeRenderPass([&](render_graph::RenderPassContext& rc) {
                if (foregroundPipeline) {
                    require(
                        renderer::bindRasterPipeline(rc.renderPass(), *foregroundPipeline, extent));
                    require(rc.renderPass().setViewport({.25f,
                        .25f,
                        float(extent.width) - .5f,
                        float(extent.height) - .5f,
                        0.f,
                        1.f}));
                    require(rc.renderPass().bindDescriptorSet(0u, *foregroundSet));
                    require(rc.renderPass().draw(3u, 1u, 0u, 0u));
                }
            });
        cloud::CloudGraphContext c{graph, color, depth};
        c.layer = layer;
        c.cameraPosition = {0,
            o.camera == "below"        ? 20.0f
                : o.camera == "inside" ? 2400.0f
                                       : 6000.0f,
            -100};
        c.view = core::lookAt(c.cameraPosition,
            c.cameraPosition + core::Vec3{.25f, o.camera == "above" ? -.5f : .25f, 1});
        c.projection = core::perspective(65, float(extent.width) / extent.height, 1, 100000);
        rhi::semantics::applyProjectionYConvention(c.projection.m.data(), device->backend());
        c.sunDirection = core::normalize(core::Vec3{.7f, .5f, .8f});
        c.sunRadiance = {12, 11, 10};
        c.ambientRadiance = {.3f, .4f, .55f};
        if (o.referenceCase) {
            c.cameraPosition = {39.f, o.referenceCase->altitude, -57.f};
            c.view = core::lookAt(c.cameraPosition,
                c.cameraPosition + core::Vec3{.25f, o.referenceCase->viewElevation, 1.f});
            c.orthographic = o.referenceCase->orthographic;
            c.projection = c.orthographic
                ? core::orthographic(1600.f, 1200.f, 1.f, 20000.f)
                : core::perspective(57.f, float(extent.width) / extent.height, 1.f, 20000.f);
            rhi::semantics::applyProjectionYConvention(c.projection.m.data(), device->backend());
            c.sunDirection = core::normalize(o.referenceCase->sun);
            c.sunRadiance = {2.f, 1.8f, 1.6f};
            c.ambientRadiance = {.1f, .2f, .3f};
        }
        c.time = o.referenceCase ? 0.f : 10.0f; // Fixed camera/time for capture reproducibility.
        cloud::CloudOutputs output;
        requireCloud(feature.contributeGraph(c, output));
        historyFrames += output.historyUsed;
        rhi::AcquiredFrame acquired;
        if (swapchain) {
            acquired = swapchain->acquireNextFrame();
            require(acquired);
            auto image = swapchain->acquiredImage(acquired);
            require(image);
            const auto target = graph.importSwapchainTexture(std::move(image.texture), image.ref);
            graph.addPass("Cloud.DemoTonemapPresent")
                .read(output.color, rhi::ResourceState::ShaderRead)
                .writeAttachment(target,
                    rhi::ResourceState::ColorAttachment,
                    rhi::LoadOp::DontCare,
                    rhi::StoreOp::Store)
                .onSubmitted(flight)
                .executeRenderPass([&flight, &graph, handle = output.color, &present, extent](
                                       render_graph::RenderPassContext& rc) {
                    auto& texture = graph.texture(handle);
                    auto viewCreation = rc.device().createTextureView(texture,
                        {"Cloud.DemoPresentInput",
                            texture.desc().format,
                            rhi::TextureUsage::Sampled});
                    viewCreation.status().requireSuccess();
                    flight.view = std::move(viewCreation).takeValue();
                    if (!flight.view)
                        throw std::runtime_error("CLOUD-DEMO-TEXTURE-VIEW");
                    require(flight.set->write({0u,
                        rhi::DescriptorType::SampledTexture,
                        flight.view->id(),
                        rhi::DescriptorResourceKind::TextureView}));
                    require(renderer::bindRasterPipeline(rc.renderPass(), *present, extent));
                    require(rc.renderPass().bindDescriptorSet(0u, *flight.set));
                    require(rc.renderPass().draw(3u, 1u, 0u, 0u));
                });
        } else {
            graph.addPass("Cloud.DemoNullConsume")
                .read(output.color, rhi::ResourceState::ShaderRead)
                .externalSideEffects()
                .onSubmitted(flight)
                .execute([](render_graph::RenderContext&) {});
        }
        const bool capturing = frame == o.captureFrame && !o.capture.empty();
        if (capturing && !capture.begin(o.capture))
            throw std::runtime_error("RENDERDOC-INJECTION-UNAVAILABLE");
        graph.execute();
        if (swapchain)
            require(swapchain->present(acquired, {flight.completion}));
        if (capturing && !capture.end())
            throw std::runtime_error("RENDERDOC-END-FAILED");
        collectTiming(frame);
        ++frame;
    }
    drain.complete();
    collectTiming(o.frames);
    std::cout << "Cloud example frames=" << o.frames << " history=" << historyFrames
              << " retainedBytes=" << feature.plan().retainedGpuBytes << '\n';
    if (swapchain && !o.prototypeBatch && !o.referenceCase) {
        const auto ledger = device->physicalBudgetLedger();
        const auto& pipelines =
            ledger.category(rhi::semantics::PhysicalBudgetCategory::DirectPipelineObjects);
        const auto& descriptors =
            ledger.category(rhi::semantics::PhysicalBudgetCategory::DirectDescriptorArenas);
        if (!ledger.valid() || !pipelines.observed() || !descriptors.observed()
            || pipelines.capacity != directBudget.pipelineObjectCapacity
            || descriptors.capacity != directBudget.descriptorCapacity)
            throw std::runtime_error("CLOUD-DEMO-DIRECT-BUDGET-UNOBSERVED");
        std::cout << "Cloud direct object budget pipelineEntriesPeak=" << pipelines.peak
                  << " descriptorCapacityPeak=" << descriptors.peak
                  << " liveDescriptorReservations=" << descriptors.liveCount << '\n';
        const auto& staging =
            ledger.category(rhi::semantics::PhysicalBudgetCategory::UploadStaging);
        if (!staging.observed() || staging.capacity != stagingBudget.totalCapacityBytes)
            throw std::runtime_error("CLOUD-DEMO-STAGING-BUDGET-UNOBSERVED");
        std::cout << "Cloud upload staging budget capacityBytes=" << staging.capacity
                  << " peakBytes=" << staging.peak << " liveSlices=" << staging.liveCount << '\n';
    }
    if (o.timings) {
        double median = 0, p95 = 0;
        if (!gpuTimes.percentile(.5, median) || !gpuTimes.percentile(.95, p95))
            throw std::runtime_error("CLOUD-DEMO-TIMING-NO-COMPLETED-SAMPLES");
        const auto memory = device->memoryStats();
        std::cout << "Cloud native timestamps extent=" << extent.width << 'x' << extent.height
                  << " divisor=" << config.resolutionDivisor << " viewSteps=" << config.viewSteps
                  << " lightSteps=" << config.lightSteps << " observations=" << gpuTimes.count()
                  << " warmupFrames=" << o.warmup << " medianMs=" << median << " p95Ms=" << p95
                  << " devicePeakBytes=" << memory.peakAllocatedBytes << '\n';
    }
    for (auto& flight : flights)
        flight.graph.reset();
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    try {
        return run(parse(argc, argv));
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
