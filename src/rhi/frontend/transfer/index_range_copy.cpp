#include "rhi/semantics/index_range_copy.h"

#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/frontend/transfer/transfer_index_range_copy.h"
#include "rhi/gpu_device.h"

#include <algorithm>
#include <cstring>

namespace arp::rhi {

Result<IndexRangeCopy> GpuDevice::copyIndexRanges(const IndexRangeCopyDesc& desc,
    const IndexRangeCopyBudget& budget,
    core::SharedPtr<core::CpuMemoryQuota> contentQuota,
    core::SharedPtr<core::CpuMemoryQuota> preparationQuota)
try {
    using Output = Result<IndexRangeCopy>;
    if (const auto current = availability(); !current.active())
        return Output::failure(current.diagnosticId);
    if (const auto* id = semantics::IndexRangeCopyContract::inspect(desc.ranges.data() != nullptr,
            desc.ranges.size(),
            desc.maxAnalysisIndices,
            budget,
            contentQuota ? contentQuota->limitBytes() : 0u,
            preparationQuota ? preparationQuota->limitBytes() : 0u))
        return Output::failure(id);
    const auto lowering = semantics::IndexRangeCopyContract::lowering(backend());
    if (!lowering.available)
        return Output::failure(lowering.diagnostic);
    const auto caps = capabilities();
    if (!caps.memory.deviceLocal || !caps.explicitFeatures.explicitBarriers)
        return Output::failure("RHI-INDEX-COPY-EXECUTION-UNAVAILABLE");
    if (contentQuota == preparationQuota || overlapsOriginalDeviceCpuOwner(contentQuota)
        || overlapsOriginalDeviceCpuOwner(preparationQuota))
        return Output::failure("RHI-INDEX-COPY-QUOTA-DOMAIN");

    core::pmr::Vector<IndexRangeCopyRange> ranges{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::SharedPtr<GpuBuffer>> sources{&core::defaultCpuMemoryResource()};
    std::uint64_t totalBytes = 0u, copyCount = 0u;
    bool pending = false;
    core::SharedPtr<const IndexInputConsumptionContract> indices;
    {
        core::CpuMemoryQuotaScope preparationScope(preparationQuota);
        ranges.assign(desc.ranges.begin(), desc.ranges.end());
        for (const auto& range : ranges) {
            if (!range.source)
                return Output::failure("RHI-INDEX-COPY-SOURCE");
            const auto& source = *range.source;
            if (source.gpuWriteSeal_->factoryDeviceGeneration_ != runtime_->generation())
                return Output::failure("RHI-INDEX-COPY-DEVICE");
            if (!source.hostWritesSealed() || !source.gpuWritesSealed()
                || !source.gpuTransferWritesSealed()
                || (source.desc().usage & (ResourceUsage::IndexBuffer | ResourceUsage::CopySrc))
                    != (ResourceUsage::IndexBuffer | ResourceUsage::CopySrc))
                return Output::failure("RHI-INDEX-COPY-IMMUTABLE-SOURCE");
            if (!source.initializedIndexContent_)
                return Output::failure("RHI-INDEX-COPY-CONTENT");
            const auto& content = *source.initializedIndexContent_;
            if (const auto* id = content.diagnostic()) {
                if (std::strcmp(id, "RHI-INDEX-CONTENT-UPLOAD-PENDING") != 0)
                    return Output::failure(id);
                pending = true;
            }
            if (content.indices_->format() != IndexFormat::Uint32)
                return Output::failure("RHI-INDEX-COPY-FORMAT");
            const auto count = content.indices_->elementCount();
            if (!range.indexCount || range.firstIndex > count
                || range.indexCount > count - range.firstIndex)
                return Output::failure("RHI-INDEX-COPY-RANGE");
            // elementCount is derived from captured bytes; multiplication cannot
            // overflow because Uint32 content already fits addressable storage.
            const auto bytes = range.indexCount * 4u;
            if (bytes > budget.maxDestinationBytes - totalBytes)
                return Output::failure("RHI-INDEX-COPY-PAYLOAD-CAPACITY");
            totalBytes += bytes;
            copyCount += bytes / budget.maxCopyBytes + (bytes % budget.maxCopyBytes != 0u);
            if (copyCount > budget.maxCopyCommands)
                return Output::failure("RHI-INDEX-COPY-COPY-CAPACITY");
            if (std::find(sources.begin(), sources.end(), range.source) == sources.end()) {
                if (sources.size() == budget.maxSources)
                    return Output::failure("RHI-INDEX-COPY-SOURCE-CAPACITY");
                sources.push_back(range.source);
            }
        }
        if (copyCount + 2u * sources.size() + 3u > UINT32_MAX || totalBytes > SIZE_MAX)
            return Output::failure("RHI-INDEX-COPY-COMMAND-CAPACITY");
        if (pending)
            return Output::success({});
        for (const auto& source : sources)
            if (!source->originalStateControl_ || source->originalStateBindingInvalid_
                || !source->originalStateControl_->active()
                || source->originalStateControl_->pending()
                || source->state() != ResourceState::ShaderRead)
                return Output::failure("RHI-INDEX-COPY-SOURCE-STATE");

        core::pmr::Vector<std::uint8_t> captured{&core::defaultCpuMemoryResource()};
        captured.resize(static_cast<std::size_t>(totalBytes));
        std::size_t offset = 0u;
        for (const auto& range : ranges) {
            const auto& bytes = range.source->initializedIndexContent_->indices_->bytes();
            const auto count = static_cast<std::size_t>(range.indexCount * 4u);
            std::memcpy(captured.data() + offset, bytes.data() + range.firstIndex * 4u, count);
            offset += count;
        }
        {
            core::CpuMemoryQuotaScope contentScope(contentQuota);
            indices = core::makeShared<IndexInputConsumptionContract>(captured.data(),
                captured.size(),
                IndexFormat::Uint32,
                core::UnsignedElementSpan::ByteOrder::LittleEndian,
                IndexInputConsumptionContract::PrimitiveRestart::Disabled);
        }
        if (const auto* id = indices->diagnostic())
            return Output::failure(id);
    }
    // The destination's CPU wrapper/control owners can survive this call and
    // accepted GPU work; charge them to the durable quota, never preparation.
    core::CpuMemoryQuotaScope destinationScope(contentQuota);
    auto creation = createBuffer({"IndexRangeCopy.Destination",
        totalBytes,
        ResourceUsage::IndexBuffer | ResourceUsage::CopyDst
            | (desc.copySource ? ResourceUsage::CopySrc : ResourceUsage::None),
        MemoryUsage::GpuOnly,
        ResourceState::CopyDst});
    if (!creation)
        return Output::failure(creation.status());
    auto destination = std::move(creation).takeValue();
    destination->sealHostWrites();
    auto recordingQuota = core::makeShared<core::CpuMemoryQuota>(budget.maxRecordingCpuBytes);
    core::CpuMemoryQuotaScope recordingScope(recordingQuota);
    CommandEncoderDesc commandsDesc;
    commandsDesc.label = "IndexRangeCopy";
    commandsDesc.maxResourceOwners = static_cast<std::uint32_t>(sources.size()) + 1u;
    commandsDesc.maxRecordedCommandCount =
        static_cast<std::uint32_t>(copyCount + 2u * sources.size() + 3u);
    auto encoderCreation = createCommandEncoder(commandsDesc);
    if (!encoderCreation)
        return Output::failure(encoderCreation.status());
    auto encoder = std::move(encoderCreation).takeValue();
    const auto transitionSource = [&](GpuBuffer& source, bool restore) {
        ResourceBarrierDesc barrier;
        barrier.resource = source.id();
        barrier.before = restore ? ResourceState::CopySrc : ResourceState::ShaderRead;
        barrier.after = restore ? ResourceState::ShaderRead : ResourceState::CopySrc;
        barrier.sourceStages = restore ? PipelineStage::Transfer : PipelineStage::VertexInput;
        barrier.destinationStages = restore ? PipelineStage::VertexInput : PipelineStage::Transfer;
        barrier.sourceAccess = restore ? ResourceAccess::TransferRead : ResourceAccess::IndexRead;
        barrier.destinationAccess =
            restore ? ResourceAccess::IndexRead : ResourceAccess::TransferRead;
        return encoder->transition(source, barrier);
    };
    for (const auto& source : sources)
        if (const auto moved = transitionSource(*source, false); !moved)
            return Output::failure(moved.status());
    auto passCreation = encoder->beginTransferPass({"IndexRangeCopy.Copy"});
    if (!passCreation)
        return Output::failure(passCreation.status());
    auto pass = std::move(passCreation).takeValue();
    std::uint64_t destinationOffset = 0u;
    for (const auto& range : ranges) {
        const auto bytes = range.indexCount * 4u;
        for (std::uint64_t copied = 0u; copied < bytes;) {
            const auto size = std::min(budget.maxCopyBytes, bytes - copied);
            const auto result = pass->copyBufferToBuffer({range.source->id(),
                destination->id(),
                range.firstIndex * 4u + copied,
                destinationOffset + copied,
                size});
            if (!result)
                return Output::failure(result.status());
            copied += size;
        }
        destinationOffset += bytes;
    }
    if (const auto ended = pass->end(); !ended)
        return Output::failure(ended.status());
    pass.reset();
    for (const auto& source : sources)
        if (const auto restored = transitionSource(*source, true); !restored)
            return Output::failure(restored.status());
    ResourceBarrierDesc barrier;
    barrier.resource = destination->id();
    barrier.before = ResourceState::CopyDst;
    barrier.after = ResourceState::ShaderRead;
    barrier.sourceStages = PipelineStage::Transfer;
    barrier.destinationStages = PipelineStage::VertexInput;
    barrier.sourceAccess = ResourceAccess::TransferWrite;
    barrier.destinationAccess = ResourceAccess::IndexRead;
    if (const auto ready = encoder->transition(*destination, barrier); !ready)
        return Output::failure(ready.status());
    auto commandCreation = encoder->finish();
    if (!commandCreation)
        return Output::failure(commandCreation.status());
    auto commands = std::move(commandCreation).takeValue();
    auto submitted = queue().submit(*commands);
    if (!submitted.accepted())
        return Output::failure(submitted.status());
    destination->sealWrites();
    if (submitted.completion()->kind() != lowering.completion)
        return Output::success({IndexRangeCopyState::Submitted,
            std::move(destination),
            submitted.withFailure(Status::failure("RHI-INDEX-COPY-COMPLETION-KIND"))});
    if (submitted.success) {
        destination->gpuWriteSeal_->indexContentRevision_.store(1u, std::memory_order_release);
        destination->initializedIndexContent_ =
            GpuBuffer::InitializedIndexContent(std::move(indices),
                destination->gpuWriteSeal_,
                1u,
                desc.maxAnalysisIndices,
                submitted.completion());
    }
    return Output::success(
        {IndexRangeCopyState::Submitted, std::move(destination), std::move(submitted)});
} catch (const std::bad_alloc&) {
    return Result<IndexRangeCopy>::failure("RHI-INDEX-COPY-CPU-ALLOCATION");
} catch (const std::length_error&) {
    return Result<IndexRangeCopy>::failure("RHI-INDEX-COPY-CPU-ALLOCATION");
}

} // namespace arp::rhi
