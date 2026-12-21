#include "2d/sprite_resources.h"
#include "core/io/filesystem_path.h"
#include "platform/render_system.h"
#include "platform/renderdoc_capture_scope.h"
#include "renderer/materials/texture_upload.h"
#include "renderer/pipeline/basic_forward_contract.h"
#include "renderer/pipeline/basic_forward_pipeline.h"
#include "renderer/postprocess/fxaa_renderer.h"
#include "renderer/scene/render_scene.h"
#include "renderer/scene/render_view.h"
#include "resource/mesh_asset_resources.h"
#include "rhi/gpu_device.h"

#include <charconv>
#include <chrono>
#include <cstdio>
#include <thread>

namespace {
using namespace arp;
constexpr auto meshId = "dd543b6c-a07c-4ade-a271-8a4f1750f53f";
constexpr auto imageId = "00000000-0000-4000-8000-000000000001";
constexpr auto shaderId = "9899157c-684c-4ff4-a52c-dc94d572a293";
constexpr auto materialId = "541705aa-10ef-47cb-86d4-6ac5af089f3c";
constexpr std::uint32_t width = 640, height = 360;
constexpr std::uint64_t imageBudget = 16u * 1024 * 1024;

int fail(const char* id, const char* detail = "")
{
    std::fprintf(stderr, "%s %s\n", id, detail);
    return 1;
}

bool number(const wchar_t* arg, float& output)
{
    const auto text = core::FilePath::utf8(arg);
    auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, output);
    return result.ec == std::errc{} && result.ptr == end && std::isfinite(output);
}

// Static directional light: select once, before recording the graph. The mesh
// remains registered with BasicForward; only lighting varies between views.
const char* selectLight(std::wstring_view name, renderer::BasicForwardLighting& sun)
{
    using namespace renderer;
    constexpr std::uint32_t worldLayer = 1u, mapLayer = 2u;
    RenderScene scene(1);
    RenderSceneUpdateBatch update(1);
    update.revision = 1;
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.properties.layers = worldLayer;
    proxy.properties.frustumCull = false;
    proxy.payload = LightProxy{sun.color, sun.direction, sun.intensity};
    update.upserts.push_back(std::move(proxy));
    if (scene.apply(update) != RenderSceneStatus::Success)
        return "ARP-LIT-PROXY";
    if (name == L"stale") {
        if (scene.apply(update) != RenderSceneStatus::InvalidRevision)
            return "ARP-LIT-UNEXPECTED-REVISION";
        return "ARP-LIT-REVISION";
    }
    RenderView view;
    view.layers = name == L"map" ? mapLayer : worldLayer;
    view.cull = false;
    RenderDrawPacket packet(1);
    if (scene.buildDrawPacket(view, packet) != RenderSceneStatus::Success
        || packet.revision != update.revision)
        return "ARP-LIT-PACKET";
    if (packet.proxies.empty()) {
        sun.lightCount = 0;
        sun.intensity = 0;
        return nullptr;
    }
    const auto* light = std::get_if<LightProxy>(&packet.proxies.front().payload);
    if (!light || light->kind != LightKind::Directional)
        return "ARP-LIT-DIRECTIONAL";
    sun.direction = light->direction;
    sun.color = light->color;
    sun.intensity = light->intensity;
    return nullptr;
}
} // namespace

