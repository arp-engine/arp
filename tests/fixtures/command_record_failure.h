#pragma once

#include "rhi/frontend/command/recording_lifecycle.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/gpu_commands.h"

#include <cassert>
#include <string_view>
#include <utility>

namespace arp::tests {

// Test-only result injection around a real encoder. It never manufactures a
// successful command, completion, or native payload. The counter also detects
// a consumer issuing any further operation after the injected first failure.
class CommandRecordFailure final : public rhi::CommandEncoder {
public:
    enum class Point {
        Begin,
        Pipeline,
        Descriptor,
        PushConstants,
        Dispatch,
        End,
        Finish,
        DebugPush,
        DebugPop,
        None,
        RenderBegin,
        RenderPipeline,
        Viewport,
        Scissor,
        Vertex,
        Index,
        RenderDescriptor,
        RenderPushConstants,
        Draw,
        RenderEnd,
        TransferBegin,
        Upload,
        Copy,
        TransferEnd
    };

    struct Stats {
        unsigned attempts = 0u;
        bool failed = false;
        bool targetMatched = false;
    };

    // Synchronous observation after a real render operation succeeds. All
    // pointers are borrowed only for the callback; observers copy needed values.
    // parameter is the binding slot, push byte count, or direct draw count.
    struct RenderObservation {
        Point point;
        const rhi::RenderPipeline* pipeline = nullptr;
        const rhi::GpuBuffer* buffer = nullptr;
        const rhi::DescriptorSet* descriptors = nullptr;
        const void* constants = nullptr;
        std::uint32_t parameter = 0u;
        bool indexed = false;
    };

    using RenderObserver = void (*)(void*, const RenderObservation&);

    void observeRenderCommands(void* context, RenderObserver observer) noexcept
    {
        renderObserverContext_ = context;
        renderObserver_ = observer;
    }

    CommandRecordFailure(const rhi::GpuDevice& device,
        rhi::CommandEncoder& inner,
        Point point,
        std::string_view targetLabel = {})
        : inner_(&inner), point_(point), targetLabel_(targetLabel)
    {
        attachCountObservation();
        assert(rhi::DeviceRuntime::bindRecording(*this, device));
    }

    CommandRecordFailure(core::UniquePtr<rhi::CommandEncoder> inner,
        Point point,
        std::string_view targetLabel,
        Stats* stats = nullptr)
        : ownedInner_(std::move(inner)), inner_(ownedInner_.get()), point_(point),
          targetLabel_(targetLabel), stats_(stats)
    {
        assert(inner_);
        attachCountObservation();
    }

    unsigned attempts = 0u;
    bool failed = false;
    bool exposeRecordingIdentity = true;

    std::uint32_t recordedCommandCount() const noexcept override
    {
        return inner_->recordedCommandCount();
    }

    rhi::ResourceBarrierResult transition(
        rhi::GpuBuffer& buffer, rhi::ResourceState before, rhi::ResourceState after) override
    {
        assert(!failed);
        return observe(inner_->transition(buffer, before, after));
    }

    rhi::ResourceBarrierResult transition(
        rhi::GpuTexture& texture, rhi::ResourceState before, rhi::ResourceState after) override
    {
        assert(!failed);
        return observe(inner_->transition(texture, before, after));
    }

    rhi::ResourceBarrierResult transition(rhi::GpuTexture& texture,
        const rhi::TextureSubresourceRange& range,
        rhi::ResourceState before,
        rhi::ResourceState after) override
    {
        assert(!failed);
        return observe(inner_->transition(texture, range, before, after));
    }

    rhi::ResourceBarrierResult transition(
        rhi::GpuBuffer& buffer, const rhi::ResourceBarrierDesc& desc) override
    {
        assert(!failed);
        return observe(inner_->transition(buffer, desc));
    }

