#include "prepared_offscreen.h"

#include "core/diagnostics/frame_time_statistics.h"
#include "platform/renderdoc_capture_scope.h"
#include "renderer/render_graph/original_frame_graph_execution.h"
#include "renderer/volumetric_cloud/cloud_prepared_descriptors.h"
#include "renderer/volumetric_cloud/cloud_prepared_feature.h"
#include "renderer/volumetric_cloud/cloud_scene_binding.h"
#include "rhi/frontend/memory/memory_allocator_backing.h"
#include "rhi/frontend/query/query_creation.h"
#include "rhi/frontend/query/query_pool_arguments.h"
#include "rhi/semantics/render_target_coordinates.h"
#include "rhi/semantics/transfer_upload_destination_validation.h"
#include "rhi/semantics/transfer_validation.h"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace arp::cloud_demo {
namespace {
using namespace rhi;
using namespace renderer::cloud;
using namespace render_graph;
using Sources = OriginalCommandResourceSources;

// Authored demo ceilings, never queried device capabilities or driver bytes.
constexpr std::uint64_t cpuBytes = 4u * 1024u * 1024u;
constexpr std::uint64_t initializationBytes = 128u * 1024u * 1024u;
constexpr std::uint32_t commandCapacity = 64u, ownerCapacity = 2048u;

void require(const char* id)
{
    if (id)
        throw std::runtime_error(id);
}

void require(const CloudResult& r)
{
    require(r.success ? nullptr : r.diagnostic);
}

auto quota(std::uint64_t bytes = cpuBytes)
{
    return core::makeShared<core::CpuMemoryQuota>(bytes);
}

OriginalRenderPassPreparationRequest preparation()
{
    return {6u,
        true,
        {1u, true, 2u, 1u, 3u, {1u, true, 2u, 0u, 0u, 0u, 1024u, cpuBytes}},
        7u,
        2u,
        OriginalRenderPassContentBudget{3u, true, 3u, 1u, 64u, 512u, 512u},
        OriginalRenderPassRecordingBudget{3u, true, 512u, 1024u}};
}

struct Flight final : PassSubmissionObserver {
    std::shared_ptr<core::CpuMemoryQuota> intent = quota(), states = quota(), recording = quota();
    core::UniquePtr<FrameGraph> graph;
    core::UniquePtr<OriginalFrameGraphExecution> execution;
    std::shared_ptr<const GpuCompletion> completion;
    std::shared_ptr<QueryPool> timingPool;
    std::uint64_t timingSerial = 0u;
    bool historyUsed = false;

    void onSubmitted(
        PassSubmissionToken, const std::shared_ptr<const GpuCompletion>& fence) noexcept override
    {
        completion = fence;
    }

    bool ready() const noexcept { return !completion || completion->completed(); }

    void retire()
    {
        require(ready() ? nullptr : "CLOUD-DEMO-PREPARED-IN-FLIGHT");
        execution.reset();
        graph.reset();
        completion.reset();
    }
};

// Declared last so failure drains the real device before releasing graph owners.
struct Drain final {
    GpuDevice& device;

