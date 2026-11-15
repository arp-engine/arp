#include "editor/viewport/editor_scene_viewport_sprite_renderer.h"

#include "core/diagnostics/diagnostic_error.h"
#include "core/math/quad_geometry.h"
#include "editor/viewport/editor_scene_viewport_sprite_contract.h"
#include "renderer/materials/texture_upload.h"
#include "renderer/shader_package_reflection.h"

#include <algorithm>
#include <array>
#include <limits>

namespace arp::editor {
namespace {

bool hasSuffix(std::string_view value, std::string_view suffix)
{
    return value.size() >= suffix.size() && value.substr(value.size() - suffix.size()) == suffix;
}

bool makeSpritePipelinePackage(const EditorSceneViewportShaderArtifacts& artifacts,
    rhi::TextureFormat colorFormat,
    rhi::TextureFormat depthFormat,
    rhi::ShaderPackageDesc& package,
    rhi::PipelineLayoutDesc& layout,
    rhi::RenderPipelineDesc& pipeline,
    core::pmr::String& diagnostics)
{
    if (!hasSuffix(artifacts.sourcePath, ".slang") || !hasSuffix(artifacts.spirvPath, ".spv")
        || !hasSuffix(artifacts.mslPath, ".metal") || !hasSuffix(artifacts.wgslPath, ".wgsl")
        || !hasSuffix(artifacts.reflectionPath, ".reflection.yaml")) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-ARTIFACT-PATH-INVALID";
        return false;
    }
    package.label = "ARP Editor Viewport Sprite";
    package.slangModulePath = artifacts.sourcePath;
    package.artifacts.spirvPath = artifacts.spirvPath;
    package.artifacts.mslPath = artifacts.mslPath;
    package.artifacts.wgslPath = artifacts.wgslPath;
    package.artifacts.reflectionPath = artifacts.reflectionPath;
    package.entrypoints.push_back(
        {package.slangModulePath, "vertexMain", rhi::ShaderStage::Vertex});
    package.entrypoints.push_back(
        {package.slangModulePath, "fragmentMain", rhi::ShaderStage::Fragment});
    if (!hydrateEditorSceneViewportShaderPackage(package, artifacts, diagnostics)) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-PACKAGE-HYDRATION-FAILED";
        return false;
    }
    const auto& reflection = package.generatedArtifactSet->module().reflection;
    if (!validateEditorSceneViewportSpriteReflection(reflection)) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-REFLECTION-ABI-INVALID";
        return false;
    }
    for (const auto& reflected : reflection.bindings) {
        const auto type = rhi::descriptorTypeFromShaderBinding(reflected.type);
        if (!type) {
            diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-REFLECTION-BINDING-INVALID";
            return false;
        }
        package.reflection.descriptorBindings.push_back({reflected.set,
            reflected.binding,
            *type,
            static_cast<rhi::ShaderStage>(reflected.stageMask),
            reflected.arrayCount,
            reflected.subpassAttachmentIndex,
            reflected.depthTexture});
    }
    layout = rhi::buildPipelineLayoutDescFromShaderReflection(package.reflection);
    if (layout.descriptorSets.size() != 1u || layout.descriptorLayouts.size() != 1u
        || layout.descriptorSets[0].set != 0u || layout.pushConstantRanges.size() != 0u
        || !rhi::validatePipelineLayoutAgainstShaderReflection(layout, package.reflection)
            .success) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-PIPELINE-LAYOUT-INVALID";
        return false;
    }

    pipeline =
        buildEditorSceneViewportSpritePipeline(package.slangModulePath, {colorFormat, depthFormat});
    if (!rhi::validateRenderPipelineState(pipeline).success) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-PIPELINE-STATE-INVALID";
        return false;
    }
    return true;
}

} // namespace

EditorSceneViewportSpriteRenderer::~EditorSceneViewportSpriteRenderer()
{
    if (resources_)
        resources_->removeLifecycleObserver(*this);
}

