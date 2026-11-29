#pragma once

#include "core/container/bounded_sequence.h"
#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_native_completion_receipt.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/backends/webgpu/webgpu_transfer_retention.h"
#include "rhi/frontend/command/command_retention_storage.h"
#include "rhi/frontend/command/prototype_command_batch_validation.h"
#include "rhi/semantics/owned_graphics_command_batch.h"
#include "rhi/semantics/owned_transfer_command_batch.h"

namespace arp::rhi_webgpu {

// Frozen, finite non-bindless recording language. Only the public backend
// factory may install it. All records retain factory-owned native closures;
// replay never reads caller arguments or invokes renderer callbacks.
class WebGpuCommandBatch final {
    friend struct WebGpuNativeCommandPayload;

public:
    enum class Op {
        BufferBarrier,
        TextureBarrier,
        BufferMemory,
        TextureMemory,
        RenderBegin,
        RenderEnd,
        ComputeBegin,
        ComputeEnd,
        GraphicsPipeline,
        ComputePipeline,
        RenderDescriptors,
        ComputeDescriptors,
        Viewport,
        Scissor,
        Push,
        Draw,
        VertexBuffer,
        IndexBuffer,
        DrawIndexed,
        RenderBundle,
        Dispatch,
        PushDebug,
        PopDebug,
        Marker,
        BufferCopy,
        TextureUpload
    };

    struct BufferCopy {
        rhi::BufferCopyDesc desc;
        WebGpuTransferResourceObservation source, destination;
    };

    struct TextureUpload {
        rhi::UploadTextureDesc desc;
        WebGpuTransferResourceObservation destination;
        std::shared_ptr<WebGpuRhiStagingUploadPool> pool;
        std::shared_ptr<WebGpuNativeBufferPayload> staging;
        core::ByteBuffer bytes{&core::defaultCpuMemoryResource()};
    };

    struct Record {
        Op op;
        rhi::ResourceBarrierDesc barrier;
        rhi::ResourceMemoryBarrierDesc memory;
        rhi::ResourceState memoryState = rhi::ResourceState::Undefined;
        rhi::RenderPassDesc render;
        rhi::ComputePassDesc compute;
        rhi::ViewportState viewport;
        rhi::ScissorState scissor;
        rhi::ShaderStage stages = rhi::ShaderStage::None;
        std::array<std::uint32_t, 4> args{};
        std::uint64_t offsetBytes = 0;
        std::int32_t vertexOffset = 0;
        rhi::CommandValidationMode validationMode = rhi::CommandValidationMode::Runtime;
        rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
        std::shared_ptr<WebGpuNativeBufferPayload> buffer;
        std::shared_ptr<const WebGpuOriginalGeometryContent> indexContent;
        std::optional<rhi::GpuBuffer::InitializedIndexContent> ordinaryIndexContent;
        std::shared_ptr<WebGpuNativeTexturePayload> texture;
        std::shared_ptr<WebGpuNativeRenderPipelinePayload> graphics;
        std::shared_ptr<WebGpuNativeRenderBundlePayload> bundle;
        std::shared_ptr<WebGpuNativeComputePipelinePayload> pipeline;
        std::shared_ptr<WebGpuNativeDescriptorGroupPayload> descriptors;
        core::pmr::Vector<std::shared_ptr<WebGpuNativeTexturePayload>> colors, resolves;
        core::pmr::String label;
        core::UniquePtr<BufferCopy> copy;
        core::UniquePtr<TextureUpload> upload;
    };

    struct Completion final : rhi::GpuCompletion {
        rhi::GpuCompletionKind kind() const noexcept override
        {
            return rhi::GpuCompletionKind::Native;
        }

        rhi::GpuCompletionObservation poll() const noexcept override;
        rhi::Status wait() const override;
        bool nativeSuccess = false;
        bool accepted = false;
        bool terminal = false;
        const char* diagnostic = "RHI-PROTOTYPE-BATCH-NOT-SUBMITTED";
    };

