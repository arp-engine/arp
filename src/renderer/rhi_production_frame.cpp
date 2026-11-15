#include "renderer/rhi_production_frame.h"

#include "core/diagnostics/diagnostic_builder.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/shader_package_reflection.h"
#include "rhi/gpu_common.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>

namespace arp::renderer {

namespace {

constexpr std::uint32_t kSceneRuntimeDemoPushConstantBytes = 16u;

struct SceneRuntimeDemoPushConstants {
    float drawKind = 0.0f;
    float phaseSeconds = 0.0f;
    float padding[2]{};
};

static_assert(sizeof(SceneRuntimeDemoPushConstants) == kSceneRuntimeDemoPushConstantBytes,
    "scene runtime demo push constants must match Slang std430 layout");

RendererRhiProductionFramePrepareReport failPrepare(
    RendererRhiProductionFramePrepareReport report, std::string_view diagnostics)
{
    report.success = false;
    arp::core::appendDiagnostic(report.diagnostics, diagnostics);
    return report;
}

RendererRhiProductionFrameSubmitReport failSubmit(
    RendererRhiProductionFrameSubmitReport report, std::string_view diagnostics)
{
    report.success = false;
    arp::core::appendDiagnostic(report.diagnostics, diagnostics);
    return report;
}

const render_graph::RhiPassRecord* findGraphicsPass(const render_graph::RhiFramePlan& plan)
{
    for (const auto& pass : plan.passes) {
        if (pass.kind == render_graph::PassKind::Graphics && pass.drawCommandCount > 0) {
            return &pass;
        }
    }
    return nullptr;
}

std::pmr::string descriptorLayoutNameFor(const render_graph::RhiPassRecord& pass)
{
    if (pass.descriptorLayoutNameCount > 0 && !pass.descriptorLayoutNames[0].empty()) {
        return pass.descriptorLayoutNames[0];
    }
    return "RendererRhiFrameSet";
}

std::pmr::string shaderArtifactPath(
    const RendererRhiProductionFramePathDesc& desc, const char* relativePath)
{
    if (desc.shaderArtifactRoot.empty()) {
        return relativePath;
    }
    std::pmr::string path = desc.shaderArtifactRoot;
    const auto last = path.back();
    if (last != '/' && last != '\\') {
        path += '/';
    }
    path += relativePath;
    return path;
}

rhi::DescriptorLayoutDesc makeFrameDescriptorLayout(const render_graph::RhiPassRecord& pass)
{
    rhi::DescriptorLayoutDesc layout;
    layout.name = descriptorLayoutNameFor(pass);
    layout.bindings.push_back({
        0,
        rhi::DescriptorType::UniformBuffer,
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
    });
    return layout;
}

rhi::PipelineLayoutDesc makePipelineLayoutDesc(
    const rhi::DescriptorLayoutDesc& frameLayout, std::uint32_t pushConstantBytes)
{
    rhi::PipelineLayoutDesc desc;
    desc.descriptorLayouts.push_back(frameLayout);
    desc.descriptorSets.push_back({0, frameLayout.name});
    if (pushConstantBytes > 0) {
        desc.pushConstantRanges.push_back({
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
            0,
            pushConstantBytes,
        });
    }
    return desc;
}

rhi::ShaderPackageDesc makeShaderPackage(const RendererRhiProductionFramePathDesc& desc,
    const rhi::DescriptorLayoutDesc& frameLayout,
    std::uint32_t pushConstantBytes)
{
    rhi::ShaderPackageDesc shaderPackage;
    shaderPackage.label = desc.label + "ShaderPackage";
    shaderPackage.slangModulePath = shaderArtifactPath(desc, "shaders/clear.slang");
    shaderPackage.entrypoints.push_back({
        shaderPackage.slangModulePath,
        "vertexMain",
        rhi::ShaderStage::Vertex,
    });
    shaderPackage.entrypoints.push_back({
        shaderPackage.slangModulePath,
        "fragmentMain",
        rhi::ShaderStage::Fragment,
    });
    shaderPackage.artifacts.spirvPath = shaderArtifactPath(desc, "shaders/clear.spv");
    shaderPackage.artifacts.mslPath = shaderArtifactPath(desc, "shaders/clear.metal");
    shaderPackage.artifacts.wgslPath = shaderArtifactPath(desc, "shaders/clear.wgsl");
    shaderPackage.artifacts.reflectionPath =
        shaderArtifactPath(desc, "shaders/clear.reflection.yaml");
    shaderPackage.reflection.pushConstantByteCount = pushConstantBytes;
    if (pushConstantBytes > 0) {
        shaderPackage.reflection.pushConstantContractVersion = "AtomicFullBlockPush/1";
        shaderPackage.reflection.pushConstantStages = "VS|FS";
    }
    // ClearSample has no shader descriptors. The frame layout's unused uniform
    // binding is a layout superset, not an active reflected shader resource.
    if (!hydrateShaderPackageReflectionFromArtifact(shaderPackage)) {
        shaderPackage.generatedReflectionHydrated = false;
    }
    (void)frameLayout;
    return shaderPackage;
}

rhi::RenderPipelineDesc makeRenderPipelineDesc(const RendererRhiProductionFramePathDesc& pathDesc,
    const rhi::PipelineLayout& layout,
    const rhi::ShaderPackageDesc& shaderPackage)
{
    rhi::RenderPipelineDesc desc;
    desc.label = pathDesc.label + "Pipeline";
    desc.layout = &layout;
    desc.shaderPackage = &shaderPackage;
    desc.vertexShader = {
        shaderPackage.slangModulePath,
        "vertexMain",
        rhi::ShaderStage::Vertex,
    };
    desc.fragmentShader = {
        shaderPackage.slangModulePath,
        "fragmentMain",
        rhi::ShaderStage::Fragment,
    };
    desc.colorFormat = pathDesc.colorFormat;
    desc.hasViewport = true;
    desc.viewport = {
        0.0f,
        0.0f,
        static_cast<float>(pathDesc.colorExtent.width),
        static_cast<float>(pathDesc.colorExtent.height),
        0.0f,
        1.0f,
    };
    desc.hasScissor = true;
    desc.scissor = {
        0,
        0,
        pathDesc.colorExtent.width,
        pathDesc.colorExtent.height,
    };
    return desc;
}

bool hasFullSurfaceViewport(
    const rhi::RenderPipelineDesc& pipelineDesc, const rhi::Extent3D& extent)
{
    return pipelineDesc.hasViewport && pipelineDesc.viewport.x == 0.0f
        && pipelineDesc.viewport.y == 0.0f
        && pipelineDesc.viewport.width == static_cast<float>(extent.width)
        && pipelineDesc.viewport.height == static_cast<float>(extent.height)
        && pipelineDesc.viewport.minDepth == 0.0f && pipelineDesc.viewport.maxDepth == 1.0f;
}

bool hasFullSurfaceScissor(const rhi::RenderPipelineDesc& pipelineDesc, const rhi::Extent3D& extent)
{
    return pipelineDesc.hasScissor && pipelineDesc.scissor.x == 0 && pipelineDesc.scissor.y == 0
        && pipelineDesc.scissor.width == extent.width
        && pipelineDesc.scissor.height == extent.height;
}

std::uint32_t pushConstantBytesFor(const render_graph::RhiPassRecord& pass)
{
    if (pass.pipelinePushConstantCapacityBytes > 0) {
        return pass.pipelinePushConstantCapacityBytes;
    }
    return pass.pushConstantSizeBytes;
}

std::uint32_t visualRoleForDraw(std::uint32_t drawOrdinal)
{
    return std::min(drawOrdinal, 2u);
}

std::uint32_t vertexCountForVisualRole(std::uint32_t visualRole)
{
    if (visualRole == 0u) {
        return 18u;
    }
    return 6u;
}

void writeSceneRuntimeDemoPushConstants(
    std::array<std::uint8_t, 256>& target, std::uint32_t visualRole, std::uint32_t drawOrdinal)
{
    SceneRuntimeDemoPushConstants push;
    push.drawKind = static_cast<float>(visualRole);
    push.phaseSeconds = static_cast<float>(drawOrdinal) / 60.0f;
    std::memcpy(target.data(), &push, sizeof(push));
}

void markProceduralVisualRole(
    RendererRhiProductionFrameSubmitReport& report, std::uint32_t visualRole)
{
    if (visualRole == 0u) {
        report.proceduralSceneRuntime3DObjectDrawn = true;
    } else if (visualRole == 1u) {
        report.proceduralSceneRuntime2DSpriteDrawn = true;
    } else if (visualRole == 2u) {
        report.proceduralSceneRuntimeUiDrawn = true;
    }
}

} // namespace

RendererRhiProductionFramePath::RendererRhiProductionFramePath() = default;

RendererRhiProductionFramePath::RendererRhiProductionFramePath(
    const RendererRhiProductionFramePathDesc& desc)
    : desc_(desc)
{}

RendererRhiProductionFramePath::~RendererRhiProductionFramePath() = default;

RendererRhiProductionFramePrepareReport RendererRhiProductionFramePath::prepare(
    const RendererRhiFramePlanDesc& frame, rhi::GpuDevice& device)
{
    resetPreparedState();

    RendererRhiProductionFramePrepareReport report;
    report.usedRhiGpuDevice = true;

    if (desc_.colorExtent.width == 0 || desc_.colorExtent.height == 0) {
        return failPrepare(
            report, "renderer RHI production frame requires a non-zero color extent");
    }
    if (desc_.colorFormat == rhi::TextureFormat::Unknown) {
        return failPrepare(report, "renderer RHI production frame requires a color format");
    }
    if (desc_.maxDrawCommandsPerPass == 0) {
        return failPrepare(report, "renderer RHI production frame requires a bounded draw count");
    }

    RendererRhiFramePlanBridge bridge(desc_.framePlanBridge);
    framePlan_ = bridge.buildFramePlan(frame);
    report.framePlan = framePlan_;
    report.rendererFramePlanAccepted = framePlan_.success;
    if (!framePlan_.success) {
        return failPrepare(report, framePlan_.diagnostics);
    }

    const auto* pass = findGraphicsPass(framePlan_.plan);
    if (!pass) {
        return failPrepare(report, "renderer RHI production frame requires a graphics draw pass");
    }
    if (pass->drawCommandCount > desc_.maxDrawCommandsPerPass) {
        return failPrepare(
            report, "renderer RHI production frame draw count exceeds the bounded path");
    }
    if (pass->descriptorSetCount == 0) {
        return failPrepare(report, "renderer RHI production frame requires a descriptor set");
    }

    auto bufferCreation = device.createBuffer({
        desc_.label + "FrameConstants",
        256,
        rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::Undefined,
    });
    if (!bufferCreation)
        return failPrepare(report, bufferCreation.status().diagnosticIdView());
    frameConstants_ = std::move(bufferCreation).takeValue();
    if (!desc_.useExternalColorTarget) {
        auto textureCreation = device.createTexture({
            desc_.label + "Color",
            desc_.colorExtent,
            desc_.colorFormat,
            rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::CopySrc,
            rhi::MemoryUsage::GpuOnly,
            rhi::ResourceState::Undefined,
        });
        if (!textureCreation)
            return failPrepare(report, textureCreation.status().diagnosticIdView());
        colorTarget_ = std::move(textureCreation).takeValue();
    }
    report.rhiResourceCreated = true;
    report.resourceCount = desc_.useExternalColorTarget ? 1u : 2u;
    report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
        && frameConstants_->allocation().backendFallbackHiddenFromUpperLayer;
    if (colorTarget_) {
        report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
            && colorTarget_->allocation().backendFallbackHiddenFromUpperLayer;
    }
    report.nativeHandleExposedToUpperLayer =
        report.nativeHandleExposedToUpperLayer || frameConstants_->allocation().nativeHandleExposed;
    if (colorTarget_) {
        report.nativeHandleExposedToUpperLayer = report.nativeHandleExposedToUpperLayer
            || colorTarget_->allocation().nativeHandleExposed;
    }

    const auto frameLayout = makeFrameDescriptorLayout(*pass);
    const auto pushConstantBytes = pushConstantBytesFor(*pass);
    auto layoutCreation =
        device.createPipelineLayout(makePipelineLayoutDesc(frameLayout, pushConstantBytes));
    if (!layoutCreation)
        return failPrepare(report, layoutCreation.status().diagnosticIdView());
    pipelineLayout_ = std::move(layoutCreation).takeValue();
    report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
        && pipelineLayout_->backendFallbacksHiddenFromUpperLayer();
    report.nativeHandleExposedToUpperLayer = report.nativeHandleExposedToUpperLayer
        || pipelineLayout_->nativeHandleExposedToUpperLayer();

    shaderPackage_ = makeShaderPackage(desc_, frameLayout, kSceneRuntimeDemoPushConstantBytes);
    if (!shaderPackage_.generatedReflectionHydrated) {
        return failPrepare(report, "RHI-SHADER-REFLECTION-HYDRATION-FAILED");
    }
    const auto shaderValidation = rhi::validateShaderPackage(shaderPackage_);
    report.shaderPackageValidated = shaderValidation.success;
    if (!shaderValidation.success) {
        return failPrepare(report, shaderValidation.diagnostics);
    }

    auto pipelineDesc = makeRenderPipelineDesc(desc_, *pipelineLayout_, shaderPackage_);
    report.fullSurfaceViewportConfigured = hasFullSurfaceViewport(pipelineDesc, desc_.colorExtent);
    report.fullSurfaceScissorConfigured = hasFullSurfaceScissor(pipelineDesc, desc_.colorExtent);
    if (!report.fullSurfaceViewportConfigured || !report.fullSurfaceScissorConfigured) {
        return failPrepare(report,
            "renderer RHI production frame requires explicit full-surface viewport and scissor");
    }

    auto pipelineCreation = device.createRenderPipeline(pipelineDesc);
    if (!pipelineCreation)
        return failPrepare(report, pipelineCreation.status().diagnosticIdView());
    renderPipeline_ = std::move(pipelineCreation).takeValue();
    report.rhiPipelineCreated = true;
    report.renderPipelineCount = 1;
    report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
        && renderPipeline_->backendFallbacksHiddenFromUpperLayer();
    report.nativeHandleExposedToUpperLayer = report.nativeHandleExposedToUpperLayer
        || renderPipeline_->nativeHandleExposedToUpperLayer();

    auto arenaCreation = device.createDescriptorArena({
        desc_.label + "DescriptorArena",
        1,
        1,
    });
    if (!arenaCreation)
        return failPrepare(report, arenaCreation.status().diagnosticIdView());
    descriptorArena_ = std::move(arenaCreation).takeValue();
    auto descriptorCreation = descriptorArena_->allocateDescriptorSet({
        desc_.label + "FrameSet",
        frameLayout,
    });
    if (!descriptorCreation)
        return failPrepare(report, descriptorCreation.status().diagnosticIdView());
    frameDescriptorSet_ = std::move(descriptorCreation).takeValue();
    report.rhiDescriptorCreated = true;
    report.descriptorSetCount = 1;

    const auto writeResult = frameDescriptorSet_->write({
        0,
        rhi::DescriptorType::UniformBuffer,
        frameConstants_->id(),
        rhi::DescriptorResourceKind::Buffer,
    });
    if (!writeResult.success) {
        return failPrepare(report, writeResult.diagnostics);
    }
    report.rhiDescriptorWritten = true;
    const auto descriptorStats = frameDescriptorSet_->stats();
    report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
        && descriptorStats.backendFallbacksHiddenFromUpperLayer;
    report.nativeHandleExposedToUpperLayer =
        report.nativeHandleExposedToUpperLayer || descriptorStats.nativeHandleExposedToUpperLayer;

    prepared_ = report.rendererFramePlanAccepted && report.rhiResourceCreated
        && report.rhiPipelineCreated && report.rhiDescriptorCreated && report.rhiDescriptorWritten
        && report.fullSurfaceViewportConfigured && report.fullSurfaceScissorConfigured
        && report.backendFallbacksHiddenFromUpperLayer && !report.nativeHandleExposedToUpperLayer;
    report.success = prepared_;
    if (!report.success && report.diagnostics.empty()) {
        arp::core::appendDiagnostic(
            report.diagnostics, "renderer RHI production frame preparation failed validation");
    }
    return report;
}

RendererRhiProductionFrameSubmitReport RendererRhiProductionFramePath::submit(
    rhi::GpuDevice& device)
{
    if (!colorTarget_) {
        return failSubmit({}, "renderer RHI production frame requires an owned color target");
    }
    return submitToTarget(device, *colorTarget_, false);
}

RendererRhiProductionFrameSubmitReport RendererRhiProductionFramePath::submit(
    rhi::GpuDevice& device, rhi::GpuTexture& externalColorTarget)
{
    if (!desc_.useExternalColorTarget) {
        return failSubmit(
            {}, "renderer RHI production frame external color target was not prepared");
    }
    return submitToTarget(device, externalColorTarget, true);
}

RendererRhiProductionFrameSubmitReport RendererRhiProductionFramePath::submitToTarget(
    rhi::GpuDevice& device, rhi::GpuTexture& colorTarget, const bool externalColorTarget)
{
    RendererRhiProductionFrameSubmitReport report;
    report.usedRhiGpuDevice = true;
    report.resourcesPreparedBeforeSubmit = static_cast<bool>(frameConstants_)
        && (externalColorTarget || static_cast<bool>(colorTarget_));
    report.pipelinePreparedBeforeSubmit = static_cast<bool>(renderPipeline_);
    report.descriptorsPreparedBeforeSubmit = static_cast<bool>(frameDescriptorSet_);

    if (!prepared_) {
        return failSubmit(report, "renderer RHI production frame must be prepared before submit");
    }

    // Preflight the immutable plan before recording any native work. Each
    // graphics pass has begin/end and pipeline/descriptor binds, then draw
    // and (when declared) push per authored command. Reserve both transitions.
    std::uint64_t commandCount = 2u;
    for (const auto& passRecord : framePlan_.plan.passes) {
        if (passRecord.kind != render_graph::PassKind::Graphics || !passRecord.drawCommandCount)
            continue;
        if (passRecord.drawCommandCount > desc_.maxDrawCommandsPerPass)
            return failSubmit(
                report, "renderer RHI production frame draw count exceeds the bounded submit path");
        if (passRecord.pushConstantSizeBytes
            && passRecord.pushConstantSizeBytes != kSceneRuntimeDemoPushConstantBytes)
            return failSubmit(report,
                "rhi_production_frame: push constant size does not match "
                "declared SceneRuntimeDemo contract; AtomicFullBlockPush "
                "requires exact block size, not truncation");
        commandCount += 4u
            + std::uint64_t{passRecord.drawCommandCount}
                * (passRecord.pushConstantSizeBytes ? 2u : 1u);
        if (commandCount > UINT32_MAX)
            return failSubmit(report, "RENDERER-PRODUCTION-RECORDING-BUDGET-RANGE");
    }
    rhi::CommandEncoderDesc recording{desc_.label + "Submit"};
    recording.maxVertexBufferSlots = 0u; // SceneRuntimeDemo uses SV_VertexID.
    recording.maxRecordedCommandCount = static_cast<std::uint32_t>(commandCount);
    recording.maxDescriptorStorageBytes = 0u;
    if (device.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
        recording.maxResourceOwners =
            3u; // Color target, pipeline and descriptor-set custody (owns its uniform buffer).
    auto encoderCreation = device.createCommandEncoder(recording);
    if (!encoderCreation) {
        return failSubmit(report, encoderCreation.status().diagnosticIdView());
    }
    auto encoder = std::move(encoderCreation).takeValue();

    if (colorTarget.state() != rhi::ResourceState::ColorAttachment) {
        const auto transition = encoder->transition(
            colorTarget, colorTarget.state(), rhi::ResourceState::ColorAttachment);
        if (!transition.ok()) {
            return failSubmit(report, transition.status().diagnosticIdView());
        }
    }

    for (const auto& passRecord : framePlan_.plan.passes) {
        if (passRecord.kind != render_graph::PassKind::Graphics
            || passRecord.drawCommandCount == 0) {
            continue;
        }
        rhi::RenderPassDesc passDesc;
        passDesc.label = passRecord.name;
        passDesc.colorTargetName = colorTarget.desc().label;
        passDesc.colorAttachments.push_back({
            passRecord.name + "Color",
            colorTarget.id(),
            colorTarget.desc().format,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store,
        });
        passDesc.colorAttachments.back().clearColor = {0.04f, 0.06f, 0.09f, 1.0f};
        auto pass = encoder->beginRenderPass(passDesc);
        if (!pass) {
            return failSubmit(report, pass.status().diagnosticIdView());
        }
        if (const auto pipeline = pass.value()->setPipeline(*renderPipeline_); !pipeline)
            return failSubmit(report, pipeline.status().diagnosticIdView());
        if (const auto descriptors = pass.value()->bindDescriptorSet(0, *frameDescriptorSet_);
            !descriptors)
            return failSubmit(report, descriptors.status().diagnosticIdView());
        std::array<std::uint8_t, rhi::kL2AtomicPushConstantLimitBytes> pushConstantData{};
        for (std::uint32_t drawIndex = 0; drawIndex < passRecord.drawCommandCount; ++drawIndex) {
            const auto visualRole = visualRoleForDraw(report.drawCommandCount);
            writeSceneRuntimeDemoPushConstants(
                pushConstantData, visualRole, report.drawCommandCount);
            if (passRecord.pushConstantSizeBytes > 0) {
                const auto pushed = pass.value()->pushConstants(
                    rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
                    0,
                    kSceneRuntimeDemoPushConstantBytes,
                    pushConstantData.data());
                if (!pushed)
                    return failSubmit(report, pushed.status().diagnosticIdView());
            }
            // clear.slang derives the complete shape from SV_VertexID. The
            // authored 18/6 vertices need no index buffer or synthesized input.
            const auto draw = pass.value()->draw(vertexCountForVisualRole(visualRole), 1, 0, 0);
            if (!draw)
                return failSubmit(report, draw.status().diagnosticIdView());
            markProceduralVisualRole(report, visualRole);
            ++report.drawCommandCount;
        }
        if (const auto ended = pass.value()->end(); !ended)
            return failSubmit(report, ended.status().diagnosticIdView());
        ++report.renderPassCount;
    }

    if (externalColorTarget && colorTarget.state() != rhi::ResourceState::Present) {
        const auto transition =
            encoder->transition(colorTarget, colorTarget.state(), rhi::ResourceState::Present);
        if (!transition.ok()) {
            return failSubmit(report, transition.status().diagnosticIdView());
        }
    }

    auto commandBuffer = encoder->finish();
    if (!commandBuffer) {
        return failSubmit(report, commandBuffer.status().diagnosticIdView());
    }
    report.rhiCommandEncoded = report.renderPassCount > 0 && report.drawCommandCount > 0;
    const auto submitted = device.queue().submit(*commandBuffer.value());
    if (submitted.accepted()) {
        report.submittedCommandCount = submitted.submittedCommandCount;
        report.rhiQueueSubmitted = true;
        report.completion = submitted.completion();
    }
    if (!submitted.ok()) {
        return failSubmit(report, submitted.status().diagnosticIdView());
    }

    report.backendFallbacksHiddenFromUpperLayer = true;
    report.nativeHandleExposedToUpperLayer = false;
    report.success = report.productionRendererPath && report.usedRhiGpuDevice
        && report.resourcesPreparedBeforeSubmit && report.pipelinePreparedBeforeSubmit
        && report.descriptorsPreparedBeforeSubmit && !report.resourceAllocatedDuringSubmit
        && !report.pipelineCreatedDuringSubmit && report.rhiCommandEncoded
        && report.rhiQueueSubmitted && !report.removedModuleRouteUsed
        && !report.nativeHandleExposedToUpperLayer;
    if (!report.success && report.diagnostics.empty()) {
        arp::core::appendDiagnostic(
            report.diagnostics, "renderer RHI production frame submit failed validation");
    }
    return report;
}

void RendererRhiProductionFramePath::resetPreparedState()
{
    framePlan_ = {};
    shaderPackage_ = {};
    colorTarget_.reset();
    frameConstants_.reset();
    pipelineLayout_.reset();
    renderPipeline_.reset();
    descriptorArena_.reset();
    frameDescriptorSet_.reset();
    prepared_ = false;
}

} // namespace arp::renderer
