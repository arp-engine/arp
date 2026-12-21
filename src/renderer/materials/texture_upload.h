#pragma once
#include "core/container/array_view.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/render_graph/render_graph.h"
#include "renderer/renderer_result.h"
#include "rhi/gpu_commands.h"
#include "rhi/gpu_device.h"
#include "rhi/gpu_resources.h"

#include <cstring>
#include <limits>

namespace arp::renderer {
struct PackedRgba8TextureRows {
    PackedRgba8TextureRows() = default;

    explicit PackedRgba8TextureRows(std::pmr::memory_resource* resource) : pixels(resource) {}

    core::pmr::Vector<std::uint8_t> pixels{&core::defaultCpuMemoryResource()};
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    std::uint32_t bytesPerRow = 0u;
    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};

    bool success() const noexcept { return diagnostics.empty() && bytesPerRow != 0u; }
};

inline PackedRgba8TextureRows packRgba8TextureRows(const std::uint8_t* rgba8,
    std::size_t sourceSizeBytes,
    std::uint32_t width,
    std::uint32_t height,
    std::uint64_t maxStagingBytes,
    std::uint32_t sourceBytesPerRow = 0u,
    std::pmr::memory_resource* resource = &core::defaultCpuMemoryResource())
{
    PackedRgba8TextureRows result(resource);
    if (rgba8 == nullptr || width == 0u || height == 0u || maxStagingBytes == 0u) {
        result.diagnostics =
            "RGBA8 row packing requires pixels, dimensions, and an explicit staging budget";
        return result;
    }

    const auto tightRowBytes = static_cast<std::uint64_t>(width) * 4u;
    if (tightRowBytes > std::numeric_limits<std::uint32_t>::max()) {
        result.diagnostics = "RGBA8 source dimensions exceed the upload contract";
        return result;
    }
    const auto tightSizeBytes = tightRowBytes * height;
    // Zero authors tightly packed, exact-size source data. Explicit stride
    // permits a borrowed subrectangle of a larger atlas, including its last row.
    const auto sourcePitch = sourceBytesPerRow ? sourceBytesPerRow : tightRowBytes;
    const bool validSource = sourceBytesPerRow
        ? sourcePitch >= tightRowBytes && sourceSizeBytes >= tightRowBytes
            && std::uint64_t(height - 1u) <= (sourceSizeBytes - tightRowBytes) / sourcePitch
        : tightSizeBytes == sourceSizeBytes;
    if (!validSource) {
        result.diagnostics = "RGBA8 source size does not match the declared dimensions";
        return result;
    }

    const auto alignedRow = core::alignCpuAllocationOffsetUp(
        static_cast<std::size_t>(tightRowBytes), rhi::kTextureUploadRowPitchAlignment);
    if (!alignedRow.success
        || alignedRow.alignedValue > std::numeric_limits<std::uint32_t>::max()) {
        result.diagnostics = "RGBA8 aligned row pitch exceeds the upload contract";
        return result;
    }
    const auto stagingSizeBytes = static_cast<std::uint64_t>(alignedRow.alignedValue) * height;
    if (stagingSizeBytes == 0u || stagingSizeBytes > maxStagingBytes
        || stagingSizeBytes > std::numeric_limits<std::uint32_t>::max()) {
        result.diagnostics = "RGBA8 aligned staging data exceeds its explicit budget";
        return result;
    }

    result.width = width;
    result.height = height;
    result.bytesPerRow = static_cast<std::uint32_t>(alignedRow.alignedValue);
    try {
        result.pixels.resize(static_cast<std::size_t>(stagingSizeBytes), 0u);
    } catch (const std::bad_alloc&) {
        result.bytesPerRow = 0u;
        result.diagnostics = "RGBA8 aligned staging allocation failed";
        return result;
    }
    for (std::uint32_t row = 0u; row < height; ++row) {
        std::memcpy(result.pixels.data() + static_cast<std::size_t>(row) * result.bytesPerRow,
            rgba8 + static_cast<std::size_t>(row) * static_cast<std::size_t>(sourcePitch),
            static_cast<std::size_t>(tightRowBytes));
    }
    return result;
}

namespace detail {
// Both the standalone recorder and the graph use the same row partition and staging contract.
struct Rgba8Transfer {
    rhi::GpuTexture& texture;
    const std::uint8_t* rgba8;
    std::uint32_t width, height, bytesPerRow, rowsPerImage, arrayLayer, rowsPerRequest;

    std::uint32_t requestCount() const
    {
        return rowsPerRequest ? 1u + (height - 1u) / rowsPerRequest : 1u;
    }

