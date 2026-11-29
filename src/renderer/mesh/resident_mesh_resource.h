#pragma once

#include "renderer/mesh/mesh_gpu_buffer.h"
#include "rhi/frontend/transfer/transfer_index_buffer_upload.h"
#include "rhi/semantics/buffer_upload_recording.h"
#include "rhi/semantics/index_buffer_upload.h"

#include <cstring>
#include <limits>

namespace arp::renderer {

struct ResidentMeshBudget {
    std::uint32_t contractVersion = 0;
    std::uint64_t maxDestinationBytes = 0, maxStagingBytes = 0;
    std::uint64_t maxMetadataBytes = 0, maxIndexContentBytes = 0;
    std::uint64_t maxRecordingBytes = 0, maxCopyBytes = 0;
    std::uint32_t maxCopyCommands = 0;
    std::size_t maxVertices = 0, maxIndices = 0, maxSections = 0, maxSourceRanges = 0;
    bool readbackSource = false;
    std::optional<rhi::PrototypeCommandBatchBudget> prototypeBatch;
    std::optional<rhi::OwnedTransferCommandBatchBudget> ownedTransferBatch;
    bool combineUploads = false;
};

// Synchronous capture only. The resource retains bytes in its sealed upload,
// never this borrowed view. Position is an explicit Float32x3 source contract.
struct ResidentMeshVertexStream {
    std::uint32_t contractVersion = 0u;
    core::ArrayView<std::uint8_t> bytes;
    std::uint32_t strideBytes = 0u, positionOffsetBytes = 0u;
};

struct ResidentMeshUploadReceipts {
    core::SharedPtr<const rhi::GpuCompletion> vertices, indices;
};

struct ResidentMeshUploadCpuTimings {
    rhi::BufferUploadCpuTimings vertices, indices;
};

// Immutable render-side version. Only the cold factory may create a version;
// frames retain this owner rather than borrowing a preparation/session object.
class ResidentMeshResource final {
    class ConstructionKey {
        friend class ResidentMeshResource;

        // A user-provided private constructor prevents external {} arguments
        // from bypassing the factory via C++17 aggregate initialization.
        ConstructionKey() {}

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };

public:
    explicit ResidentMeshResource(ConstructionKey) {}

    ResidentMeshResource(const ResidentMeshResource&) = delete;
    ResidentMeshResource& operator=(const ResidentMeshResource&) = delete;

    using Owner = core::SharedPtr<const ResidentMeshResource>;
    using Creation = rhi::Result<Owner>;

    const MeshGpuBuffer& mesh() const noexcept { return mesh_; }

    std::uint64_t sourceGeneration() const noexcept { return sourceGeneration_; }

    std::uint64_t destinationBytes() const noexcept { return destinationBytes_; }

    std::uint32_t vertexStrideBytes() const noexcept { return vertexStrideBytes_; }

    std::uint32_t positionOffsetBytes() const noexcept { return positionOffsetBytes_; }

    // Exact backend-issued credentials, for bounded cold upload scheduling.
    const core::SharedPtr<const rhi::GpuCompletion>& vertexUploadCompletion() const noexcept
    {
        return vertices_ ? vertices_->completion() : indices_->completion();
    }

    const core::SharedPtr<const rhi::GpuCompletion>& indexUploadCompletion() const noexcept
    {
        return indices_->completion();
    }

    rhi::GpuCompletionState completionState() const noexcept
    {
        bool pending = false;
        for (const auto* submission : {vertices_ ? &*vertices_ : nullptr, &*indices_}) {
            if (!submission)
                continue;
            if (!submission->success)
                return rhi::GpuCompletionState::Failed;
            const auto observed = submission->completion()->poll();
            if (observed.state == rhi::GpuCompletionState::Failed)
                return rhi::GpuCompletionState::Failed;
            pending |= observed.state != rhi::GpuCompletionState::Completed;
        }
        return pending ? rhi::GpuCompletionState::Pending : rhi::GpuCompletionState::Completed;
    }

    // Success means ready; Pending and Failed remain distinguishable diagnostics.
    rhi::Status readiness() const noexcept
    {
        switch (completionState()) {
        case rhi::GpuCompletionState::Pending:
            return rhi::Status::failure("RESIDENT-MESH-UPLOAD-PENDING");
        case rhi::GpuCompletionState::Failed:
            return rhi::Status::failure("RESIDENT-MESH-UPLOAD-FAILED");
        case rhi::GpuCompletionState::Completed:
            return rhi::Status::success();
        }
        return rhi::Status::failure("RESIDENT-MESH-UPLOAD-FAILED");
    }

