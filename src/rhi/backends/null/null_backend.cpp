#include "core/memory/cpu_allocator.h"
#include "null_backend_internal.h"
#include "null_bindless.h"
#include "rhi/backends/null/dummy_sync.h"
#include "rhi/frontend/bindless/bindless_indirect_packet.h"
#include "rhi/frontend/command/command_recorded_state.h"
#include "rhi/frontend/device/device_validation.h"
#include "rhi/frontend/device/fallback_planner.h"
#include "rhi/frontend/memory/heap_placement_contract.h"
#include "rhi/frontend/memory/memory_physical_budget_ledger.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "rhi/frontend/pipeline/pipeline_lowering_input.h"
#include "rhi/frontend/transfer/cold_texture_initialization.h"
#include "rhi/gpu_bindless.h"
#include "rhi/gpu_descriptors.h"
#include "rhi/gpu_extensions.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/semantics/bindless_original_execution_lowering.h"
#include "rhi/semantics/native_backend_capabilities.h"
#include "rhi/semantics/native_pipeline_state_lowering.h"

namespace arp::rhi {

namespace {

class NullQueue final : public GpuQueue {

public:
    explicit NullQueue(
        GpuQueueRole role = GpuQueueRole::Graphics, const BindlessCrossExtension* issuer = nullptr)
        : role_(role), issuer_(issuer)
    {}

    GpuQueueRole role() const override { return role_; }

    SubmitResult executeSubmit(const CommandBuffer& commandBuffer) override
    {
        return executeSubmit(commandBuffer, nullptr);
    }

    SubmitResult executeSubmit(const CommandBuffer& commandBuffer, GpuFence* signalFence) override
    {
        const auto bindless = null_backend::validateBindlessSubmission(commandBuffer, issuer_);
        if (!bindless.success)
            return rhi::SubmitResult::rejected(rhi::Status::failure(bindless.diagnostics), 0u);
        if (!acceptRecordedCommandOwnership(commandBuffer))
            return rhi::SubmitResult::rejected(
                rhi::Status::failure("RHI-NULL-COMMAND-STATE-OWNER-MISSING"), 0u);
        ++submitCount_;
        if (signalFence) {
            signalFence->signal();
        }
        return SubmitResult::accepted(
            null_backend::submissionCompletion(commandBuffer), commandBuffer.commandCount());
    }

    SubmitResult executeSubmit(const CommandBuffer& commandBuffer,
        GpuTimelineSemaphore* waitSemaphore,
        uint64_t waitValue,
        GpuTimelineSemaphore* signalSemaphore,
        uint64_t signalValue,
        GpuFence* signalFence) override
    {
        if (waitSemaphore) {
            const auto status = waitSemaphore->hostWait(waitValue, UINT64_MAX);
            if (!status)
                return SubmitResult::rejected(status);
        }
        auto result = executeSubmit(commandBuffer);
        if (result.success) {
            if (signalSemaphore) {
                const auto status = signalSemaphore->signal(signalValue);
                if (!status)
                    return result.withFailure(status);
            }
            if (signalFence)
                signalFence->signal();
        }
        return result;
    }

    std::uint32_t submitCount() const override { return submitCount_; }

private:
    GpuQueueRole role_ = GpuQueueRole::Graphics;
    const BindlessCrossExtension* issuer_ = nullptr;
    std::uint32_t submitCount_ = 0;
};

class NullFence final : public GpuFence {
public:
    void signal() override { signaled_ = true; }

    bool isSignaled() const override { return signaled_; }

    void wait() override { /* No-op: Null backend has no GPU work to wait for. */ }

    void reset() override { signaled_ = false; }

private:
    bool signaled_ = false;
};

class NullMemoryHeap final : public GpuMemoryHeap {
public:
    NullMemoryHeap(
        std::uint64_t sizeBytes, std::uint64_t alignmentBytes, null_backend::MemoryLedgerPtr ledger)
        : sizeBytes_(sizeBytes), alignmentBytes_(alignmentBytes),
          lease_(core::makeShared<null_backend::MemoryLedgerLease>(std::move(ledger), sizeBytes))
    {
        bindOriginalAllocationLifetime(*lease_);
    }

    GpuResourceId id() const override { return lease_->id(); }

    std::uint64_t sizeBytes() const override { return sizeBytes_; }

    std::uint64_t alignmentBytes() const override { return alignmentBytes_; }

