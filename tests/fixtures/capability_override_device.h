#pragma once

#include "rhi/frontend/memory/memory_shutdown_drain.h"

// Test-only device proxy used to exercise FrameGraph capability branches
// against a real Null backend without changing production capabilities.

#include "command_record_failure.h"
#include "rhi/gpu_device.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <optional>
#include <string_view>

namespace arp::tests {

class CapabilityOverrideDevice : public rhi::GpuDevice {
public:
    using Mutator = void (*)(rhi::DeviceCapabilities&);

    CapabilityOverrideDevice(rhi::GpuDevice& inner,
        Mutator mutator,
        std::shared_ptr<const rhi::DiagnosticSink> sink = {})
        : GpuDevice(std::move(sink)), inner_(inner), mutator_(mutator)
    {
        auto caps = inner_.capabilities();
        if (mutator_ != nullptr)
            mutator_(caps);
        publishCapabilities(std::move(caps));
    }

    rhi::Backend backend() const override { return inner_.backend(); }

    rhi::MemoryStats memoryStats() const override { return inner_.memoryStats(); }

    // Borrowed callback runs only after the underlying write succeeds, including
    // an injected failure after that write. It never changes the returned result.
    using BufferWriteObserver = void (*)(
        void*, const rhi::GpuBuffer&, const void*, std::uint64_t, std::uint64_t);

    void observeBufferWrites(void* context, BufferWriteObserver observer) noexcept
    {
        bufferWriteObserverContext_ = context;
        bufferWriteObserver_ = observer;
    }

    rhi::GpuTimingSample latestGpuTiming() const override { return inner_.latestGpuTiming(); }

    using GpuDevice::bindSubmissionQueue;

    void overrideQueue(rhi::GpuQueue* queue)
    {
        if (queue)
            bindSubmissionQueue(*queue);
        queueOverride_ = queue;
    }

    using ShutdownDrain = rhi::semantics::ShutdownDrainReport (*)(
        void*, const rhi::semantics::ShutdownDrainRequest&);

    void overrideShutdownDrain(void* context, ShutdownDrain drain)
    {
        shutdownDrainContext_ = context;
        shutdownDrain_ = drain;
    }

    rhi::semantics::ShutdownDrainReport drainForShutdown(
        const rhi::semantics::ShutdownDrainRequest& request) override
    {
        return shutdownDrain_ ? shutdownDrain_(shutdownDrainContext_, request)
                              : GpuDevice::drainForShutdown(request);
    }

    // Explicit negative accepted-candidate injection; never production authority.
    using AcceptedComputeFactory = core::UniquePtr<rhi::ComputePipeline> (*)(void*,
        const rhi::ComputePipelineDesc&,
        const std::shared_ptr<const rhi::OriginalComputePipelineCreation>&,
        const std::shared_ptr<core::CpuMemoryQuota>&,
        const char*&);
    using AcceptedGraphicsFactory = core::UniquePtr<rhi::RenderPipeline> (*)(void*,
        const rhi::RenderPipelineDesc&,
        const std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>&,
        const std::shared_ptr<core::CpuMemoryQuota>&,
        const char*&);

    void injectAcceptedFactory(
        void* context, AcceptedComputeFactory compute, AcceptedGraphicsFactory graphics) noexcept
    {
        acceptedFactoryContext_ = context;
        acceptedComputeFactory_ = compute;
        acceptedGraphicsFactory_ = graphics;
    }

    // Negative/logical publication fixtures only. This does not certify the
    // forwarded backend's native payload or grant execution authority.
    template <class T> auto completeOriginalFixtureCandidate(core::UniquePtr<T> candidate)
    {
        return completeOriginalResourceCreation(std::move(candidate));
    }

    void failTexturePlacementQuery(bool fail) { failTexturePlacementQuery_ = fail; }

    std::uint64_t texturePlacementQueryCount() const { return texturePlacementQueryCount_; }

    void failCommandEncoderCreation(bool fail) { failCommandEncoderCreation_ = fail; }

    // Reduce an existing product reservation; do not manufacture a bound for
    // an unbounded caller. Used to exercise the actual recorder's refusal.
    void limitCommandRecording(
        std::optional<std::uint32_t> commands, std::optional<std::uint32_t> owners)
    {
        recordingCommandLimit_ = commands;
        recordingOwnerLimit_ = owners;
    }