bool EditorSceneViewportSpriteRenderer::create(rhi::GpuDevice& device,
    resource::ResourceManager& resources,
    const EditorSceneViewportShaderArtifacts& artifacts,
    const std::uint32_t maxInstances,
    const std::uint32_t maxAtlases,
    const std::uint64_t maxUploadBytes,
    core::pmr::String& diagnostics,
    EditorSceneViewportSurfaceProfile profile)
{
    if (device_ || !maxInstances || !maxAtlases || !maxUploadBytes) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-RENDERER-BUDGET-INVALID";
        return false;
    }
    const auto& capabilities = device.capabilities();
    if (capabilities.backend != device.backend() || device.backend() != rhi::Backend::Vulkan
        || !capabilities.core.graphics) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-BACKEND-EXECUTION-UNAVAILABLE";
        return false;
    }
    rhi::ShaderPackageDesc package;
    rhi::PipelineLayoutDesc layoutDesc;
    rhi::RenderPipelineDesc pipelineDesc;
    if (!makeSpritePipelinePackage(artifacts,
            profile.color,
            profile.depth,
            package,
            layoutDesc,
            pipelineDesc,
            diagnostics))
        return false;
    EditorSceneViewportDevicePipelineResources candidate;
    candidate.package = std::move(package);
    auto objectCreation0 = device.createPipelineLayout(layoutDesc);
    candidate.layout = (objectCreation0 ? std::move(objectCreation0).takeValue()
                                        : decltype(std::move(objectCreation0).takeValue()){});
    if (!candidate.layout) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-PIPELINE-LAYOUT-CREATE-FAILED";
        return false;
    }
    pipelineDesc.layout = candidate.layout.get();
    pipelineDesc.shaderPackage = &candidate.package;
    const auto validation = device.validateRenderPipeline(pipelineDesc);
    if (!validation.success) {
        diagnostics = validation.diagnostics;
        return false;
    }
    auto objectCreation1 = device.createRenderPipeline(pipelineDesc);
    candidate.pipeline = (objectCreation1 ? std::move(objectCreation1).takeValue()
                                          : decltype(std::move(objectCreation1).takeValue()){});
    if (!candidate.pipeline) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-PIPELINE-CREATE-FAILED";
        return false;
    }
    if (!createStorage(device, resources, maxInstances, maxAtlases, maxUploadBytes, diagnostics))
        return false;
    pipeline_ = std::move(candidate);
    return true;
}

bool EditorSceneViewportSpriteRenderer::createStorage(rhi::GpuDevice& device,
    resource::ResourceManager& resources,
    std::uint32_t maxInstances,
    std::uint32_t maxAtlases,
    std::uint64_t maxUploadBytes,
    core::pmr::String& diagnostics)
{
    rhi::SamplerDesc samplerDesc;
    samplerDesc.label = "EditorViewportSpriteNearest";
    samplerDesc.minFilter = rhi::SamplerFilter::Nearest;
    samplerDesc.magFilter = rhi::SamplerFilter::Nearest;
    samplerDesc.addressU = rhi::SamplerAddressMode::ClampToEdge;
    samplerDesc.addressV = rhi::SamplerAddressMode::ClampToEdge;
    samplerDesc.addressW = rhi::SamplerAddressMode::ClampToEdge;
    samplerDesc.compareOp = rhi::CompareOp::Never;
    samplerDesc.mipFilter = rhi::SamplerMipFilter::None;
    auto samplerCreation = device.createSampler(samplerDesc);
    if (!samplerCreation) {
        diagnostics = samplerCreation.status().diagnosticId();
        return false;
    }
    auto sampler = std::move(samplerCreation).takeValue();
    if (!sampler) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-SAMPLER-CREATE-FAILED";
        return false;
    }
    const auto instanceBytes =
        static_cast<std::uint64_t>(maxInstances) * sizeof(scene2d::SpriteInstance);
    if (instanceBytes > std::numeric_limits<std::uint32_t>::max()) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-INSTANCE-BUFFER-BUDGET-EXCEEDED";
        return false;
    }
    auto bufferCreation0 = device.createBuffer({"EditorViewportSpriteInstances",
        instanceBytes,
        rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::ShaderRead});
    auto instances = (bufferCreation0 ? std::move(bufferCreation0).takeValue()
                                      : decltype(std::move(bufferCreation0).takeValue()){});
    if (!instances) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-INSTANCE-BUFFER-CREATE-FAILED";
        return false;
    }
    auto bufferCreation1 = device.createBuffer({"EditorSpriteCorners",
        sizeof(core::QuadTriangleTopology::corners),
        rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::ShaderRead});
    auto corners = (bufferCreation1 ? std::move(bufferCreation1).takeValue()
                                    : decltype(std::move(bufferCreation1).takeValue()){});
    if (!corners
        || !device
            .writeBuffer(*corners,
                core::QuadTriangleTopology::corners.data(),
                sizeof(core::QuadTriangleTopology::corners))
            .ok()) {
        diagnostics = "EDITOR-VIEWPORT-SPRITE-CORNERS";
        return false;
    }
    corners_ = std::move(corners);
    device_ = &device;
    resources_ = &resources;
    resources.addLifecycleObserver(*this);
    sampler_ = std::move(sampler);
    instances_ = std::move(instances);
    maxInstances_ = maxInstances;
    maxAtlases_ = maxAtlases;
    maxUploadBytes_ = maxUploadBytes;
    return true;
}