    /// Validator resources share this original accounting lease. There is
    /// no native allocation, aliasing or GPU completion proof.
    bool supportsAliasing() const override { return false; }

    std::shared_ptr<const null_backend::MemoryLedgerLease> lease() const { return lease_; }

private:
    std::uint64_t sizeBytes_;
    std::uint64_t alignmentBytes_;
    std::shared_ptr<null_backend::MemoryLedgerLease> lease_;
};

class NullSemaphore final : public GpuSemaphore {
public:
    void signal() override { signaled_ = true; }

    void wait() override { /* No-op: Null backend has no GPU work to order. */ }

    void reset() override { signaled_ = false; }

private:
    bool signaled_ = false;
};

// BindlessCross/1 validator ceilings, not native GPU limits. All snapshots
// still require explicit opt-in, concrete package mappings and bounded budgets.
class NullBindlessExtension final : public BindlessCrossExtension {
public:
    explicit NullBindlessExtension(null_backend::ResourceRegistryPtr registry)
        : registry_(std::move(registry))
    {
        caps_.deviceIdentity = allocateGpuResourceId().value;
        caps_.execution = BindlessExecution::Validator;
        caps_.indirectInstanceConsumerContractVersion = 1u;
        caps_.indirectPacketStorageContractVersion = 1u;
        caps_.preparedComputeBindingContractVersion = 1u;
        caps_.preparedGraphicsBindingContractVersion = 1u;
        caps_.preparedGraphicsPassFaultScopeContractVersion = 1u;
        caps_.limitsQueried = true;
        caps_.maxBindGroups = 4;
        caps_.maxBindingsPerGroup = 4096;
        caps_.maxUniformBufferBindingSize = 64u * 1024u;
        caps_.maxStorageBufferBindingSize = 128u * 1024u * 1024u;
        // Validator profile, not a physical-device query or native capability.
        caps_.uniformBufferOffsetAlignment = 16u;
        caps_.storageBufferOffsetAlignment = 16u;
        for (std::size_t stage = 0; stage < kBindlessShaderStages; ++stage) {
            caps_.stageLimits[stage] = {4096, 4096, 4096, 4096, 4096};
            const auto read = BindlessOperation::Load | BindlessOperation::Query;
            caps_.support[stage][0] = {read | BindlessOperation::SampleLevel
                    | BindlessOperation::SampleCompare
                    | (stage == 1 ? BindlessOperation::SampleGrad : BindlessOperation::None),
                true};
            caps_.support[stage][1] = {BindlessOperation::None, true};
            caps_.support[stage][2] = {read | BindlessOperation::Store, true};
            caps_.support[stage][3] = {BindlessOperation::Load, true};
            caps_.support[stage][4] = {read, true};
            caps_.support[stage][5] = {
                read | BindlessOperation::Store | BindlessOperation::Atomic, true};
        }
    }

    const BindlessCapabilities& capabilities() const noexcept override { return caps_; }

    core::UniquePtr<ComputePipeline> createComputePipeline(
        std::shared_ptr<const BindlessAuthorization> authorization,
        core::StringView entry,
        core::pmr::String& diagnostic) const override
    {
        return null_backend::createBindlessComputePipeline(
            *this, std::move(authorization), entry, diagnostic);
    }

    core::UniquePtr<RenderPipeline> createRenderPipeline(
        std::shared_ptr<const BindlessAuthorization> authorization,
        const RenderPipelineDesc& state,
        core::StringView vertex,
        core::StringView fragment,
        core::pmr::String& diagnostic) const override
    {
        return null_backend::createBindlessRenderPipeline(
            *this, std::move(authorization), state, vertex, fragment, diagnostic);
    }

    core::UniquePtr<RenderPipeline> createRenderPipeline(
        std::shared_ptr<const BindlessAuthorization> authorization,
        const RenderPipelineDesc& state,
        core::StringView vertex,
        core::StringView fragment,
        const BindlessGraphicsPushRequest& request,
        core::pmr::String& diagnostic) const override
    {
        return null_backend::createBindlessRenderPipeline(
            *this, std::move(authorization), state, vertex, fragment, diagnostic, &request);
    }

private:
    std::shared_ptr<const BindlessPreparedComputeBinding> prepareComputeBinding(
        std::shared_ptr<const BindlessComputeBindingOwners> owners,
        const BindlessComputeBindingBudget&,
        core::pmr::String& diagnostic) const override
    {
        return null_backend::prepareComputeBinding(std::move(owners), diagnostic);
    }