    rhi::ResourceBarrierResult transition(
        rhi::GpuTexture& texture, const rhi::ResourceBarrierDesc& desc) override
    {
        assert(!failed);
        return observe(inner_->transition(texture, desc));
    }

    rhi::ResourceBarrierResult memoryBarrier(
        rhi::GpuBuffer& buffer, const rhi::ResourceMemoryBarrierDesc& desc) override
    {
        assert(!failed);
        return observe(inner_->memoryBarrier(buffer, desc));
    }

    rhi::ResourceBarrierResult memoryBarrier(
        rhi::GpuTexture& texture, const rhi::ResourceMemoryBarrierDesc& desc) override
    {
        assert(!failed);
        return observe(inner_->memoryBarrier(texture, desc));
    }

    rhi::ResourceBarrierResult aliasBarrier(const rhi::AliasingBarrierDesc& desc) override
    {
        assert(!failed);
        return observe(inner_->aliasBarrier(desc));
    }

    rhi::Result<core::UniquePtr<rhi::RenderPassEncoder>> executeBeginRenderPass(
        const rhi::RenderPassDesc& desc) override
    {
        assert(!failed);
        using Output = rhi::Result<core::UniquePtr<rhi::RenderPassEncoder>>;
        const bool inject =
            point_ >= Point::RenderBegin && point_ <= Point::RenderEnd && matches(desc.label);
        if (stats_ && inject)
            stats_->targetMatched = true;
        if (reject(Point::RenderBegin, inject))
            return Output::failure("TEST-GRAPHICS-RECORD-FIRST-FAILURE");
        auto pass = observe(inner_->beginRenderPass(desc));
        if (!pass)
            return Output::failure(pass.status());
        notifyRender({Point::RenderBegin});
        return Output::success(
            core::makeUnique<RenderPass>(*this, std::move(pass).takeValue(), inject));
    }

    rhi::Result<core::UniquePtr<rhi::TransferPassEncoder>> executeBeginTransferPass(
        const rhi::TransferPassDesc& desc) override
    {
        assert(!failed);
        using Output = rhi::Result<core::UniquePtr<rhi::TransferPassEncoder>>;
        const bool inject =
            point_ >= Point::TransferBegin && point_ <= Point::TransferEnd && matches(desc.label);
        if (stats_ && inject)
            stats_->targetMatched = true;
        if (reject(Point::TransferBegin, inject))
            return Output::failure("TEST-TRANSFER-RECORD-FIRST-FAILURE");
        auto pass = observe(inner_->beginTransferPass(desc));
        if (!pass)
            return Output::failure(pass.status());
        return Output::success(
            core::makeUnique<TransferPass>(*this, std::move(pass).takeValue(), inject));
    }

    rhi::Result<core::UniquePtr<rhi::ComputePassEncoder>> executeBeginComputePass(
        const rhi::ComputePassDesc& desc) override
    {
        assert(!failed);
        const bool inject =
            point_ != Point::None && point_ < Point::RenderBegin && matches(desc.label);
        if (stats_ && inject)
            stats_->targetMatched = true;
        if (reject(Point::Begin, inject)) {
            return rhi::Result<core::UniquePtr<rhi::ComputePassEncoder>>::failure(
                "TEST-COMPUTE-RECORD-FIRST-FAILURE");
        }
        auto pass = observe(inner_->beginComputePass(desc));
        if (!pass)
            return rhi::Result<core::UniquePtr<rhi::ComputePassEncoder>>::failure(pass.status());
        return rhi::Result<core::UniquePtr<rhi::ComputePassEncoder>>::success(
            core::makeUnique<Pass>(*this, std::move(pass).takeValue(), inject));
    }

    std::uint64_t recordingIdentity() const noexcept override
    {
        return exposeRecordingIdentity ? inner_->recordingIdentity() : 0u;
    }