    void failFenceCreation(bool fail) { failFenceCreation_ = fail; }

    void failComputeRecording(std::string_view passLabel, CommandRecordFailure::Point point)
    {
        failComputePassLabel_ = passLabel;
        failComputePoint_ = point;
        computeFailureStats_ = {};
    }

    void clearComputeRecordingFailure() { failComputePassLabel_ = {}; }

    const CommandRecordFailure::Stats& computeRecordingFailureStats() const
    {
        return computeFailureStats_;
    }

    void failBufferCreation(std::string_view label) { failBufferCreateLabel_ = label; }

    void failObjectCreation(std::string_view label, std::uint32_t attempt = UINT32_MAX)
    {
        failObjectCreateLabel_ = label;
        failObjectCreateAttempt_ = attempt;
        objectCreateMatches_ = 0u;
        objectCreationFailed_ = false;
        objectCreationsAfterFailure_ = 0u;
    }

    std::uint64_t objectCreationsAfterFailure() const { return objectCreationsAfterFailure_; }

    void failTextureViewCreation(std::uint32_t attempt = UINT32_MAX)
    {
        failTextureViewAttempt_ = attempt;
        textureViewAttempts_ = 0u;
    }

    std::uint32_t textureViewCreateAttempts() const { return textureViewAttempts_; }

    void failDescriptorSetAllocation(std::uint32_t attempt = UINT32_MAX)
    {
        assert(observeDescriptorWrites_);
        failDescriptorSetAttempt_ = attempt;
        descriptorSetAttempts_ = 0u;
    }

    std::uint32_t descriptorSetAllocationAttempts() const { return descriptorSetAttempts_; }

    // Opt-in Null orchestration only; wrappers forward real descriptor writes
    // and can refuse one binding before mutation. They grant no native payload.
    void observeDescriptorWrites()
    {
        assert(inner_.backend() == rhi::Backend::Null);
        observeDescriptorWrites_ = true;
    }

    void failDescriptorWrites(std::uint32_t binding = UINT32_MAX)
    {
        failDescriptorBinding_ = binding;
        descriptorWriteMask_ = 0u;
    }

    std::uint64_t descriptorWriteMask() const { return descriptorWriteMask_; }

    void failBufferWrites(
        std::string_view label, bool afterWrite = false, std::uint32_t attempt = UINT32_MAX)
    {
        failBufferWriteLabel_ = label;
        failBufferWriteAfter_ = afterWrite;
        failBufferWriteAttempt_ = attempt;
        bufferWriteMatches_ = 0u;
        customBufferWriteDiagnostic_ = false;
    }

    void failBufferWritesWithDiagnostic(
        std::string_view label, bool afterWrite, std::string_view diagnostic)
    {
        failBufferWrites(label, afterWrite);
        customBufferWriteDiagnostic_ = true;
        bufferWriteDiagnostic_ = diagnostic;
    }

    std::uint64_t bufferWriteAttempts() const { return bufferWriteAttempts_; }

    std::uint64_t injectedBufferWriteFailures() const { return injectedBufferWriteFailures_; }

    std::uint64_t bufferCreateAttempts() const { return bufferCreateAttempts_; }

    // Observe an actual allocation by its explicit test fixture label. The
    // caller must not retain this non-owning pointer beyond the resource owner.
    void observeBuffer(std::string_view label, std::size_t slot = 0u)
    {
        assert(slot < observedBuffers_.size());
        observedBuffers_[slot] = {label, nullptr};
    }

    rhi::GpuBuffer* observedBuffer(std::size_t slot = 0u) const
    {
        assert(slot < observedBuffers_.size());
        return observedBuffers_[slot].buffer;
    }

    std::uint64_t observedBufferWriteAttempts(std::size_t slot = 0u) const
    {
        assert(slot < observedBuffers_.size());
        return observedBuffers_[slot].writes;
    }

    rhi::GpuQueue& queue() override { return queueOverride_ ? *queueOverride_ : inner_.queue(); }

    void waitIdle() override { inner_.waitIdle(); }

    rhi::GpuQueue* computeQueue() override { return inner_.computeQueue(); }