bool EditorSceneViewportSpriteRenderer::prepare(
    const scene2d::SpriteDrawPlan& plan, core::pmr::String& diagnostics)
{
    if (!device_ || !resources_ || !activePipeline() || plan.diagnostic()
        || plan.instances().size() > maxInstances_) {
        diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-PLAN-INVALID";
        return false;
    }
    std::uint64_t stagingBytes = 0u;
    for (const auto& batch : plan.batches()) {
        if (!batch.atlas.ready()) {
            diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-ATLAS-NOT-READY";
            return false;
        }
        if (std::any_of(atlases_.begin(), atlases_.end(), [&](const auto& owner) {
                return owner.source.get() == batch.atlas.get();
            }))
            continue;
        if (atlases_.size() >= maxAtlases_) {
            diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-ATLAS-BUDGET-EXCEEDED";
            return false;
        }
        const auto& image = batch.atlas.get()->image();
        const auto packed = renderer::packRgba8TextureRows(image.rgba8.data(),
            image.rgba8.size(),
            image.width,
            image.height,
            maxUploadBytes_ - stagingBytes);
        if (!packed.success() || packed.pixels.size() > maxUploadBytes_ - stagingBytes) {
            diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-ATLAS-UPLOAD-BUDGET-EXCEEDED";
            return false;
        }
        stagingBytes += packed.pixels.size();
        const auto format =
            image.srgb ? rhi::TextureFormat::Rgba8UnormSrgb : rhi::TextureFormat::Rgba8Unorm;
        AtlasOwner owner;
        owner.source = batch.atlas;
        auto textureCreation0 = device_->createTexture({batch.atlas.id(),
            {image.width, image.height, 1u},
            format,
            rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
            rhi::MemoryUsage::GpuOnly,
            execution_ ? rhi::ResourceState::ShaderRead : rhi::ResourceState::Undefined});
        owner.texture = (textureCreation0 ? std::move(textureCreation0).takeValue()
                                          : decltype(std::move(textureCreation0).takeValue()){});
        if (!owner.texture) {
            diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-ATLAS-TEXTURE-CREATE-FAILED";
            return false;
        }
        renderer::RendererResult uploaded;
        if (execution_) {
            rhi::semantics::ClientTextureUpload upload;
            upload.contractVersion = 1;
            upload.extent = {image.width, image.height, 1};
            upload.bytesPerRow = packed.bytesPerRow;
            upload.bytes = packed.pixels;
            const auto result = execution_->uploadTexture(*owner.texture, upload);
            uploaded = {result.ok(),
                core::pmr::String(
                    result.status().diagnosticIdView(), &core::defaultCpuMemoryResource())};
        } else {
            uploaded = renderer::uploadTextureRgba8(*device_,
                *owner.texture,
                packed.pixels.data(),
                image.width,
                image.height,
                packed.bytesPerRow,
                image.height);
        }
        if (!uploaded.success) {
            diagnostics = uploaded.diagnostics;
            return false;
        }
        auto textureCreation1 = device_->createTextureView(*owner.texture,
            {batch.atlas.id(),
                format,
                rhi::TextureUsage::Sampled,
                rhi::TextureViewDimension::Texture2D});
        owner.view = (textureCreation1 ? std::move(textureCreation1).takeValue()
                                       : decltype(std::move(textureCreation1).takeValue()){});
        auto objectCreation2 =
            device_->createDescriptorArena({"EditorViewportSpriteAtlasArena", 1u, 2u});
        owner.arena = (objectCreation2 ? std::move(objectCreation2).takeValue()
                                       : decltype(std::move(objectCreation2).takeValue()){});
        if (!owner.view || !owner.arena) {
            diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-ATLAS-DESCRIPTOR-CREATE-FAILED";
            return false;
        }
        const auto& layoutDesc = activePipeline()->layout()->desc();
        if (layoutDesc.descriptorSets.size() != 1u || layoutDesc.descriptorLayouts.size() != 1u) {
            diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-ATLAS-LAYOUT-INVALID";
            return false;
        }
        auto descriptorCreation0 = owner.arena->allocateDescriptorSet(
            {"EditorViewportSpriteAtlasSet", layoutDesc.descriptorLayouts.front()});
        owner.set = (descriptorCreation0 ? std::move(descriptorCreation0).takeValue()
                                         : decltype(std::move(descriptorCreation0).takeValue()){});
        if (!owner.set) {
            diagnostics = "ARP-EDITOR-VIEWPORT-SPRITE-ATLAS-SET-ALLOCATE-FAILED";
            return false;
        }
        auto written = owner.set->write({0u,
            rhi::DescriptorType::SampledTexture,
            owner.view->id(),
            rhi::DescriptorResourceKind::TextureView,
            rhi::ResourceState::ShaderRead});
        if (written.success)
            written = owner.set->write({1u,
                rhi::DescriptorType::Sampler,
                sampler_->id(),
                rhi::DescriptorResourceKind::Sampler});
        if (!written.success) {
            diagnostics = written.diagnostics;
            return false;
        }
        atlases_.push_back(std::move(owner));
    }
    return true;
}