    std::shared_ptr<const BindlessPreparedGraphicsBinding> prepareGraphicsBinding(
        std::shared_ptr<const BindlessGraphicsBindingOwners> owners,
        const BindlessGraphicsBindingBudget&,
        core::pmr::String& diagnostic) const override
    {
        return null_backend::prepareGraphicsBinding(std::move(owners), diagnostic);
    }

    ValidationResult validateIndirectProcessorSource(const GpuBuffer& source) const override
    {
        return registry_->ownsResource(source.id(), null_backend::RegisteredResourceKind::Buffer)
            ? ValidationResult{true, {}}
            : ValidationResult{false, "RHI-BINDLESS-INDIRECT-PROCESSOR-SOURCE-DEVICE-MISMATCH"};
    }

    ValidationResult validateIndirectPacketPayload(
        const BindlessIndirectPacket& packet) const override
    {
        const auto plan = validateIndirectPacketCreation(packet.consumerPlan());
        return plan.success ? packet.validate() : plan;
    }

    ValidationResult validateIndirectPacketCreation(const BindlessLoweringPlan& plan) const override
    {
        return plan.execution == BindlessExecution::Validator && !plan.executable
                && plan.deviceIdentity == caps_.deviceIdentity
            ? ValidationResult{true, {}}
            : ValidationResult{false, "RHI-BINDLESS-INDIRECT-PACKET-STORAGE-UNAVAILABLE"};
    }

    ValidationResult validateAuthorization(
        const BindlessShaderPackage&, const BindlessSnapshot& snapshot) const override
    {
        const auto& plan = snapshot.plan();
        return caps_.execution == BindlessExecution::Validator && !caps_.executablePayload
                && plan.execution == BindlessExecution::Validator && !plan.executable
                && plan.deviceIdentity == caps_.deviceIdentity
            ? ValidationResult{true, {}}
            : ValidationResult{false, "RHI-BINDLESS-AUTHORIZATION-EXECUTION-UNAVAILABLE"};
    }

    ValidationResult validateSnapshotCreation(const BindlessLoweringPlan& plan) const override
    {
        if (plan.originalExecutionContractVersion)
            return {false,
                semantics::OriginalBindlessExecutionLowering::lowering(
                    Backend::Null, plan.originalExecutionContractVersion)
                    .diagnostic};
        return plan.execution == BindlessExecution::Validator && !plan.executable
                && plan.deviceIdentity == caps_.deviceIdentity
            ? ValidationResult{true, {}}
            : ValidationResult{false, "RHI-BINDLESS-SNAPSHOT-EXECUTION-UNAVAILABLE"};
    }

    BindlessCapabilities caps_;
    null_backend::ResourceRegistryPtr registry_;
};

class NullDevice final : public GpuDevice, public ColdTextureInitializationBackend {
public:
    explicit NullDevice(std::shared_ptr<const DiagnosticSink> sink) : GpuDevice(std::move(sink))
    {
        bindSubmissionQueue(queue_);
        bindSubmissionQueue(computeQueue_);
        publishCapabilities(discoverCapabilities());
    }

    Backend backend() const override { return Backend::Null; }

    void* queryInterface(std::string_view extensionId) noexcept override
    {
        return extensionId == kExtensionBindlessCross
            ? static_cast<BindlessCrossExtension*>(&bindless_)
            : nullptr;
    }

    semantics::ShutdownDrainReport drainForShutdown(
        const semantics::ShutdownDrainRequest& request) override
    {
        const auto started = std::chrono::steady_clock::now();
        if (!request.validAt(started)) {
            return semantics::rejectedShutdownDrainReport(backend(), started, request, started);
        }
        semantics::ShutdownDrainReport report;
        report.backend = backend();
        report.outcome = semantics::ShutdownDrainOutcome::Equivalent;
        report.state = semantics::ShutdownDrainState::Completed;
        const auto finished = std::chrono::steady_clock::now();
        semantics::finalizeShutdownDrainTiming(report, started, request, finished);
        return report;
    }

    bool discoverTimestampQueriesSupported() const { return false; }

    bool discoverTransientAliasingSupported() const { return false; }