    WebGpuCommandBatch(rhi::PrototypeCommandBatchBudget,
        std::shared_ptr<core::CpuMemoryQuota>,
        std::shared_ptr<WebGpuRhiResourceRegistry>);
    WebGpuCommandBatch(rhi::OwnedGraphicsCommandBatchBudget,
        std::shared_ptr<core::CpuMemoryQuota>,
        std::shared_ptr<WebGpuRhiResourceRegistry>);
    WebGpuCommandBatch(rhi::OwnedTransferCommandBatchBudget,
        std::shared_ptr<core::CpuMemoryQuota>,
        std::shared_ptr<WebGpuRhiResourceRegistry>);
    ~WebGpuCommandBatch();

    static bool fixedStorageFits(std::uint32_t commands, std::uint64_t cpuBytes) noexcept;

    const char* diagnostic() const noexcept { return failure_; }

    bool capturing() const noexcept { return !replaying_ && !sealed_; }

    bool replaying() const noexcept { return replaying_; }

    rhi::ResourceState replayMemoryState() const noexcept
    {
        return replayRecord_ ? replayRecord_->memoryState : rhi::ResourceState::Undefined;
    }

    bool sealed() const noexcept { return sealed_; }

    using Domain = rhi::semantics::CommandBatchDomain;

    Domain domain() const noexcept { return config_.domain; }

    bool graphics() const noexcept
    {
        return domain() == Domain::Graphics || domain() == Domain::GraphicsBufferCopy;
    }

    bool bufferCopies() const noexcept
    {
        return domain() == Domain::BufferTransfer || domain() == Domain::GraphicsBufferCopy;
    }

    bool owned() const noexcept { return config_.owned; }

    bool nonblocking() const noexcept { return config_.nonblocking; }

    const char* transitionDiagnostic(const rhi::ResourceBarrierDesc& d, bool texture) const noexcept
    {
        return owned()
            ? rhi::semantics::CommandBatchBarrierLowering::transition(d, texture, domain())
            : rhi::semantics::PrototypeCommandBatchBarrierLowering::transition(
                  d, texture, config_.legacyVersion);
    }

    const char* memoryDiagnostic(const rhi::ResourceMemoryBarrierDesc& d,
        rhi::ResourceState state,
        bool texture) const noexcept
    {
        return owned()
            ? rhi::semantics::CommandBatchBarrierLowering::memory(d, state, texture, domain())
            : rhi::semantics::PrototypeCommandBatchBarrierLowering::memory(
                  d, state, texture, config_.legacyVersion);
    }

    bool geometry(
        Record&, rhi::GpuResourceId, const WebGpuNativeBufferPayload&, bool, core::pmr::String&);

    bool append(Record&&, core::pmr::String&);

    template <class Builder> bool capture(Op op, Builder&& build, core::pmr::String& message)
    {
        if (failure_ || !capturing() || !records_.canAppend())
            return reject("RHI-PROTOTYPE-BATCH-COMMAND-CAPACITY-OR-STATE", message);
        try {
            core::CpuMemoryQuotaScope quota(quota_);
            Record record{op};
            return build(record) && append(std::move(record), message);
        } catch (const std::bad_alloc&) {
            return reject("RHI-PROTOTYPE-BATCH-CPU-BUDGET", message);
        }
    }

    const char* latch(const char* id) noexcept
    {
        if (!failure_)
            failure_ = id;
        return failure_;
    }

    bool reject(const char*, core::pmr::String&);
    bool resource(Record&, rhi::GpuResourceId, const void*, bool, core::pmr::String&);
    bool resource(
        Record&, const WebGpuRhiRegisteredResource&, const void*, bool, core::pmr::String&);
    bool copy(const WebGpuNativeBufferPayload&,
        const WebGpuNativeBufferPayload&,
        const rhi::BufferCopyDesc&,
        core::pmr::String&);
    bool upload(const WebGpuNativeTexturePayload&,
        const rhi::UploadTextureDesc&,
        std::shared_ptr<WebGpuRhiStagingUploadPool>,
        core::pmr::String&);
    bool validateLeases(core::pmr::String&);
    bool replay(WebGpuNativeCommandPayload&, core::pmr::String&);
    bool submit(const std::shared_ptr<WebGpuNativeCommandPayload>&, core::pmr::String&);
    void discard() noexcept;