    ~Drain() { device.waitIdle(); }
};

void createFeature(const PreparedOffscreenRequest& request,
    const std::shared_ptr<core::CpuMemoryQuota>& sourceQuota,
    VolumetricCloudFeature& feature)
{
    CloudPreparedPipelineCreateContext p{request.device};
    p.selection = {1u,
        request.compactHistory       ? CloudPreparedResolve::Reconstruction2
            : request.reconstruction ? CloudPreparedResolve::Reconstruction1
                                     : CloudPreparedResolve::Temporal1,
        request.reconstruction
            ? CloudReconstructionConfig{request.compactHistory ? 2u : 1u, .025f, .025f}
            : CloudReconstructionConfig{}};
    p.resources = {request.config,
        request.extent,
        request.asset.cells.size() * sizeof(core::Vec4),
        request.config.framesInFlight * kCloudPipelineCount,
        request.config.framesInFlight * (request.reconstruction ? 15u : 12u)};
    const core::pmr::String compute = ARP_CLOUD_PREPARED_COMPUTE_DIR;
    const core::pmr::String graphics = ARP_CLOUD_PREPARED_GRAPHICS_DIR;
    p.publications = {compute + "/cloud_raymarch.computeMain.entry.yaml",
        compute + "/cloud_temporal.computeMain.entry.yaml",
        graphics + "/cloud_composite.graphics.module.yaml",
        compute + "/cloud_spatial_resolve.computeMain.entry.yaml",
        graphics + "/cloud_spatial_composite.graphics.module.yaml",
        compute + "/cloud_compact_resolve.computeMain.entry.yaml",
        graphics + "/cloud_compact_composite.graphics.module.yaml"};
    p.preparation = preparation();
    CloudPreparedResourcePlan plan;
    require(CloudPreparedPipelines::planResources(
        p.selection, p.resources, request.device.capabilities().computeResources, plan));
    const auto lowering =
        OriginalRenderPassPreparationContract::lowering(request.device.backend(), p.preparation);
    require(lowering.recordingAvailable ? nullptr : lowering.diagnostic);
    // Explicit caller-owned prerequisites; the legacy device path has not
    // opted into original factory registration. These L2 APIs grant no new
    // backend support and preserve their independent native-loss validation.
    request.device.prepareOriginalDeviceLifetime({1u, true, 1u, 2u, cpuBytes}, quota())
        .requireSuccess();
    request.device.prepareOriginalDeviceNativeResultLoss({1u, true, 1u, 2u, cpuBytes}, quota())
        .requireSuccess();
    OriginalResourceRegistrationBudget registry;
    registry.contractVersion = 10u;
    registry.prototypeOptIn = true;
    registry.maxBuffers =
        2u * request.config.framesInFlight + 6u + (request.reconstruction ? 2u : 0u);
    registry.maxTextures = 3u;
    registry.maxTextureViews = 5u;
    registry.maxPipelineLayouts = 3u;
    registry.maxGraphicsPipelines = 1u;
    registry.maxComputePipelines = 2u;
    registry.maxDescriptorArenas = 1u;
    registry.maxDescriptorSets = 3u;
    registry.maxRetainedOwners = ownerCapacity;
    registry.maxCpuMetadataBytes = cpuBytes;
    if (request.timings) {
        registry.queries = {1u, true, 1u};
        registry.queryNativeLoss = {1u, true};
        registry.maxRetainedOwners += OriginalResourceRegistrationContract::ownerCount(
            OriginalRegisteredResourceKind::QueryPool, registry.contractVersion);
    }
    const auto loss = request.device.observeOriginalDeviceNativeLoss();
    loss.status().requireSuccess();
    require(loss ? nullptr : "CLOUD-DEMO-NATIVE-LOSS-OBSERVATION");
    request.device
        .prepareOriginalTypedNativeLossRegistration({3u, true}, registry, quota(), loss.value())
        .requireSuccess();
    p.orchestrationQuota = quota();
    auto& b = p.budget;
    b.maxCpuOrchestrationBytes = cpuBytes;
    b.computeLoad = {cpuBytes, 8u * cpuBytes, cpuBytes, 7u};
    b.graphicsLoad = {cpuBytes, 8u * cpuBytes, cpuBytes, 4u, 4u, 256u, 2u};
    b.computeInput = {1u, cpuBytes};
    b.graphicsInput = {1u, cpuBytes};
    b.computeCreation = {1u, true, cpuBytes, 256u, cpuBytes, cpuBytes};
    b.graphicsCreation = {1u, true, cpuBytes, 256u, cpuBytes, cpuBytes};
    b.computeWrapper = b.graphicsWrapper = {2u, true, cpuBytes};
    for (auto& q : p.quotas)
        q = {quota(), quota(), quota(), quota(), quota()};
    CloudPreparedResourceCreateContext r{request.device, request.asset};
    r.contractVersion = 1u;
    r.prototypeOptIn = true;
    r.cameraId = 1u;
    r.selection = p.selection;
    r.resources = p.resources;
    r.sampleMemory = MemoryUsage::CpuToGpu;
    if (request.hostDeviceBuffers)
        r.hostVisibleDeviceLocal = {1u, true};
    r.maxCpuOwnerBytes = cpuBytes;
    r.maxCpuInitializationBytes = initializationBytes;
    r.ownerQuota = quota();
    r.initializationQuota = quota(initializationBytes);
    r.sourceQuota = sourceQuota;
    r.historyQuota = quota();
    r.retainedLogicalBytes =
        core::makeShared<core::AtomicCapacityBudget>(request.config.gpuBudgetBytes);
    CloudPreparedFeatureCreateContext c{p, r};
    c.contractVersion = 1u;
    c.prototypeOptIn = true;
    c.maxCpuStateBytes = cpuBytes;
    c.stateQuota = quota();
    core::pmr::String diagnostic;
    const auto result = request.scenePacket.environment.cloud
        ? feature.createScene(*request.scenePacket.environment.cloud, c, diagnostic)
        : feature.create(c, diagnostic);
    if (!result.success)
        throw std::runtime_error(
            diagnostic.empty() ? result.diagnostic : core::toStdString(diagnostic));
}

// The caller composes the scene attachments and pending cloud buffers into one
// inventory. Reset history may alias raw; canonical owners appear only once.
class FrameSources final {
public:
    FrameSources(GpuDevice& device, std::shared_ptr<core::CpuMemoryQuota> quota)
        : device_(device), quota_(std::move(quota))
    {}