    DeviceCapabilities discoverCapabilities() const
    {
        auto caps =
            makeSharedDeviceCapabilities(Backend::Null, "RHI Null Device", std::pmr::string{});
        // NullValidatorProfile/2: explicit validator facts, never native proof.
        caps.core = {true, true};
        caps.explicitFeatures.explicitBarriers = true;
        caps.explicitFeatures.ordinaryResourceOwnerReservation = true; // Validator only.
        caps.swapchain = rhi::SwapchainCapabilities{};
        caps.memory.deviceLocal = true;
        caps.memory.hostVisible = true;
        caps.memory.hostVisibleDeviceLocalBuffers =
            false; // Validator cannot prove native placement.
        caps.explicitFeatures.pushConstants = true;
        caps.explicitFeatures.secondaryCommandBuffers = true;
        caps.memory.transientAliasing = false;
        caps.features.pushConstants = caps.explicitFeatures.pushConstants;
        caps.features.secondaryCommandBuffers = caps.explicitFeatures.secondaryCommandBuffers;
        caps.features.descriptorTable = true;
        caps.features.transientAliasing = caps.memory.transientAliasing;
        caps.features.timelineSync = true;
        caps.features.storageTextureBinding = true;
        caps.features.r32FloatSampledUpload = true; // R32SampledUpload/1 validator only.
        caps.features.nativeSync = true;
        caps.features.timestampQueries = false;
        caps.features.subpassInputAttachment = true;
        // Versioned Null validation profile. These are validator ceilings,
        // not claims about a native GPU, hence Equivalent rather than Native.
        caps.computeResources.mode = CapabilityMode::Equivalent;
        caps.computeResources.sampledDepthTexture = true;
        caps.computeResources.maxComputeWorkgroupInvocations = 256u;
        caps.computeResources.maxComputeWorkgroupSizeX = 256u;
        caps.computeResources.maxComputeWorkgroupSizeY = 256u;
        caps.computeResources.maxComputeWorkgroupMemoryBytes = 32768u;
        caps.computeResources.maxStorageBufferBindingsPerStage = 8u;
        caps.computeResources.maxStorageBufferBindingSizeBytes = 128u * 1024u * 1024u;
        caps.computeResources.maxComputeWorkgroupSizeZ = 64u;
        caps.computeResources.maxComputeWorkgroupCountX = 65535u;
        caps.computeResources.maxComputeWorkgroupCountY = 65535u;
        caps.computeResources.maxComputeWorkgroupCountZ = 65535u;
        caps.computeResources.maxUniformBufferBindingsPerStage = 12u;
        caps.computeResources.maxUniformBufferBindingSizeBytes = 64u * 1024u;
        caps.computeResources.maxSampledTextureBindingsPerStage = 16u;
        caps.computeResources.maxTexture2DDimension = 8192u;
        {
            auto contract = rhi::semantics::nativeBackendCapabilityContract(rhi::Backend::Null);
            rhi::EngineFeatureRequirementSet requirements;
            requirements.logicalFrameSlots = 2;
            requirements.features = {
                {rhi::EngineFeature::PushConstants, {}},
                {rhi::EngineFeature::SecondaryCommandBuffer, {}},
                {rhi::EngineFeature::DescriptorTable, {}},
                {rhi::EngineFeature::TransientAliasing, {}},
                {rhi::EngineFeature::TimelineSync, {}},
                {rhi::EngineFeature::ComputeDispatch, {}},
                {rhi::EngineFeature::StorageTextureBinding, {}},
                {rhi::EngineFeature::NativeSync, {}},
                {rhi::EngineFeature::SubpassDepthInputAttachment, {}},
                {rhi::EngineFeature::Rg16FloatStorageTexture, {}},
                {rhi::EngineFeature::Rgba16FloatStorageTexture, {}},
                {rhi::EngineFeature::StorageBufferBinding, {}},
                {rhi::EngineFeature::StructuredStorageBufferPair, {}},
                {rhi::EngineFeature::IndirectDraw, {}},
                {rhi::EngineFeature::MultiDrawIndirectCount, {}},
            };
            auto plan = rhi::semantics::buildNativeEngineFallbackPlan(contract, requirements);
            plan.applyTo(caps);

            // Track A P2: push-constant lowering plan.
            {
                auto pcPlan =
                    rhi::semantics::buildPushConstantLoweringPlan(rhi::Backend::Null, contract);
                rhi::semantics::applyPushConstantLoweringPlan(caps, pcPlan);
            }
        }
        // Null validates alias contracts but never claims shared native memory.
        caps.memory.transientAliasing = false;
        caps.features.transientAliasing = false;
        rhi::synchronizeExecutionStatuses(caps);
        rhi::synchronizeQueryExecutionStatuses(caps);
        return caps;
    }