    std::shared_ptr<const rhi::GpuCompletion> completion() const { return completion_; }

private:
    using Receipt = WebGpuNativeCompletionReceipt;

    struct Listener {
        WebGpuCommandBatch* owner = nullptr;
        std::uintptr_t receipt = 0;
        bool drained = false;
    };
    enum class Pass { None, Render, Compute };
    bool openScopes(WebGpuNativeCommandPayload&, std::size_t, core::pmr::String&);
    bool closeScopes(std::size_t, core::pmr::String&);
    bool wait(std::size_t, std::size_t, core::pmr::String&);
    bool charge(std::uint64_t, core::pmr::String&);
    bool chargeDescriptorGroup(const WebGpuNativeDescriptorGroupPayload&, core::pmr::String&);
    bool captureDescriptorOffsets(Record&, const std::uint32_t*, std::uint32_t, core::pmr::String&);
    static bool textureLeaseValid(const std::shared_ptr<WebGpuNativeTexturePayload>&) noexcept;
    void releaseIfDrained() noexcept;
    void cancelPrepared() noexcept;
    static void completed(void*, Receipt::Outcome) noexcept;
    static void lost(void*) noexcept;

    struct Configuration {
        Domain domain;
        bool owned, nonblocking;
        std::uint32_t legacyVersion, maxCommands;
        std::uint64_t maxCpuBytes, maxRetainedBytes, maxReferences, timeoutNanoseconds;
        bool renderBundles = false;
    };

    WebGpuCommandBatch(Configuration,
        std::shared_ptr<core::CpuMemoryQuota>,
        std::shared_ptr<WebGpuRhiResourceRegistry>);
    struct PassTiming;
    core::UniquePtr<PassTiming> passTiming_;
    const Configuration config_;
    std::uint64_t references_ = 0;
    std::shared_ptr<core::CpuMemoryQuota> quota_;
    std::shared_ptr<WebGpuRhiResourceRegistry> registry_;
    core::BoundedSequence<Record> records_;
    core::ByteBuffer pushBytes_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint32_t> descriptorOffsets_{&core::defaultCpuMemoryResource()};
    core::UniquePtr<rhi::common::CommandRetentionStorage> indexRetention_;
    std::shared_ptr<Completion> completion_;
    std::array<Listener, 1 + WebGpuErrorScopeContract::count> listeners_{};
    std::shared_ptr<WebGpuNativeCommandPayload> callbackLease_;
    std::weak_ptr<WebGpuNativeCommandPayload> command_;
    void* device_ = nullptr;
    void* queue_ = nullptr;
    std::uintptr_t lossRegistration_ = 0;
    std::uint64_t gpuBytes_ = 0;
    Pass pass_ = Pass::None;
    std::size_t renderBeginIndex_ = 0u;
    std::optional<std::size_t> graphicsRecord_, indexRecord_;

    struct VertexBinding {
        std::uint32_t slot;
        std::size_t record;
    };

    core::pmr::Vector<VertexBinding> vertexRecords_{&core::defaultCpuMemoryResource()};
    std::uint32_t debugDepth_ = 0;
    bool pipelineBound_ = false;
    std::uint64_t remainingIndices_ = 0;
    bool replaying_ = false, sealed_ = false, submitted_ = false;
    bool scopeClaimed_ = false, scopesOpen_ = false, physicalLoss_ = false;
    bool nativeUncertain_ = false;
    const char* failure_ = nullptr;
    const Record* replayRecord_ = nullptr;
};
} // namespace arp::rhi_webgpu