bool EditorSceneViewportSpriteRenderer::createOrdered(rhi::GpuDevice& device,
    resource::ResourceManager& resources,
    std::shared_ptr<rhi::RenderPipeline> pipeline,
    std::shared_ptr<rhi::OriginalOrderedGraphicsExecution> execution,
    std::uint32_t maxInstances,
    std::uint32_t maxAtlases,
    std::uint64_t maxUploadBytes,
    core::pmr::String& diagnostics)
{
    if (device_ || !pipeline || !execution || weak_from_this().expired() || !maxInstances
        || !maxAtlases || !maxUploadBytes) {
        diagnostics = "EDITOR-SPRITE-ORDERED-CONFIG";
        return false;
    }
    if (const auto* id = execution->diagnostic(device)) {
        diagnostics = id;
        return false;
    }
    const auto definition = execution->pipelineDefinition(*pipeline);
    if (!definition) {
        diagnostics = definition.status().diagnosticId();
        return false;
    }
    if (!createStorage(device, resources, maxInstances, maxAtlases, maxUploadBytes, diagnostics))
        return false;
    orderedPipeline_ = std::move(pipeline);
    execution_ = std::move(execution);
    atlases_.reserve(maxAtlases);
    return true;
}

bool EditorSceneViewportSpriteRenderer::addPass(render_graph::FrameGraph& graph,
    render_graph::TextureHandle color,
    render_graph::TextureHandle depth,
    const scene2d::SpriteDrawPlan& plan,
    const core::pmr::Vector<scene2d::SpriteInstance>& projected,
    core::pmr::String& diagnostics)
{
    if (!execution_ || !valid() || projected.size() != plan.instances().size()
        || projected.size() > maxInstances_) {
        diagnostics = "EDITOR-SPRITE-ORDERED-PLAN";
        return false;
    }
    if (projected.empty())
        return true;
    if (const auto* id = execution_->resourceReuseDiagnostic(*instances_)) {
        diagnostics = id;
        return false;
    }
    const auto uploaded = device_->writeBuffer(
        *instances_, projected.data(), projected.size() * sizeof(projected[0]));
    if (!uploaded.ok()) {
        diagnostics = uploaded.diagnosticId();
        return false;
    }

    struct Batch {
        const rhi::DescriptorSet* set;
        std::uint32_t first, count;
    };

    core::pmr::Vector<Batch> batches;
    batches.reserve(plan.batches().size());
    auto owner = shared_from_this();
    auto pass = graph.addPass("EditorViewportSprite");
    pass.writeAttachment(
            color, rhi::ResourceState::ColorAttachment, rhi::LoadOp::Load, rhi::StoreOp::Store)
        .writeAttachment(
            depth, rhi::ResourceState::DepthAttachment, rhi::LoadOp::Load, rhi::StoreOp::Store);
    for (auto* buffer : {instances_.get(), corners_.get()})
        pass.access(graph.importBufferRef({owner, buffer}),
            {rhi::ResourceState::ShaderRead,
                rhi::PipelineStage::VertexInput,
                rhi::ResourceAccess::VertexAttributeRead},
            0,
            buffer->desc().sizeBytes);
    for (const auto& batch : plan.batches()) {
        const auto atlas = std::find_if(atlases_.begin(), atlases_.end(), [&](const auto& value) {
            return value.source.get() == batch.atlas.get();
        });
        if (atlas == atlases_.end()) {
            diagnostics = "EDITOR-SPRITE-ORDERED-ATLAS";
            return false;
        }
        pass.read(
            graph.importTextureRef({owner, atlas->texture.get()}), rhi::ResourceState::ShaderRead);
        batches.push_back({atlas->set.get(), batch.first, batch.count});
    }
    const auto extent = graph.texture(color).desc().extent;
    pass.executeRenderPass(
        [owner, batches = std::move(batches), extent](render_graph::RenderPassContext& context) {
            auto& encoder = context.renderPass();
            (encoder.setPipeline(*owner->orderedPipeline_)).status().requireSuccess();
            (encoder.setViewport({0, 0, float(extent.width), float(extent.height), 0, 1}))
                .status()
                .requireSuccess();
            (encoder.setScissor({0, 0, extent.width, extent.height})).status().requireSuccess();
            (encoder.bindVertexBuffer(1, *owner->corners_)).status().requireSuccess();
            for (const auto& batch : batches) {
                (encoder.bindDescriptorSet(0, *batch.set)).status().requireSuccess();
                (encoder.bindVertexBuffer(0,
                     *owner->instances_,
                     std::uint64_t(batch.first) * sizeof(scene2d::SpriteInstance)))
                    .status()
                    .requireSuccess();
                (encoder.draw(core::QuadTriangleTopology::vertexCount, batch.count, 0, 0))
                    .status()
                    .requireSuccess();
            }
        });
    return true;
}