    MemoryStats memoryStats() const override { return memoryLedger_->stats(); }

    semantics::PhysicalBudgetLedgerReport physicalBudgetLedger() const override
    {
        semantics::PhysicalBudgetLedgerReport report;
        report.backend = backend();
        if (descriptorCache_) {
            const auto descriptors = descriptorCache_->budgetStats();
            if (descriptors.configured) {
                report.category(semantics::PhysicalBudgetCategory::Descriptor) =
                    semantics::observedPhysicalBudgetObservation(
                        semantics::PhysicalBudgetUnit::Descriptors,
                        descriptors.capacity,
                        descriptors.current,
                        descriptors.peak,
                        descriptors.rejectionCount,
                        descriptorCache_->entryCount());
            }
        }
        if (pipelineCache_) {
            const auto pipelines = pipelineCache_->budgetStats();
            if (pipelines.configured) {
                report.category(semantics::PhysicalBudgetCategory::PipelineCache) =
                    semantics::observedPhysicalBudgetObservation(
                        semantics::PhysicalBudgetUnit::PipelineEntries,
                        pipelines.capacity,
                        pipelines.current,
                        pipelines.peak,
                        pipelines.rejectionCount,
                        pipelineCache_->entryCount());
            }
        }
        return report;
    }

    GpuTimingSample latestGpuTiming() const override
    {
        GpuTimingSample sample;
        sample.availability = GpuTimingAvailability::Unsupported;
        sample.diagnostic = "Null backend has no GPU execution timeline";
        return sample;
    }

    semantics::UploadStagingReadiness uploadStagingReadiness() const override
    {
        // Null submits complete synchronously as an explicit validator
        // equivalent. The value is a completion epoch, not a queue handle.
        return {
            semantics::UploadStagingReadinessStatus::Equivalent,
            queue_.submitCount(),
            nullptr,
        };
    }

    GpuQueue& queue() override { return queue_; }

    void waitIdle() override {}

    /// Async compute queue. The Null backend exposes a real compute queue so
    /// the multi-queue async-compute path (timeline semaphore submit) can be
    /// exercised in tests without a native deadlock-capable backend. The queue
    /// is emulated (DummyTimelineSemaphore hostWait returns immediately), so
    /// semaphore parameter bugs do not hang — but the submit wait/signal
    /// values are observable via FrameGraphRhiCommandExecutionReport.
    GpuQueue* computeQueue() override { return &computeQueue_; }

private:
    Result<core::UniquePtr<GpuBuffer>> executeBufferCreation(const BufferDesc& desc) override
    {
        return null_backend::createBuffer(desc, memoryLedger_, resourceRegistry_);
    }

private:
    Status executeBufferWrite(GpuBuffer& buffer,
        const void* data,
        std::uint64_t sizeBytes,
        std::uint64_t offsetBytes = 0) override
    {
        if (buffer.hostWritesSealed())
            return Status::failure("RHI-BUFFER-HOST-WRITES-SEALED");
        if (!null_backend::resourceRegistryMatches(buffer, resourceRegistry_))
            return Status::failure("RHI-NULL-BUFFER-WRITE-ORIGINAL-OWNER");
        if (!data || sizeBytes == 0u || offsetBytes > buffer.desc().sizeBytes
            || sizeBytes > buffer.desc().sizeBytes - offsetBytes) {
            return Status::failure("Null RHI buffer write desc is invalid");
        }
        return Status::success();
    }

public:
private:
    Result<core::UniquePtr<GpuBufferView>> executeBufferViewCreation(
        const GpuBuffer& buffer, const BufferViewDesc& desc) override
    {
        return null_backend::createBufferView(buffer, desc, memoryLedger_, resourceRegistry_);
    }

public:
private:
    Result<core::UniquePtr<GpuTexture>> executeTextureCreation(const TextureDesc& desc) override
    {
        return null_backend::createTexture(desc, memoryLedger_, resourceRegistry_);
    }

private:
    Status executeTexturePoolReuse(GpuTexture& texture) override
    {
        if (!null_backend::resourceRegistryMatches(texture, resourceRegistry_))
            return Status::failure("RHI-POOL-REUSE-TEXTURE-BACKEND-MISMATCH");
        if (const auto* diagnostic = poolReuseStateDiagnostic(texture))
            return Status::failure(diagnostic);
        if (texture.state() == ResourceState::Undefined)
            return Status::success();
        const auto result =
            dynamic_cast<null_backend::StatefulTextureResource*>(&texture)->transitionState(
                texture.state(), ResourceState::Undefined);
        return result.status();
    }