    rhi::Result<rhi::TexturePlacementRequirements> executeTexturePlacementQuery(
        const rhi::TextureDesc& desc) override
    {
        ++texturePlacementQueryCount_;
        return failTexturePlacementQuery_ ? rhi::Result<rhi::TexturePlacementRequirements>::failure(
                                                "TEST-TEXTURE-PLACEMENT-QUERY-FAILED")
                                          : inner_.queryTexturePlacementRequirements(desc);
    }

protected:
    rhi::Result<core::UniquePtr<rhi::GpuBuffer>> executeBufferCreation(
        const rhi::BufferDesc& desc) override
    {
        ++bufferCreateAttempts_;
        if (rejectObjectCreation(desc.label))
            return rhi::Result<core::UniquePtr<rhi::GpuBuffer>>::failure(
                "TEST-OBJECT-CREATE-FAILED");
        if (!failBufferCreateLabel_.empty() && desc.label == failBufferCreateLabel_)
            return rhi::Result<core::UniquePtr<rhi::GpuBuffer>>::failure(
                "TEST-BUFFER-CREATE-FAILED");
        auto buffer = inner_.createBuffer(desc);
        for (auto& observed : observedBuffers_)
            if (desc.label == observed.label)
                observed.buffer = buffer ? buffer.value().get() : nullptr;
        return buffer;
    }

private:
    rhi::Status executeBufferWrite(rhi::GpuBuffer& buffer,
        const void* data,
        std::uint64_t sizeBytes,
        std::uint64_t offsetBytes = 0) override
    {
        const bool matches =
            !failBufferWriteLabel_.empty() && buffer.desc().label == failBufferWriteLabel_;
        const bool fail = matches
            && (bufferWriteMatches_++ == failBufferWriteAttempt_
                || failBufferWriteAttempt_ == UINT32_MAX);
        ++bufferWriteAttempts_;
        for (auto& observed : observedBuffers_)
            if (buffer.desc().label == observed.label)
                ++observed.writes;
        const auto failure = [this](std::string_view diagnostic) {
            ++injectedBufferWriteFailures_;
            return rhi::Status::failure(
                customBufferWriteDiagnostic_ ? bufferWriteDiagnostic_ : diagnostic);
        };
        if (fail && !failBufferWriteAfter_)
            return failure("TEST-BUFFER-UPLOAD-FAILED");
        // The outer facade owns tracked content and has already admitted this
        // write. Null has no backing bytes/native write to forward; reentering
        // the inner facade would arbitrate the same write twice after ownership
        // transferred to this proxy. This fixture supplies validator evidence only.
        auto result = buffer.initializedIndexContent() && inner_.backend() == rhi::Backend::Null
            ? rhi::Status::success()
            : inner_.writeBuffer(buffer, data, sizeBytes, offsetBytes);
        if (result.ok() && bufferWriteObserver_)
            bufferWriteObserver_(bufferWriteObserverContext_, buffer, data, sizeBytes, offsetBytes);
        if (fail && result.ok())
            return failure("TEST-BUFFER-UPLOAD-FAILED-AFTER-WRITE");
        return result;
    }

public:
private:
    rhi::Result<core::UniquePtr<rhi::GpuBufferView>> executeBufferViewCreation(
        const rhi::GpuBuffer& buffer, const rhi::BufferViewDesc& desc) override
    {
        return inner_.createBufferView(buffer, desc);
    }

public:
private:
    rhi::Result<core::UniquePtr<rhi::GpuTexture>> executeTextureCreation(
        const rhi::TextureDesc& desc) override
    {
        if (rejectObjectCreation(desc.label))
            return rhi::Result<core::UniquePtr<rhi::GpuTexture>>::failure(
                "TEST-OBJECT-CREATE-FAILED");
        return inner_.createTexture(desc);
    }

public:
private:
    rhi::Status executeTexturePoolReuse(rhi::GpuTexture& texture) override
    {
        return inner_.prepareTextureForPoolReuse(texture);
    }

