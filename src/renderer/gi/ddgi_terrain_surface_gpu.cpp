#include "renderer/gi/ddgi_terrain_surface_gpu.h"

#include "rhi/gpu_commands.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <string_view>

namespace arp::renderer {
namespace {

DdgiTerrainSurfaceGpuResult failure(
    DdgiTerrainSurfaceGpuStatus status, std::string_view diagnostics)
{
    DdgiTerrainSurfaceGpuResult result;
    result.status = status;
    result.diagnostics = diagnostics;
    return result;
}

} // namespace

DdgiTerrainSurfaceGpuResult DdgiTerrainSurfaceGpuPayload::create(
    rhi::GpuDevice& device, const DdgiBakedTerrainGrid& grid, std::uint64_t terrainGeneration)
{
    clear();
    if (!grid.valid() || terrainGeneration == 0u) {
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, "DDGI-BAKED-TERRAIN-PAYLOAD-INVALID");
    }
    for (const float height : grid.heights) {
        if (!std::isfinite(height)) {
            return failure(DdgiTerrainSurfaceGpuStatus::DiagnosticFailure,
                "DDGI-BAKED-TERRAIN-PAYLOAD-NONFINITE-HEIGHT");
        }
    }
    if (!device.capabilities().features.r32FloatSampledUpload) {
        return failure(DdgiTerrainSurfaceGpuStatus::Degraded,
            "DDGI-BAKED-TERRAIN-PAYLOAD-DEGRADED: R32SampledUpload/1 capability unavailable");
    }

    rhi::TextureDesc textureDesc;
    textureDesc.label = "DdgiBakedTerrainHeight";
    textureDesc.extent = {grid.samplesX, grid.samplesZ, 1u};
    textureDesc.format = rhi::TextureFormat::R32Float;
    textureDesc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    textureDesc.memory = rhi::MemoryUsage::GpuOnly;
    textureDesc.initialState = rhi::ResourceState::Undefined;
    auto texture = device.createTexture(textureDesc);
    if (!texture)
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, texture.status().diagnosticIdView());
    rhi::TextureViewDesc viewDesc;
    viewDesc.label = "DdgiBakedTerrainHeightView";
    viewDesc.format = rhi::TextureFormat::R32Float;
    viewDesc.usage = rhi::TextureUsage::Sampled;
    viewDesc.dimension = rhi::TextureViewDimension::Texture2D;
    auto view = device.createTextureView(*texture.value(), viewDesc);
    if (!view)
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, view.status().diagnosticIdView());

    const auto tightRowBytes = static_cast<std::size_t>(grid.samplesX) * sizeof(float);
    const auto rowPitch =
        core::alignCpuAllocationOffsetUp(tightRowBytes, rhi::kTextureUploadRowPitchAlignment);
    if (!rowPitch.success || rowPitch.alignedValue > std::numeric_limits<std::uint32_t>::max()) {
        return failure(DdgiTerrainSurfaceGpuStatus::DiagnosticFailure,
            "DDGI-BAKED-TERRAIN-UPLOAD-ROW-PITCH-INVALID");
    }
    core::pmr::Vector<std::uint8_t> uploadBytes{&core::defaultCpuMemoryResource()};
    uploadBytes.resize(rowPitch.alignedValue * grid.samplesZ, 0u);
    for (std::uint32_t z = 0u; z < grid.samplesZ; ++z) {
        std::memcpy(uploadBytes.data() + rowPitch.alignedValue * z,
            grid.heights.data() + static_cast<std::size_t>(z) * grid.samplesX,
            tightRowBytes);
    }
    rhi::CommandEncoderDesc recording{"DdgiBakedTerrainUpload"};
    recording.maxVertexBufferSlots = 0u;
    recording.maxRecordedCommandCount = 2u + 2u + 1u;
    recording.maxDescriptorStorageBytes = 0u;
    recording.maxStagingUploads = 1u;
    if (device.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
        recording.maxResourceOwners = 1u + recording.maxStagingUploads;
    recording.maxStagingUploadMetadataBytes =
        rhi::CommandEncoderDesc::stagingUploadMetadataBytesRequired(recording.maxStagingUploads);
    auto encoder = device.createCommandEncoder(recording);
    if (!encoder)
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, encoder.status().diagnosticIdView());
    const rhi::TextureSubresourceRange range{0u, 1u, 0u, 1u, rhi::TextureAspect::Color};
    const auto toCopy = encoder.value()->transition(*texture.value(),
        range,
        texture.value()->subresourceState(range),
        rhi::ResourceState::CopyDst);
    if (!toCopy.ok())
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, toCopy.status().diagnosticIdView());
    auto transfer = encoder.value()->beginTransferPass({"DdgiBakedTerrainUploadTransfer"});
    if (!transfer)
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, transfer.status().diagnosticIdView());
    rhi::UploadTextureDesc upload;
    upload.label = "DdgiBakedTerrainHeightUpload";
    upload.destinationTexture = texture.value()->id();
    upload.extent = {grid.samplesX, grid.samplesZ, 1u};
    upload.format = rhi::TextureFormat::R32Float;
    upload.bytesPerRow = static_cast<std::uint32_t>(rowPitch.alignedValue);
    upload.rowsPerImage = grid.samplesZ;
    upload.subresources = range;
    upload.pixelData = uploadBytes.data();
    upload.pixelDataSize = static_cast<std::uint32_t>(uploadBytes.size());
    upload.backendOwnedStaging = true;
    upload.frameSerial = terrainGeneration;
    upload.resourceGeneration = terrainGeneration;
    const auto uploaded = transfer.value()->uploadTexture(upload);
    if (!uploaded.ok())
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, uploaded.status().diagnosticIdView());
    const auto ended = transfer.value()->end();
    if (!ended.ok())
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, ended.status().diagnosticIdView());
    const auto toRead = encoder.value()->transition(
        *texture.value(), range, rhi::ResourceState::CopyDst, rhi::ResourceState::ShaderRead);
    if (!toRead.ok())
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, toRead.status().diagnosticIdView());
    auto commands = encoder.value()->finish();
    if (!commands)
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, commands.status().diagnosticIdView());
    const auto submitted = device.queue().submit(*commands.value());
    if (!submitted.ok())
        return failure(
            DdgiTerrainSurfaceGpuStatus::DiagnosticFailure, submitted.status().diagnosticIdView());
    // The backend retains accepted native payloads, including accepted errors.
    // Publish only usable uploads; a failed operation does not undo acceptance.
    texture_ = std::move(texture).takeValue();
    view_ = std::move(view).takeValue();
    grid_ = grid;
    DdgiTerrainSurfaceGpuResult result;
    result.success = true;
    result.status = device.backend() == rhi::Backend::Null
        ? DdgiTerrainSurfaceGpuStatus::NullValidation
        : DdgiTerrainSurfaceGpuStatus::Native;
    return result;
}

void DdgiTerrainSurfaceGpuPayload::clear() noexcept
{
    view_.reset();
    texture_.reset();
    grid_ = {};
}

} // namespace arp::renderer