    Status executeBufferPoolReuse(GpuBuffer& buffer) override
    {
        if (!null_backend::resourceRegistryMatches(buffer, resourceRegistry_))
            return Status::failure("RHI-POOL-REUSE-BUFFER-BACKEND-MISMATCH");
        if (const auto* diagnostic = poolReuseStateDiagnostic(buffer))
            return Status::failure(diagnostic);
        if (buffer.state() == ResourceState::Undefined)
            return Status::success();
        const auto result = dynamic_cast<null_backend::StatefulResource*>(&buffer)->transitionState(
            buffer.state(), ResourceState::Undefined);
        return result.status();
    }

private:
    Result<core::UniquePtr<GpuMemoryHeap>> executeMemoryHeapCreation(
        std::uint64_t sizeBytes, std::uint64_t alignmentBytes, MemoryUsage usage) override
    {
        using HeapResult = Result<core::UniquePtr<GpuMemoryHeap>>;
        const char* diagnostic = HeapPlacementContract::heap(sizeBytes, alignmentBytes, usage);
        if (diagnostic)
            return HeapResult::failure(diagnostic);
        if (!memoryLedger_->canAllocate(sizeBytes))
            return HeapResult::failure("RHI-NULL-HEAP-BUDGET-REJECTED");
        return createOriginalMemoryHeap([&]() -> HeapResult {
            try {
                return HeapResult::success(
                    core::makeUnique<NullMemoryHeap>(sizeBytes, alignmentBytes, memoryLedger_));
            } catch (const std::bad_alloc&) {
                return HeapResult::failure("RHI-NULL-HEAP-HOST-ALLOCATION-FAILED");
            }
        });
    }

public:
    ::arp::rhi::Result<::arp::rhi::TexturePlacementRequirements> executeTexturePlacementQuery(
        const TextureDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::rhi::TexturePlacementRequirements>;
        std::uint64_t logicalBytes = 0u;
        if (const auto* id = HeapPlacementContract::texture(desc, logicalBytes))
            return Output::failure(id);
        return Output::success(HeapPlacementContract::validatorRequirements(desc));
    }

