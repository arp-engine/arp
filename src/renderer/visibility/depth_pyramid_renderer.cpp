#include "renderer/visibility/depth_pyramid_renderer.h"

#include "renderer/shader_package_reflection.h"

namespace arp::renderer::visibility {
namespace {

struct DepthPyramidPushConstants {
    std::uint32_t destinationWidth;
    std::uint32_t destinationHeight;
    std::uint32_t sourceWidth;
    std::uint32_t sourceHeight;
};

static_assert(sizeof(DepthPyramidPushConstants) == 16u);

core::pmr::String replaceExtension(const core::pmr::String& path, const char* extension)
{
    const auto slash = path.find_last_of("/\\");
    const auto dot = path.find_last_of('.');
    if (dot == core::pmr::String::npos || (slash != core::pmr::String::npos && dot < slash)) {
        return path + extension;
    }
    return path.substr(0u, dot) + extension;
}

rhi::DescriptorLayoutDesc descriptorLayout()
{
    auto depth = rhi::DescriptorBindingDesc{
        0u, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Compute};
    depth.depthTexture = true;
    return {
        "DepthPyramidSet",
        {
            depth,
            {1u, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Compute},
            {2u,
                rhi::DescriptorType::StorageTexture,
                rhi::ShaderStage::Compute,
                1u,
                false,
                false,
                false,
                rhi::TextureViewDimension::Texture2D,
                false,
                rhi::TextureFormat::Rgba16Float},
        },
    };
}

RendererResult failed(const char* diagnostic)
{
    return {false, diagnostic};
}

std::uint32_t divideRoundUp(std::uint32_t value, std::uint32_t divisor) noexcept
{
    return (value + divisor - 1u) / divisor;
}

} // namespace

RendererResult DepthPyramidRenderer::create(const DepthPyramidCreateContext& context)
{
    release();
    if (!validDepthPyramidExtent(context.extent)) {
        return failed("Depth pyramid requires a non-zero source extent");
    }
    if (context.shaderPath.empty()) {
        return failed("Depth pyramid requires generated Slang shader artifacts");
    }
    const auto& capabilities = context.device.capabilities();
    if (!rhi::isFeatureSupported(capabilities, rhi::EngineFeature::ComputeDispatch)
        || !rhi::isFeatureSupported(capabilities, rhi::EngineFeature::StorageTextureBinding)
        || !rhi::isFeatureSupported(capabilities, rhi::EngineFeature::Rgba16FloatStorageTexture)) {
        return failed("Depth pyramid requires compute and Rgba16Float storage-texture capability");
    }

    const auto levels = depthPyramidMipLevelCount(context.extent);
    if (levels > kMaxMipLevels) {
        return failed("Depth pyramid mip chain exceeds the portable renderer limit");
    }
    device_ = &context.device;

    const auto execution = createExecutionResources(context.shaderPath);
    if (!execution.success) {
        release();
        return execution;
    }
    const auto textureCreated = replacePyramidTexture(context.extent, levels);
    if (!textureCreated.success) {
        release();
        return textureCreated;
    }
    return {true, ""};
}

RendererResult DepthPyramidRenderer::createExecutionResources(const core::pmr::String& shaderPath)
{
    const auto layout = descriptorLayout();
    rhi::PipelineLayoutDesc pipelineLayoutDesc;
    pipelineLayoutDesc.descriptorLayouts.push_back(layout);
    pipelineLayoutDesc.descriptorSets.push_back({0u, layout.name});
    pipelineLayoutDesc.pushConstantRanges.push_back(
        {rhi::ShaderStage::Compute, 0u, sizeof(DepthPyramidPushConstants)});
    auto objectCreation0 = device_->createPipelineLayout(pipelineLayoutDesc);
    if (!objectCreation0)
        return failed(objectCreation0.status().diagnosticId());
    pipelineLayout_ = std::move(objectCreation0).takeValue();

    shaderPackage_.label = "DepthPyramid";
    shaderPackage_.slangModulePath = shaderPath;
    shaderPackage_.entrypoints.push_back({shaderPath,
        "depthPyramidCopyMain",
        rhi::ShaderStage::Compute,
        rhi::ShaderSourceLanguage::Slang});
    shaderPackage_.entrypoints.push_back({shaderPath,
        "depthPyramidReduceMain",
        rhi::ShaderStage::Compute,
        rhi::ShaderSourceLanguage::Slang});
    shaderPackage_.artifacts.spirvPath = replaceExtension(shaderPath, ".spv");
    shaderPackage_.artifacts.mslPath = replaceExtension(shaderPath, ".metal");
    shaderPackage_.artifacts.wgslPath = replaceExtension(shaderPath, ".wgsl");
    shaderPackage_.artifacts.reflectionPath = replaceExtension(shaderPath, ".reflection.yaml");
    if (!hydrateShaderPackageReflectionFromArtifact(shaderPackage_)) {
        return failed("Depth pyramid generated shader reflection could not be hydrated");
    }
    for (const auto& binding : layout.bindings) {
        shaderPackage_.reflection.descriptorBindings.push_back(
            rhi::makeShaderReflectionBinding(0u, binding));
    }
    const auto shaderValidation = rhi::validateShaderPackage(shaderPackage_);
    if (!shaderValidation.success) {
        return {false, shaderValidation.diagnostics};
    }

    rhi::ComputePipelineDesc pipelineDesc;
    pipelineDesc.label = "DepthPyramidCopyPipeline";
    pipelineDesc.layout = pipelineLayout_.get();
    pipelineDesc.shaderPackage = &shaderPackage_;
    pipelineDesc.computeShader = shaderPackage_.entrypoints[0];
    auto objectCreation1 = device_->createComputePipeline(pipelineDesc);
    if (!objectCreation1)
        return failed(objectCreation1.status().diagnosticId());
    copyPipeline_ = std::move(objectCreation1).takeValue();
    pipelineDesc.label = "DepthPyramidReducePipeline";
    pipelineDesc.computeShader = shaderPackage_.entrypoints[1];
    auto objectCreation2 = device_->createComputePipeline(pipelineDesc);
    if (!objectCreation2)
        return failed(objectCreation2.status().diagnosticId());
    reducePipeline_ = std::move(objectCreation2).takeValue();

    auto objectCreation3 = device_->createDescriptorArena({
        "DepthPyramidDescriptorArena",
        kFrameSlots * kMaxMipLevels,
        kFrameSlots * kMaxMipLevels * 3u,
    });
    if (!objectCreation3)
        return failed(objectCreation3.status().diagnosticId());
    descriptorArena_ = std::move(objectCreation3).takeValue();
    for (std::uint32_t frameSlot = 0u; frameSlot < kFrameSlots; ++frameSlot) {
        for (std::uint32_t mip = 0u; mip < kMaxMipLevels; ++mip) {
            auto descriptorCreation0 =
                descriptorArena_->allocateDescriptorSet({"DepthPyramidSet", layout});
            if (!descriptorCreation0)
                return failed(descriptorCreation0.status().diagnosticId());
            descriptorSets_[frameSlot][mip] = std::move(descriptorCreation0).takeValue();
        }
    }
    return {true, ""};
}

RendererResult DepthPyramidRenderer::replacePyramidTexture(
    DepthPyramidExtent extent, std::uint32_t levels)
{
    rhi::TextureDesc desc;
    desc.label = "DepthPyramid";
    desc.extent = {extent.width, extent.height, 1u};
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage;
    desc.memory = rhi::MemoryUsage::GpuOnly;
    desc.initialState = rhi::ResourceState::Undefined;
    desc.mipLevelCount = levels;
    auto textureCreation0 = device_->createTexture(desc);
    if (!textureCreation0)
        return failed(textureCreation0.status().diagnosticId());
    auto texture = core::shareUnique(std::move(textureCreation0).takeValue());
    rhi::TextureViewDesc wholePyramid;
    wholePyramid.label = "DepthPyramidSampled";
    wholePyramid.format = rhi::TextureFormat::Rgba16Float;
    wholePyramid.usage = rhi::TextureUsage::Sampled;
    wholePyramid.dimension = rhi::TextureViewDimension::Texture2D;
    wholePyramid.baseMipLevel = 0u;
    wholePyramid.mipLevelCount = levels;
    wholePyramid.arrayLayerCount = 1u;
    wholePyramid.aspect = rhi::TextureAspect::Color;
    auto textureCreation1 = device_->createTextureView(*texture, wholePyramid);
    if (!textureCreation1)
        return failed(textureCreation1.status().diagnosticId());
    auto wholeView = std::move(textureCreation1).takeValue();
    decltype(sampledViews_) sampledViews;
    decltype(storageViews_) storageViews;
    for (std::uint32_t mip = 0u; mip < levels; ++mip) {
        rhi::TextureViewDesc sampled;
        sampled.label = "DepthPyramidSampledMip";
        sampled.format = rhi::TextureFormat::Rgba16Float;
        sampled.usage = rhi::TextureUsage::Sampled;
        sampled.dimension = rhi::TextureViewDimension::Texture2D;
        sampled.baseMipLevel = mip;
        sampled.mipLevelCount = 1u;
        sampled.arrayLayerCount = 1u;
        sampled.aspect = rhi::TextureAspect::Color;
        auto textureCreation2 = device_->createTextureView(*texture, sampled);
        if (!textureCreation2)
            return failed(textureCreation2.status().diagnosticId());
        auto sampledView = std::move(textureCreation2).takeValue();
        rhi::TextureViewDesc storage = sampled;
        storage.label = "DepthPyramidStorageMip";
        storage.usage = rhi::TextureUsage::Storage;
        auto textureCreation3 = device_->createTextureView(*texture, storage);
        if (!textureCreation3)
            return failed(textureCreation3.status().diagnosticId());
        auto storageView = std::move(textureCreation3).takeValue();
        sampledViews[mip] = std::move(sampledView);
        storageViews[mip] = std::move(storageView);
    }
    std::shared_ptr<rhi::GpuTexture> nextDummyTexture;
    core::UniquePtr<rhi::GpuTextureView> nextDummyView;
    if (!copyDummySampledTexture_) {
        rhi::TextureDesc dummyDesc;
        dummyDesc.label = "DepthPyramidCopyDummySampled";
        dummyDesc.extent = {1u, 1u, 1u};
        dummyDesc.format = rhi::TextureFormat::Rgba16Float;
        dummyDesc.usage = rhi::TextureUsage::Sampled;
        dummyDesc.memory = rhi::MemoryUsage::GpuOnly;
        dummyDesc.initialState = rhi::ResourceState::Undefined;
        dummyDesc.mipLevelCount = 1u;
        dummyDesc.arrayLayerCount = 1u;
        auto textureCreation4 = device_->createTexture(dummyDesc);
        if (!textureCreation4)
            return failed(textureCreation4.status().diagnosticId());
        auto dummyTexture = std::move(textureCreation4).takeValue();
        rhi::TextureViewDesc dummyViewDesc;
        dummyViewDesc.label = "DepthPyramidCopyDummySampledView";
        dummyViewDesc.format = rhi::TextureFormat::Rgba16Float;
        dummyViewDesc.usage = rhi::TextureUsage::Sampled;
        dummyViewDesc.dimension = rhi::TextureViewDimension::Texture2D;
        dummyViewDesc.mipLevelCount = 1u;
        dummyViewDesc.arrayLayerCount = 1u;
        dummyViewDesc.aspect = rhi::TextureAspect::Color;
        auto textureCreation5 = device_->createTextureView(*dummyTexture, dummyViewDesc);
        if (!textureCreation5)
            return failed(textureCreation5.status().diagnosticId());
        auto dummyView = std::move(textureCreation5).takeValue();
        nextDummyTexture = core::shareUnique(std::move(dummyTexture));
        nextDummyView = std::move(dummyView);
    }
    // All fallible work is complete. Old views retire before their texture;
    // candidate overlap is charged to ordinary device resource quotas.
    sampledViews_ = std::move(sampledViews);
    storageViews_ = std::move(storageViews);
    sampledTextureView_ = std::move(wholeView);
    texture_ = std::move(texture);
    if (nextDummyTexture) {
        copyDummySampledView_ = std::move(nextDummyView);
        copyDummySampledTexture_ = std::move(nextDummyTexture);
    }
    extent_ = extent;
    mipLevelCount_ = levels;
    return {true, ""};
}

RendererResult DepthPyramidRenderer::resize(DepthPyramidExtent extent)
{
    if (!created()) {
        return failed("Depth pyramid renderer must be created before resize");
    }
    if (!validDepthPyramidExtent(extent)) {
        return failed("Depth pyramid resize requires a non-zero source extent");
    }
    if (extent == extent_) {
        return {true, ""};
    }
    const auto levels = depthPyramidMipLevelCount(extent);
    if (levels > kMaxMipLevels) {
        return failed("Depth pyramid mip chain exceeds the portable renderer limit");
    }
    return replacePyramidTexture(extent, levels);
}

RendererResult DepthPyramidRenderer::contributeGraph(
    const DepthPyramidGraphContext& context, DepthPyramidGraphOutputs& outputs)
{
    if (!created() || !texture_) {
        return failed("Depth pyramid renderer must be created before graph contribution");
    }
    const auto sourceDesc = context.graph.textureDesc(context.sourceDepth);
    const DepthPyramidExtent sourceExtent{sourceDesc.extent.width, sourceDesc.extent.height};
    if (sourceDesc.format != rhi::TextureFormat::D32Float || sourceExtent != extent_) {
        return failed(
            "Depth pyramid source must be a D32Float texture matching the renderer extent");
    }
    const auto pyramid = context.graph.importTextureRef(texture_);
    const auto frameSlot = context.frameIndex % kFrameSlots;
    context.graph.addPass("DepthPyramid.Copy")
        .kind(render_graph::PassKind::Compute)
        .queue(render_graph::QueueRole::Compute)
        .asyncComputeEligible(false)
        .read(context.sourceDepth, rhi::ResourceState::ShaderRead)
        .write(pyramid, rhi::ResourceState::ShaderWrite)
        .execute([this, &graph = context.graph, source = context.sourceDepth, frameSlot](
                     render_graph::RenderContext& renderContext) {
            recordCopyPass(renderContext, graph.texture(source), frameSlot);
        });
    for (std::uint32_t destinationMip = 1u; destinationMip < mipLevelCount_; ++destinationMip) {
        const auto sourceMip = destinationMip - 1u;
        context.graph.addPass("DepthPyramid.Reduce")
            .kind(render_graph::PassKind::Compute)
            .queue(render_graph::QueueRole::Compute)
            .asyncComputeEligible(false)
            .access(pyramid,
                {rhi::ResourceState::ShaderWrite,
                    rhi::PipelineStage::ComputeShader,
                    rhi::ResourceAccess::ShaderRead},
                {sourceMip, 1u, 0u, 1u})
            .access(pyramid,
                {rhi::ResourceState::ShaderWrite,
                    rhi::PipelineStage::ComputeShader,
                    rhi::ResourceAccess::ShaderWrite},
                {destinationMip, 1u, 0u, 1u})
            .execute([this, sourceMip, destinationMip, frameSlot](
                         render_graph::RenderContext& renderContext) {
                recordReducePass(renderContext, sourceMip, destinationMip, frameSlot);
            });
    }
    outputs.texture = pyramid;
    outputs.mipLevelCount = mipLevelCount_;
    return {true, ""};
}

void DepthPyramidRenderer::recordCopyPass(
    render_graph::RenderContext& context, rhi::GpuTexture& sourceDepth, std::uint32_t frameSlot)
{
    rhi::TextureViewDesc sourceView;
    sourceView.label = "DepthPyramidSourceDepth";
    sourceView.format = sourceDepth.desc().format;
    sourceView.usage = rhi::TextureUsage::Sampled;
    sourceView.dimension = rhi::TextureViewDimension::Texture2D;
    sourceView.mipLevelCount = 1u;
    sourceView.arrayLayerCount = 1u;
    sourceView.aspect = rhi::TextureAspect::Depth;
    auto sourceCreation = context.device().createTextureView(sourceDepth, sourceView);
    sourceCreation.status().requireSuccess();
    auto nextSourceView = std::move(sourceCreation).takeValue();
    auto& descriptorSet = *descriptorSets_[frameSlot][0u];
    // Binding 1 is required by the shared reflected layout but unused by copy.
    // Keep it disjoint from the storage destination on every backend.
    const rhi::DescriptorBindingWrite writes[] = {
        {0u,
            rhi::DescriptorType::SampledTexture,
            nextSourceView->id(),
            rhi::DescriptorResourceKind::TextureView},
        {1u,
            rhi::DescriptorType::SampledTexture,
            copyDummySampledView_->id(),
            rhi::DescriptorResourceKind::TextureView},
        {2u,
            rhi::DescriptorType::StorageTexture,
            storageViews_[0u]->id(),
            rhi::DescriptorResourceKind::TextureView},
    };
    for (const auto& write : writes) {
        const auto written = descriptorSet.write(write);
        if (!written.success)
            throw core::DiagnosticError(written.diagnostics.c_str());
    }
    sourceDepthViews_[frameSlot] = std::move(nextSourceView);
    const auto destination = depthPyramidMipExtent(extent_, 0u);
    const DepthPyramidPushConstants constants{
        destination.width, destination.height, destination.width, destination.height};
    auto pass = context.commands().beginComputePass({"DepthPyramid.Copy"});
    pass.status().requireSuccess();
    if (const auto* timingPool = context.gpuTimingPool()) {
        pass.value()
            ->writeTimestamp(*timingPool, context.gpuTimingBeginQuery())
            .status()
            .requireSuccess();
    }
    pass.value()->setPipeline(*copyPipeline_).status().requireSuccess();
    pass.value()->bindDescriptorSet(0u, descriptorSet).status().requireSuccess();
    pass.value()
        ->pushConstants(rhi::ShaderStage::Compute, 0u, sizeof(constants), &constants)
        .status()
        .requireSuccess();
    pass.value()
        ->dispatch(divideRoundUp(destination.width, kWorkgroupSize),
            divideRoundUp(destination.height, kWorkgroupSize),
            1u)
        .status()
        .requireSuccess();
    if (const auto* timingPool = context.gpuTimingPool()) {
        pass.value()
            ->writeTimestamp(*timingPool, context.gpuTimingEndQuery())
            .status()
            .requireSuccess();
    }
    pass.value()->end().status().requireSuccess();
}

void DepthPyramidRenderer::recordReducePass(render_graph::RenderContext& context,
    std::uint32_t sourceMip,
    std::uint32_t destinationMip,
    std::uint32_t frameSlot)
{
    auto& descriptorSet = *descriptorSets_[frameSlot][destinationMip];
    rhi::DescriptorBindingWrite writes[] = {
        {0u,
            rhi::DescriptorType::SampledTexture,
            sourceDepthViews_[frameSlot]->id(),
            rhi::DescriptorResourceKind::TextureView},
        {1u,
            rhi::DescriptorType::SampledTexture,
            sampledViews_[sourceMip]->id(),
            rhi::DescriptorResourceKind::TextureView},
        {2u,
            rhi::DescriptorType::StorageTexture,
            storageViews_[destinationMip]->id(),
            rhi::DescriptorResourceKind::TextureView},
    };
    // The graph keeps the pyramid in ShaderWrite during mip reduction;
    // Vulkan sampled loads therefore consume GENERAL for the source view.
    writes[1].resourceState = rhi::ResourceState::ShaderWrite;
    for (const auto& write : writes) {
        const auto written = descriptorSet.write(write);
        if (!written.success)
            throw core::DiagnosticError(written.diagnostics.c_str());
    }
    const auto source = depthPyramidMipExtent(extent_, sourceMip);
    const auto destination = depthPyramidMipExtent(extent_, destinationMip);
    const DepthPyramidPushConstants constants{
        destination.width, destination.height, source.width, source.height};
    auto pass = context.commands().beginComputePass({"DepthPyramid.Reduce"});
    pass.status().requireSuccess();
    pass.value()->setPipeline(*reducePipeline_).status().requireSuccess();
    pass.value()->bindDescriptorSet(0u, descriptorSet).status().requireSuccess();
    pass.value()
        ->pushConstants(rhi::ShaderStage::Compute, 0u, sizeof(constants), &constants)
        .status()
        .requireSuccess();
    pass.value()
        ->dispatch(divideRoundUp(destination.width, kWorkgroupSize),
            divideRoundUp(destination.height, kWorkgroupSize),
            1u)
        .status()
        .requireSuccess();
    pass.value()->end().status().requireSuccess();
}

void DepthPyramidRenderer::release() noexcept
{
    for (auto& frameSets : descriptorSets_) {
        for (auto& descriptorSet : frameSets)
            descriptorSet.reset();
    }
    for (auto& view : sourceDepthViews_)
        view.reset();
    for (auto& view : sampledViews_)
        view.reset();
    for (auto& view : storageViews_)
        view.reset();
    sampledTextureView_.reset();
    copyDummySampledView_.reset();
    copyDummySampledTexture_.reset();
    texture_.reset();
    descriptorArena_.reset();
    reducePipeline_.reset();
    copyPipeline_.reset();
    pipelineLayout_.reset();
    shaderPackage_ = {};
    mipLevelCount_ = 0u;
    extent_ = {};
    device_ = nullptr;
}

} // namespace arp::renderer::visibility