    std::size_t addBuffer(const std::shared_ptr<const OriginalCommandBufferLease>& lease)
    {
        for (std::size_t i = 0u; i < count_; ++i)
            if (const auto* existing =
                    std::get_if<std::shared_ptr<const OriginalCommandBufferLease>>(&prefix_[i]);
                existing && existing->get() == lease.get())
                return i;
        return append(lease);
    }

    std::size_t attachment(Extent2D extent, TextureFormat format, TextureUsage extra)
    {
        TextureDesc d;
        d.extent = {extent.width, extent.height, 1u};
        d.format = format;
        d.usage = TextureUsage::RenderAttachment | extra;
        const char* id = nullptr;
        const auto allocation = device_.queryOriginalContentTextureAllocation(d, 4u).takeValue();
        require(id);
        std::uint64_t footprint = 0u;
        require(semantics::TextureUploadDestinationValidation::footprint(d, footprint));
        auto object =
            device_
                .createOriginalContentTexture(
                    d, {4u, true, 1u, 1u, footprint, 1u, cpuBytes, 1u, allocation}, quota_)
                .takeValue();
        require(id);
        auto lease = OriginalCommandTextureLease::prepareOriginal(
            object, {1u, true, 2u, cpuBytes}, quota_, id);
        require(id);
        return append(lease);
    }

    std::size_t view(std::size_t parent, TextureUsage usage)
    {
        const auto& texture =
            std::get<std::shared_ptr<const OriginalCommandTextureLease>>(prefix_[parent]);
        TextureViewDesc d;
        d.format = texture->layout().format;
        d.aspect =
            d.format == TextureFormat::D32Float ? TextureAspect::Depth : TextureAspect::Color;
        d.usage = usage;
        auto textureCreation0 = device_.createTextureView(*texture->originalObject(), d);
        auto object = (textureCreation0 ? std::move(textureCreation0).takeValue()
                                        : decltype(std::move(textureCreation0).takeValue()){});
        const char* id = nullptr;
        auto lease = OriginalCommandTextureViewLease::prepareOriginal(
            object, {1u, true, 2u, cpuBytes}, quota_, id);
        require(id);
        auto source = OriginalCommandTextureViewSource::prepareOriginal(
            lease, texture, {1u, true, 5u, cpuBytes}, quota_, id);
        require(id);
        return append(source);
    }

    std::size_t readback(std::uint64_t bytes)
    {
        require(bytes && bytes <= initializationBytes ? nullptr : "CLOUD-DEMO-READBACK-BUDGET");
        BufferDesc d;
        d.sizeBytes = bytes;
        d.memory = MemoryUsage::GpuToCpu;
        d.usage = ResourceUsage::CopyDst;
        d.initialState = ResourceState::CopyDst;
        auto bufferCreation0 = device_.createBuffer(d);
        auto object = (bufferCreation0 ? std::move(bufferCreation0).takeValue()
                                       : decltype(std::move(bufferCreation0).takeValue()){});
        require(object ? nullptr : "CLOUD-DEMO-READBACK-CREATE");
        {
            const auto scratch = quota(initializationBytes);
            core::CpuMemoryQuotaScope scope(scratch);
            core::pmr::Vector<std::byte> zeros(static_cast<std::size_t>(bytes));
            const auto result = device_.writeBuffer(*object, zeros.data(), bytes);
            require(result.ok() ? nullptr : "CLOUD-DEMO-READBACK-INITIALIZATION");
        }
        object->sealHostWrites();
        const char* id = nullptr;
        auto lease = OriginalCommandBufferLease::prepareOriginal(
            object, {1u, true, 2u, cpuBytes}, quota_, id);
        require(id);
        return addBuffer(lease);
    }