    rhi::Status executeBufferPoolReuse(rhi::GpuBuffer& buffer) override
    {
        return inner_.prepareBufferForPoolReuse(buffer);
    }

public:
    rhi::Result<core::UniquePtr<rhi::GpuMemoryHeap>> executeMemoryHeapCreation(
        std::uint64_t sizeBytes, std::uint64_t alignmentBytes, rhi::MemoryUsage usage) override
    {
        return inner_.createMemoryHeap(sizeBytes, alignmentBytes, usage);
    }

private:
    rhi::Result<core::UniquePtr<rhi::GpuTexture>> executePlacedTextureCreation(
        const rhi::TextureDesc& desc,
        const rhi::GpuMemoryHeap& heap,
        std::uint64_t offsetBytes) override
    {
        return inner_.createPlacedTexture(desc, heap, offsetBytes);
    }

public:
private:
    rhi::Result<core::UniquePtr<rhi::GpuTextureView>> executeTextureViewCreation(
        const rhi::GpuTexture& texture, const rhi::TextureViewDesc& desc) override
    {
        if (textureViewAttempts_++ == failTextureViewAttempt_)
            return rhi::Result<core::UniquePtr<rhi::GpuTextureView>>::failure(
                "TEST-TEXTURE-VIEW-CREATE-FAILED");
        if (rejectObjectCreation(desc.label))
            return rhi::Result<core::UniquePtr<rhi::GpuTextureView>>::failure(
                "TEST-OBJECT-CREATE-FAILED");
        return inner_.createTextureView(texture, desc);
    }

public:
    rhi::Result<core::UniquePtr<rhi::GpuSampler>> executeSamplerCreation(
        const rhi::SamplerDesc& desc) override
    {
        if (rejectObjectCreation(desc.label))
            return rhi::Result<core::UniquePtr<rhi::GpuSampler>>::failure(
                "TEST-OBJECT-CREATE-FAILED");
        return inner_.createSampler(desc);
    }

    rhi::Result<core::UniquePtr<rhi::PipelineLayout>> executePipelineLayoutCreation(
        const rhi::PipelineLayoutDesc& desc) override
    {
        return inner_.createPipelineLayout(desc);
    }

    rhi::PipelineValidationReport validateRenderPipeline(
        const rhi::RenderPipelineDesc& desc) override
    {
        return inner_.validateRenderPipeline(desc);
    }

    rhi::PipelineValidationReport validateComputePipeline(
        const rhi::ComputePipelineDesc& desc) override
    {
        return inner_.validateComputePipeline(desc);
    }

    rhi::Result<core::UniquePtr<rhi::RenderPipeline>> executeRenderPipelineCreation(
        const rhi::RenderPipelineDesc& desc) override
    {
        if (rejectObjectCreation(desc.label))
            return rhi::Result<core::UniquePtr<rhi::RenderPipeline>>::failure(
                "TEST-OBJECT-CREATE-FAILED");
        return inner_.createRenderPipeline(desc);
    }

    rhi::Result<core::UniquePtr<rhi::ComputePipeline>> executeComputePipelineCreation(
        const rhi::ComputePipelineDesc& desc) override
    {
        if (rejectObjectCreation(desc.label))
            return rhi::Result<core::UniquePtr<rhi::ComputePipeline>>::failure(
                "TEST-OBJECT-CREATE-FAILED");
        return inner_.createComputePipeline(desc);
    }

    rhi::Result<core::UniquePtr<rhi::DescriptorArena>> executeDescriptorArenaCreation(
        const rhi::DescriptorArenaDesc& desc) override
    {
        if (rejectObjectCreation(desc.label))
            return rhi::Result<core::UniquePtr<rhi::DescriptorArena>>::failure(
                "TEST-OBJECT-CREATE-FAILED");
        auto result = inner_.createDescriptorArena(desc);
        if (!result || !observeDescriptorWrites_)
            return result;
        return rhi::Result<core::UniquePtr<rhi::DescriptorArena>>::success(
            core::makeUnique<ObservedDescriptorArena>(*this, std::move(result).takeValue()));
    }