    static Creation create(rhi::GpuDevice& device,
        const assets::MeshAsset& source,
        std::uint64_t sourceGeneration,
        const ResidentMeshBudget& budget,
        core::SharedPtr<core::CpuMemoryQuota> metadataQuota,
        core::SharedPtr<core::CpuMemoryQuota> indexContentQuota,
        ResidentMeshUploadReceipts* receipts = nullptr)
    {
        return createEncoded(device,
            source,
            {1u,
                {reinterpret_cast<const std::uint8_t*>(source.vertices.data()),
                    source.vertices.size() * sizeof(assets::MeshVertex)},
                sizeof(assets::MeshVertex),
                offsetof(assets::MeshVertex, position)},
            sourceGeneration,
            budget,
            std::move(metadataQuota),
            std::move(indexContentQuota),
            receipts);
    }

    static Creation createEncoded(rhi::GpuDevice& device,
        const assets::MeshAsset& source,
        const ResidentMeshVertexStream& stream,
        std::uint64_t sourceGeneration,
        const ResidentMeshBudget& budget,
        core::SharedPtr<core::CpuMemoryQuota> metadataQuota,
        core::SharedPtr<core::CpuMemoryQuota> indexContentQuota,
        ResidentMeshUploadReceipts* receipts = nullptr,
        ResidentMeshUploadCpuTimings* timings = nullptr)
    try {
        if (timings)
            *timings = {};
        rhi::BufferUploadCpuTimer cpu(timings ? &timings->vertices : nullptr);
        if (receipts)
            *receipts = {};
        if (budget.contractVersion != 1u || !sourceGeneration)
            return Creation::failure("RESIDENT-MESH-VERSION-OR-GENERATION");
        if (!budget.maxDestinationBytes || !budget.maxStagingBytes || !budget.maxMetadataBytes
            || !budget.maxIndexContentBytes || !budget.maxRecordingBytes || !budget.maxCopyBytes
            || budget.maxCopyBytes % 4u || !budget.maxCopyCommands
            || budget.maxCopyCommands > UINT32_MAX - 3u || !budget.maxVertices || !budget.maxIndices
            || !budget.maxSections)
            return Creation::failure("RESIDENT-MESH-BUDGET");
        if (!metadataQuota || !indexContentQuota || metadataQuota == indexContentQuota
            || metadataQuota->limitBytes() != budget.maxMetadataBytes
            || indexContentQuota->limitBytes() != budget.maxIndexContentBytes)
            return Creation::failure("RESIDENT-MESH-CPU-QUOTA");
        if (source.vertices.size() > budget.maxVertices || source.indices.size() > budget.maxIndices
            || source.submeshes.size() > budget.maxSections
            || source.sourceRanges.size() > budget.maxSourceRanges
            || source.indices.size() > UINT32_MAX || source.vertices.size() > UINT32_MAX)
            return Creation::failure("RESIDENT-MESH-GEOMETRY-CAPACITY");
        if (source.vertices.empty() || source.indices.empty() || source.submeshes.empty())
            return Creation::failure("RESIDENT-MESH-GEOMETRY");
        if (stream.contractVersion != 1u || !stream.strideBytes || stream.strideBytes % 4u
            || stream.positionOffsetBytes % 4u || stream.positionOffsetBytes > stream.strideBytes
            || sizeof(assets::MeshVertex::position)
                > stream.strideBytes - stream.positionOffsetBytes)
            return Creation::failure("RESIDENT-MESH-VERTEX-LAYOUT");
        const auto vertexBytes = std::uint64_t(source.vertices.size()) * stream.strideBytes;
        if (!stream.bytes.data() || vertexBytes != stream.bytes.size())
            return Creation::failure("RESIDENT-MESH-VERTEX-SIZE");
        for (std::size_t index = 0; index < source.vertices.size(); ++index)
            if (std::memcmp(source.vertices[index].position,
                    stream.bytes.data() + index * stream.strideBytes + stream.positionOffsetBytes,
                    sizeof(source.vertices[index].position)))
                return Creation::failure("RESIDENT-MESH-VERTEX-POSITION");
        for (auto index : source.indices)
            if (index >= source.vertices.size())
                return Creation::failure("RESIDENT-MESH-INDEX");
        for (const auto& vertex : source.vertices)
            for (unsigned axis = 0u; axis < 3u; ++axis)
                if (!std::isfinite(vertex.position[axis]))
                    return Creation::failure("RESIDENT-MESH-POSITION-NONFINITE");
        for (const auto& section : source.submeshes)
            if (!section.indexCount || section.firstIndex > source.indices.size()
                || section.indexCount > source.indices.size() - section.firstIndex)
                return Creation::failure("RESIDENT-MESH-SECTION");
        assets::validateMeshSourceRanges(source);
        const auto indexBytes = std::uint64_t(source.indices.size()) * sizeof(std::uint32_t);
        if (indexBytes > std::numeric_limits<std::size_t>::max()
            || vertexBytes > budget.maxDestinationBytes
            || indexBytes > budget.maxDestinationBytes - vertexBytes
            || vertexBytes > budget.maxStagingBytes
            || indexBytes > budget.maxStagingBytes - vertexBytes)
            return Creation::failure("RESIDENT-MESH-PAYLOAD-CAPACITY");
        const auto copyCount = [&](std::uint64_t bytes) {
            return bytes / budget.maxCopyBytes + (bytes % budget.maxCopyBytes != 0u);
        };
        const auto vertexCopies = copyCount(vertexBytes), indexCopies = copyCount(indexBytes);
        if (vertexCopies + indexCopies > budget.maxCopyCommands)
            return Creation::failure("RESIDENT-MESH-COPY-CAPACITY");
        const auto caps = device.capabilities();
        if (const auto* id =
                rhi::semantics::BufferUploadRecordingContract::inspect(device.backend(),
                    budget.prototypeBatch,
                    caps.prototypeCommandBatch,
                    static_cast<std::uint32_t>(budget.combineUploads
                            ? vertexCopies + indexCopies
                            : std::max(vertexCopies, indexCopies)),
                    budget.maxRecordingBytes,
                    budget.ownedTransferBatch,
                    caps.ownedTransferCommandBatch,
                    budget.combineUploads))
            return Creation::failure(id);
        const auto lowering = rhi::semantics::IndexBufferUploadContract::lowering(device.backend(),
            budget.prototypeBatch ? &*budget.prototypeBatch : nullptr,
            caps.prototypeCommandBatch,
            budget.ownedTransferBatch ? &*budget.ownedTransferBatch : nullptr,
            caps.ownedTransferCommandBatch);
        if (!lowering.available)
            return Creation::failure(lowering.diagnostic);
        if (!caps.memory.deviceLocal || !caps.memory.hostVisible
            || !caps.explicitFeatures.explicitBarriers)
            return Creation::failure("RESIDENT-MESH-EXECUTION-UNAVAILABLE");

        core::SharedPtr<ResidentMeshResource> next;
        core::pmr::Vector<assets::Submesh> sections{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<SubmeshDrawBounds> bounds{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<assets::MeshSourceRange> ranges{&core::defaultCpuMemoryResource()};
        {
            core::CpuMemoryQuotaScope scope(metadataQuota);
            next = core::makeShared<ResidentMeshResource>(ConstructionKey{});
            sections.assign(source.submeshes.begin(), source.submeshes.end());
            bounds = calculateSubmeshDrawBounds(source);
            ranges.assign(source.sourceRanges.begin(), source.sourceRanges.end());
        }
        next->sourceGeneration_ = sourceGeneration;
        next->destinationBytes_ = vertexBytes + indexBytes;
        next->vertexStrideBytes_ = stream.strideBytes;
        next->positionOffsetBytes_ = stream.positionOffsetBytes;
        cpu.mark(&rhi::BufferUploadCpuTimings::prepareNs);
        core::UniquePtr<rhi::GpuBuffer> vertices;
        if (!budget.combineUploads) {
            auto verticesCreation = device.createBuffer({"ResidentMesh.Vertices",
                vertexBytes,
                rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst
                    | (budget.readbackSource ? rhi::ResourceUsage::CopySrc
                                             : rhi::ResourceUsage::None),
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::CopyDst});
            if (!verticesCreation)
                return Creation::failure(verticesCreation.status());
            vertices = std::move(verticesCreation).takeValue();
            auto stagingCreation = device.createBuffer({"ResidentMesh.VertexUpload",
                vertexBytes,
                rhi::ResourceUsage::CopySrc | rhi::ResourceUsage::CopyDst,
                rhi::MemoryUsage::CpuToGpu,
                rhi::ResourceState::CopySrc});
            if (!stagingCreation)
                return Creation::failure(stagingCreation.status());
            auto staging = std::move(stagingCreation).takeValue();
            cpu.mark(&rhi::BufferUploadCpuTimings::createBuffersNs);
            if (const auto written = device.writeBuffer(*staging, stream.bytes.data(), vertexBytes);
                !written)
                return Creation::failure(written);
            staging->sealWrites();
            vertices->sealHostWrites();
            cpu.mark(&rhi::BufferUploadCpuTimings::writeStagingNs);
            {
                auto recordingQuota =
                    core::makeShared<core::CpuMemoryQuota>(budget.maxRecordingBytes);
                core::CpuMemoryQuotaScope scope(recordingQuota);
                rhi::CommandEncoderDesc desc;
                desc.label = "ResidentMesh.VertexUpload";
                rhi::semantics::BufferUploadRecordingContract::configure(desc,
                    budget.prototypeBatch,
                    static_cast<std::uint32_t>(vertexCopies),
                    budget.ownedTransferBatch);
                auto creation = device.createCommandEncoder(desc);
                if (!creation)
                    return Creation::failure(creation.status());
                auto encoder = std::move(creation).takeValue();
                auto transferCreation = encoder->beginTransferPass({"ResidentMesh.VertexCopy"});
                if (!transferCreation)
                    return Creation::failure(transferCreation.status());
                auto transfer = std::move(transferCreation).takeValue();
                for (std::uint64_t offset = 0u; offset < vertexBytes;) {
                    const auto bytes = std::min(budget.maxCopyBytes, vertexBytes - offset);
                    if (const auto copied = transfer->copyBufferToBuffer(
                            {staging->id(), vertices->id(), offset, offset, bytes});
                        !copied)
                        return Creation::failure(copied.status());
                    offset += bytes;
                }
                if (const auto ended = transfer->end(); !ended)
                    return Creation::failure(ended.status());
                transfer.reset();
                rhi::ResourceBarrierDesc barrier;
                barrier.resource = vertices->id();
                barrier.before = rhi::ResourceState::CopyDst;
                barrier.after = rhi::ResourceState::ShaderRead;
                barrier.sourceStages = rhi::PipelineStage::Transfer;
                barrier.destinationStages = rhi::PipelineStage::VertexInput;
                barrier.sourceAccess = rhi::ResourceAccess::TransferWrite;
                barrier.destinationAccess = rhi::ResourceAccess::VertexAttributeRead;
                if (const auto transitioned = encoder->transition(*vertices, barrier);
                    !transitioned)
                    return Creation::failure(transitioned.status());
                auto commandCreation = encoder->finish();
                if (!commandCreation)
                    return Creation::failure(commandCreation.status());
                auto commands = std::move(commandCreation).takeValue();
                cpu.mark(&rhi::BufferUploadCpuTimings::recordNs);
                next->vertices_.emplace(device.queue().submit(*commands));
                cpu.mark(&rhi::BufferUploadCpuTimings::submitNs);
            }
            if (receipts && next->vertices_->accepted())
                receipts->vertices = next->vertices_->completion();
            if (!next->vertices_->accepted() || !next->vertices_->success)
                return Creation::failure(next->vertices_->status());
            vertices->sealWrites();
            if (next->vertices_->completion()->kind() != lowering.completion)
                return Creation::failure("RESIDENT-MESH-COMPLETION-KIND");
        }
        const rhi::IndexBufferUploadBudget indexBudget{1u,
            budget.combineUploads ? vertexBytes + indexBytes : indexBytes,
            budget.maxIndexContentBytes,
            budget.maxCopyBytes,
            static_cast<std::uint32_t>(
                budget.combineUploads ? vertexCopies + indexCopies : indexCopies),
            budget.maxRecordingBytes,
            budget.prototypeBatch,
            budget.ownedTransferBatch};
        auto indexCreation = device.uploadIndexBuffer(
            {{reinterpret_cast<const std::uint8_t*>(source.indices.data()),
                 static_cast<std::size_t>(indexBytes)},
                rhi::IndexFormat::Uint32,
                source.indices.size(),
                budget.readbackSource,
                timings ? &timings->indices : nullptr,
                budget.combineUploads ? stream.bytes : core::ArrayView<std::uint8_t>{}},
            indexBudget,
            std::move(indexContentQuota));
        if (!indexCreation)
            return Creation::failure(indexCreation.status());
        auto index = std::move(indexCreation).takeValue();
        if (receipts && index.submission.accepted()) {
            receipts->indices = index.submission.completion();
            if (budget.combineUploads)
                receipts->vertices = receipts->indices;
        }
        if (!index.submission.success)
            return Creation::failure(index.submission.status());
        next->indices_.emplace(std::move(index.submission));
        if (budget.combineUploads)
            vertices = std::move(index.vertexBuffer);
        next->mesh_.reset(std::move(vertices),
            std::move(index.buffer),
            source.vertices.size(),
            source.indices.size(),
            std::move(sections),
            std::move(bounds),
            std::move(ranges),
            source.sourceRangesVersion);
        return Creation::success(std::move(next));
    } catch (const core::DiagnosticError& error) {
        return Creation::failure(error.what());
    } catch (const std::bad_alloc&) {
        return Creation::failure("RESIDENT-MESH-CPU-CAPACITY");
    } catch (const std::length_error&) {
        return Creation::failure("RESIDENT-MESH-CPU-CAPACITY");
    }

private:
    MeshGpuBuffer mesh_;
    std::uint64_t sourceGeneration_ = 0u, destinationBytes_ = 0u;
    std::uint32_t vertexStrideBytes_ = 0u, positionOffsetBytes_ = 0u;
    std::optional<rhi::SubmitResult> vertices_, indices_;
};

} // namespace arp::renderer