    rhi::Result<core::UniquePtr<rhi::CommandBuffer>> executeFinish() override
    {
        assert(!failed);
        if (point_ == Point::Finish) {
            return rhi::Result<core::UniquePtr<rhi::CommandBuffer>>::failure(
                "TEST-COMMAND-FINISH-FAILED");
        }
        return observe(inner_->finish());
    }

    rhi::Status pushDebugGroup(std::string_view label) override
    {
        assert(!failed);
        if (point_ == Point::DebugPush && reject(Point::DebugPush))
            return rhi::Status::failure("TEST-COMMAND-DEBUG-FAILED");
        return observe(inner_->pushDebugGroup(label));
    }

    rhi::Status popDebugGroup() override
    {
        assert(!failed);
        if (point_ == Point::DebugPop && reject(Point::DebugPop))
            return rhi::Status::failure("TEST-COMMAND-DEBUG-FAILED");
        return observe(inner_->popDebugGroup());
    }

    rhi::Status insertDebugMarker(std::string_view label) override
    {
        assert(!failed);
        return observe(inner_->insertDebugMarker(label));
    }

private:
    bool matches(std::string_view label) const
    {
        return targetLabel_.empty() || label == targetLabel_;
    }

    bool reject(Point point, bool inject = true)
    {
        assert(!failed);
        if (!inject)
            return false;
        ++attempts;
        failed = point_ == point;
        if (stats_) {
            stats_->attempts = attempts;
            stats_->failed = failed;
        }
        return failed;
    }

    static rhi::CommandValidationResult failure()
    {
        return arp::rhi::CommandValidationResult::failure("TEST-COMPUTE-RECORD-FIRST-FAILURE", 0u);
    }

    class Pass final : public rhi::ComputePassEncoder {
    public:
        Pass(CommandRecordFailure& owner,
            core::UniquePtr<rhi::ComputePassEncoder> inner,
            bool inject)
            : owner_(owner), inner_(std::move(inner)), inject_(inject)
        {}

        rhi::CommandValidationResult setPipeline(const rhi::ComputePipeline& pipeline) override
        {
            return owner_.observe(owner_.reject(Point::Pipeline, inject_)
                    ? failure()
                    : inner_->setPipeline(pipeline));
        }

        rhi::CommandValidationResult bindDescriptorSet(std::uint32_t set,
            const rhi::DescriptorSet& descriptors,
            const std::uint32_t* offsets,
            std::uint32_t count) override
        {
            return owner_.observe(owner_.reject(Point::Descriptor, inject_)
                    ? failure()
                    : inner_->bindDescriptorSet(set, descriptors, offsets, count));
        }

        rhi::CommandValidationResult bindDescriptorTable(
            std::uint32_t set, const rhi::DescriptorTable& table) override
        {
            assert(!owner_.failed);
            return owner_.observe(inner_->bindDescriptorTable(set, table));
        }

        rhi::CommandValidationResult pushConstants(rhi::ShaderStage stage,
            std::uint32_t offset,
            std::uint32_t size,
            const void* data) override
        {
            return owner_.observe(owner_.reject(Point::PushConstants, inject_)
                    ? failure()
                    : inner_->pushConstants(stage, offset, size, data));
        }

        rhi::CommandValidationResult dispatch(
            std::uint32_t x, std::uint32_t y, std::uint32_t z) override
        {
            return owner_.observe(
                owner_.reject(Point::Dispatch, inject_) ? failure() : inner_->dispatch(x, y, z));
        }

        rhi::CommandValidationResult dispatchIndirect(
            const rhi::GpuBuffer& buffer, std::uint64_t offset) override
        {
            assert(!owner_.failed);
            return owner_.observe(inner_->dispatchIndirect(buffer, offset));
        }

        rhi::CommandValidationResult writeTimestamp(
            const rhi::QueryPool& pool, std::uint32_t query) override
        {
            assert(!owner_.failed);
            return owner_.observe(inner_->writeTimestamp(pool, query));
        }

