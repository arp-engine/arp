#include "rhi/backends/webgl/webgl_device.h"

#include "rhi/backends/webgl/webgl_canvas_internal.h"
#include "rhi/backends/webgl/webgl_device.h"
#include "rhi/backends/webgl/webgl_pipeline_internal.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "rhi/gpu_swapchain.h"

// Webgl device
namespace arp::rhi::webgl {
WebGlDevice::WebGlDevice(ConstructionKey,
    core::UniquePtr<WebGlResources> resources,
    std::shared_ptr<core::CpuMemoryQuota> quota,
    std::shared_ptr<const DiagnosticSink> sink)
    : GpuDevice(std::move(sink)), resources_(core::shareUnique(std::move(resources))),
      quota_(std::move(quota)), pipelines_(*this), descriptors_(*this)
{
    bindSubmissionQueue(resources_->queue());
    publishCapabilities(discoverCapabilities());
}

WebGlDevice::~WebGlDevice() = default;

core::UniquePtr<WebGlDevice> WebGlDevice::create(core::UniquePtr<WebGlResources> resources,
    const semantics::WebGlDeviceCompositionRequest& request,
    const std::shared_ptr<core::CpuMemoryQuota>& quota,
    const char*& diagnostic,
    std::shared_ptr<const DiagnosticSink> sink)
{
    diagnostic = semantics::WebGlDeviceCompositionContract::validate(Backend::WebGL, request);
    if (diagnostic)
        return {};
    if (!resources || (diagnostic = resources->currentDiagnostic())) {
        if (!diagnostic)
            diagnostic = "RHI-WEBGL1-DEVICE-ORIGINAL-RESOURCES";
        return {};
    }
    const std::array quotas{
        quota, resources->domain_->metadataQuota, resources->domain_->uploadQuota};
    if (!quota || quota->limitBytes() != request.maxCpuMetadataBytes
        || !core::SharedOwnerProjection::hasIndependentOwners(
            quotas.size(), [&](std::size_t i) noexcept {
                return quotas[i];
            })) {
        diagnostic = "RHI-WEBGL1-DEVICE-CPU-QUOTA";
        return {};
    }
    const auto& capacity = resources->domain_->request.budget.capacity;
    if (capacity.logicalBufferBytes > UINT64_MAX - capacity.logicalTextureBytes) {
        diagnostic = "RHI-WEBGL1-DEVICE-LOGICAL-BUDGET-OVERFLOW";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(quota);
        auto device = core::makeUnique<WebGlDevice>(
            ConstructionKey{}, std::move(resources), quota, std::move(sink));
        device->pipelinePolicy_ = request.pipelines.policyId;
        device->descriptorPolicy_ = request.descriptors.policyId;
        auto pipelines = request.pipelines;
        auto descriptors = request.descriptors;
        pipelines.policyId = device->pipelinePolicy_.c_str();
        descriptors.policyId = device->descriptorPolicy_.c_str();
        if (!device->pipelines_.configureBudget(pipelines)
            || !device->descriptors_.configureBudget(descriptors)) {
            diagnostic = "RHI-WEBGL1-DEVICE-CACHE-BUDGET";
            return {};
        }
        return device;
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-WEBGL1-DEVICE-CPU-ALLOCATION";
        return {};
    }
}

Backend WebGlDevice::backend() const
{
    return Backend::WebGL;
}

DeviceCapabilities WebGlDevice::discoverCapabilities() const
{
    DeviceCapabilities c;
    c.backend = Backend::WebGL;
    c.deviceName = "WebGlDeviceComposition/1 Prototype";
    c.explicitFeatures.ordinaryResourceOwnerReservation = false;
    c.swapchain.requestedImageCount = 0;
    c.swapchain.maxFramesInFlight = 0;
    c.pushConstantLoweringDiagnosticId = "RHI-WEBGL1-DEVICE-PROTOTYPE-ONLY";
    return c;
}

bool WebGlDevice::backendDeviceLost() const noexcept
{
    return !resources_->domain_->contextEpoch.isCurrent()
        || resources_->contextPhase() != semantics::WebGlContextPhase::Ready;
}

MemoryStats WebGlDevice::memoryStats() const
{
    const auto live = resources_->counters();
    MemoryStats stats;
    stats.allocatedBytes = live.logicalBufferBytes + live.logicalTextureBytes;
    stats.liveResourceCount = static_cast<std::uint32_t>(live.objectCount);
    return stats;
}

GpuQueue& WebGlDevice::queue()
{
    return resources_->queue();
}

PipelineCache& WebGlDevice::pipelineCache()
{
    return pipelines_;
}

DescriptorCache& WebGlDevice::descriptorCache()
{
    return descriptors_;
}

const semantics::WebGlRuntimeProfile& WebGlDevice::profile() const noexcept
{
    return resources_->profile();
}

const char* WebGlDevice::enableRecovery(const semantics::WebGlContextRecoveryRequest& request)
{
    return diagnostic_ = resources_->enableRecovery(request);
}

const char* WebGlDevice::enableSurfaceLifecycle(
    const semantics::WebGlSurfaceLifecycleRequest& request)
{
    return diagnostic_ = resources_->enableSurfaceLifecycle(request);
}

semantics::WebGlContextPhase WebGlDevice::contextPhase() const noexcept
{
    return resources_->contextPhase();
}

core::UniquePtr<WebGlResources> WebGlDevice::restoreResources(
    const semantics::WebGlResourceOwnershipRequest& request,
    std::shared_ptr<core::CpuMemoryQuota> metadata,
    std::shared_ptr<core::CpuMemoryQuota> upload,
    const char*& diagnostic)
{
    return resources_->restore(request, std::move(metadata), std::move(upload), diagnostic);
}

const char* WebGlDevice::diagnostic() const noexcept
{
    if (const auto* id = resources_->currentDiagnostic())
        return id;
    return diagnostic_;
}

semantics::WebGlExecutionTelemetryReport WebGlDevice::executionTelemetry() const noexcept
{
    return resources_->executionTelemetry();
}

void WebGlDevice::waitIdle()
{
    diagnostic_ = "RHI-WEBGL1-GPU-COMPLETION-UNAVAILABLE";
    throw core::DiagnosticError(diagnostic_);
}

semantics::WebGlCpuRetirementReport WebGlDevice::retireCpu(
    const semantics::WebGlCpuRetirementRequest& request)
{
    semantics::WebGlCpuRetirementReport report;
    report.diagnostic = semantics::WebGlCpuRetirementContract::validate(Backend::WebGL, request);
    if (report.diagnostic || (report.diagnostic = resources_->retireCpuDomain()))
        return report;
    retireOriginalDeviceLifetime();
    prepared_.reset();
    layout_.reset();
    artifact_.reset();
    descriptors_.clearForShutdown();
    pipelines_.clearForShutdown();
    report.success = report.admissionClosed = true;
    report.retainedResourceCount = resources_->counters().objectCount;
    return report;
}

semantics::ShutdownDrainReport WebGlDevice::drainForShutdown(
    const semantics::ShutdownDrainRequest& request)
{
    const auto started = std::chrono::steady_clock::now();
    return semantics::rejectedShutdownDrainReport(
        Backend::WebGL, started, request, std::chrono::steady_clock::now());
}

const char* WebGlDevice::selectPipelineInputs(const std::shared_ptr<PipelineLayout>& layout,
    const std::shared_ptr<const shader::WebGlShaderProgramArtifact>& artifact,
    const semantics::WebGlPipelineCreationRequest& request)
{
    if ((diagnostic_ = resources_->currentDiagnostic()))
        return diagnostic_;
    if (request.contractVersion != 1)
        return diagnostic_ = "RHI-WEBGL1-PIPELINE-CREATION-VERSION";
    if ((diagnostic_ =
                semantics::WebGlProgramCreationContract::validate(Backend::WebGL, request.program))
        || (diagnostic_ = shader::WebGlShaderProgramArtifact::validateOriginal(artifact)))
        return diagnostic_;
    const auto original = std::dynamic_pointer_cast<WebGlPipelineLayout>(layout);
    if (!original || original->object->domain != resources_->domain_
        || !original->object->current())
        return diagnostic_ = "RHI-WEBGL1-PIPELINE-ORIGINAL-LAYOUT";
    if ((diagnostic_ = artifact->assess(resources_->domain_->runtime->shaderLimits())))
        return diagnostic_;
    layout_ = layout;
    artifact_ = artifact;
    pipelineRequest_ = request;
    return nullptr;
}

Status WebGlDevice::prepareCommand(const std::shared_ptr<RenderPipeline>& pipeline,
    const std::shared_ptr<WebGlFramebuffer>& target,
    const semantics::PreparedGraphicsCommandsRequest& request,
    const std::shared_ptr<core::CpuMemoryQuota>& quota)
{
    return prepareCommand({&pipeline, 1}, target, request, quota);
}

Status WebGlDevice::prepareCommand(core::ArrayView<std::shared_ptr<RenderPipeline>> pipelines,
    const std::shared_ptr<WebGlFramebuffer>& target,
    const semantics::PreparedGraphicsCommandsRequest& request,
    const std::shared_ptr<core::CpuMemoryQuota>& quota)
{
    return prepareCommand(pipelines, {&target, 1}, request, quota);
}

Status WebGlDevice::prepareCommand(core::ArrayView<std::shared_ptr<RenderPipeline>> pipelines,
    core::ArrayView<std::shared_ptr<WebGlFramebuffer>> targets,
    const semantics::PreparedGraphicsCommandsRequest& request,
    const std::shared_ptr<core::CpuMemoryQuota>& quota)
{
    if (prepared_)
        return Status::failure("RHI-WEBGL1-DEVICE-COMMAND-ALREADY-PREPARED");
    if (quota == quota_)
        return Status::failure("RHI-WEBGL1-DEVICE-COMMAND-QUOTA-DOMAIN");
    auto result = WebGlExecution::prepare(*resources_, pipelines, targets, request, quota);
    if (!result)
        return result.status();
    prepared_ = std::move(result).takeValue();
    return Status::success();
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::CommandEncoder>>
WebGlDevice::executeCommandEncoderCreation(const CommandEncoderDesc& desc)
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::CommandEncoder>>;
    if (const auto* id = resources_->currentDiagnostic())
        return Output::failure(id);
    if (desc.maxBindlessPipelines || desc.maxBindlessSnapshots || desc.maxBindlessIndirectAccesses
        || desc.maxBindlessIndirectProcessors || desc.maxBindlessGraphicsAccesses
        || desc.retentionBudget || desc.maxVertexBufferSlots || desc.maxRecordedCommandCount
        || desc.maxResourceOwners || desc.maxDescriptorStorageBytes || desc.maxStagingUploads
        || desc.maxStagingUploadMetadataBytes || desc.maxIndexContentObservations
        || desc.maxIndexContentMetadataBytes)
        return Output::failure("RHI-WEBGL1-DEVICE-COMMAND-RESERVATIONS-UNSUPPORTED");
    if (!prepared_)
        return Output::failure("RHI-WEBGL1-DEVICE-COMMAND-NOT-PREPARED");
    diagnostic_ = nullptr;
    return Output::success(std::move(prepared_));
}

Result<core::UniquePtr<GpuBuffer>> WebGlDevice::executeBufferCreation(const BufferDesc& desc)
{
    auto result = resources_->createBuffer(desc);
    if (!result)
        return Result<core::UniquePtr<GpuBuffer>>::failure(resources_->diagnostic());
    return Result<core::UniquePtr<GpuBuffer>>::success(std::move(result));
}

Status WebGlDevice::executeBufferWrite(
    GpuBuffer& object, const void* data, std::uint64_t bytes, std::uint64_t offset)
{
    return resources_->writeBuffer(object, data, bytes, offset);
}

Result<core::UniquePtr<GpuTexture>> WebGlDevice::executeTextureCreation(const TextureDesc& desc)
{
    auto result = resources_->createTexture(desc);
    if (!result)
        return Result<core::UniquePtr<GpuTexture>>::failure(resources_->diagnostic());
    return Result<core::UniquePtr<GpuTexture>>::success(std::move(result));
}

Result<core::UniquePtr<GpuTextureView>> WebGlDevice::executeTextureViewCreation(
    const GpuTexture& object, const TextureViewDesc& desc)
{
    auto result = resources_->createTextureView(object, desc);
    if (!result)
        return Result<core::UniquePtr<GpuTextureView>>::failure(resources_->diagnostic());
    return Result<core::UniquePtr<GpuTextureView>>::success(std::move(result));
}

Result<core::UniquePtr<GpuSampler>> WebGlDevice::executeSamplerCreation(const SamplerDesc& desc)
{
    auto result = resources_->createSampler(desc);
    if (!result)
        return Result<core::UniquePtr<GpuSampler>>::failure(resources_->diagnostic());
    return Result<core::UniquePtr<GpuSampler>>::success(std::move(result));
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::PipelineLayout>>
WebGlDevice::executePipelineLayoutCreation(const PipelineLayoutDesc& desc)
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::PipelineLayout>>;
    auto result = resources_->createPipelineLayout(desc);
    if (!result)
        return Output::failure(resources_->diagnostic());
    return Output::success(std::move(result));
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorArena>>
WebGlDevice::executeDescriptorArenaCreation(const DescriptorArenaDesc& desc)
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorArena>>;
    auto result = resources_->createDescriptorArena(desc);
    if (!result)
        return Output::failure(resources_->diagnostic());
    return Output::success(std::move(result));
}

core::UniquePtr<WebGlFramebuffer> WebGlDevice::createFramebuffer(
    GpuTexture& color, GpuTexture* depth)
{
    auto result = resources_->createFramebuffer(color, depth);
    diagnostic_ = resources_->diagnostic();
    return result;
}

CommandValidationResult WebGlDevice::uploadTexture(
    GpuTexture& object, const semantics::WebGlColdTextureUpload& upload)
{
    auto result = resources_->uploadTexture(object, upload);
    diagnostic_ = resources_->diagnostic();
    return result;
}

const char* WebGlDevice::enableCanvasReuse(
    Swapchain& canvas, const semantics::WebGlCanvasReuseRequest& request)
{
    return diagnostic_ = resources_->enableCanvasReuse(canvas, request);
}

const char* WebGlDevice::recycleCanvas(
    Swapchain& canvas, const AcquiredFrame& frame, core::UniquePtr<GpuTexture>& image)
{
    return diagnostic_ = resources_->recycleCanvas(canvas, frame, image);
}

PipelineValidationReport WebGlDevice::validateRenderPipeline(const RenderPipelineDesc& desc)
{
    return resources_->validateRenderPipeline(desc, layout_, artifact_, pipelineRequest_);
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderPipeline>>
WebGlDevice::executeRenderPipelineCreation(const RenderPipelineDesc& desc)
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderPipeline>>;
    auto result = resources_->createRenderPipeline(desc, layout_, artifact_, pipelineRequest_);
    if (!result)
        return Output::failure(resources_->diagnostic());
    return Output::success(std::move(result));
}

PipelineValidationReport WebGlDevice::validateComputePipeline(const ComputePipelineDesc&)
{
    PipelineValidationReport result;
    result.backend = Backend::WebGL;
    result.diagnostics = "RHI-WEBGL1-COMPUTE-UNSUPPORTED";
    return result;
}

Result<core::UniquePtr<GpuBufferView>> WebGlDevice::executeBufferViewCreation(
    const GpuBuffer&, const BufferViewDesc&)
{
    return Result<core::UniquePtr<GpuBufferView>>::failure("RHI-WEBGL1-BUFFER-VIEW-UNSUPPORTED");
}

Result<core::UniquePtr<GpuMemoryHeap>> WebGlDevice::executeMemoryHeapCreation(
    std::uint64_t, std::uint64_t, MemoryUsage)
{
    return Result<core::UniquePtr<GpuMemoryHeap>>::failure("RHI-WEBGL1-ALIAS-HEAP-UNAVAILABLE");
}

Result<core::UniquePtr<GpuTexture>> WebGlDevice::executePlacedTextureCreation(
    const TextureDesc&, const GpuMemoryHeap&, std::uint64_t)
{
    return Result<core::UniquePtr<GpuTexture>>::failure("RHI-WEBGL1-PLACED-TEXTURE-UNAVAILABLE");
}

Result<TexturePlacementRequirements> WebGlDevice::executeTexturePlacementQuery(const TextureDesc&)
{
    return Result<TexturePlacementRequirements>::failure("RHI-WEBGL1-PLACED-TEXTURE-UNAVAILABLE");
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::ComputePipeline>>
WebGlDevice::executeComputePipelineCreation(const ComputePipelineDesc&)
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::ComputePipeline>>;
    return Output::failure("RHI-WEBGL1-COMPUTE-UNSUPPORTED");
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::SecondaryCommandEncoder>>
WebGlDevice::executeSecondaryCommandEncoderCreation(const SecondaryCommandEncoderDesc&)
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::SecondaryCommandEncoder>>;
    return Output::failure("RHI-WEBGL1-SECONDARY-UNSUPPORTED");
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderBundleEncoder>>
WebGlDevice::executeRenderBundleEncoderCreation(const RenderBundleDesc&)
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderBundleEncoder>>;
    return Output::failure("RHI-WEBGL1-BUNDLE-UNSUPPORTED");
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::Swapchain>>
WebGlDevice::executeSwapchainCreation(const SwapchainDesc& desc)
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::Swapchain>>;
    auto result = resources_->createCanvas(desc);
    if (!result)
        return Output::failure(resources_->diagnostic());
    return Output::success(std::move(result));
}

std::shared_ptr<WebGlFramebuffer> WebGlDevice::canvasFramebuffer(
    Swapchain& canvas, const AcquiredFrame& frame)
{
    auto result = resources_->canvasFramebuffer(canvas, frame);
    diagnostic_ = resources_->diagnostic();
    return result;
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuFence>> WebGlDevice::executeFenceCreation()
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuFence>>;
    return Output::failure("RHI-WEBGL1-GPU-COMPLETION-UNAVAILABLE");
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuSemaphore>>
WebGlDevice::executeSemaphoreCreation()
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuSemaphore>>;
    return Output::failure("RHI-WEBGL1-GPU-COMPLETION-UNAVAILABLE");
}

::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuTimelineSemaphore>>
WebGlDevice::executeTimelineSemaphoreCreation(std::uint64_t)
{
    using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuTimelineSemaphore>>;
    return Output::failure("RHI-WEBGL1-GPU-COMPLETION-UNAVAILABLE");
}

Result<core::UniquePtr<QueryPool>> WebGlDevice::executeQueryPoolCreation(const QueryPoolDesc&)
{
    return Result<core::UniquePtr<QueryPool>>::failure("RHI-WEBGL1-QUERY-UNAVAILABLE");
}
} // namespace arp::rhi::webgl