    std::shared_ptr<Sources> inventory(bool timing)
    {
        OriginalCommandAdmissionBudget b;
        b.contractVersion = 1u;
        b.prototypeOptIn = true;
        b.maxCommands = b.maxReferences = b.maxInputDescriptors = commandCapacity;
        b.maxStateObservations = b.maxTextureRanges = commandCapacity;
        b.maxPassColorAttachments = 2u;
        b.maxPassAttachmentReferences = 3u;
        b.maxLabelBytes = 1024u;
        b.maxGraphOwners = ownerCapacity;
        b.maxCpuBytes.fill(cpuBytes);
        for (std::size_t i = 0u; i < count_; ++i)
            std::visit(
                [&](const auto& source) {
                    ++b.maxSourceOwners[static_cast<std::size_t>(source->domain)];
                },
                prefix_[i]);
        b.maxSourceOwners[static_cast<std::size_t>(CommandReferenceDomain::Pipeline)] = 3u;
        b.maxSourceOwners[static_cast<std::size_t>(CommandReferenceDomain::Descriptor)] = 3u;
        if (timing) {
            b.maxSourceOwners[static_cast<std::size_t>(CommandReferenceDomain::Query)] = 1u;
            b.maxGraphOwners += OriginalCommandQueryPoolSource::cpuOwnerSlots;
        }
        const char* id = nullptr;
        auto result = Sources::prepareColdOriginalTyped(
            prefix_.data(), count_, b, {timing ? 9u : 8u, true, timing ? 7u : 6u}, quota_, id);
        require(id);
        return result;
    }

    TextureHandle importTexture(FrameGraph& graph, std::size_t index) const
    {
        const auto& lease =
            std::get<std::shared_ptr<const OriginalCommandTextureLease>>(prefix_[index]);
        return graph.importTextureRef({lease, const_cast<GpuTexture*>(lease->originalObject())});
    }

    BufferHandle importBuffer(FrameGraph& graph, std::size_t index) const
    {
        const auto& lease =
            std::get<std::shared_ptr<const OriginalCommandBufferLease>>(prefix_[index]);
        return graph.importBufferRef({lease, const_cast<GpuBuffer*>(lease->originalObject())});
    }

    template <class Pipeline>
    std::size_t appendPipeline(
        std::shared_ptr<Sources>& inventory, const std::shared_ptr<Pipeline>& pipeline)
    {
        using Source = std::conditional_t<std::is_same_v<Pipeline, RenderPipeline>,
            OriginalCommandGraphicsPipelineSource,
            OriginalCommandComputePipelineSource>;
        const char* id = nullptr;
        auto source = Source::prepareOriginal(pipeline,
            {2u,
                true,
                Source::kind,
                pipeline->originalResourceRegistration().generation(),
                cpuBytes,
                Source::exclusiveOwnerCount},
            quota_,
            device_,
            id);
        require(id);
        const auto index = inventory->sources().size();
        require(Sources::appendOriginalTyped(inventory, source, device_));
        return index;
    }

private:
    std::size_t append(Sources::Source source)
    {
        require(count_ < prefix_.size() ? nullptr : "CLOUD-DEMO-SOURCE-CAPACITY");
        prefix_[count_] = std::move(source);
        return count_++;
    }