    rhi::CommandEncoderDesc budget(rhi::GpuDevice& device) const
    {
        const auto requestCount = this->requestCount();
        rhi::CommandEncoderDesc recording{texture.desc().label + "Upload"};
        recording.maxVertexBufferSlots = 0u;
        // Two transitions and transfer begin/end, plus the explicit row requests.
        recording.maxRecordedCommandCount = 4u + requestCount;
        if (device.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
            recording.maxResourceOwners =
                1u + requestCount; // Destination and each staging request.
        recording.maxDescriptorStorageBytes = 0u;
        recording.maxStagingUploads = requestCount;
        recording.maxStagingUploadMetadataBytes =
            rhi::CommandEncoderDesc::stagingUploadMetadataBytesRequired(
                recording.maxStagingUploads);
        return recording;
    }

    rhi::CommandValidationResult record(rhi::TransferPassEncoder& transfer) const
    {
        const bool partitioned = rowsPerRequest && rowsPerRequest < height;
        const auto requestRows = partitioned ? rowsPerRequest : height;
        const rhi::TextureSubresourceRange range{0, 1, arrayLayer, 1, rhi::TextureAspect::Color};
        rhi::UploadTextureDesc uploadDesc;
        uploadDesc.label = texture.desc().label + "Upload";
        uploadDesc.destinationTexture = texture.id();
        uploadDesc.format = texture.desc().format;
        uploadDesc.bytesPerRow = bytesPerRow;
        uploadDesc.subresources = range;
        uploadDesc.arrayLayer = arrayLayer;
        uploadDesc.backendOwnedStaging = true;
        for (auto remaining = height; remaining;) {
            const auto rowCount = remaining < requestRows ? remaining : requestRows;
            const auto firstRow = height - remaining;
            uploadDesc.extent = {width, rowCount, 1u};
            uploadDesc.destinationOffset = {0u, firstRow, 0u};
            uploadDesc.rowsPerImage = partitioned ? rowCount : rowsPerImage;
            uploadDesc.pixelData = rgba8 + static_cast<std::size_t>(firstRow) * bytesPerRow;
            uploadDesc.pixelDataSize =
                static_cast<std::uint32_t>(std::uint64_t(bytesPerRow) * uploadDesc.rowsPerImage);
            const auto uploaded = transfer.uploadTexture(uploadDesc);
            if (!uploaded.ok()) {
                return uploaded;
            }
            remaining -= rowCount;
        }
        return transfer.end();
    }
};

// A preparation graph owns both full uploads and in-place region updates.
// The recorder ends the transfer pass; the graph publishes its final state and completion.
template <class Record>
RendererResult submitRgba8Graph(rhi::GpuDevice& device,
    const core::SharedPtr<rhi::GpuTexture>& texture,
    const char* name,
    rhi::CommandEncoderDesc commands,
    const Record& record,
    core::SharedPtr<const rhi::GpuCompletion>* completion)
{
    render_graph::FrameGraph graph(
        device, nullptr, render_graph::FrameGraph::BarrierTracing::Disabled);
    try {
        graph.setCommandEncoderDesc(std::move(commands));
        const auto target = graph.importTextureRef(texture);
        graph.setExternalFinalState(target, rhi::ResourceState::ShaderRead);
        auto pass = graph.addPass(name).kind(render_graph::PassKind::Copy);
        pass.write(target, rhi::ResourceState::CopyDst).externalSideEffects();
        pass.execute([&record, name](render_graph::RenderContext& context) {
            auto transfer = context.commands().beginTransferPass({name});
            transfer.status().requireSuccess();
            record(*transfer.value()).status().requireSuccess();
        });
        graph.execute();
    } catch (const std::exception& error) {
        // A reporting failure after queue acceptance still owns a live submission.
        if (completion)
            *completion = graph.submissionCompletion();
        return {false, error.what()};
    }
    if (!graph.submissionCompletion())
        return {false, "RGBA8-GRAPH-NO-COMPLETION"};
    if (completion)
        *completion = graph.submissionCompletion();
    return {true, {}};
}
} // namespace detail

// Prepare a complete single-layer sampled texture before the first frame uses it.
// The graph imports the actual shared owner and publishes the queue completion.
inline RendererResult uploadTextureRgba8Graph(rhi::GpuDevice& device,
    const core::SharedPtr<rhi::GpuTexture>& texture,
    core::ArrayView<std::uint8_t> pixels,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t bytesPerRow,
    std::uint32_t rowsPerImage,
    core::SharedPtr<const rhi::GpuCompletion>* completion = nullptr,
    std::uint32_t rowsPerRequest = 0u)
{
    if (completion)
        completion->reset();
    if (!texture || !pixels.data())
        return {false, "RGBA8-GRAPH-INPUT"};
    const auto& desc = texture->desc();
    const auto size = std::uint64_t(bytesPerRow) * rowsPerImage;
    if ((desc.format != rhi::TextureFormat::Rgba8Unorm
            && desc.format != rhi::TextureFormat::Rgba8UnormSrgb)
        || !desc.extent.width || !desc.extent.height || desc.extent.depth != 1
        || width != desc.extent.width || height != desc.extent.height || rowsPerImage < height
        || desc.mipLevelCount != 1 || desc.arrayLayerCount != 1
        || bytesPerRow < std::uint64_t(desc.extent.width) * 4
        || bytesPerRow % rhi::kTextureUploadRowPitchAlignment || size > UINT32_MAX
        || size != pixels.size())
        return {false, "RGBA8-GRAPH-LAYOUT"};
    const detail::Rgba8Transfer request{*texture,
        pixels.data(),
        desc.extent.width,
        desc.extent.height,
        bytesPerRow,
        rowsPerImage,
        0,
        rowsPerRequest};
    return detail::submitRgba8Graph(
        device,
        texture,
        "PrepareRgba8",
        request.budget(device),
        [&request](rhi::TransferPassEncoder& transfer) {
            return request.record(transfer);
        },
        completion);
}

inline RendererResult uploadTextureRgba8Graph(rhi::GpuDevice& device,
    const core::SharedPtr<rhi::GpuTexture>& texture,
    const PackedRgba8TextureRows& packed,
    core::SharedPtr<const rhi::GpuCompletion>* completion = nullptr,
    std::uint32_t rowsPerRequest = 0u)
{
    if (!packed.success()) {
        if (completion)
            completion->reset();
        return {false, "RGBA8-GRAPH-INPUT"};
    }
    return uploadTextureRgba8Graph(device,
        texture,
        packed.pixels,
        packed.width,
        packed.height,
        packed.bytesPerRow,
        packed.height,
        completion,
        rowsPerRequest);
}

inline rhi::Result<core::UniquePtr<rhi::CommandBuffer>> recordTextureRgba8Upload(
    rhi::GpuDevice& device,
    rhi::GpuTexture& texture,
    const std::uint8_t* rgba8,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t bytesPerRow,
    std::uint32_t rowsPerImage,
    std::uint32_t arrayLayer = 0,
    std::uint32_t rowsPerRequest = 0u)
{
    using Recording = rhi::Result<core::UniquePtr<rhi::CommandBuffer>>;
    if (rgba8 == nullptr || width == 0u || height == 0u || bytesPerRow == 0u
        || rowsPerImage < height || arrayLayer >= texture.desc().arrayLayerCount) {
        return Recording::failure(
            "RGBA8 texture upload requires explicit RGBA8 pixels and upload metadata");
    }

    const auto uploadSizeBytes =
        static_cast<std::uint64_t>(bytesPerRow) * static_cast<std::uint64_t>(rowsPerImage);
    if (uploadSizeBytes == 0u || uploadSizeBytes > std::numeric_limits<std::uint32_t>::max()) {
        return Recording::failure("RGBA8 texture upload size is outside the supported contract");
    }

    // The caller authors the partition before recording. Each region is an
    // ordinary atomic upload; native request limits never choose a partition.
    const detail::Rgba8Transfer request{
        texture, rgba8, width, height, bytesPerRow, rowsPerImage, arrayLayer, rowsPerRequest};
    if (request.requestCount() > UINT32_MAX - 4u)
        return Recording::failure("RGBA8 upload request count exceeds the recording contract");
    auto recording = request.budget(device);
    auto objectCreation0 = device.createCommandEncoder(recording);
    if (!objectCreation0)
        return Recording::failure(objectCreation0.status());
    auto encoder = std::move(objectCreation0).takeValue();

    const rhi::TextureSubresourceRange range{0, 1, arrayLayer, 1, rhi::TextureAspect::Color};
    const auto transitionedToCopy = encoder->transition(
        texture, range, rhi::ResourceState::Undefined, rhi::ResourceState::CopyDst);
    if (!transitionedToCopy.ok()) {
        return Recording::failure(transitionedToCopy.status());
    }

    auto transfer = encoder->beginTransferPass({texture.desc().label + "Upload"});
    if (!transfer) {
        return Recording::failure(transfer.status());
    }

    const auto transferEnded = request.record(*transfer.value());
    if (!transferEnded.ok()) {
        return Recording::failure(transferEnded.status());
    }

    const auto transitionedToShader = encoder->transition(
        texture, range, rhi::ResourceState::CopyDst, rhi::ResourceState::ShaderRead);
    if (!transitionedToShader.ok()) {
        return Recording::failure(transitionedToShader.status());
    }

    auto commands = encoder->finish();
    if (!commands) {
        return Recording::failure(commands.status());
    }
    return commands;
}

inline RendererResult uploadTextureRgba8(rhi::GpuDevice& device,
    rhi::GpuTexture& texture,
    const std::uint8_t* rgba8,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t bytesPerRow,
    std::uint32_t rowsPerImage,
    core::SharedPtr<const rhi::GpuCompletion>* completion = nullptr,
    std::uint32_t arrayLayer = 0,
    std::uint32_t rowsPerRequest = 0u)
{
    if (completion)
        completion->reset();
    auto commands = recordTextureRgba8Upload(device,
        texture,
        rgba8,
        width,
        height,
        bytesPerRow,
        rowsPerImage,
        arrayLayer,
        rowsPerRequest);
    if (!commands)
        return {false, commands.status().diagnosticId()};
    const auto submitted = device.queue().submit(*commands.value());
    if (submitted.accepted() && completion)
        *completion = submitted.completion();
    return RendererResult{submitted.success, core::pmr::String(submitted.diagnostics)};
}

} // namespace arp::renderer
