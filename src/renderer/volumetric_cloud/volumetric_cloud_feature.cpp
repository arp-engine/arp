#include "renderer/volumetric_cloud/volumetric_cloud_feature.h"

#include "core/diagnostics/diagnostic_error.h"
#include "renderer/raster_viewport.h"
#include "renderer/render_graph/original_frame_graph_execution.h"
#include "renderer/renderer_common.h"
#include "renderer/shader_package_reflection.h"
#include "renderer/volumetric_cloud/cloud_prepared_feature.h"
#include "renderer/volumetric_cloud/cloud_scene_binding.h"

#include <cstring>
#include <stdexcept>
#include <tuple>

namespace arp::renderer::cloud {

struct VolumetricCloudFeature::PreparedState {
    std::shared_ptr<core::CpuMemoryQuota> quota;
    CloudPreparedPipelines pipelines;
    // Destruction drains history before dropping its pipelines.
    CloudPreparedResources resources;
    std::shared_ptr<const CloudSceneBinding> sceneBinding;
    RenderResourceLease sceneResource;
    std::uint64_t contributedGeneration = 0u;
};

namespace {

bool sameSelection(
    const CloudPreparedPipelineSelection& a, const CloudPreparedPipelineSelection& b) noexcept
{
    return a.contractVersion == b.contractVersion && a.resolve == b.resolve
        && a.reconstruction.contractVersion == b.reconstruction.contractVersion
        && a.reconstruction.maxRadianceRange == b.reconstruction.maxRadianceRange
        && a.reconstruction.maxTransmittanceRange == b.reconstruction.maxTransmittanceRange;
}

auto configFields(const CloudRenderConfig& c) noexcept
{
    return std::tie(c.resolutionDivisor,
        c.viewSteps,
        c.lightSteps,
        c.framesInFlight,
        c.gpuBudgetBytes,
        c.maxDensityEvaluations,
        c.maxDistance,
        c.historyWeight,
        c.historyDepthTolerance,
        c.temporal);
}

bool sameResources(
    const CloudPreparedResourceRequest& a, const CloudPreparedResourceRequest& b) noexcept
{
    return configFields(a.config) == configFields(b.config) && a.extent.width == b.extent.width
        && a.extent.height == b.extent.height && a.assetBytes == b.assetBytes
        && a.maxDescriptorSets == b.maxDescriptorSets
        && a.maxDescriptorElements == b.maxDescriptorElements;
}

void require(const rhi::ValidationResult& result)
{
    if (!result.success)
        throw std::runtime_error(core::toStdString(result.diagnostics));
}

void bindBuffer(rhi::DescriptorSet& set,
    std::uint32_t binding,
    rhi::DescriptorType type,
    const rhi::GpuBuffer& buffer)
{
    require(set.write({binding, type, buffer.id(), rhi::DescriptorResourceKind::Buffer}));
}

} // namespace

VolumetricCloudFeature::VolumetricCloudFeature() = default;

VolumetricCloudFeature::~VolumetricCloudFeature()
{
    release();
}

CloudResult VolumetricCloudFeature::create(
    const CloudPreparedFeatureCreateContext& c, core::pmr::String& diagnostic)
{
    diagnostic.clear();
    if (created())
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-ALREADY-CREATED");
    if (c.contractVersion != 1u || !c.prototypeOptIn)
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-OPT-IN");
    if (&c.pipelines.device != &c.resources.device
        || !sameSelection(c.pipelines.selection, c.resources.selection)
        || !sameResources(c.pipelines.resources, c.resources.resources)
        || ((c.pipelines.dispatchDomain || c.resources.dispatchDomain)
            && !core::SharedOwnerProjection::sameOwner(
                c.pipelines.dispatchDomain, c.resources.dispatchDomain)))
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-CREATE-MISMATCH");
    if (!c.maxCpuStateBytes || !c.stateQuota || c.stateQuota->limitBytes() != c.maxCpuStateBytes)
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-STATE-QUOTA");
    try {
        core::CpuMemoryQuotaScope state(c.stateQuota);
        const auto& capabilities = c.resources.device.capabilities();
        CloudPreparedResourcePlan planned;
        if (const auto result =
                CloudPreparedResources::validateCreate(c.resources, capabilities, planned);
            !result.success)
            return result;
        auto next = core::makeUnique<PreparedState>();
        next->quota = c.stateQuota;
        if (const auto result = next->resources.create(c.resources); !result.success)
            return result;
        if (const auto result = next->pipelines.create(c.pipelines, diagnostic); !result.success)
            return result;
        if (const auto result = preparedSubmission_.attach(*next->resources.history());
            !result.success)
            return result;
        // Publish only after both complete owners exist. Failed prefixes never
        // change this feature and retain their original quota provenance.
        plan_ = planned.raw;
        config_ = c.resources.resources.config;
        assetDesc_ = c.resources.asset.source;
        assetBytes_ = c.resources.resources.assetBytes;
        cameraId_ = c.resources.cameraId;
        device_ = &c.resources.device;
        prepared_ = std::move(next);
        return {};
    } catch (const std::bad_alloc&) {
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-ALLOCATION");
    }
}

CloudResult VolumetricCloudFeature::createScene(const RenderCloudState& state,
    const CloudPreparedFeatureCreateContext& context,
    core::pmr::String& diagnostic)
{
    diagnostic.clear();
    const auto binding = std::dynamic_pointer_cast<const CloudSceneBinding>(state.density.data);
    if (!CloudSceneBinding::from(state) || !binding->asset())
        return CloudResult::failure("CLOUD-SCENE-BINDING-EMPTY");
    if (const auto* id = scene3d::CloudLayerValidator::diagnostic(state.layer))
        return CloudResult::failure(id);
    if (&context.resources.asset != binding->asset().get())
        return CloudResult::failure("CLOUD-SCENE-FEATURE-ASSET");
    if (const auto result = create(context, diagnostic); !result.success)
        return result;
    prepared_->sceneBinding = binding;
    prepared_->sceneResource = state.density;
    return {};
}

const CloudPreparedResources* VolumetricCloudFeature::preparedResources() const noexcept
{
    return prepared_ ? &prepared_->resources : nullptr;
}

const CloudPreparedPipelines* VolumetricCloudFeature::preparedPipelines() const noexcept
{
    return prepared_ ? &prepared_->pipelines : nullptr;
}

const CloudSceneBinding* VolumetricCloudFeature::preparedSceneBinding() const noexcept
{
    return prepared_ ? prepared_->sceneBinding.get() : nullptr;
}

const RenderResourceLease* VolumetricCloudFeature::preparedSceneResource() const noexcept
{
    return prepared_ && prepared_->sceneBinding ? &prepared_->sceneResource : nullptr;
}

bool VolumetricCloudFeature::matchesSceneResource(const RenderCloudState& state) const noexcept
{
    const auto* accepted = preparedSceneResource();
    const auto& incoming = state.density;
    return accepted && CloudSceneBinding::from(state) && accepted->id.slot == incoming.id.slot
        && accepted->id.generation == incoming.id.generation
        && accepted->id.version == incoming.id.version
        && accepted->storageSlot == incoming.storageSlot
        && accepted->data.get() == incoming.data.get()
        && !accepted->data.owner_before(incoming.data)
        && !incoming.data.owner_before(accepted->data);
}

CloudPreparedHistory* VolumetricCloudFeature::preparedHistory() noexcept
{
    return prepared_ ? prepared_->resources.history() : nullptr;
}

render_graph::PassSubmissionToken VolumetricCloudFeature::preparedToken() const noexcept
{
    return preparedSubmission_.token();
}

CloudResult VolumetricCloudFeature::prepareFrame(
    const CloudGraphContext& c, CloudPreparedFrameBuffers& output)
{
    output = {};
    if (prepared_ && prepared_->sceneBinding)
        return CloudResult::failure("CLOUD-SCENE-FEATURE-PREPARE-REQUIRED");
    return prepareFrameInternal(c, output);
}

CloudResult VolumetricCloudFeature::prepareSceneFrame(
    const RenderCloudState& state, CloudGraphContext context, CloudPreparedFrameBuffers& output)
{
    output = {};
    if (!prepared_ || !prepared_->sceneBinding)
        return CloudResult::failure("CLOUD-SCENE-FEATURE-NOT-CREATED");
    if (!matchesSceneResource(state))
        return CloudResult::failure("CLOUD-SCENE-FEATURE-RESOURCE");
    if (const auto* id = scene3d::CloudLayerValidator::diagnostic(state.layer))
        return CloudResult::failure(id);
    context.layer = state.layer;
    return prepareFrameInternal(context, output);
}

CloudResult VolumetricCloudFeature::prepareFrameInternal(
    const CloudGraphContext& c, CloudPreparedFrameBuffers& output)
{
    output = {};
    if (!prepared_)
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-NOT-CREATED");
    if (preparedSubmission_.token().ownerId)
        return CloudResult::failure("CLOUD-GRAPH-PENDING");
    if (const auto result = prepared_->resources.prepareFrame(c); !result.success)
        return result;
    if (const auto result = preparedSubmission_.beginFrame(); !result.success)
        return result;
    prepared_->contributedGeneration = 0u;
    return prepared_->resources.pendingBuffers(output);
}

CloudResult VolumetricCloudFeature::contributeGraph(
    const CloudPreparedFeatureGraphContext& c, CloudOutputs& output)
{
    return contributeGraphInternal(c, output, false);
}

CloudResult VolumetricCloudFeature::validateGraph(const CloudPreparedFeatureGraphContext& c)
{
    CloudOutputs ignored;
    return contributeGraphInternal(c, ignored, true);
}

CloudResult VolumetricCloudFeature::contributeGraphInternal(
    const CloudPreparedFeatureGraphContext& c, CloudOutputs& output, bool validateOnly)
{
    output = {};
    if (!prepared_)
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-NOT-CREATED");
    if (c.contractVersion != 1u || !c.prototypeOptIn)
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-GRAPH-OPT-IN");
    CloudPreparedFrameBuffers buffers;
    if (const auto result = prepared_->resources.pendingBuffers(buffers); !result.success)
        return result;
    const auto token = preparedSubmission_.token();
    if (!token.ownerId || c.frameToken.ownerId != token.ownerId
        || c.frameToken.generation != token.generation)
        return CloudResult::failure("CLOUD-PREPARED-HISTORY-STALE-GENERATION");
    if (prepared_->contributedGeneration == buffers.historyGeneration)
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-GRAPH-ALREADY-CONTRIBUTED");
    const auto& sources = c.execution.sources();
    const std::array<const void*, kCloudPipelineCount> expected{
        prepared_->pipelines.raymarch().get(),
        prepared_->pipelines.resolve().get(),
        prepared_->pipelines.composite().get()};
    for (std::size_t pass = 0u; pass < kCloudPipelineCount; ++pass) {
        if (c.pipelines[pass] >= sources.sources().size())
            return CloudResult::failure("CLOUD-PREPARED-FEATURE-PIPELINE-POSITION");
        const auto& source = sources.sources()[c.pipelines[pass]];
        const void* actual = nullptr;
        if (pass == 2u) {
            const auto* p =
                std::get_if<std::shared_ptr<const rhi::OriginalCommandGraphicsPipelineSource>>(
                    &source);
            if (p && *p)
                actual = (*p)->originalObject();
        } else {
            const auto* p =
                std::get_if<std::shared_ptr<const rhi::OriginalCommandComputePipelineSource>>(
                    &source);
            if (p && *p)
                actual = (*p)->originalObject();
        }
        if (actual != expected[pass])
            return CloudResult::failure("CLOUD-PREPARED-FEATURE-PIPELINE-OWNER");
    }
    auto& graph = c.execution.graph();
    const auto import = [&](const auto& lease) {
        // The alias retains the full original lease and its budget custody.
        // GPU mutability is authorized only by the ordinary graph access set.
        return graph.importBufferRef({lease, const_cast<rhi::GpuBuffer*>(lease->originalObject())});
    };
    const bool spatial = prepared_->pipelines.selection().isReconstruction();
    CloudPreparedGraphContext next{spatial
            ? (prepared_->pipelines.selection().resolve == CloudPreparedResolve::Reconstruction2
                      ? 4u
                      : 3u)
            : 2u,
        true,
        c.execution,
        plan_,
        c.color,
        c.depth,
        c.output,
        import(buffers.constants),
        import(buffers.density),
        import(buffers.raw),
        import(buffers.previous),
        import(buffers.resolved),
        c.pipelines,
        c.descriptors};
    next.history = prepared_->resources.history();
    next.historyGeneration = buffers.historyGeneration;
    if (spatial) {
        next.reconstruction = &next.history->reconstructionPlan();
        next.reconstructionConstants = import(buffers.reconstructionConstants);
    }
    if (const auto result =
            contributePreparedGraph(next, output, &preparedSubmission_, token, validateOnly);
        !result.success)
        return result;
    if (validateOnly)
        return {};
    if (const auto result = preparedSubmission_.markContributed(token); !result.success)
        return result;
    prepared_->contributedGeneration = buffers.historyGeneration;
    return {};
}

CloudResult VolumetricCloudFeature::resize(const CloudPreparedResourceCreateContext& c)
try {
    if (!prepared_)
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-NOT-CREATED");
    if (prepared_->sceneBinding && &c.asset != prepared_->sceneBinding->asset().get())
        return CloudResult::failure("CLOUD-SCENE-FEATURE-ASSET");
    if (&c.device != device_ || c.cameraId != cameraId_
        || !sameSelection(c.selection, prepared_->pipelines.selection()))
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-RESIZE-MISMATCH");
    core::CpuMemoryQuotaScope state(prepared_->quota);
    const auto& capabilities = c.device.capabilities();
    CloudPreparedResourcePlan planned;
    if (const auto result = CloudPreparedResources::validateCreate(c, capabilities, planned);
        !result.success)
        return result;
    if (!prepared_->resources.history()->idle())
        return CloudResult::failure("CLOUD-RESIZE-IN-FLIGHT");
    preparedSubmission_.detach();
    if (const auto result = prepared_->resources.releaseIdle(); !result.success) {
        preparedSubmission_.attach(*prepared_->resources.history());
        return result;
    }
    // Only idle replacement: release the old allowance before new allocation.
    // Surviving original graph leases still charge their authored budgets.
    if (const auto result = prepared_->resources.create(c); !result.success) {
        release();
        return result;
    }
    if (const auto result = preparedSubmission_.attach(*prepared_->resources.history());
        !result.success) {
        release();
        return result;
    }
    plan_ = planned.raw;
    config_ = c.resources.config;
    assetDesc_ = c.asset.source;
    assetBytes_ = c.resources.assetBytes;
    prepared_->contributedGeneration = 0u;
    return {};
} catch (const std::bad_alloc&) {
    return CloudResult::failure("CLOUD-PREPARED-FEATURE-ALLOCATION");
}

CloudResult VolumetricCloudFeature::resetHistory() noexcept
{
    if (prepared_) {
        const auto result = prepared_->resources.history()->resetHistory();
        if (result.success)
            preparedSubmission_.invalidateFrame();
        return result;
    }
    if (pending_)
        return CloudResult::failure("CLOUD-RESET-PENDING-FRAME");
    historyValid_ = false;
    samplingFrame_ = 0u;
    return {};
}

CloudResult VolumetricCloudFeature::create(const CloudCreateContext& context)
{
    if (prepared_)
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-ALREADY-CREATED");
    if (created() && !idle())
        return CloudResult::failure("CLOUD-CREATE-IN-FLIGHT");
    release();
    const auto valid = assets::cloud::CloudAssetCooker::validate(context.asset);
    if (!valid.success)
        return CloudResult::failure(valid.diagnostic);
    if (context.shaderDirectory.empty() || !context.cameraId)
        return CloudResult::failure("CLOUD-CREATE-IDENTITY");
    assetBytes_ = context.asset.cells.size() * sizeof(core::Vec4);
    auto result = CloudExecutionPlanner::plan(context.config,
        context.extent,
        assetBytes_,
        sizeof(CloudGpuConstants),
        context.device.capabilities(),
        plan_);
    if (!result.success)
        return result;
    device_ = &context.device;
    config_ = context.config;
    cameraId_ = context.cameraId;
    assetDesc_ = context.asset.source;
    shaderDirectory_ = context.shaderDirectory;
    rhi::BufferDesc desc;
    desc.label = "Cloud.DensityAsset";
    desc.sizeBytes = assetBytes_;
    desc.usage = rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopyDst;
    desc.memory = rhi::MemoryUsage::CpuToGpu;
    desc.initialState = rhi::ResourceState::ShaderRead;
    auto bufferCreation0 = device_->createBuffer(desc);
    if (!bufferCreation0)
        result = CloudResult::failure("CLOUD-ASSET-BUFFER", bufferCreation0.status());
    else {
        asset_ = core::shareUnique(std::move(bufferCreation0).takeValue());
        if (const auto written =
                device_->writeBuffer(*asset_, context.asset.cells.data(), assetBytes_);
            !written)
            result = CloudResult::failure("CLOUD-ASSET-UPLOAD", written);
    }
    if (result.success)
        result = createPipelines();
    if (result.success)
        result = createSlots();
    if (!result.success)
        release();
    return result;
}

CloudResult VolumetricCloudFeature::createPipelines()
{
    using D = rhi::DescriptorType;
    constexpr const char* names[] = {"cloud_raymarch", "cloud_temporal", "cloud_composite"};
    constexpr D types[3][4] = {
        {D::UniformBuffer, D::ReadOnlyStorageBuffer, D::SampledTexture, D::StorageBuffer},
        {D::UniformBuffer, D::ReadOnlyStorageBuffer, D::ReadOnlyStorageBuffer, D::StorageBuffer},
        {D::UniformBuffer, D::ReadOnlyStorageBuffer, D::SampledTexture, D::SampledTexture}};
    for (std::uint32_t i = 0; i < pipelines_.size(); ++i) {
        auto& p = pipelines_[i];
        const auto stage = i == 2u ? rhi::ShaderStage::Fragment : rhi::ShaderStage::Compute;
        p.bindings.name = names[i];
        for (std::uint32_t binding = 0; binding < 4u; ++binding) {
            rhi::DescriptorBindingDesc d{binding, types[i][binding], stage};
            if (d.type == D::SampledTexture) {
                d.textureViewDimensionConstrained = true;
                d.textureViewDimension = rhi::TextureViewDimension::Texture2D;
                d.sampledTextureFilterable = false;
            }
            d.depthTexture = (i == 0u && binding == 2u) || (i == 2u && binding == 3u);
            p.bindings.bindings.push_back(d);
        }
        rhi::PipelineLayoutDesc layout;
        layout.descriptorLayouts.push_back(p.bindings);
        layout.descriptorSets.push_back({0u, p.bindings.name});
        auto objectCreation0 = device_->createPipelineLayout(layout);
        if (!objectCreation0)
            return CloudResult::failure("CLOUD-PIPELINE-LAYOUT", objectCreation0.status());
        p.layout = std::move(objectCreation0).takeValue();
        const auto path = shaderDirectory_ + "/" + names[i] + ".slang";
        if (i == 2u)
            p.package = renderer::detail::makeGraphicsShaderPackage(names[i], path, 0u);
        else {
            p.package.label = names[i];
            p.package.slangModulePath = path;
            p.package.entrypoints.push_back(
                {path, "computeMain", stage, rhi::ShaderSourceLanguage::Slang});
            p.package.artifacts.spirvPath = renderer::detail::replaceShaderExtension(path, ".spv");
            p.package.artifacts.mslPath = renderer::detail::replaceShaderExtension(path, ".metal");
            p.package.artifacts.wgslPath = renderer::detail::replaceShaderExtension(path, ".wgsl");
            p.package.artifacts.reflectionPath =
                renderer::detail::replaceShaderExtension(path, ".reflection.yaml");
        }
        if (!hydrateShaderPackageReflectionFromArtifact(p.package))
            return CloudResult::failure("CLOUD-SHADER-REFLECTION");
        for (const auto& binding : p.bindings.bindings)
            p.package.reflection.descriptorBindings.push_back(
                rhi::makeShaderReflectionBinding(0u, binding));
        if (!rhi::validateShaderPackage(p.package).success)
            return CloudResult::failure("CLOUD-SHADER-BINDING");
        if (i == 2u) {
            auto d = renderer::detail::makeRenderPipelineDesc(
                names[i], *p.layout, p.package, rhi::TextureFormat::Rgba16Float, plan_.extent);
            useDynamicRasterViewport(d);
            d.colorTargets = {{rhi::TextureFormat::Rgba16Float}};
            d.depthStencil.depthTestEnabled = false;
            d.depthStencil.depthWriteEnabled = false;
            d.cullMode = rhi::CullMode::None;
            d.frontFace = rhi::FrontFace::CounterClockwise;
            d.topology = rhi::PrimitiveTopology::TriangleList;
            auto objectCreation1 = device_->createRenderPipeline(d);
            if (!objectCreation1)
                return CloudResult::failure("CLOUD-GRAPHICS-PIPELINE", objectCreation1.status());
            p.graphics = std::move(objectCreation1).takeValue();
        } else {
            rhi::ComputePipelineDesc d;
            d.label = names[i];
            d.layout = p.layout.get();
            d.shaderPackage = &p.package;
            d.computeShader = p.package.entrypoints.front();
            auto objectCreation2 = device_->createComputePipeline(d);
            if (!objectCreation2)
                return CloudResult::failure("CLOUD-COMPUTE-PIPELINE", objectCreation2.status());
            p.compute = std::move(objectCreation2).takeValue();
        }
    }
    return {};
}

CloudResult VolumetricCloudFeature::createSlots()
{
    auto objectCreation3 = device_->createDescriptorArena({"Cloud.Descriptors",
        config_.framesInFlight * kCloudPipelineCount,
        config_.framesInFlight * kCloudDescriptorElementsPerSlot});
    if (!objectCreation3)
        return CloudResult::failure("CLOUD-DESCRIPTOR-BUDGET", objectCreation3.status());
    arena_ = std::move(objectCreation3).takeValue();
    slots_.resize(config_.framesInFlight);
    for (auto& slot : slots_) {
        const auto buffer = [this](std::shared_ptr<rhi::GpuBuffer>& destination,
                                const char* label,
                                std::uint64_t size,
                                bool uniform) -> rhi::Status {
            rhi::BufferDesc d;
            d.label = label;
            d.sizeBytes = size;
            d.usage = uniform ? rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst
                              : rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopySrc;
            d.memory = uniform ? rhi::MemoryUsage::CpuToGpu : rhi::MemoryUsage::GpuOnly;
            d.initialState =
                uniform ? rhi::ResourceState::ShaderRead : rhi::ResourceState::Undefined;
            auto bufferCreation1 = device_->createBuffer(d);
            if (!bufferCreation1)
                return bufferCreation1.status();
            destination = core::shareUnique(std::move(bufferCreation1).takeValue());
            return rhi::Status::success();
        };
        if (const auto result =
                buffer(slot.constants, "Cloud.Constants", sizeof(CloudGpuConstants), true);
            !result)
            return CloudResult::failure("CLOUD-BUFFER-CREATE", result);
        if (const auto result = buffer(slot.raw, "Cloud.Raw", plan_.sampleBufferBytes, false);
            !result)
            return CloudResult::failure("CLOUD-BUFFER-CREATE", result);
        if (const auto result =
                buffer(slot.resolved, "Cloud.Resolved", plan_.sampleBufferBytes, false);
            !result)
            return CloudResult::failure("CLOUD-BUFFER-CREATE", result);
        rhi::TextureDesc d;
        d.label = "Cloud.HdrComposite";
        d.extent = {plan_.extent.width, plan_.extent.height, 1u};
        d.format = rhi::TextureFormat::Rgba16Float;
        d.usage = rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled
            | rhi::TextureUsage::CopySrc;
        d.memory = rhi::MemoryUsage::GpuOnly;
        auto textureCreation0 = device_->createTexture(d);
        if (!textureCreation0)
            return CloudResult::failure("CLOUD-TEXTURE-CREATE", textureCreation0.status());
        slot.color = core::shareUnique(std::move(textureCreation0).takeValue());
        for (std::uint32_t i = 0; i < pipelines_.size(); ++i) {
            auto descriptorCreation0 = arena_->allocateDescriptorSet(
                {pipelines_[i].bindings.name, pipelines_[i].bindings});
            if (!descriptorCreation0)
                return CloudResult::failure(
                    "CLOUD-DESCRIPTOR-ALLOCATE", descriptorCreation0.status());
            slot.sets[i] = std::move(descriptorCreation0).takeValue();
        }
    }
    return {};
}

bool VolumetricCloudFeature::frameReady() const noexcept
{
    if (prepared_)
        return prepared_->resources.history()->frameReady();
    if (!created() || pending_)
        return false;
    for (std::size_t i = 0; i < slots_.size(); ++i)
        if (i != previousSlot_ && (!slots_[i].completion || slots_[i].completion->completed()))
            return true;
    return false;
}

bool VolumetricCloudFeature::idle() const noexcept
{
    if (prepared_)
        return prepared_->resources.history()->idle();
    if (pending_)
        return false;
    for (const auto& slot : slots_)
        if (slot.completion && !slot.completion->completed())
            return false;
    return true;
}

CloudResult VolumetricCloudFeature::resize(rhi::Extent2D extent)
{
    if (prepared_)
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-RESIZE-CONTEXT");
    if (!created())
        return CloudResult::failure("CLOUD-NOT-CREATED");
    if (!idle())
        return CloudResult::failure("CLOUD-RESIZE-IN-FLIGHT");
    CloudExecutionPlan next;
    const auto planned = CloudExecutionPlanner::plan(
        config_, extent, assetBytes_, sizeof(CloudGpuConstants), device_->capabilities(), next);
    if (!planned.success)
        return planned;
    // Idle replacement releases old slots before allocating the new set: no
    // hidden double-budget peak and no blocking frame-path wait.
    slots_.clear();
    arena_.reset();
    plan_ = next;
    historyValid_ = false;
    samplingFrame_ = 0u;
    const auto result = createSlots();
    if (!result.success)
        release();
    return result;
}

CloudResult VolumetricCloudFeature::cancelPendingFrame() noexcept
{
    if (prepared_) {
        const auto result = prepared_->resources.history()->cancelPendingFrame();
        if (result.success)
            preparedSubmission_.invalidateFrame();
        return result;
    }
    if (executionValidated_)
        return CloudResult::failure("CLOUD-CANCEL-AFTER-EXECUTION-VALIDATION");
    pending_ = false;
    ++generation_;
    return {};
}

void VolumetricCloudFeature::release() noexcept
{
    if (prepared_) {
        preparedSubmission_.detach();
        prepared_.reset();
        device_ = nullptr;
        plan_ = {};
        return;
    }
    // Explicit teardown only. Admission/resize/frame recording never waits.
    if (device_ && !idle())
        device_->waitIdle();
    slots_.clear();
    arena_.reset();
    asset_.reset();
    for (auto& p : pipelines_)
        p = Pipeline{};
    device_ = nullptr;
    pending_ = historyValid_ = false;
    samplingFrame_ = 0u;
    executionValidated_ = false;
    ++generation_;
}

const char* VolumetricCloudFeature::validateSubmission(
    render_graph::PassSubmissionToken token) const noexcept
{
    if (prepared_)
        return preparedSubmission_.validateSubmission(token);
    if (!pending_ || token.ownerId != cameraId_ || token.generation != generation_)
        return "CLOUD-STALE-SUBMISSION";
    // FrameGraph validates before recording and again before queue acceptance.
    // No rejection/throw receipt reaches this observer, so cancellation after
    // this boundary conservatively requires explicit teardown and device drain.
    executionValidated_ = true;
    return nullptr;
}

void VolumetricCloudFeature::onSubmitted(render_graph::PassSubmissionToken token,
    const std::shared_ptr<const rhi::GpuCompletion>& completion) noexcept
{
    if (prepared_) {
        preparedSubmission_.onSubmitted(token, completion);
        return;
    }
    if (validateSubmission(token) || !completion) {
        historyValid_ = false;
        return;
    }
    slots_[pendingSlot_].completion = completion;
    if (slots_[pendingSlot_].frame.parameters.previousCamera.w > 0)
        slots_[pendingPrevious_].completion = completion;
    previousSlot_ = pendingSlot_;
    pending_ = false;
    executionValidated_ = false;
    historyValid_ = true;
    ++samplingFrame_;
}

void VolumetricCloudFeature::bindTexture(Slot& slot,
    std::uint32_t view,
    rhi::DescriptorSet& set,
    std::uint32_t binding,
    rhi::GpuTexture& texture,
    bool depth)
{
    core::UniquePtr<rhi::GpuTextureView> candidate;
    if (!slot.views[view] || slot.viewedTextures[view] != texture.id()) {
        rhi::TextureViewDesc d;
        d.label = "Cloud.InputView";
        d.format = texture.desc().format;
        d.usage = rhi::TextureUsage::Sampled;
        d.aspect = depth ? rhi::TextureAspect::Depth : rhi::TextureAspect::Color;
        auto textureCreation1 = device_->createTextureView(texture, d);
        if (!textureCreation1)
            throw core::DiagnosticError(
                core::pmr::String("CLOUD-TEXTURE-VIEW: ", &core::defaultCpuMemoryResource())
                    .append(textureCreation1.status().diagnosticIdView()));
        candidate = std::move(textureCreation1).takeValue();
    }
    const auto& selected = candidate ? candidate : slot.views[view];
    require(set.write({binding,
        rhi::DescriptorType::SampledTexture,
        selected->id(),
        rhi::DescriptorResourceKind::TextureView}));
    if (candidate) {
        slot.views[view] = std::move(candidate);
        slot.viewedTextures[view] = texture.id();
    }
}

void VolumetricCloudFeature::recordCompute(
    render_graph::RenderContext& context, std::uint32_t pass, std::uint32_t slot)
{
    auto encoder = context.commands().beginComputePass({pipelines_[pass].bindings.name});
    if (!encoder)
        throw core::DiagnosticError(
            core::pmr::String("CLOUD-COMPUTE-ENCODER: ", &core::defaultCpuMemoryResource())
                .append(encoder.status().diagnosticIdView()));
    if (context.gpuTimingPool())
        encoder.value()
            ->writeTimestamp(*context.gpuTimingPool(), context.gpuTimingBeginQuery())
            .status()
            .requireSuccess();
    encoder.value()->setPipeline(*pipelines_[pass].compute).status().requireSuccess();
    encoder.value()->bindDescriptorSet(0u, *slots_[slot].sets[pass]).status().requireSuccess();
    encoder.value()
        ->dispatch(
            plan_.dispatchGroups.width, plan_.dispatchGroups.height, plan_.dispatchGroups.depth)
        .status()
        .requireSuccess();
    if (context.gpuTimingPool())
        encoder.value()
            ->writeTimestamp(*context.gpuTimingPool(), context.gpuTimingEndQuery())
            .status()
            .requireSuccess();
    encoder.value()->end().status().requireSuccess();
}

CloudResult VolumetricCloudFeature::contributeGraph(
    const CloudGraphContext& c, CloudOutputs& output)
{
    output = {};
    if (prepared_)
        return CloudResult::failure("CLOUD-PREPARED-FEATURE-GRAPH-CONTEXT");
    if (!created())
        return CloudResult::failure("CLOUD-NOT-CREATED");
    if (pending_)
        return CloudResult::failure("CLOUD-GRAPH-PENDING");
    if (c.cameraId != cameraId_)
        return CloudResult::failure("CLOUD-CAMERA-IDENTITY");
    if (!c.color.id || !c.depth.id)
        return CloudResult::failure("CLOUD-ATTACHMENT-CONTRACT");
    const auto& color = c.graph.textureDesc(c.color);
    const auto& depth = c.graph.textureDesc(c.depth);
    if (color.format != rhi::TextureFormat::Rgba16Float
        || depth.format != rhi::TextureFormat::D32Float || color.extent != depth.extent
        || color.extent.width != plan_.extent.width || color.extent.height != plan_.extent.height
        || color.extent.depth != 1u || color.sampleCount != 1u || depth.sampleCount != 1u)
        return CloudResult::failure("CLOUD-ATTACHMENT-CONTRACT");
    CloudFrameState nextFrame;
    const auto built = CloudFrameParameters::build(c,
        device_->backend(),
        config_,
        plan_,
        assetDesc_,
        samplingFrame_,
        historyValid_ ? &slots_[previousSlot_].frame : nullptr,
        nextFrame);
    if (!built.success)
        return built;
    std::uint32_t index = static_cast<std::uint32_t>(slots_.size());
    for (std::uint32_t i = 0; i < slots_.size(); ++i)
        if (i != previousSlot_ && (!slots_[i].completion || slots_[i].completion->completed())) {
            index = i;
            break;
        }
    if (index == slots_.size())
        return CloudResult::failure("CLOUD-FRAMES-IN-FLIGHT");
    auto& slot = slots_[index];
    slot.frame = nextFrame;
    auto& p = slot.frame.parameters;
    const bool history = slot.frame.historyUsed;
    const auto& old = slots_[previousSlot_];
    if (const auto written = device_->writeBuffer(*slot.constants, &p, sizeof(p)); !written)
        return CloudResult::failure("CLOUD-CONSTANT-UPLOAD", written);
    using D = rhi::DescriptorType;
    for (auto& set : slot.sets)
        bindBuffer(*set, 0u, D::UniformBuffer, *slot.constants);
    bindBuffer(*slot.sets[0], 1u, D::ReadOnlyStorageBuffer, *asset_);
    bindBuffer(*slot.sets[0], 3u, D::StorageBuffer, *slot.raw);
    bindBuffer(*slot.sets[1], 1u, D::ReadOnlyStorageBuffer, *slot.raw);
    const auto historyInput = history ? old.resolved : slot.raw;
    bindBuffer(*slot.sets[1], 2u, D::ReadOnlyStorageBuffer, *historyInput);
    bindBuffer(*slot.sets[1], 3u, D::StorageBuffer, *slot.resolved);
    bindBuffer(*slot.sets[2], 1u, D::ReadOnlyStorageBuffer, *slot.resolved);
    auto& graph = c.graph;
    const auto constants = graph.importBufferRef(slot.constants);
    const auto asset = graph.importBufferRef(asset_);
    const auto raw = graph.importBufferRef(slot.raw);
    const auto resolved = graph.importBufferRef(slot.resolved);
    const auto previous = graph.importBufferRef(historyInput);
    const auto outputColor = graph.importTextureRef(slot.color);
    graph.addPass("Cloud.Raymarch")
        .kind(render_graph::PassKind::Compute)
        .queue(render_graph::QueueRole::Graphics)
        .read(constants, rhi::ResourceState::ShaderRead)
        .read(asset, rhi::ResourceState::ShaderRead)
        .read(c.depth, rhi::ResourceState::ShaderRead)
        .write(raw, rhi::ResourceState::ShaderWrite)
        .execute([this, index, depthHandle = c.depth, &graph](render_graph::RenderContext& rc) {
            bindTexture(
                slots_[index], 0u, *slots_[index].sets[0], 2u, graph.texture(depthHandle), true);
            recordCompute(rc, 0u, index);
        });
    graph.addPass("Cloud.Temporal")
        .kind(render_graph::PassKind::Compute)
        .queue(render_graph::QueueRole::Graphics)
        .read(constants, rhi::ResourceState::ShaderRead)
        .read(raw, rhi::ResourceState::ShaderRead)
        .read(previous, rhi::ResourceState::ShaderRead)
        .write(resolved, rhi::ResourceState::ShaderWrite)
        .execute([this, index](render_graph::RenderContext& rc) {
            recordCompute(rc, 1u, index);
        });
    pending_ = true;
    executionValidated_ = false;
    pendingSlot_ = index;
    pendingPrevious_ = previousSlot_;
    ++generation_;
    graph.addPass("Cloud.Composite")
        .read(constants, rhi::ResourceState::ShaderRead)
        .read(resolved, rhi::ResourceState::ShaderRead)
        .read(c.color, rhi::ResourceState::ShaderRead)
        .read(c.depth, rhi::ResourceState::ShaderRead)
        .writeAttachment(outputColor,
            rhi::ResourceState::ColorAttachment,
            rhi::LoadOp::DontCare,
            rhi::StoreOp::Store)
        .onSubmitted(*this, {cameraId_, generation_})
        .executeRenderPass([this, index, colorHandle = c.color, depthHandle = c.depth, &graph](
                               render_graph::RenderPassContext& context) {
            auto& encoder = context.renderPass();
            auto& s = slots_[index];
            bindTexture(s, 1u, *s.sets[2], 2u, graph.texture(colorHandle), false);
            bindTexture(s, 0u, *s.sets[2], 3u, graph.texture(depthHandle), true);
            bindRasterPipeline(encoder, *pipelines_[2].graphics, plan_.extent)
                .status()
                .requireSuccess();
            encoder.bindDescriptorSet(0u, *s.sets[2]).status().requireSuccess();
            encoder.draw(3u, 1u, 0u, 0u).status().requireSuccess();
        });
    output = {outputColor, resolved, constants, history, plan_.retainedGpuBytes};
    return {};
}

} // namespace arp::renderer::cloud