        rhi::CommandValidationResult end() override
        {
            return owner_.observe(owner_.reject(Point::End, inject_) ? failure() : inner_->end());
        }

    private:
        CommandRecordFailure& owner_;
        core::UniquePtr<rhi::ComputePassEncoder> inner_;
        bool inject_;
    };

    class RenderPass final : public rhi::RenderPassEncoder {
    public:
        RenderPass(
            CommandRecordFailure& owner, core::UniquePtr<rhi::RenderPassEncoder> inner, bool inject)
            : owner_(owner), inner_(std::move(inner)), inject_(inject)
        {}

        rhi::CommandValidationResult setPipeline(const rhi::RenderPipeline& pipeline) override
        {
            return owner_.observeRender(owner_.reject(Point::RenderPipeline, inject_)
                    ? failure()
                    : inner_->setPipeline(pipeline),
                {Point::RenderPipeline, &pipeline});
        }

        rhi::CommandValidationResult setViewport(const rhi::ViewportState& viewport) override
        {
            return owner_.observe(owner_.reject(Point::Viewport, inject_)
                    ? failure()
                    : inner_->setViewport(viewport));
        }

        rhi::CommandValidationResult setScissor(const rhi::ScissorState& scissor) override
        {
            return owner_.observe(
                owner_.reject(Point::Scissor, inject_) ? failure() : inner_->setScissor(scissor));
        }

        rhi::CommandValidationResult bindVertexBuffer(
            std::uint32_t slot, const rhi::GpuBuffer& buffer, std::uint64_t offset) override
        {
            return owner_.observeRender(owner_.reject(Point::Vertex, inject_)
                    ? failure()
                    : inner_->bindVertexBuffer(slot, buffer, offset),
                {Point::Vertex, nullptr, &buffer, nullptr, nullptr, slot});
        }

        rhi::CommandValidationResult bindIndexBuffer(
            const rhi::GpuBuffer& buffer, rhi::IndexFormat format, std::uint64_t offset) override
        {
            return owner_.observeRender(owner_.reject(Point::Index, inject_)
                    ? failure()
                    : inner_->bindIndexBuffer(buffer, format, offset),
                {Point::Index, nullptr, &buffer});
        }

        rhi::CommandValidationResult bindTessellationFactorBuffer(
            const rhi::GpuBuffer& buffer, std::uint64_t offset, std::uint32_t stride) override
        {
            assert(!owner_.failed);
            return owner_.observe(inner_->bindTessellationFactorBuffer(buffer, offset, stride));
        }

        rhi::CommandValidationResult bindDescriptorSet(std::uint32_t set,
            const rhi::DescriptorSet& descriptors,
            const std::uint32_t* offsets,
            std::uint32_t count) override
        {
            return owner_.observeRender(owner_.reject(Point::RenderDescriptor, inject_)
                    ? failure()
                    : inner_->bindDescriptorSet(set, descriptors, offsets, count),
                {Point::RenderDescriptor, nullptr, nullptr, &descriptors, nullptr, set});
        }

        rhi::CommandValidationResult bindDescriptorTable(
            std::uint32_t set, const rhi::DescriptorTable& table) override
        {
            return owner_.observe(owner_.reject(Point::RenderDescriptor, inject_)
                    ? failure()
                    : inner_->bindDescriptorTable(set, table));
        }

        rhi::CommandValidationResult pushConstants(rhi::ShaderStage stages,
            std::uint32_t offset,
            std::uint32_t bytes,
            const void* data) override
        {
            return owner_.observeRender(owner_.reject(Point::RenderPushConstants, inject_)
                    ? failure()
                    : inner_->pushConstants(stages, offset, bytes, data),
                {Point::RenderPushConstants, nullptr, nullptr, nullptr, data, bytes});
        }

        rhi::CommandValidationResult executeSecondary(
            const rhi::SecondaryCommandBuffer& commands) override
        {
            assert(!owner_.failed);
            return owner_.observe(inner_->executeSecondary(commands));
        }