    rhi::Result<core::UniquePtr<rhi::CommandEncoder>> executeCommandEncoderCreation(
        const rhi::CommandEncoderDesc& desc) override
    {
        if (failCommandEncoderCreation_)
            return rhi::Result<core::UniquePtr<rhi::CommandEncoder>>::failure(
                "TEST-COMMAND-ENCODER-CREATE");
        auto result = [&] {
            if (!recordingCommandLimit_ && !recordingOwnerLimit_)
                return inner_.createCommandEncoder(desc);
            auto limited = desc;
            if (recordingCommandLimit_) {
                assert(desc.maxRecordedCommandCount);
                limited.maxRecordedCommandCount =
                    std::min(*desc.maxRecordedCommandCount, *recordingCommandLimit_);
            }
            if (recordingOwnerLimit_) {
                assert(desc.maxResourceOwners);
                limited.maxResourceOwners =
                    std::min(*desc.maxResourceOwners, *recordingOwnerLimit_);
            }
            return inner_.createCommandEncoder(limited);
        }();
        if (!result)
            return result;
        auto encoder = std::move(result).takeValue();
        return rhi::Result<core::UniquePtr<rhi::CommandEncoder>>::success(
            core::makeUnique<CommandRecordFailure>(std::move(encoder),
                failComputePassLabel_.empty() ? CommandRecordFailure::Point::None
                                              : failComputePoint_,
                std::string_view(failComputePassLabel_),
                &computeFailureStats_));
    }

    rhi::Result<core::UniquePtr<rhi::SecondaryCommandEncoder>>
    executeSecondaryCommandEncoderCreation(const rhi::SecondaryCommandEncoderDesc& desc) override
    {
        auto result = inner_.createSecondaryCommandEncoder(desc);
        if (!result)
            return result;
        return decltype(result)::success(
            core::makeUnique<ForwardedSecondary>(std::move(result).takeValue()));
    }

    rhi::Result<core::UniquePtr<rhi::RenderBundleEncoder>> executeRenderBundleEncoderCreation(
        const rhi::RenderBundleDesc& desc) override
    {
        auto result = inner_.createRenderBundleEncoder(desc);
        if (!result)
            return result;
        return decltype(result)::success(
            core::makeUnique<ForwardedBundle>(std::move(result).takeValue()));
    }

    rhi::Result<core::UniquePtr<rhi::Swapchain>> executeSwapchainCreation(
        const rhi::SwapchainDesc& desc) override
    {
        if (rejectObjectCreation(desc.surfaceName))
            return rhi::Result<core::UniquePtr<rhi::Swapchain>>::failure(
                "TEST-OBJECT-CREATE-FAILED");
        return inner_.createSwapchain(desc);
    }

    rhi::Result<core::UniquePtr<rhi::GpuFence>> executeFenceCreation() override
    {
        return failFenceCreation_ ? rhi::Result<core::UniquePtr<rhi::GpuFence>>::failure(
                                        "RHI-TEST-FENCE-CREATION-REFUSED")
                                  : inner_.createFence();
    }

    rhi::Result<core::UniquePtr<rhi::GpuSemaphore>> executeSemaphoreCreation() override
    {
        return inner_.createSemaphore();
    }

    rhi::Result<core::UniquePtr<rhi::GpuTimelineSemaphore>> executeTimelineSemaphoreCreation(
        std::uint64_t initialValue = 0) override
    {
        return inner_.createTimelineSemaphore(initialValue);
    }

    rhi::PipelineCache& pipelineCache() override { return inner_.pipelineCache(); }

    rhi::DescriptorCache& descriptorCache() override { return inner_.descriptorCache(); }

    rhi::Result<core::UniquePtr<rhi::QueryPool>> executeQueryPoolCreation(
        const rhi::QueryPoolDesc& desc) override
    {
        return inner_.createQueryPool(desc);
    }