    // Validator-only placement: check original ledger/range and retain its
    // accounting lease. No native aliasing or completion is implied.
private:
    Result<core::UniquePtr<GpuTexture>> executePlacedTextureCreation(
        const TextureDesc& desc, const GpuMemoryHeap& heap, std::uint64_t offsetBytes) override
    {
        using TextureResult = Result<core::UniquePtr<GpuTexture>>;
        if (const auto* id = originalMemoryHeapPlacementDiagnostic(heap))
            return TextureResult::failure(id);
        const auto* validatorHeap = dynamic_cast<const NullMemoryHeap*>(&heap);
        if (!validatorHeap || !validatorHeap->lease()->belongsTo(memoryLedger_))
            return TextureResult::failure("RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        const auto requirements = HeapPlacementContract::validatorRequirements(desc);
        if (HeapPlacementContract::placement(
                heap.sizeBytes(), heap.alignmentBytes(), offsetBytes, requirements))
            return TextureResult::failure("RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        try {
            return null_backend::createTexture(
                desc, memoryLedger_, resourceRegistry_, validatorHeap->lease());
        } catch (const std::bad_alloc&) {
            return TextureResult::failure("RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        }
    }

private:
    Result<core::UniquePtr<GpuTextureView>> executeTextureViewCreation(
        const GpuTexture& texture, const TextureViewDesc& desc) override
    {
        return null_backend::createTextureView(texture, desc, memoryLedger_, resourceRegistry_);
    }

private:
    Result<core::UniquePtr<GpuSampler>> executeSamplerCreation(const SamplerDesc& desc) override
    {
        return Result<core::UniquePtr<GpuSampler>>::success(
            null_backend::createSampler(desc, memoryLedger_, resourceRegistry_));
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::PipelineLayout>>
    executePipelineLayoutCreation(const PipelineLayoutDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::PipelineLayout>>;
        {
            auto candidate = null_backend::createPipelineLayout(desc);
            return candidate ? Output::success(std::move(candidate))
                             : Output::failure("RHI-NULL-PIPELINE-LAYOUT-CREATION-FAILED");
        }
    }

    PipelineValidationReport validateRenderPipeline(const RenderPipelineDesc& desc) override
    {
        return null_backend::validateRenderPipeline(desc);
    }

    PipelineValidationReport validateComputePipeline(const ComputePipelineDesc& desc) override
    {
        return null_backend::validateComputePipeline(desc);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderPipeline>>
    executeRenderPipelineCreation(const RenderPipelineDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderPipeline>>;
        // Capability lowering gate: Null is the reference validator, but it
        // still runs the same L2 lowering decision as the real backends so
        // parity tests and production code share one fail-closed path. The
        // contract is rebuilt on demand (Null has no per-device capability
        // state), matching the pattern used in capabilities().
        const auto contract = rhi::semantics::nativeBackendCapabilityContract(rhi::Backend::Null);
        const auto decision = rhi::semantics::lowerRenderPipelineState(
            contract, ::arp::rhi::buildRenderPipelineLoweringInput(desc));
        if (!decision.success) {
            return Output::failure(decision.diagnostics.c_str());
        }
        return null_backend::createRenderPipeline(desc, resourceRegistry_);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::ComputePipeline>>
    executeComputePipelineCreation(const ComputePipelineDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::ComputePipeline>>;
        // Capability lowering gate: Null is the reference validator, but it
        // still runs the same L2 compute lowering decision as the real
        // backends so parity tests and production code share one fail-closed
        // path. The contract is rebuilt on demand (Null has no per-device
        // capability state), matching the pattern used in capabilities().
        const auto contract = rhi::semantics::nativeBackendCapabilityContract(rhi::Backend::Null);
        const auto decision = rhi::semantics::lowerComputePipelineState(
            contract, ::arp::rhi::buildComputePipelineLoweringInput(desc));
        if (!decision.success) {
            return Output::failure(decision.diagnostics.c_str());
        }
        return null_backend::createComputePipeline(desc, resourceRegistry_);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorArena>>
    executeDescriptorArenaCreation(const DescriptorArenaDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorArena>>;
        {
            auto candidate = null_backend::createDescriptorArena(desc, resourceRegistry_);
            return candidate ? Output::success(std::move(candidate))
                             : Output::failure("RHI-NULL-DESCRIPTOR-ARENA-CREATION-FAILED");
        }
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::CommandEncoder>>
    executeCommandEncoderCreation(const CommandEncoderDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::CommandEncoder>>;
        return null_backend::createCommandEncoder(desc, &bindless_, resourceRegistry_);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::SecondaryCommandEncoder>>
    executeSecondaryCommandEncoderCreation(const SecondaryCommandEncoderDesc& desc) override
    {
        using Output =
            ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::SecondaryCommandEncoder>>;
        {
            auto candidate = null_backend::createSecondaryCommandEncoder(desc);
            return candidate
                ? Output::success(std::move(candidate))
                : Output::failure("RHI-NULL-SECONDARY-COMMAND-ENCODER-CREATION-FAILED");
        }
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderBundleEncoder>>
    executeRenderBundleEncoderCreation(const RenderBundleDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderBundleEncoder>>;
        {
            auto candidate = null_backend::createRenderBundleEncoder(desc);
            return candidate ? Output::success(std::move(candidate))
                             : Output::failure("RHI-NULL-RENDER-BUNDLE-ENCODER-CREATION-FAILED");
        }
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::Swapchain>> executeSwapchainCreation(
        const SwapchainDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::Swapchain>>;
        {
            auto candidate = null_backend::createSwapchain(desc, memoryLedger_, resourceRegistry_);
            return candidate ? Output::success(std::move(candidate))
                             : Output::failure("RHI-NULL-SWAPCHAIN-CREATION-FAILED");
        }
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuFence>> executeFenceCreation() override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuFence>>;
        return Output::success(arp::core::makeUnique<NullFence>());
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuSemaphore>>
    executeSemaphoreCreation() override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuSemaphore>>;
        return Output::success(arp::core::makeUnique<NullSemaphore>());
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuTimelineSemaphore>>
    executeTimelineSemaphoreCreation(uint64_t initialValue = 0) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuTimelineSemaphore>>;
        return Output::success(arp::core::makeUnique<DummyTimelineSemaphore>(initialValue));
    }

    Result<core::UniquePtr<QueryPool>> executeQueryPoolCreation(const QueryPoolDesc&) override
    {
        return Result<core::UniquePtr<QueryPool>>::failure("RHI-NULL-QUERY-UNAVAILABLE");
    }

    PipelineCache& pipelineCache() override
    {
        if (!pipelineCache_) {
            pipelineCache_ = arp::core::makeUnique<PipelineCache>(*this);
        }
        return *pipelineCache_;
    }

    DescriptorCache& descriptorCache() override
    {
        if (!descriptorCache_) {
            descriptorCache_ = arp::core::makeUnique<DescriptorCache>(*this);
        }
        return *descriptorCache_;
    }

private:
    Result<core::UniquePtr<GpuTexture>> createPrivateColdTexture(
        const TextureDesc& desc, const ColdTextureInitialization& input) override
    {
        using Output = Result<core::UniquePtr<GpuTexture>>;
        auto creation = executeTextureCreation(desc);
        if (!creation)
            return Output::failure(creation.status());
        auto published = completeOriginalResourceCreation(std::move(creation).takeValue());
        if (!published)
            return Output::failure(published.status());
        auto texture = std::move(published).takeValue();
        auto encoderCreation = createCommandEncoder({"ColdTextureInitialization/1"});
        if (!encoderCreation)
            return Output::failure(encoderCreation.status());
        auto encoder = std::move(encoderCreation).takeValue();
        TextureSubresourceRange range;
        range.arrayLayerCount = desc.arrayLayerCount;
        auto transition =
            encoder->transition(*texture, range, ResourceState::Undefined, ResourceState::CopyDst);
        if (!transition.ok())
            return Output::failure(transition.status());
        auto pass = encoder->beginTransferPass({"ColdTextureInitialization/1"});
        if (!pass)
            return Output::failure(pass.status());
        UploadTextureDesc upload;
        upload.destinationTexture = texture->id();
        upload.extent = desc.extent;
        upload.extent.depth = desc.arrayLayerCount;
        upload.subresources = range;
        upload.format = desc.format;
        upload.bytesPerRow = input.bytesPerRow;
        upload.rowsPerImage = desc.extent.height;
        upload.pixelData = input.pixels.data();
        upload.pixelDataSize = static_cast<std::uint32_t>(input.pixels.size());
        upload.backendOwnedStaging = true;
        auto recorded = pass.value()->uploadTexture(upload);
        if (!recorded.ok())
            return Output::failure(recorded.status());
        recorded = pass.value()->end();
        if (!recorded.ok())
            return Output::failure(recorded.status());
        transition =
            encoder->transition(*texture, range, ResourceState::CopyDst, ResourceState::ShaderRead);
        if (!transition.ok())
            return Output::failure(transition.status());
        auto commands = encoder->finish();
        if (!commands)
            return Output::failure(commands.status());
        const auto submitted = queue().submit(*commands.value());
        if (!submitted.success)
            return Output::failure(submitted.status());
        // Null completes validator submission synchronously; no native wait.
        return Output::success(std::move(texture));
    }

    null_backend::MemoryLedgerPtr memoryLedger_ =
        arp::core::makeShared<null_backend::MemoryLedger>();
    null_backend::ResourceRegistryPtr resourceRegistry_ =
        arp::core::makeShared<null_backend::ResourceRegistry>();
    NullBindlessExtension bindless_{resourceRegistry_};
    NullQueue queue_{GpuQueueRole::Graphics, &bindless_};
    NullQueue computeQueue_{GpuQueueRole::Compute, &bindless_};
    arp::core::UniquePtr<PipelineCache> pipelineCache_;
    arp::core::UniquePtr<DescriptorCache> descriptorCache_;
};

} // namespace

arp::core::UniquePtr<GpuDevice> createNullDevice(std::shared_ptr<const DiagnosticSink> sink)
{
    return arp::core::makeUnique<NullDevice>(std::move(sink));
}

} // namespace arp::rhi