    GpuDevice& device_;
    std::shared_ptr<core::CpuMemoryQuota> quota_;
    std::array<Sources::Source, 16u> prefix_{};
    std::size_t count_ = 0u;
};

OriginalFrameGraphBudget graphBudget(std::size_t sourceCount, bool spatial)
{
    OriginalFrameGraphBudget b;
    b.contractVersion = 1u;
    b.prototypeOptIn = true;
    b.maxCpuIntentBytes = cpuBytes;
    b.inputs = {10u, true, 3u, 3u};
    b.states = {5u,
        true,
        1u,
        static_cast<std::uint32_t>(sourceCount + 4u),
        32u,
        32u,
        ownerCapacity,
        cpuBytes};
    const auto accesses = spatial ? 15u : 12u;
    auto& c = b.states.descriptorConsumption;
    c = {4u, true, 1u, 1u, true, true, 3u, accesses};
    c.maxTextureAccesses = spatial ? 4u : 3u;
    c.generalShaderResourcesVersion = 2u;
    c.generalShaderResourcesOptIn = true;
    auto& r = b.states.renderDescriptorUsage;
    r = {4u, true, 1u, 1u, true, true, commandCapacity, 1u, 4u};
    r.maxTextureAccesses = 2u;
    r.generalShaderResourcesVersion = 2u;
    r.generalShaderResourcesOptIn = true;
    auto& s = b.stream;
    s.contractVersion = 5u;
    s.prototypeOptIn = true;
    s.maxCommands = s.maxDescriptors = s.maxReferences = commandCapacity;
    s.maxCopyElements = 1u;
    s.maxRenderPasses = 2u;
    s.maxAttachmentReferences = 3u;
    s.maxPipelineBinds = s.maxDescriptorBinds = s.maxConsumptions = 3u;
    s.maxImplicitAccesses = accesses + 4u;
    s.maxRetainedOwners = ownerCapacity;
    s.maxCpuMetadataBytes = cpuBytes;
    s.descriptorConsumption = c;
    s.renderDescriptorUsage = r;
    s.stateSequence = {5u, true, commandCapacity, 0u, 32u, 64u, accesses + 4u};
    b.preparation = preparation();
    return b;
}

void assembleFrame(const PreparedOffscreenRequest& r,
    const std::shared_ptr<core::CpuMemoryQuota>& sourceQuota,
    VolumetricCloudFeature& feature,
    Flight& flight)
{
    flight.graph = core::makeUnique<FrameGraph>(r.device);
    auto& graph = *flight.graph;
    if (r.timings)
        require(flight.timingPool->reset().success ? nullptr : "CLOUD-DEMO-TIMING-RESET");
    CloudGraphContext c{graph, {}, {}};
    c.layer = r.layer;
    c.cameraPosition = {0.f,
        r.camera == "below"        ? 20.f
            : r.camera == "inside" ? 2400.f
                                   : 6000.f,
        -100.f};
    c.view = core::lookAt(c.cameraPosition,
        c.cameraPosition + core::Vec3{.25f, r.camera == "above" ? -.5f : .25f, 1.f});
    c.projection = core::perspective(65.f, float(r.extent.width) / r.extent.height, 1.f, 100000.f);
    semantics::applyProjectionYConvention(c.projection.m.data(), r.device.backend());
    c.sunDirection = core::normalize(core::Vec3{.7f, .5f, .8f});
    c.sunRadiance = {12.f, 11.f, 10.f};
    c.ambientRadiance = {.3f, .4f, .55f};
    c.time = 10.f;
    CloudPreparedFrameBuffers buffers;
    if (r.scenePacket.environment.cloud)
        require(feature.prepareSceneFrame(*r.scenePacket.environment.cloud, c, buffers));
    else
        require(feature.prepareFrame(c, buffers));
    flight.historyUsed = feature.preparedHistory()->pendingFrame().historyUsed;
    FrameSources sources(r.device, sourceQuota);
    CloudPreparedDescriptorLocations locations;
    locations.constants = sources.addBuffer(buffers.constants);
    locations.density = sources.addBuffer(buffers.density);
    locations.raw = sources.addBuffer(buffers.raw);
    locations.previous = sources.addBuffer(buffers.previous);
    locations.resolved = sources.addBuffer(buffers.resolved);
    if (r.reconstruction)
        locations.reconstructionConstants = sources.addBuffer(buffers.reconstructionConstants);
    const std::array parents{
        sources.attachment(r.extent, TextureFormat::Rgba16Float, TextureUsage::Sampled),
        sources.attachment(r.extent, TextureFormat::D32Float, TextureUsage::Sampled),
        sources.attachment(r.extent, TextureFormat::Rgba16Float, TextureUsage::CopySrc)};
    locations.color = sources.view(parents[0], TextureUsage::Sampled);
    locations.depth = sources.view(parents[1], TextureUsage::Sampled);
    const std::array attachments{sources.view(parents[0], TextureUsage::RenderAttachment),
        sources.view(parents[1], TextureUsage::RenderAttachment),
        sources.view(parents[2], TextureUsage::RenderAttachment)};
    const auto aligned =
        core::alignCpuAllocationOffsetUp(semantics::TextureTransferValidation::copyRowBytes(
                                             TextureFormat::Rgba16Float, r.extent.width),
            kTextureUploadRowPitchAlignment);
    require(
        aligned.success && aligned.alignedValue <= UINT32_MAX ? nullptr : "CLOUD-DEMO-COPY-PITCH");
    const auto readback = sources.readback(aligned.alignedValue * r.extent.height);
    auto inventory = sources.inventory(r.timings);
    std::size_t queryIndex = SIZE_MAX;
    if (r.timings) {
        using QuerySource = OriginalCommandQueryPoolSource;
        const char* id = nullptr;
        const auto query = QuerySource::prepareOriginal(flight.timingPool,
            {1u,
                true,
                flight.timingPool->originalResourceRegistration().generation(),
                cpuBytes,
                QuerySource::cpuOwnerSlots},
            sourceQuota,
            r.device,
            id);
        require(id);
        queryIndex = inventory->sources().size();
        require(Sources::appendOriginalTyped(inventory, query, r.device));
    }
    const auto& pipelines = *feature.preparedPipelines();
    const std::array pipelineIndices{sources.appendPipeline(inventory, pipelines.raymarch()),
        sources.appendPipeline(inventory, pipelines.resolve()),
        sources.appendPipeline(inventory, pipelines.composite())};
    auto arenaCreation = r.device.createOriginalDescriptorArena(
        {"Cloud.DemoPrepared", 3u, r.reconstruction ? 15u : 12u});
    arenaCreation.status().requireSuccess();
    auto arena = std::move(arenaCreation).takeValue();
    require(arena ? nullptr : "CLOUD-DEMO-DESCRIPTOR-ARENA");
    CloudPreparedDescriptorPublishContext publication{
        r.device, *feature.preparedResources(), pipelines, inventory, arena};
    publication.contractVersion = 1u;
    publication.prototypeOptIn = true;
    publication.locations = locations;
    publication.pipelineSources = pipelineIndices;
    publication.maxCpuOwnerBytes = cpuBytes;
    publication.ownerQuota = quota();
    for (std::size_t pass = 0u; pass < kCloudPipelineCount; ++pass) {
        auto& request = publication.requests[pass];
        request.contractVersion = pass == 2u ? 3u : 4u;
        request.prototypeOptIn = true;
        request.maxBindings = r.reconstruction && pass == 1u ? 7u : 4u;
        request.maxRetainedOwnerSlots = OriginalGeneralDescriptorWriteContract::ownerSlots(
            request.maxBindings, request.contractVersion);
        request.maxCpuBytes.fill(cpuBytes);
        request.maxRetainedAllocationBytes = r.config.gpuBudgetBytes;
        for (auto& q : publication.quotas[pass])
            q = quota();
    }
    CloudPreparedDescriptorOutput descriptors;
    require(CloudPreparedDescriptors::publish(publication, descriptors));
    flight.execution =
        core::makeUnique<OriginalFrameGraphExecution>(graph, inventory, flight.intent);
    auto& execution = *flight.execution;
    std::array<TextureHandle, 3u> textures;
    for (std::size_t i = 0u; i < textures.size(); ++i) {
        textures[i] = sources.importTexture(graph, parents[i]);
        require(execution.bindAttachment(textures[i], attachments[i]));
    }
    execution.clear("Cloud.DemoClear")
        .writeAttachment(textures[0],
            ResourceState::ColorAttachment,
            LoadOp::Clear,
            StoreOp::Store,
            {},
            {.15f, .35f, .65f, 1.f})
        .writeAttachment(
            textures[1], ResourceState::DepthAttachment, LoadOp::Clear, StoreOp::Store);
    CloudPreparedFeatureGraphContext context{execution};
    context.contractVersion = 1u;
    context.prototypeOptIn = true;
    context.frameToken = feature.preparedToken();
    context.color = textures[0];
    context.depth = textures[1];
    context.output = textures[2];
    context.pipelines = pipelineIndices;
    context.descriptors = descriptors.descriptors;
    CloudOutputs output;
    require(feature.contributeGraph(context, output));
    const auto target = sources.importBuffer(graph, readback);
    TextureToBufferCopyDesc copy;
    copy.sourceTexture = graph.texture(output.color).id();
    copy.destinationBuffer = graph.buffer(target).id();
    copy.extent = {r.extent.width, r.extent.height, 1u};
    copy.textureSubresources = {0u, 1u, 0u, 1u, TextureAspect::Color};
    copy.bytesPerRow = static_cast<std::uint32_t>(aligned.alignedValue);
    copy.rowsPerImage = r.extent.height;
    execution.copy("Cloud.DemoReadback", copy)
        .read(output.color, ResourceState::CopySrc)
        .write(target, ResourceState::CopyDst)
        .onSubmitted(flight);
    auto budget = graphBudget(inventory->sources().size(), r.reconstruction);
    if (r.timings) {
        budget.contractVersion = 2u;
        budget.inputs.contractVersion = 11u;
        budget.inputs.maxQueryBindings = 6u;
        budget.inputs.passTiming =
            OriginalPassTimingBudget{1u, true, 1u, 6u, 3u, commandCapacity, 64u};
        const auto& input = flight.timingPool->originalInput();
        budget.timing = OriginalFrameGraphTimingBudget{queryIndex,
            {1u,
                true,
                commandCapacity,
                5u,
                6u,
                0u,
                0u,
                0u,
                0u,
                6u * input->scalarFields().count(),
                6u * input->scopeIds().size(),
                6u * input->label().size(),
                cpuBytes}};
        budget.preparation.contractVersion = 8u;
        budget.preparation.content->contractVersion = 5u;
        budget.preparation.recording->contractVersion = 5u;
        budget.preparation.passTimingRetention =
            CommandRetentionBudget{1u, true, 0u, 1u, 6u, 0u, cpuBytes};
        budget.preparation.passTimingRecordingQuota = flight.recording;
        flight.timingSerial = r.device.latestGpuTiming().completedFrameSerial + 1u;
        require(flight.timingSerial ? nullptr : "CLOUD-DEMO-TIMING-SERIAL-OVERFLOW");
        budget.preparation.passTimingFrameSerial = flight.timingSerial;
        graph.setGpuTimingPassScopes({{"Cloud.Raymarch", 101u, true},
            {"Cloud.Temporal", 103u, true},
            {"Cloud.Composite", 107u, false}});
    }
    require(execution.prepare(budget, flight.intent, flight.states, flight.recording));
}

void createTimingPool(const PreparedOffscreenRequest& r, Flight& flight)
{
    if (!r.timings)
        return;
    const std::array<std::uint64_t, 3u> scopes{101u, 103u, 107u};
    QueryPoolDesc desc;
    desc.label = "Cloud.PreparedDemoTiming/1";
    desc.type = QueryType::Timestamp;
    desc.count = 2u * scopes.size();
    desc.timingScopeIds = scopes.data();
    desc.timingScopeIdCount = scopes.size();
    const char* id = nullptr;
    const auto input = QueryPoolInputSnapshot::prepareOriginal(desc,
        {1u, true, scopes.size(), desc.label.size(), cpuBytes, cpuBytes, cpuBytes},
        flight.intent,
        quota(),
        quota(),
        id);
    require(id);
    auto created = r.device.createOriginalQueryPool(
        input, {1u, true, 1u, desc.count, scopes.size(), desc.label.size(), cpuBytes}, quota());
    created.status().requireSuccess();
    flight.timingPool = std::move(created).takeValue();
    require(flight.timingPool ? nullptr : "CLOUD-DEMO-TIMING-POOL");
}
} // namespace