        rhi::CommandValidationResult executeRenderBundle(const rhi::RenderBundle& bundle) override
        {
            assert(!owner_.failed);
            return owner_.observe(inner_->executeRenderBundle(bundle));
        }

        rhi::CommandValidationResult draw(std::uint32_t vertices,
            std::uint32_t instances,
            std::uint32_t first,
            std::uint32_t firstInstance) override
        {
            return owner_.observeRender(owner_.reject(Point::Draw, inject_)
                    ? failure()
                    : inner_->draw(vertices, instances, first, firstInstance),
                {Point::Draw, nullptr, nullptr, nullptr, nullptr, vertices, false});
        }

        rhi::CommandValidationResult drawIndexed(std::uint32_t indices,
            std::uint32_t instances,
            std::uint32_t first,
            std::int32_t vertexOffset,
            std::uint32_t firstInstance) override
        {
            return owner_.observeRender(owner_.reject(Point::Draw, inject_)
                    ? failure()
                    : inner_->drawIndexed(indices, instances, first, vertexOffset, firstInstance),
                {Point::Draw, nullptr, nullptr, nullptr, nullptr, indices, true});
        }

        rhi::CommandValidationResult drawIndexedIndirect(const rhi::GpuBuffer& buffer,
            std::uint64_t offset,
            std::uint32_t count,
            std::uint32_t stride) override
        {
            return owner_.observe(owner_.reject(Point::Draw, inject_)
                    ? failure()
                    : inner_->drawIndexedIndirect(buffer, offset, count, stride));
        }

        rhi::CommandValidationResult drawIndexedIndirectCount(const rhi::GpuBuffer& buffer,
            std::uint64_t offset,
            const rhi::GpuBuffer& counts,
            std::uint64_t countOffset,
            std::uint32_t maximum,
            std::uint32_t stride) override
        {
            return owner_.observe(owner_.reject(Point::Draw, inject_)
                    ? failure()
                    : inner_->drawIndexedIndirectCount(
                          buffer, offset, counts, countOffset, maximum, stride));
        }

        rhi::CommandValidationResult writeTimestamp(
            const rhi::QueryPool& pool, std::uint32_t query) override
        {
            assert(!owner_.failed);
            return owner_.observe(inner_->writeTimestamp(pool, query));
        }

        rhi::CommandValidationResult writePipelineStatistics(
            const rhi::QueryPool& pool, std::uint32_t query) override
        {
            assert(!owner_.failed);
            return owner_.observe(inner_->writePipelineStatistics(pool, query));
        }

        rhi::CommandValidationResult nextSubpass() override
        {
            assert(!owner_.failed);
            return owner_.observe(inner_->nextSubpass());
        }

        std::uint32_t currentSubpassIndex() const override { return inner_->currentSubpassIndex(); }

        rhi::CommandValidationResult end() override
        {
            return owner_.observe(
                owner_.reject(Point::RenderEnd, inject_) ? failure() : inner_->end());
        }

    private:
        static rhi::CommandValidationResult failure()
        {
            return rhi::CommandValidationResult::failure("TEST-GRAPHICS-RECORD-FIRST-FAILURE", 0u);
        }

        CommandRecordFailure& owner_;
        core::UniquePtr<rhi::RenderPassEncoder> inner_;
        bool inject_;
    };

    class TransferPass final : public rhi::TransferPassEncoder {
    public:
        TransferPass(CommandRecordFailure& owner,
            core::UniquePtr<rhi::TransferPassEncoder> inner,
            bool inject)
            : owner_(owner), inner_(std::move(inner)), inject_(inject)
        {}

        rhi::CommandValidationResult copyBufferToBuffer(std::uint64_t bytes) override
        {
            return owner_.observe(owner_.reject(Point::Copy, inject_)
                    ? failure()
                    : inner_->copyBufferToBuffer(bytes));
        }