int wmain(int argc, wchar_t** argv)
try {
    using namespace arp;
    renderer::BasicForwardLighting sun{1, 1, 1, {0, 0, -1}, .75f, {1, 1, 1}, {.25f, .25f, .25f}};
    float red = 1;
    core::pmr::String capturePath;
    bool captureUpload = false;
    bool show = false;
    bool fixture = false, shadows = false;
    std::wstring_view lightView;
    renderer::FxaaSettings fxaa{false};
    bool thresholdSet = false;
    constexpr auto postId = "6b4017d0-56df-4167-9809-8c2c2c53dd8e";
    constexpr auto casterId = "25f1a301-a709-4139-ab6d-63df6bb29179";
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if ((arg == L"--capture" || arg == L"--capture-upload") && i + 1 < argc
            && capturePath.empty()) {
            captureUpload = arg == L"--capture-upload";
            capturePath = core::FilePath::utf8(std::filesystem::absolute(argv[++i]));
        } else if (arg == L"--show")
            show = true;
        else if (arg == L"--fxaa" && !fxaa.enabled)
            fxaa.enabled = true;
        else if (arg == L"--fxaa-threshold" && i + 1 < argc && !thresholdSet) {
            if (!number(argv[++i], fxaa.contrastThreshold) || fxaa.contrastThreshold < 0
                || fxaa.contrastThreshold > 1)
                return fail("ARP-LIT-FXAA-THRESHOLD");
            thresholdSet = true;
        } else if (arg == L"--shadow" && i + 1 < argc && !fixture) {
            const std::wstring_view mode(argv[++i]);
            if (mode != L"off" && mode != L"left" && mode != L"right")
                return fail("ARP-LIT-SHADOW-MODE");
            fixture = true;
            shadows = mode != L"off";
            sun.direction.x = mode == L"right" ? -.75f : .75f;
        } else if (arg == L"--light-view" && i + 1 < argc && lightView.empty()) {
            lightView = argv[++i];
            if (lightView != L"world" && lightView != L"map" && lightView != L"stale")
                return fail("ARP-LIT-VIEW");
        } else if (arg == L"--intensity" && i + 1 < argc) {
            if (!number(argv[++i], sun.intensity))
                return fail("ARP-LIT-INTENSITY");
        } else if (arg == L"--red" && i + 1 < argc) {
            if (!number(argv[++i], red))
                return fail("ARP-LIT-RED");
        } else
            return fail("ARP-LIT-ARGS");
    }

    if (thresholdSet && !fxaa.enabled)
        return fail("ARP-LIT-FXAA-DISABLED");
    if (!lightView.empty()) {
        if (fixture || fxaa.enabled)
            return fail("ARP-LIT-VIEW-FIXTURE");
        if (const auto* issue = selectLight(lightView, sun))
            return fail(issue);
    }
    const auto root = std::filesystem::absolute(argv[0]).parent_path();
    const auto assetsDir = root / "assets";
    resource::ResourceManager resources;
    resource::ResourceLoadContext limits;
    resource::MeshGlbSourceDesc source;
    source.path = core::FilePath::utf8(assetsDir / (fixture ? "shadow.glb" : "plant.glb"));
    source.limits = {.maxSourceBytes = 16u * 1024 * 1024,
        .maxVertices = 65536,
        .maxIndices = 196608,
        .maxPrimitives = 64,
        .strictGeometryOnly = true,
        .maxJsonDepth = 64,
        .maxJsonValues = 100000};
    source.maxImportBytes = limits.maxDecodedBytes = 128u * 1024 * 1024;
    const auto loaded = resources.load<resource::MeshAssetResource>(limits, meshId, source);
    auto geometry = resources.find<resource::MeshAssetResource>(meshId);
    if (!loaded.success || !geometry.ready() || !geometry.get()->mesh())
        return fail("ARP-LIT-MESH", loaded.diagnostics.c_str());
    limits.maxDecodedBytes = imageBudget;
    const auto decoded = resources.load<scene2d::SpriteAtlasResource>(limits,
        imageId,
        core::FilePath::utf8(assetsDir / "atlas.yaml"),
        core::FilePath::utf8(assetsDir / "atlas.png"),
        imageBudget);
    auto atlas = resources.find<scene2d::SpriteAtlasResource>(imageId);
    if (!decoded.success || !atlas.ready() || atlas.get()->image().srgb)
        return fail("ARP-LIT-TEXTURE", decoded.diagnostics.c_str());

    const auto shaders = root / "shaders";
    const auto loadShader = [&](const char* id, const char* module, const char* contract) {
        auto package = core::makeUnique<resource::ShaderPackageResource>();
        package->name = module;
        package->materialInterfaceContract = contract;
        package->materialInterfaceVersion = 1;
        auto path = shaders / module;
        package->slangPath = core::FilePath::utf8(path.replace_extension(".slang"));
        package->spirvPath = core::FilePath::utf8(path.replace_extension(".spv"));
        package->mslPath = core::FilePath::utf8(path.replace_extension(".metal"));
        package->reflectionPath = core::FilePath::utf8(path.replace_extension(".reflection.yaml"));
        package->configureMetadata({id, package->resourceTypeName(), {}, "Contract Complete", {}},
            package->dependencies());
        return resources.loadResource(std::move(package));
    };
    if (shadows) {
        const auto caster = loadShader(casterId, "basic_shadow_depth", "arp/depth/basic-shadow");
        if (!caster.success)
            return fail("ARP-LIT-CASTER", caster.diagnostics.c_str());
    }
    if (fxaa.enabled) {
        const auto loaded = loadShader(postId, "fxaa", "arp/post/fxaa");
        if (!loaded.success)
            return fail("ARP-LIT-FXAA-SHADER", loaded.diagnostics.c_str());
    }
    auto surface = core::makeUnique<resource::MaterialResource>();
    surface->name = "Paint";
    surface->shaderPackageId = shaderId;
    surface->surfaceModel = renderer::kBasicForwardMaterialContract;
    surface->materialContractVersion = 1;
    surface->metallicFactor = 0;
    surface->roughnessFactor = 1;
    surface->baseColorR = red;
    surface->alphaMode = "Opaque";
    surface->doubleSided = true;
    surface->baseColorTextureId = imageId;
    surface->textureBindingCount = 1;
    surface->configureMetadata(
        {materialId, surface->resourceTypeName(), {}, "Contract Complete", {}},
        surface->dependencies());
    const auto loadedShader = loadShader(shaderId,
        shadows ? "basic_shadow_lit" : "basic_forward",
        renderer::kBasicForwardMaterialContract);
    if (!loadedShader.success)
        return fail("ARP-LIT-SHADER", loadedShader.diagnostics.c_str());
    const auto loadedSurface = resources.loadResource(std::move(surface));
    if (!loadedSurface.success)
        return fail("ARP-LIT-MATERIAL", loadedSurface.diagnostics.c_str());
    const auto shader = resources.find<resource::ShaderPackageResource>(shaderId);
    const auto material = resources.find<resource::MaterialResource>(materialId);
    if (!shader.ready() || !material.ready())
        return fail("ARP-LIT-MATERIAL");

    platform::WindowSystem windows;
    if (!windows.initialize().success)
        return fail("ARP-LIT-WINDOW-SYSTEM");
    auto window = windows.createWindow({"Lit Mesh", width, height, !show, true, false, false});
    if (!window.valid())
        return fail("ARP-LIT-WINDOW");
    const rhi::semantics::UploadStagingMetadataBudget staging{1, 65536};
    auto rendering = platform::createDefaultRenderSystem(
        windows, window, "Lit Mesh", rhi::PresentationMode::VSync, nullptr, nullptr, &staging);
    if (!rendering.valid() || !rendering.gpuDevice() || !rendering.swapchain())
        return fail("ARP-LIT-DEVICE", rendering.diagnostics().c_str());

    auto run = [&]() -> int {
        rhi::GpuDevice& device = *rendering.gpuDevice();
        renderer::BasicForwardPipelineDesc config;
        config.contractVersion = config.maxMaterialsPerMesh = config.maxMeshes = 1;
        config.maxSectionsPerFrame = source.limits.maxPrimitives;
        config.frameSlots = renderer::FxaaRenderer::kFxaaDescriptorSetSlots;
        config.maxCpuMetadataBytes = 4u * 1024 * 1024;
        config.quota = core::makeShared<core::CpuMemoryQuota>(config.maxCpuMetadataBytes);
        config.shaderPackageId = shaderId;
        if (shadows)
            config.shadows = renderer::BasicForwardShadowDesc{1,
                512,
                512u * 512 * 4 * config.frameSlots,
                resources.find<resource::ShaderPackageResource>(casterId)};
        constexpr auto inputFormat = rhi::TextureFormat::Rgba8Unorm;
        std::array<core::SharedPtr<rhi::GpuTexture>,
            renderer::FxaaRenderer::kFxaaDescriptorSetSlots>
            colors;
        renderer::FxaaRenderer post(device);
        if (fxaa.enabled) {
            const auto shaderResource = resources.find<resource::ShaderPackageResource>(postId);
            if (!shaderResource.ready())
                return fail("ARP-LIT-FXAA-SHADER");
            const auto ready = post.create(
                {shaderResource.get()->slangPath, rendering.colorFormat(), {width, height}});
            if (!ready.success)
                return fail("ARP-LIT-FXAA-SHADER", ready.diagnostics.c_str());
            static_assert(std::uint64_t(width) * height * 4 * colors.size() <= imageBudget);
            for (std::uint32_t slot = 0; slot < colors.size(); ++slot) {
                auto color = device.createTexture({"LitColor",
                    {width, height, 1},
                    inputFormat,
                    rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled,
                    rhi::MemoryUsage::GpuOnly,
                    rhi::ResourceState::Undefined});
                if (!color)
                    return fail("ARP-LIT-FXAA-COLOR", color.status().diagnosticId());
                colors[slot] = core::shareUnique(std::move(color).takeValue());
                const auto bound = post.prepareInput(slot, *colors[slot]);
                if (!bound.success)
                    return fail("ARP-LIT-FXAA-BIND", bound.diagnostics.c_str());
            }
        }
        renderer::BasicForwardRenderPipeline pipeline(config);
        const auto created =
            pipeline.createGraph({device,
                                     fxaa.enabled ? inputFormat : rendering.colorFormat(),
                                     rhi::TextureFormat::D32Float,
                                     {width, height}},
                shader);
        if (!created.success)
            return fail("ARP-LIT-PIPELINE", created.diagnostics.c_str());

        const auto& bitmap = atlas.get()->image();
        auto packed = renderer::packRgba8TextureRows(
            bitmap.rgba8.data(), bitmap.rgba8.size(), bitmap.width, bitmap.height, imageBudget);
        if (!packed.success())
            return fail("ARP-LIT-ROWS");
        auto texture = device.createTexture({"Paint",
            {bitmap.width, bitmap.height, 1},
            rhi::TextureFormat::Rgba8Unorm,
            rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
            rhi::MemoryUsage::GpuOnly,
            rhi::ResourceState::Undefined});
        if (!texture)
            return fail("ARP-LIT-IMAGE", texture.status().diagnosticId());
        renderer::BasicForwardMaterialBinding binding{
            material.get(), imageId, core::shareUnique(std::move(texture).takeValue())};
        renderer::BasicWorldMeshProfile profile{1,
            true,
            renderer::BasicWorldMeshIndexPolicy::Uint16Exact,
            65536,
            196608,
            64,
            1,
            1,
            65536 * sizeof(assets::MeshVertex),
            196608 * sizeof(std::uint16_t)};
        std::uint32_t mesh;
        auto ambient = sun;
        ambient.lightCount = 0;
        ambient.intensity = 0;
        const auto registered = pipeline.registerMesh(*geometry.get()->mesh(),
            profile,
            {&binding, 1},
            *shader.get(),
            shaderId,
            ambient,
            mesh);
        if (!registered.success)
            return fail("ARP-LIT-BIND", registered.diagnostics.c_str());

        renderer::BasicForwardFrame frame;
        frame.meshes = {&mesh, 1};
        frame.clear = {0, 0, 0, 1};
        frame.viewProjection = core::multiply(core::perspective(45, float(width) / height, .1f, 20),
            fixture ? core::lookAt({0, 0, 2}, {0, 0, 0})
                    : core::lookAt({1.875f, .5f, 2}, {1.875f, .5f, 0}));
        if (shadows) {
            // One texel of light-space depth bias, normalized to the 40-unit clip range.
            constexpr renderer::ShadowFrustumDesc frustum{1.5f, 150, 190};
            const auto bias = 2 * frustum.halfExtent / config.shadows->resolution
                / (frustum.farPlane - frustum.nearPlane);
            frame.shadowView = renderer::BasicForwardShadowView{{0, 0, 0}, frustum, bias};
        }
        render_graph::FrameGraph graph(
            device, nullptr, render_graph::FrameGraph::BarrierTracing::Disabled);
        const auto geometryPasses = shadows ? 2u : 1u;
        graph.reserveBuildStorage(
            2 + geometryPasses + fxaa.enabled, 3, 1 + geometryPasses + fxaa.enabled);
        platform::RenderDocCaptureScope capture;
        platform::WindowEventBatch events;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (show || frame.frameIndex < 3) {
            events.clear();
            windows.pumpEvents(events);
            for (const auto& event : events.windowEvents)
                if (event.type == platform::WindowEventType::CloseRequested)
                    return 0;
            if (window.pixelWidth() != width || window.pixelHeight() != height)
                return fail("ARP-LIT-EXTENT");
            if (!show && std::chrono::steady_clock::now() > deadline)
                return fail("ARP-LIT-TIMEOUT");
            if (!pipeline.frameInputsReady(frame.frameIndex)) {
                std::this_thread::yield();
                continue;
            }
            const bool uploadPaint = frame.frameIndex == 0;
            const bool capturing =
                frame.frameIndex == (captureUpload ? 0u : 1u) && !capturePath.empty();
            if (capturing && !capture.begin(capturePath))
                return fail("ARP-LIT-CAPTURE-BEGIN");
            const auto acquired = rendering.swapchain()->acquireNextFrame();
            if (!acquired.success)
                return fail("ARP-LIT-ACQUIRE");
            auto image = rendering.swapchain()->acquiredImage(acquired);
            if (!image.success || !image.texture)
                return fail("ARP-LIT-TARGET");
            graph.resetForNextFrame();
            rhi::CommandEncoderDesc recording{"LitMesh"};
            recording.maxVertexBufferSlots = 1;
            recording.maxIndexContentObservations = config.maxSectionsPerFrame * geometryPasses;
            recording.maxIndexContentMetadataBytes =
                rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(
                    recording.maxIndexContentObservations);
            // Pass/transition commands plus per-section state, descriptors and indexed draw.
            // FXAA: fullscreen draw, pipeline, viewport, scissor, set, push,
            // pass begin/end, two extra transitions for the intermediate image.
            recording.maxRecordedCommandCount =
                (16 + 10 * config.maxSectionsPerFrame) * geometryPasses + (fxaa.enabled ? 10 : 0)
                + (uploadPaint ? 5 : 0);
            if (device.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
                recording.maxResourceOwners = (4 + 8 * config.maxSectionsPerFrame) * geometryPasses
                    + (fxaa.enabled ? 5 : 0) + (uploadPaint ? 2 : 0);
            if (uploadPaint) {
                // One staging request, transfer begin/end and up to two texture transitions.
                recording.maxStagingUploads = 1;
                recording.maxStagingUploadMetadataBytes =
                    rhi::CommandEncoderDesc::stagingUploadMetadataBytesRequired(
                        recording.maxStagingUploads);
            }
            graph.setCommandEncoderDesc(std::move(recording));
            const auto target = graph.importSwapchainTexture(std::move(image.texture), image.ref);
            if (uploadPaint) {
                // BasicForward imports this same texture for ShaderRead. The graph owns both barriers.
                const auto paint = graph.importTextureRef(binding.linearStraightAlphaTexture);
                auto copy = graph.addPass("PaintUpload").kind(render_graph::PassKind::Copy);
                copy.write(paint, rhi::ResourceState::CopyDst);
                copy.execute([&binding, &packed](render_graph::RenderContext& context) {
                    const auto& image = *binding.linearStraightAlphaTexture;
                    rhi::UploadTextureDesc request;
                    request.label = "PaintUpload";
                    request.destinationTexture = image.id();
                    request.extent = image.desc().extent;
                    request.format = image.desc().format;
                    request.subresources = rhi::defaultTextureSubresourceRange(image.desc());
                    request.bytesPerRow = packed.bytesPerRow;
                    request.rowsPerImage = request.extent.height;
                    request.pixelData = packed.pixels.data();
                    request.pixelDataSize = static_cast<std::uint32_t>(packed.pixels.size());
                    request.backendOwnedStaging = true;
                    auto transfer = context.commands().beginTransferPass({"PaintUpload"});
                    transfer.status().requireSuccess();
                    transfer.value()->uploadTexture(request).status().requireSuccess();
                    transfer.value()->end().status().requireSuccess();
                });
            }
            // Frame zero uses the registered ambient light; later frames override it.
            if (fixture || frame.frameIndex)
                frame.lighting = sun;
            // frameInputsReady above guards the same slot through whole-graph completion.
            const auto slot = static_cast<std::uint32_t>(frame.frameIndex % config.frameSlots);
            const auto lit = fxaa.enabled ? graph.importTextureRef(colors[slot]) : target;
            const auto added = pipeline.addPass(graph, lit, frame);
            if (!added.success)
                return fail("ARP-LIT-PASS", added.diagnostics.c_str());
            if (fxaa.enabled) {
                const auto filtered = post.addPass(graph, lit, target, slot, fxaa);
                if (!filtered.success)
                    return fail("ARP-LIT-FXAA-PASS", filtered.diagnostics.c_str());
            }
            graph.execute();
            if (uploadPaint)
                packed = {};
            if (!graph.submissionCompletion()
                || !rendering.swapchain()
                    ->present(acquired, {graph.submissionCompletion()})
                    .success)
                return fail("ARP-LIT-PRESENT");
            if (capturing && !capture.end())
                return fail("ARP-LIT-CAPTURE-END");
            ++frame.frameIndex;
        }
        if (fxaa.enabled) {
            std::printf(
                "{\"pass\":\"Fxaa\",\"frames\":%llu,\"shadowPasses\":%d,\"threshold\":%g}\n",
                static_cast<unsigned long long>(frame.frameIndex),
                int(shadows),
                fxaa.contrastThreshold);
            return 0;
        }
        if (fixture) {
            std::printf(
                "{\"pass\":\"BasicForwardLambert\",\"frames\":%llu,\"shadowPasses\":%d,\"directionX\":%g}\n",
                static_cast<unsigned long long>(frame.frameIndex),
                int(shadows),
                sun.direction.x);
            return 0;
        }
        std::printf(
            "{\"pass\":\"BasicForwardLambert\",\"frames\":%llu,\"sections\":%zu,\"intensity\":%g,\"red\":%g",
            static_cast<unsigned long long>(frame.frameIndex),
            geometry.get()->mesh()->submeshes.size(),
            sun.intensity,
            red);
        if (!lightView.empty())
            std::printf(",\"visibleLights\":%u", sun.lightCount);
        std::puts("}");
        return 0;
    };
    int status;
    try {
        status = run();
    } catch (const std::exception& error) {
        status = fail("ARP-LIT-GRAPH", error.what());
    }
    rhi::semantics::ShutdownDrainRequest drain;
    drain.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const auto drained = rendering.drainGpuForShutdown(drain);
    return drained.completed() ? status : fail("ARP-LIT-DRAIN", drained.diagnosticId.c_str());
} catch (const std::exception& error) {
    return fail("ARP-LIT-EXCEPTION", error.what());
}