// Webgl ordered graphics
namespace arp::rhi::webgl {

class WebGlOrderedGraphicsPayload final : public OriginalOrderedGraphicsExecution::Payload {
public:
    WebGlOrderedGraphicsPayload(const GpuDevice& device,
        core::LifetimeEpoch::Ticket lifetime,
        std::shared_ptr<WebGlResources> resources,
        std::shared_ptr<core::CpuMemoryQuota> quota,
        std::shared_ptr<core::CpuMemoryQuota> deviceQuota,
        OrderedGraphicsExecutionRequest request)
        : device_(&device), lifetime_(std::move(lifetime)), resources_(std::move(resources)),
          quota_(std::move(quota)), deviceQuota_(std::move(deviceQuota)), request_(request)
    {}

    const char* current() const noexcept
    {
        if (!lifetime_.isCurrent())
            return "RHI-ORDERED-GRAPHICS-DEVICE-RETIRED";
        return resources_->currentDiagnostic();
    }

    const char* diagnostic(const GpuDevice& device) const noexcept override
    {
        return &device == device_ ? current() : "RHI-ORDERED-GRAPHICS-DEVICE-MISMATCH";
    }

    const char* metadataQuotaDiagnostic(
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept override
    {
        if (const auto* id = current())
            return id;
        const auto& domain = resources_->domain_;
        const std::array owners{
            quota, quota_, deviceQuota_, domain->metadataQuota, domain->uploadQuota};
        return quota
                && core::SharedOwnerProjection::hasIndependentOwners(owners.size(),
                    [&](std::size_t i) noexcept {
                        return owners[i];
                    })
            ? nullptr
            : "RHI-ORDERED-GRAPHICS-CPU-QUOTA";
    }

    Result<core::UniquePtr<CommandEncoder>> prepare(
        core::ArrayView<std::shared_ptr<RenderPipeline>> pipelines,
        core::ArrayView<OrderedGraphicsTarget> targets,
        const semantics::PreparedGraphicsCommandsRequest& request,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) override
    {
        using Prepared = Result<core::UniquePtr<CommandEncoder>>;
        if (const auto* id = current())
            return Prepared::failure(id);
        if (submissions_ >= request_.maxSubmissions)
            return Prepared::failure("RHI-ORDERED-GRAPHICS-SUBMISSION-BUDGET");
        if (request.contractVersion < 3 || request.contractVersion > 5)
            return Prepared::failure("RHI-ORDERED-GRAPHICS-COMMAND-VERSION");
        if (const auto* id = semantics::PreparedGraphicsCommandsContract::validate(request))
            return Prepared::failure(id);
        if (pipelines.empty() || pipelines.size() > request.maxPipelines || targets.empty()
            || targets.size() > request.maxTargets) {
            return Prepared::failure("RHI-ORDERED-GRAPHICS-CATALOG-BUDGET");
        }
        const auto& domain = resources_->domain_;
        if (!quota || quota->limitBytes() != request.issue.maxCpuMetadataBytes
            || metadataQuotaDiagnostic(quota)) {
            return Prepared::failure("RHI-ORDERED-GRAPHICS-COMMAND-QUOTA");
        }
        // Validate every owner before creating any target. Publication identity,
        // original profile limits and extensions were consumed at pipeline creation.
        for (const auto& pipeline : pipelines) {
            const auto original = std::dynamic_pointer_cast<WebGlRenderPipeline>(pipeline);
            if (!original || original->impl->object->domain != domain
                || !original->impl->object->current()) {
                return Prepared::failure("RHI-ORDERED-GRAPHICS-PIPELINE-OWNER");
            }
            const auto& artifact = original->impl->program->artifact();
            const auto& r = request_.requirements;
            if (artifact->vertex().inputs.size() > r.vertexAttributes
                || artifact->vertex().uniformVectors > r.vertexUniformVectors
                || artifact->fragment().uniformVectors > r.fragmentUniformVectors
                || artifact->vertex().pairs.size() > r.vertexTextureUnits
                || artifact->fragment().pairs.size() > r.fragmentTextureUnits) {
                return Prepared::failure("RHI-ORDERED-GRAPHICS-PIPELINE-REQUIREMENTS");
            }
        }
        for (const auto& target : targets) {
            if (!target.color
                || target.color->desc().extent.width > request_.requirements.textureWidth
                || target.color->desc().extent.height > request_.requirements.textureHeight) {
                return Prepared::failure("RHI-ORDERED-GRAPHICS-TARGET-REQUIREMENTS");
            }
        }
        try {
            core::CpuMemoryQuotaScope scope(quota_);
            core::pmr::Vector<std::shared_ptr<WebGlFramebuffer>> owners{
                &core::defaultCpuMemoryResource()};
            owners.reserve(targets.size());
            for (const auto& target : targets) {
                auto owner = resources_->retainFramebuffer(*target.color, target.depthStencil);
                if (!owner) {
                    return Prepared::failure(resources_->diagnostic());
                }
                owners.push_back(std::move(owner));
            }
            auto prepared = WebGlExecution::prepare(*resources_, pipelines, owners, request, quota);
            if (!prepared)
                return prepared;
            auto encoder = std::move(prepared).takeValue();
            DeviceRuntime::bindRecording(*encoder, *device_);
            return Prepared::success(std::move(encoder));
        } catch (const std::bad_alloc&) {
            return Prepared::failure("RHI-ORDERED-GRAPHICS-CPU-ALLOCATION");
        }
    }

    SubmitResult submit(const CommandBuffer& commands) override
    {
        if (const auto* id = current())
            return rhi::SubmitResult::rejected(rhi::Status::failure(id), 0u);
        if (submissions_ >= request_.maxSubmissions)
            return rhi::SubmitResult::rejected(
                rhi::Status::failure("RHI-ORDERED-GRAPHICS-SUBMISSION-BUDGET"), 0u);
        auto result = resources_->queue().submit(commands);
        if (result.accepted())
            ++submissions_;
        return result;
    }

    const char* reuseDiagnostic(const GpuTexture& resource) const noexcept override
    {
        if (const auto* id = current())
            return id;
        const auto* original = dynamic_cast<const WebGlTexture*>(&resource);
        if (!original || original->payload->domain != resources_->domain_
            || !original->payload->current())
            return "RHI-ORDERED-GRAPHICS-RESOURCE-OWNER";
        if (original->payload->retainedReads || original->payload->state.pending())
            return "RHI-ORDERED-GRAPHICS-RESOURCE-RECORDED";
        if (!original->payload->nativeContentsValid)
            return "RHI-ORDERED-GRAPHICS-RESOURCE-CONTENTS-INVALID";
        return nullptr;
    }

    const char* reuseDiagnostic(const GpuBuffer& resource) const noexcept override
    {
        if (const auto* id = current())
            return id;
        const auto* original = dynamic_cast<const WebGlBuffer*>(&resource);
        if (!original || original->payload->domain != resources_->domain_
            || !original->payload->current())
            return "RHI-ORDERED-GRAPHICS-RESOURCE-OWNER";
        if (original->payload->retainedReads || original->payload->state.pending())
            return "RHI-ORDERED-GRAPHICS-RESOURCE-RECORDED";
        return nullptr;
    }

    Status recycleCanvas(
        Swapchain& canvas, const AcquiredFrame& frame, core::UniquePtr<GpuTexture>& image) override
    {
        if (const auto* id = current())
            return Status::failure(id);
        if (const auto* id = resources_->recycleCanvas(canvas, frame, image))
            return Status::failure(id);
        return Status::success();
    }

    Result<const RenderPipelineDesc*> pipelineDefinition(
        const RenderPipeline& pipeline) const override
    {
        using Definition = Result<const RenderPipelineDesc*>;
        if (const auto* id = current())
            return Definition::failure(id);
        const auto* original = dynamic_cast<const WebGlRenderPipeline*>(&pipeline);
        if (!original || original->impl->object->domain != resources_->domain_
            || !original->impl->object->current()) {
            return Definition::failure("RHI-ORDERED-GRAPHICS-PIPELINE-OWNER");
        }
        return Definition::success(&original->impl->definition);
    }

    CommandValidationResult uploadTexture(
        GpuTexture& texture, const semantics::ClientTextureUpload& upload) override
    {
        if (const auto* id = current())
            return arp::rhi::CommandValidationResult::failure(id, 0);
        return resources_->uploadTexture(texture, upload);
    }

    Result<core::UniquePtr<Swapchain>> createCanvas(const SwapchainDesc& desc) override
    {
        using Created = Result<core::UniquePtr<Swapchain>>;
        if (const auto* id = current())
            return Created::failure(id);
        if (desc.extent.width > request_.requirements.textureWidth
            || desc.extent.height > request_.requirements.textureHeight) {
            return Created::failure("RHI-ORDERED-GRAPHICS-TARGET-REQUIREMENTS");
        }
        auto canvas = resources_->createCanvas(desc);
        if (!canvas) {
            return Created::failure(resources_->diagnostic());
        }
        if (const auto* id =
                resources_->enableCanvasReuse(*canvas, {1, true, request_.maxSubmissions + 1}))
            return Created::failure(id);
        return Created::success(std::move(canvas));
    }

private:
    const GpuDevice* device_;
    core::LifetimeEpoch::Ticket lifetime_;
    std::shared_ptr<WebGlResources> resources_;
    std::shared_ptr<core::CpuMemoryQuota> quota_;
    std::shared_ptr<core::CpuMemoryQuota> deviceQuota_;
    OrderedGraphicsExecutionRequest request_;
    std::uint32_t submissions_ = 0;
};

Result<core::UniquePtr<OriginalOrderedGraphicsExecution>>
WebGlDevice::createOrderedGraphicsExecution(const OrderedGraphicsExecutionRequest& request,
    const std::shared_ptr<core::CpuMemoryQuota>& quota)
{
    using Created = Result<core::UniquePtr<OriginalOrderedGraphicsExecution>>;
    if (request.contractVersion != 1 || !request.prototypeOptIn || !request.maxSubmissions
        || request.maxSubmissions == UINT32_MAX || !request.maxCpuMetadataBytes) {
        return Created::failure("RHI-ORDERED-GRAPHICS-EXECUTION-REQUEST");
    }
    if (const auto* id = resources_->currentDiagnostic())
        return Created::failure(id);
    if (const auto* id =
            semantics::GraphicsWorkloadRequirementsContract::orderedSubset(request.requirements))
        return Created::failure(id);
    const auto& l = resources_->profile().limits();
    const semantics::GraphicsWorkloadFacts facts{1,
        l.maxTextureSize,
        l.maxTextureSize,
        l.maxVertexAttributes,
        l.maxVertexUniformVectors,
        l.maxFragmentUniformVectors,
        l.maxVertexTextureUnits,
        l.maxFragmentTextureUnits,
        l.maxCombinedTextureUnits};
    if (const auto* id = semantics::GraphicsWorkloadRequirementsContract::assessLimits(
            request.requirements, facts))
        return Created::failure(id);
    const std::array quotas{
        quota, quota_, resources_->domain_->metadataQuota, resources_->domain_->uploadQuota};
    if (!quota || quota->limitBytes() != request.maxCpuMetadataBytes
        || !core::SharedOwnerProjection::hasIndependentOwners(
            quotas.size(), [&](std::size_t i) noexcept {
                return quotas[i];
            })) {
        return Created::failure("RHI-ORDERED-GRAPHICS-CPU-QUOTA");
    }
    try {
        core::CpuMemoryQuotaScope scope(quota);
        auto payload = core::makeUnique<WebGlOrderedGraphicsPayload>(
            *this, frameExecutionLifetime_.ticket(), resources_, quota, quota_, request);
        return Created::success(core::makeUnique<OriginalOrderedGraphicsExecution>(
            DeviceRuntime::orderedGraphicsKey(), std::move(payload), request.requirements));
    } catch (const std::bad_alloc&) {
        return Created::failure("RHI-ORDERED-GRAPHICS-CPU-ALLOCATION");
    }
}
} // namespace arp::rhi::webgl