int runPreparedOffscreen(const PreparedOffscreenRequest& request)
{
    const auto* sceneBinding = request.scenePacket.environment.cloud
        ? renderer::cloud::CloudSceneBinding::from(*request.scenePacket.environment.cloud)
        : nullptr;
    const bool scene = sceneBinding != nullptr;
    require(scene == request.scenePacket.environment.cloud.has_value() ? nullptr
                                                                       : "CLOUD-DEMO-SCENE-INPUT");
    require(!request.compactHistory || request.reconstruction
            ? nullptr
            : "CLOUD-DEMO-COMPACT-REQUIRES-RECONSTRUCTION");
    const auto rootQuota = quota(initializationBytes);
    core::CpuMemoryQuotaScope scope(rootQuota);
    const auto sourceQuota = quota();
    VolumetricCloudFeature feature;
    Flight flight;
    platform::RenderDocCaptureScope capture;
    Drain drain{request.device};
    createFeature(request, sourceQuota, feature);
    createTimingPool(request, flight);
    std::array<core::FrameTimeStatistics, 4u> statistics{core::FrameTimeStatistics(request.frames),
        core::FrameTimeStatistics(request.frames),
        core::FrameTimeStatistics(request.frames),
        core::FrameTimeStatistics(request.frames)};
    bool capturing = false;
    unsigned submitted = 0u, completed = 0u;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (completed < request.frames) {
        if (!flight.ready() || !feature.frameReady()) {
            require(std::chrono::steady_clock::now() < deadline ? nullptr
                                                                : "CLOUD-DEMO-COMPLETION-TIMEOUT");
            std::this_thread::yield();
            continue;
        }
        if (flight.completion) {
            if (request.timings) {
                const auto sample = request.device.latestGpuTiming();
                require(sample.availability == GpuTimingAvailability::Available
                            && sample.completedFrameSerial == flight.timingSerial
                            && sample.scopeCount == 3u
                        ? nullptr
                        : "CLOUD-DEMO-TIMING-COMPLETION");
                const std::array<std::uint64_t, 3u> ids{101u, 103u, 107u};
                double total = 0;
                const bool measured = completed >= request.warmupFrames;
                for (std::size_t i = 0u; i < ids.size(); ++i) {
                    require(
                        sample.scopes[i].scopeId == ids[i] ? nullptr : "CLOUD-DEMO-TIMING-SCOPE");
                    const auto ms = sample.scopes[i].elapsedMs;
                    require(std::isfinite(ms) && ms >= 0 ? nullptr : "CLOUD-DEMO-TIMING-VALUE");
                    total += ms;
                    if (measured)
                        require(
                            statistics[i].add(ms) ? nullptr : "CLOUD-DEMO-TIMING-SAMPLE-BUDGET");
                }
                if (measured)
                    require(statistics[3].add(total) ? nullptr : "CLOUD-DEMO-TIMING-SAMPLE-BUDGET");
                std::cout << "CloudPreparedTimingSample/1 frame=" << completed
                          << " serial=" << sample.completedFrameSerial << " measured=" << measured
                          << " history=" << flight.historyUsed
                          << " raymarchMs=" << sample.scopes[0].elapsedMs
                          << " resolveMs=" << sample.scopes[1].elapsedMs
                          << " compositeMs=" << sample.scopes[2].elapsedMs << " totalMs=" << total
                          << '\n';
            }
            ++completed;
            if (capturing) {
                require(capture.end() ? nullptr : "RENDERDOC-END-FAILED");
                capturing = false;
            }
            flight.retire();
        }
        if (submitted == request.frames)
            break;
        if (submitted == request.captureFrame && !request.capture.empty()) {
            require(capture.begin(request.capture) ? nullptr : "RENDERDOC-INJECTION-UNAVAILABLE");
            capturing = true;
        }
        assembleFrame(request, sourceQuota, feature, flight);
        const auto before = core::defaultCpuAllocator().stats();
        flight.execution->execute();
        const auto after = core::defaultCpuAllocator().stats();
        require(after.allocationCount == before.allocationCount ? nullptr
                                                                : "CLOUD-DEMO-HOT-ALLOCATION");
        require(flight.completion ? nullptr : "CLOUD-DEMO-COMPLETION-MISSING");
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        ++submitted;
    }
    require(feature.preparedHistory()->idle() ? nullptr : "CLOUD-DEMO-HISTORY-IN-FLIGHT");
    if (request.timings) {
        const std::array names{"raymarch", "resolve", "composite", "total"};
        for (std::size_t i = 0u; i < statistics.size(); ++i) {
            double median = 0, p95 = 0;
            require(statistics[i].count() == request.frames - request.warmupFrames
                        && statistics[i].percentile(.5, median)
                        && statistics[i].percentile(.95, p95)
                    ? nullptr
                    : "CLOUD-DEMO-TIMING-MISSING-SAMPLES");
            std::cout << "CloudPreparedTimingSummary/1 scope=" << names[i]
                      << " observations=" << statistics[i].count()
                      << " warmup=" << request.warmupFrames << " medianMs=" << median
                      << " p95Ms=" << p95 << '\n';
        }
        const auto memory = request.device.memoryStats();
        std::cout << "CloudPreparedTimingMemory/1 deviceReportedPeakBytes="
                  << memory.peakAllocatedBytes
                  << " physicalPeakValidated=false includesForeground=false presentation=false\n";
        const auto backing = request.device.observeAllocatorBacking();
        if (backing.state == AllocatorBackingState::Observed) {
            std::cout << "CloudAllocatorBacking/1 backingBytes=" << backing.backingBytes
                      << " peakBackingBytes=" << backing.peakBackingBytes
                      << " blockCount=" << backing.blockCount
                      << " peakBlockCount=" << backing.peakBlockCount
                      << " occupiedBytes=" << backing.occupiedBytes
                      << " allocationCount=" << backing.allocationCount
                      << " unusedBytes=" << backing.unusedBytes
                      << " allocationEvents=" << backing.allocationEvents
                      << " releaseEvents=" << backing.releaseEvents
                      << " scope=resourceAllocator fullPhysicalPeakValidated=false\n";
        } else {
            std::cout << "CloudAllocatorBacking/1 observed=false diagnostic=" << backing.diagnostic
                      << " fullPhysicalPeakValidated=false\n";
        }
    }
    if (scene)
        std::cout << "CloudSceneBinding/1 Prototype resource=" << sceneBinding->resourceId()
                  << " generation=" << sceneBinding->generation() << " accepted=" << submitted
                  << " completed=" << completed
                  << " source=RenderDrawPacket loader=CloudAssetResource\n";
    std::cout << "CloudPreparedDemo/1 Prototype submitted=" << submitted
              << " completed=" << completed << " resolve="
              << (request.compactHistory          ? "Reconstruction/2"
                         : request.reconstruction ? "Reconstruction/1"
                                                  : "Temporal/1")
              << " resolvedStrideBytes="
              << CloudSampleStorage::stride(request.compactHistory ? 2u : 1u) << " bufferPlacement="
              << (request.hostDeviceBuffers ? "HostVisibleDeviceLocal/1" : "Default")
              << " retainedLogicalBytes="
              << (request.reconstruction
                         ? feature.preparedResources()->plan().reconstruction.retainedGpuBytes
                         : feature.preparedResources()->plan().raw.retainedGpuBytes)
              << " hotAllocations=0 presentation=false physicalPeakValidated=false\n";
    return 0;
}
} // namespace arp::cloud_demo