        rhi::CommandValidationResult copyBufferToBuffer(const rhi::BufferCopyDesc& desc) override
        {
            return owner_.observe(
                owner_.reject(Point::Copy, inject_) ? failure() : inner_->copyBufferToBuffer(desc));
        }

        rhi::CommandValidationResult copyBufferToTexture(
            const rhi::BufferToTextureCopyDesc& desc) override
        {
            return owner_.observe(owner_.reject(Point::Copy, inject_)
                    ? failure()
                    : inner_->copyBufferToTexture(desc));
        }

        rhi::CommandValidationResult copyTextureToBuffer(
            const rhi::TextureToBufferCopyDesc& desc) override
        {
            return owner_.observe(owner_.reject(Point::Copy, inject_)
                    ? failure()
                    : inner_->copyTextureToBuffer(desc));
        }

        rhi::CommandValidationResult copyTextureToTexture(
            const rhi::TextureToTextureCopyDesc& desc) override
        {
            return owner_.observe(owner_.reject(Point::Copy, inject_)
                    ? failure()
                    : inner_->copyTextureToTexture(desc));
        }

        rhi::CommandValidationResult uploadBuffer(const rhi::UploadBufferDesc& desc) override
        {
            return owner_.observe(
                owner_.reject(Point::Upload, inject_) ? failure() : inner_->uploadBuffer(desc));
        }

        rhi::CommandValidationResult uploadTexture(const rhi::UploadTextureDesc& desc) override
        {
            return owner_.observe(
                owner_.reject(Point::Upload, inject_) ? failure() : inner_->uploadTexture(desc));
        }

        rhi::CommandValidationResult readbackTexture(const rhi::ReadbackTextureDesc& desc) override
        {
            return owner_.observe(
                owner_.reject(Point::Copy, inject_) ? failure() : inner_->readbackTexture(desc));
        }

        rhi::CommandValidationResult end() override
        {
            return owner_.observe(
                owner_.reject(Point::TransferEnd, inject_) ? failure() : inner_->end());
        }

    private:
        static rhi::CommandValidationResult failure()
        {
            return rhi::CommandValidationResult::failure("TEST-TRANSFER-RECORD-FIRST-FAILURE", 0u);
        }

        CommandRecordFailure& owner_;
        core::UniquePtr<rhi::TransferPassEncoder> inner_;
        bool inject_;
    };

    void attachCountObservation() noexcept
    {
        forwardedCount_ = inner_->recordedCommandCount();
        recording_.observeCommandCount(forwardedCount_);
        attachRecordingLifecycle(recording_);
    }

    template <class T> T observe(T result)
    {
        // This fixture observes the real encoder after forwarding. It grants
        // no recording authority: the inner encoder keeps the same descriptor
        // budget and performs every actual command and completion operation.
        // Every returned pass uses the same forwarding wrappers, including
        // passes whose domain/label is outside the selected injection target.
        forwardedCount_ = inner_->recordedCommandCount();
        return result;
    }

    void notifyRender(const RenderObservation& observation) const
    {
        if (renderObserver_)
            renderObserver_(renderObserverContext_, observation);
    }

    rhi::CommandValidationResult observeRender(
        rhi::CommandValidationResult result, const RenderObservation& observation)
    {
        if (result.ok())
            notifyRender(observation);
        return observe(std::move(result));
    }

    rhi::RecordingLifecycle recording_;
    std::uint32_t forwardedCount_ = 0u;
    core::UniquePtr<rhi::CommandEncoder> ownedInner_;
    rhi::CommandEncoder* inner_ = nullptr;
    Point point_;
    std::string_view targetLabel_;
    Stats* stats_ = nullptr;
    void* renderObserverContext_ = nullptr;
    RenderObserver renderObserver_ = nullptr;
};

} // namespace arp::tests