EditorSceneViewportDrawExecutionResult EditorSceneViewportSpriteRenderer::record(
    rhi::GpuTexture& colorTarget,
    rhi::GpuTexture& depthTarget,
    const EditorSceneViewportRect& viewport,
    const scene2d::SpriteDrawPlan& plan,
    const core::pmr::Vector<scene2d::SpriteInstance>& projectedInstances)
{
    if (!device_ || !pipeline_.pipeline || projectedInstances.empty()
        || projectedInstances.size() != plan.instances().size()
        || projectedInstances.size() > maxInstances_ || viewport.width == 0u
        || viewport.height == 0u)
        return {{}, "ARP-EDITOR-VIEWPORT-SPRITE-RECORD-INPUT-INVALID", 0u};
    const auto uploadBytes = projectedInstances.size() * sizeof(scene2d::SpriteInstance);
    if (uploadBytes > maxUploadBytes_)
        return {{}, "ARP-EDITOR-VIEWPORT-SPRITE-UPLOAD-BUDGET-EXCEEDED", 0u};
    // Two transitions, begin/end, pipeline/viewport/scissor/corners and final
    // sampling; each batch binds atlas and instances, then draws.
    constexpr std::uint32_t fixedCommands = 9u;
    constexpr std::uint32_t commandsPerBatch = 3u;
    if (plan.batches().size() > (UINT32_MAX - fixedCommands) / commandsPerBatch)
        return {{}, "ARP-EDITOR-VIEWPORT-SPRITE-RECORDING-BUDGET-RANGE", 0u};
    const auto batches = static_cast<std::uint32_t>(plan.batches().size());
    rhi::CommandEncoderDesc recording{"EditorSceneViewportSprite"};
    recording.maxVertexBufferSlots = 2u; // Instances at zero, corners at one.
    recording.maxRecordedCommandCount = fixedCommands + commandsPerBatch * batches;
    recording.maxDescriptorStorageBytes = 0u;
    // Color/depth/pipeline/corners/instances and atlas view/parent/sampler.
    if (device_->capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
        recording.maxResourceOwners = 5u + 3u * batches;
    const auto write = device_->writeBuffer(*instances_, projectedInstances.data(), uploadBytes);
    if (!write.ok())
        return {{}, write.diagnosticId(), 0u};
    auto objectCreation3 = device_->createCommandEncoder(recording);
    if (!objectCreation3)
        return {{}, objectCreation3.status().diagnosticId(), 0u};
    auto encoder = std::move(objectCreation3).takeValue();
    if (colorTarget.state() != rhi::ResourceState::ColorAttachment) {
        const auto transition = encoder->transition(
            colorTarget, colorTarget.state(), rhi::ResourceState::ColorAttachment);
        if (!transition.ok())
            return {{},
                arp::core::pmr::String(
                    transition.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource()),
                0u};
    }
    if (depthTarget.state() != rhi::ResourceState::DepthAttachment) {
        const auto transition = encoder->transition(
            depthTarget, depthTarget.state(), rhi::ResourceState::DepthAttachment);
        if (!transition.ok())
            return {{},
                arp::core::pmr::String(
                    transition.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource()),
                0u};
    }
    rhi::RenderPassDesc passDesc;
    passDesc.label = "EditorSceneViewportSprite";
    passDesc.colorTargetName = colorTarget.desc().label;
    passDesc.colorAttachments.push_back({"EditorSceneViewportSpriteColor",
        colorTarget.id(),
        colorTarget.desc().format,
        rhi::LoadOp::Load,
        rhi::StoreOp::Store});
    passDesc.hasDepthStencilAttachment = true;
    passDesc.depthStencilAttachment = {"EditorSceneViewportSpriteDepth",
        depthTarget.id(),
        depthTarget.desc().format,
        rhi::LoadOp::Load,
        rhi::StoreOp::Store,
        rhi::LoadOp::DontCare,
        rhi::StoreOp::DontCare,
        1.0f,
        0u,
        false,
        false};
    auto pass = encoder->beginRenderPass(passDesc);
    if (!pass)
        return {{},
            arp::core::pmr::String(
                pass.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource()),
            0u};
    auto status = pass.value()->setPipeline(*pipeline_.pipeline);
    if (status.ok())
        status = pass.value()->setViewport({static_cast<float>(viewport.x),
            static_cast<float>(viewport.y),
            static_cast<float>(viewport.width),
            static_cast<float>(viewport.height),
            0.0f,
            1.0f});
    if (status.ok())
        status = pass.value()->setScissor({static_cast<std::int32_t>(viewport.x),
            static_cast<std::int32_t>(viewport.y),
            viewport.width,
            viewport.height});
    if (status.ok())
        status = pass.value()->bindVertexBuffer(1u, *corners_);
    std::uint32_t drawCount = 0u;
    for (const auto& batch : plan.batches()) {
        const auto atlas = std::find_if(atlases_.begin(), atlases_.end(), [&](const auto& owner) {
            return owner.source.get() == batch.atlas.get();
        });
        if (!status.ok() || atlas == atlases_.end()) {
            if (status.ok())
                status = rhi::CommandValidationResult::failure(
                    "ARP-EDITOR-VIEWPORT-SPRITE-ATLAS-OWNER-MISSING");
            break;
        }
        status = pass.value()->bindDescriptorSet(0u, *atlas->set);
        if (status.ok())
            status = pass.value()->bindVertexBuffer(0u,
                *instances_,
                static_cast<std::uint64_t>(batch.first) * sizeof(scene2d::SpriteInstance));
        if (status.ok())
            status = pass.value()->draw(6u, batch.count, 0u, 0u);
        if (status.ok())
            ++drawCount;
    }
    const auto ended = pass.value()->end();
    if (!status.ok())
        return {{},
            arp::core::pmr::String(
                status.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource()),
            0u};
    if (!ended.ok())
        return {{},
            arp::core::pmr::String(
                ended.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource()),
            0u};
    if (colorTarget.state() != rhi::ResourceState::ShaderRead) {
        const auto transition =
            encoder->transition(colorTarget, colorTarget.state(), rhi::ResourceState::ShaderRead);
        if (!transition.ok())
            return {{},
                arp::core::pmr::String(
                    transition.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource()),
                0u};
    }
    auto commands = encoder->finish();
    if (!commands)
        return {{}, commands.status().diagnosticId(), 0u};
    return {std::move(commands).takeValue(), {}, drawCount};
}

bool EditorSceneViewportSpriteRenderer::beforeResourceUnload(resource::NameView id) noexcept
{
    if (execution_) {
        if (execution_->diagnostic(*device_))
            return false;
        for (const auto& atlas : atlases_)
            if (execution_->resourceReuseDiagnostic(*atlas.texture))
                return false;
    } else if (device_) {
        device_->waitIdle();
    }
    for (auto it = atlases_.begin(); it != atlases_.end(); ++it) {
        if (it->source.id() == id) {
            atlases_.erase(it);
            break;
        }
    }
    return true;
}

bool EditorSceneViewportSpriteRenderer::beforeRetiredResourcesRelease() noexcept
{
    if (execution_) {
        if (execution_->diagnostic(*device_))
            return false;
        for (const auto& atlas : atlases_)
            if (execution_->resourceReuseDiagnostic(*atlas.texture))
                return false;
    } else if (device_) {
        device_->waitIdle();
    }
    return true;
}

} // namespace arp::editor