    void* queryInterface(std::string_view extensionId) noexcept override
    {
        return inner_.queryInterface(extensionId);
    }

protected:
    rhi::Result<core::UniquePtr<rhi::ComputePipeline>> createAcceptedOriginalComputePipeline(
        const rhi::ComputePipelineDesc& desc,
        const std::shared_ptr<const rhi::OriginalComputePipelineCreation>& creation,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) override
    {
        using CandidateResult = rhi::Result<core::UniquePtr<rhi::ComputePipeline>>;
        if (!acceptedComputeFactory_)
            return GpuDevice::createAcceptedOriginalComputePipeline(desc, creation, quota);
        const char* diagnostic = nullptr;
        auto candidate =
            acceptedComputeFactory_(acceptedFactoryContext_, desc, creation, quota, diagnostic);
        return candidate ? CandidateResult::success(std::move(candidate))
                         : CandidateResult::failure(
                               diagnostic ? diagnostic : "RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
    }

    rhi::Result<core::UniquePtr<rhi::RenderPipeline>> createAcceptedOriginalGraphicsPipeline(
        const rhi::RenderPipelineDesc& desc,
        const std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>& creation,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) override
    {
        using CandidateResult = rhi::Result<core::UniquePtr<rhi::RenderPipeline>>;
        if (!acceptedGraphicsFactory_)
            return GpuDevice::createAcceptedOriginalGraphicsPipeline(desc, creation, quota);
        const char* diagnostic = nullptr;
        auto candidate =
            acceptedGraphicsFactory_(acceptedFactoryContext_, desc, creation, quota, diagnostic);
        return candidate ? CandidateResult::success(std::move(candidate))
                         : CandidateResult::failure(
                               diagnostic ? diagnostic : "RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
    }

private:
    bool backendDeviceLost() const noexcept override { return !inner_.availability().active(); }

    // A proxy publishes its own wrapper, not a rebound original encoder. The
    // inner keeps its real owner/loss gates; shared publication binds the outer
    // to this fixture's lifetime. No production authority or success is added.
    class ForwardedSecondary final : public rhi::SecondaryCommandEncoder {
    public:
        explicit ForwardedSecondary(core::UniquePtr<rhi::SecondaryCommandEncoder> inner)
            : inner_(std::move(inner))
        {}

        rhi::CommandValidationResult bindTessellationFactorBuffer(
            const rhi::GpuBuffer& b, std::uint64_t o, std::uint32_t n) override
        {
            return inner_->bindTessellationFactorBuffer(b, o, n);
        }

        rhi::CommandValidationResult pushConstants(
            rhi::ShaderStage s, std::uint32_t o, std::uint32_t n, const void* p) override
        {
            return inner_->pushConstants(s, o, n, p);
        }

        rhi::CommandValidationResult bindIndexBuffer(
            const rhi::GpuBuffer& b, rhi::IndexFormat f, std::uint64_t o) override
        {
            return inner_->bindIndexBuffer(b, f, o);
        }

        rhi::CommandValidationResult drawIndexed(std::uint32_t n,
            std::uint32_t instances,
            std::uint32_t first,
            std::int32_t offset,
            std::uint32_t base) override
        {
            return inner_->drawIndexed(n, instances, first, offset, base);
        }

        rhi::CommandValidationResult draw(std::uint32_t n,
            std::uint32_t instances,
            std::uint32_t first,
            std::uint32_t base) override
        {
            return inner_->draw(n, instances, first, base);
        }

    private:
        rhi::Result<core::UniquePtr<rhi::SecondaryCommandBuffer>> executeFinish() override
        {
            return inner_->finish();
        }

        core::UniquePtr<rhi::SecondaryCommandEncoder> inner_;
    };

    class ForwardedBundle final : public rhi::RenderBundleEncoder {
    public:
        explicit ForwardedBundle(core::UniquePtr<rhi::RenderBundleEncoder> inner)
            : inner_(std::move(inner))
        {}

        rhi::CommandValidationResult setPipeline(const rhi::RenderPipeline& p) override
        {
            return inner_->setPipeline(p);
        }

        rhi::CommandValidationResult bindVertexBuffer(
            std::uint32_t slot, const rhi::GpuBuffer& b, std::uint64_t o) override
        {
            return inner_->bindVertexBuffer(slot, b, o);
        }

        rhi::CommandValidationResult bindDescriptorSet(std::uint32_t set,
            const rhi::DescriptorSet& d,
            const std::uint32_t* o,
            std::uint32_t n) override
        {
            return inner_->bindDescriptorSet(set, d, o, n);
        }

        rhi::CommandValidationResult bindTessellationFactorBuffer(
            const rhi::GpuBuffer& b, std::uint64_t o, std::uint32_t n) override
        {
            return inner_->bindTessellationFactorBuffer(b, o, n);
        }

        rhi::CommandValidationResult bindIndexBuffer(
            const rhi::GpuBuffer& b, rhi::IndexFormat f, std::uint64_t o) override
        {
            return inner_->bindIndexBuffer(b, f, o);
        }

        rhi::CommandValidationResult drawIndexed(std::uint32_t n,
            std::uint32_t instances,
            std::uint32_t first,
            std::int32_t offset,
            std::uint32_t base) override
        {
            return inner_->drawIndexed(n, instances, first, offset, base);
        }

        rhi::CommandValidationResult draw(std::uint32_t n,
            std::uint32_t instances,
            std::uint32_t first,
            std::uint32_t base) override
        {
            return inner_->draw(n, instances, first, base);
        }

    private:
        rhi::Result<core::UniquePtr<rhi::RenderBundle>> executeFinish() override
        {
            return inner_->finish();
        }

        core::UniquePtr<rhi::RenderBundleEncoder> inner_;
    };

    class ObservedDescriptorSet final : public rhi::DescriptorSet {
    public:
        ObservedDescriptorSet(
            CapabilityOverrideDevice& owner, core::UniquePtr<rhi::DescriptorSet> inner)
            : owner_(owner), inner_(std::move(inner))
        {}

        const rhi::DescriptorSetAllocation& allocation() const override
        {
            return inner_->allocation();
        }

        const rhi::DescriptorLayoutDesc& layout() const override { return inner_->layout(); }

        bool isCurrentAllocation() const override { return inner_->isCurrentAllocation(); }

        bool hasWrittenBinding(std::uint32_t binding) const override
        {
            return inner_->hasWrittenBinding(binding);
        }

        rhi::ValidationResult validateBinding(std::uint32_t binding) const override
        {
            return inner_->validateBinding(binding);
        }

        bool hasWrittenBindingElement(std::uint32_t binding, std::uint32_t element) const override
        {
            return inner_->hasWrittenBindingElement(binding, element);
        }

        rhi::ValidationResult validateBindingElement(
            std::uint32_t binding, std::uint32_t element) const override
        {
            return inner_->validateBindingElement(binding, element);
        }

        rhi::DescriptorSetStats stats() const override { return inner_->stats(); }

        core::LifetimeEpoch::Ticket allocationEpochTicket() const noexcept override
        {
            return inner_->allocationEpochTicket();
        }

    private:
        std::optional<rhi::DescriptorBindingWrite> successfulBindingWrite(
            std::uint32_t binding, std::uint32_t element) const noexcept override
        {
            const char* diagnostic = nullptr;
            const auto observation =
                inner_->observeSuccessfulBindingWrite(binding, element, diagnostic);
            return observation ? std::optional<rhi::DescriptorBindingWrite>{observation->write()}
                               : std::nullopt;
        }

        rhi::ValidationResult writeImpl(const rhi::DescriptorBindingWrite& write) override
        {
            if (write.binding == owner_.failDescriptorBinding_)
                return {false, "TEST-DESCRIPTOR-WRITE-FAILED"};
            auto result = inner_->write(write);
            if (result.success && write.binding < 64u) {
                owner_.descriptorWriteMask_ |= std::uint64_t{1u} << write.binding;
            }
            return result;
        }

        CapabilityOverrideDevice& owner_;
        core::UniquePtr<rhi::DescriptorSet> inner_;
    };

    class ObservedDescriptorArena final : public rhi::DescriptorArena {
    public:
        ObservedDescriptorArena(
            CapabilityOverrideDevice& owner, core::UniquePtr<rhi::DescriptorArena> inner)
            : owner_(owner), inner_(std::move(inner))
        {}

        rhi::DescriptorSetAllocation allocateSet(const rhi::DescriptorLayoutDesc& layout) override
        {
            return inner_->allocateSet(layout);
        }

        rhi::Result<core::UniquePtr<rhi::DescriptorSet>> allocateDescriptorSet(
            const rhi::DescriptorSetDesc& desc) override
        {
            if (owner_.descriptorSetAttempts_++ == owner_.failDescriptorSetAttempt_)
                return rhi::Result<core::UniquePtr<rhi::DescriptorSet>>::failure(
                    "TEST-DESCRIPTOR-SET-ALLOCATION-FAILED");
            auto result = inner_->allocateDescriptorSet(desc);
            if (!result)
                return result;
            return rhi::Result<core::UniquePtr<rhi::DescriptorSet>>::success(
                core::makeUnique<ObservedDescriptorSet>(owner_, std::move(result).takeValue()));
        }

        rhi::DescriptorTableAllocation allocateTable(const rhi::DescriptorTableDesc& desc) override
        {
            return inner_->allocateTable(desc);
        }

        rhi::Result<core::UniquePtr<rhi::DescriptorTable>> allocateDescriptorTable(
            const rhi::DescriptorTableDesc& desc) override
        {
            return inner_->allocateDescriptorTable(desc);
        }

        rhi::DescriptorArenaStats stats() const override { return inner_->stats(); }

        rhi::Status reset() override { return inner_->reset(); }

        core::LifetimeEpoch::Ticket allocationEpochTicket() const noexcept override
        {
            return inner_->allocationEpochTicket();
        }

    private:
        CapabilityOverrideDevice& owner_;
        core::UniquePtr<rhi::DescriptorArena> inner_;
    };

    bool rejectObjectCreation(std::string_view label)
    {
        if (objectCreationFailed_)
            ++objectCreationsAfterFailure_;
        const bool matches = !failObjectCreateLabel_.empty() && label == failObjectCreateLabel_;
        const bool reject = matches
            && (objectCreateMatches_++ == failObjectCreateAttempt_
                || failObjectCreateAttempt_ == UINT32_MAX);
        objectCreationFailed_ |= reject;
        return reject;
    }

    std::uint64_t texturePlacementQueryCount_ = 0u;
    void* acceptedFactoryContext_ = nullptr;
    AcceptedComputeFactory acceptedComputeFactory_ = nullptr;
    AcceptedGraphicsFactory acceptedGraphicsFactory_ = nullptr;
    rhi::GpuQueue* queueOverride_ = nullptr;
    void* shutdownDrainContext_ = nullptr;
    ShutdownDrain shutdownDrain_ = nullptr;
    bool failFenceCreation_ = false;
    bool failCommandEncoderCreation_ = false;
    std::optional<std::uint32_t> recordingCommandLimit_, recordingOwnerLimit_;
    bool failTexturePlacementQuery_ = false;
    std::uint64_t bufferWriteAttempts_ = 0u;
    std::uint64_t injectedBufferWriteFailures_ = 0u;
    std::uint64_t bufferCreateAttempts_ = 0u;
    std::uint64_t objectCreationsAfterFailure_ = 0u;
    std::string_view failObjectCreateLabel_;
    std::uint32_t failObjectCreateAttempt_ = UINT32_MAX, objectCreateMatches_ = 0u;
    bool objectCreationFailed_ = false;
    bool observeDescriptorWrites_ = false;
    std::uint32_t failDescriptorBinding_ = UINT32_MAX;
    std::uint32_t failTextureViewAttempt_ = UINT32_MAX, textureViewAttempts_ = 0u;
    std::uint32_t failDescriptorSetAttempt_ = UINT32_MAX, descriptorSetAttempts_ = 0u;
    std::uint64_t descriptorWriteMask_ = 0u;
    std::string_view failBufferWriteLabel_;
    bool failBufferWriteAfter_ = false;
    std::uint32_t failBufferWriteAttempt_ = UINT32_MAX, bufferWriteMatches_ = 0u;
    bool customBufferWriteDiagnostic_ = false;
    std::string_view bufferWriteDiagnostic_;
    std::string_view failBufferCreateLabel_;
    std::string_view failComputePassLabel_;
    CommandRecordFailure::Point failComputePoint_ = CommandRecordFailure::Point::Begin;
    CommandRecordFailure::Stats computeFailureStats_{};

    struct ObservedBuffer {
        std::string_view label;
        rhi::GpuBuffer* buffer = nullptr;
        std::uint64_t writes = 0u;
    };

    std::array<ObservedBuffer, 8> observedBuffers_{};
    void* bufferWriteObserverContext_ = nullptr;
    BufferWriteObserver bufferWriteObserver_ = nullptr;
    rhi::GpuDevice& inner_;
    Mutator mutator_ = nullptr;
};

} // namespace arp::tests
