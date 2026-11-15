#include "renderer/terrain_gpu_rhi_uploader.h"

#include <array>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <utility>

namespace arp::renderer {
namespace {

struct TerrainTilePageTableGpuRecord final {
    float minX = 0.0f;
    float maxX = 0.0f;
    float minZ = 0.0f;
    float maxZ = 0.0f;
    std::uint32_t weightArrayLayer = 0u;
    std::uint32_t resourceGenerationLow = 0u;
    std::uint32_t resourceGenerationHigh = 0u;
    std::uint32_t reserved0 = 0u;
};

static_assert(sizeof(TerrainTilePageTableGpuRecord) == 32u,
    "TerrainTilePageTableEntry Slang ABI must remain 32 bytes");

struct TerrainPageTableParamsGpu final {
    std::uint32_t entryCount = 0u;
    std::uint32_t reserved0 = 0u;
    std::uint32_t reserved1 = 0u;
    std::uint32_t reserved2 = 0u;
};

static_assert(sizeof(TerrainPageTableParamsGpu) == 16u,
    "TerrainPageTableParams Slang ABI must remain 16 bytes");

core::pmr::String text(const char* value)
{
    return core::pmr::String(value, &core::defaultCpuMemoryResource());
}

} // namespace

TerrainGpuRhiUploaderResult TerrainGpuRhiUploader::failure(
    TerrainGpuPageBackendStatus status, const char* message) const
{
    TerrainGpuRhiUploaderResult result;
    result.status = status;
    result.diagnostics = text(message);
    return result;
}

TerrainGpuRhiUploaderResult TerrainGpuRhiUploader::create(
    rhi::GpuDevice& device, const TerrainGpuRhiUploaderDesc& desc)
{
    clear();
    if (!desc.valid()) {
        return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
            "TerrainAsset GPU uploader requires explicit samplesPerEdge and maxTilePages");
    }
    switch (device.backend()) {
    case rhi::Backend::Null:
    case rhi::Backend::Vulkan:
    case rhi::Backend::Metal:
    case rhi::Backend::WebGPU:
        break;
    case rhi::Backend::WebGL:
        return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
            "TERRAIN-GPU-WEBGL1-EXECUTION-UNAVAILABLE");
    default:
        return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
            "TERRAIN-GPU-BACKEND-DIAGNOSTIC-FAILURE: unknown RHI backend");
    }
    device_ = &device;
    desc_ = desc;
    const auto reject = [&](const rhi::Status& status) {
        auto result =
            failure(TerrainGpuPageBackendStatus::DiagnosticFailure, status.diagnosticId());
        clear();
        return result;
    };

    const auto makeTexture = [&](core::UniquePtr<rhi::GpuTexture>& destination,
                                 const char* suffix,
                                 rhi::TextureFormat format) {
        rhi::TextureDesc texture;
        texture.label = desc_.label + suffix;
        texture.extent = {desc_.samplesPerEdge, desc_.samplesPerEdge, 1u};
        texture.format = format;
        texture.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        texture.memory = rhi::MemoryUsage::GpuOnly;
        texture.initialState = rhi::ResourceState::Undefined;
        texture.arrayLayerCount = desc_.maxTilePages;
        auto created = device_->createTexture(texture);
        if (!created)
            return created.status();
        destination = std::move(created).takeValue();
        return rhi::Status::success();
    };
    auto created = makeTexture(heightPages_, "HeightPages", rhi::TextureFormat::R32Float);
    if (created)
        created = makeTexture(weightPageA_, "WeightPageA", rhi::TextureFormat::Rgba8Unorm);
    if (created)
        created = makeTexture(weightPageB_, "WeightPageB", rhi::TextureFormat::Rgba8Unorm);
    if (!created)
        return reject(created);

    const auto makeView = [&](core::UniquePtr<rhi::GpuTextureView>& destination,
                              rhi::GpuTexture& texture,
                              const char* suffix) {
        rhi::TextureViewDesc view;
        view.label = desc_.label + suffix;
        view.format = texture.desc().format;
        view.usage = rhi::TextureUsage::Sampled;
        view.dimension = rhi::TextureViewDimension::Texture2DArray;
        view.mipLevelCount = 1u;
        view.arrayLayerCount = desc_.maxTilePages;
        auto result = device_->createTextureView(texture, view);
        if (!result)
            return result.status();
        destination = std::move(result).takeValue();
        return rhi::Status::success();
    };
    created = makeView(heightPagesView_, *heightPages_, "HeightPagesView");
    if (created)
        created = makeView(weightPageAView_, *weightPageA_, "WeightPageAView");
    if (created)
        created = makeView(weightPageBView_, *weightPageB_, "WeightPageBView");
    if (!created)
        return reject(created);

    // The PBR descriptor intentionally addresses each complete texture array.
    // Vulkan therefore requires a declared layout for every layer, including
    // unleased layers that the page table never publishes. These layers remain
    // unreferenced and contain no payload; an upload transitions its explicit
    // layer back through CopyDst before that page may enter the table.
    rhi::CommandEncoderDesc initialLayout{desc_.label + "PageArrayInitialLayout"};
    initialLayout.maxVertexBufferSlots = 0u;
    // One transition for each of the height and two weight arrays.
    initialLayout.maxRecordedCommandCount = 3u;
    if (device_->capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
        initialLayout.maxResourceOwners = 3u; // Height and both weight arrays.
    initialLayout.maxDescriptorStorageBytes = 0u;
    auto layoutEncoder = device_->createCommandEncoder(initialLayout);
    if (!layoutEncoder)
        return reject(layoutEncoder.status());
    for (auto* texture : {heightPages_.get(), weightPageA_.get(), weightPageB_.get()}) {
        const auto range = rhi::defaultTextureSubresourceRange(texture->desc());
        const auto transitioned = layoutEncoder.value()->transition(
            *texture, range, texture->subresourceState(range), rhi::ResourceState::ShaderRead);
        if (!transitioned.ok())
            return reject(transitioned.status());
    }
    auto layoutCommands = layoutEncoder.value()->finish();
    if (!layoutCommands)
        return reject(layoutCommands.status());
    const auto submitted = device_->queue().submit(*layoutCommands.value());
    if (!submitted.ok())
        return reject(submitted.status());

    status_ = device.backend() == rhi::Backend::Null ? TerrainGpuPageBackendStatus::NullValidation
                                                     : TerrainGpuPageBackendStatus::Native;
    TerrainGpuRhiUploaderResult result;
    result.success = true;
    result.status = status_;
    return result;
}

TerrainGpuRhiUploaderResult TerrainGpuRhiUploader::upload(
    const TerrainGpuTilePayload& tile, std::uint32_t arrayLayer, std::uint64_t submissionSerial)
{
    if (!ready() || !tile.valid() || tile.samplesPerEdge != desc_.samplesPerEdge
        || arrayLayer >= desc_.maxTilePages || submissionSerial == 0u) {
        return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
            "TerrainAsset tile upload violates the declared page layout or submission serial contract");
    }
    rhi::CommandEncoderDesc recording{desc_.label + "TileUpload"};
    recording.maxVertexBufferSlots = 0u;
    // Each of the three arrays transitions twice and uploads once, within
    // a single transfer pass. Finish does not consume a command unit.
    recording.maxRecordedCommandCount = 3u * (2u + 1u) + 2u;
    recording.maxDescriptorStorageBytes = 0u;
    recording.maxStagingUploads = 3u;
    if (device_->capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
        recording.maxResourceOwners = 3u + recording.maxStagingUploads;
    recording.maxStagingUploadMetadataBytes =
        rhi::CommandEncoderDesc::stagingUploadMetadataBytesRequired(recording.maxStagingUploads);
    auto encoder = device_->createCommandEncoder(recording);
    if (!encoder)
        return failure(
            TerrainGpuPageBackendStatus::DiagnosticFailure, encoder.status().diagnosticId());
    const rhi::TextureSubresourceRange range{0u, 1u, arrayLayer, 1u, rhi::TextureAspect::Color};
    for (auto* texture : {heightPages_.get(), weightPageA_.get(), weightPageB_.get()}) {
        const auto transitioned = encoder.value()->transition(
            *texture, range, texture->subresourceState(range), rhi::ResourceState::CopyDst);
        if (!transitioned.ok())
            return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
                transitioned.status().diagnosticId());
    }
    auto transfer = encoder.value()->beginTransferPass({desc_.label + "TileUploadTransfer"});
    if (!transfer)
        return failure(
            TerrainGpuPageBackendStatus::DiagnosticFailure, transfer.status().diagnosticId());
    const auto uploadTexture = [&](rhi::GpuTexture& texture,
                                   const char* suffix,
                                   rhi::TextureFormat format,
                                   const void* bytes,
                                   std::size_t byteCount) {
        const auto tightRowBytes = static_cast<std::size_t>(desc_.samplesPerEdge) * 4u;
        const auto alignedRowPitch =
            core::alignCpuAllocationOffsetUp(tightRowBytes, rhi::kTextureUploadRowPitchAlignment);
        if (!alignedRowPitch.success
            || alignedRowPitch.alignedValue > std::numeric_limits<std::uint32_t>::max()
            || byteCount != tightRowBytes * desc_.samplesPerEdge) {
            return arp::rhi::CommandValidationResult::failure(
                "TerrainAsset tile upload cannot pack the declared texture row layout", 0u);
        }
        const auto rowPitch = static_cast<std::uint32_t>(alignedRowPitch.alignedValue);
        core::pmr::Vector<std::uint8_t> stagingBytes{&core::defaultCpuMemoryResource()};
        stagingBytes.resize(static_cast<std::size_t>(rowPitch) * desc_.samplesPerEdge, 0u);
        const auto* source = static_cast<const std::uint8_t*>(bytes);
        for (std::uint32_t row = 0u; row < desc_.samplesPerEdge; ++row) {
            std::memcpy(stagingBytes.data() + static_cast<std::size_t>(row) * rowPitch,
                source + static_cast<std::size_t>(row) * tightRowBytes,
                tightRowBytes);
        }
        rhi::UploadTextureDesc request;
        request.label = desc_.label + suffix;
        request.destinationTexture = texture.id();
        request.extent = {desc_.samplesPerEdge, desc_.samplesPerEdge, 1u};
        request.format = format;
        request.bytesPerRow = rowPitch;
        request.rowsPerImage = desc_.samplesPerEdge;
        request.arrayLayer = arrayLayer;
        request.subresources = range;
        request.pixelData = stagingBytes.data();
        request.pixelDataSize = static_cast<std::uint32_t>(stagingBytes.size());
        request.backendOwnedStaging = true;
        request.frameSerial = submissionSerial;
        request.resourceGeneration = tile.resourceGeneration;
        return transfer.value()->uploadTexture(request);
    };
    auto uploaded = uploadTexture(*heightPages_,
        "HeightUpload",
        rhi::TextureFormat::R32Float,
        tile.heights,
        tile.heightCount * sizeof(float));
    if (uploaded.ok())
        uploaded = uploadTexture(*weightPageA_,
            "WeightPageAUpload",
            rhi::TextureFormat::Rgba8Unorm,
            tile.weightPageA,
            tile.weightPageAByteCount);
    if (uploaded.ok())
        uploaded = uploadTexture(*weightPageB_,
            "WeightPageBUpload",
            rhi::TextureFormat::Rgba8Unorm,
            tile.weightPageB,
            tile.weightPageBByteCount);
    if (!uploaded.ok())
        return failure(
            TerrainGpuPageBackendStatus::DiagnosticFailure, uploaded.status().diagnosticId());
    const auto transferEnded = transfer.value()->end();
    if (!transferEnded.ok())
        return failure(
            TerrainGpuPageBackendStatus::DiagnosticFailure, transferEnded.status().diagnosticId());
    for (auto* texture : {heightPages_.get(), weightPageA_.get(), weightPageB_.get()}) {
        const auto transitioned = encoder.value()->transition(
            *texture, range, rhi::ResourceState::CopyDst, rhi::ResourceState::ShaderRead);
        if (!transitioned.ok())
            return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
                transitioned.status().diagnosticId());
    }
    auto commands = encoder.value()->finish();
    if (!commands)
        return failure(
            TerrainGpuPageBackendStatus::DiagnosticFailure, commands.status().diagnosticId());
    const auto submitted = device_->queue().submit(*commands.value());
    if (!submitted.ok())
        return failure(
            TerrainGpuPageBackendStatus::DiagnosticFailure, submitted.status().diagnosticId());
    TerrainGpuRhiUploaderResult result;
    result.success = true;
    result.status = status_;
    result.pages = {
        heightPages_->id().value, weightPageA_->id().value, weightPageB_->id().value, arrayLayer};
    return result;
}

TerrainGpuRhiUploaderResult TerrainGpuRhiUploader::writePageTable(
    const core::pmr::Vector<TerrainGpuPageTableEntry>& entries, std::uint64_t submissionSerial)
{
    if (!ready() || submissionSerial == 0u || entries.size() > desc_.maxTilePages) {
        return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
            "TerrainAsset page-table write violates capacity or submission serial contract");
    }
    core::pmr::Vector<TerrainTilePageTableGpuRecord> records{&core::defaultCpuMemoryResource()};
    records.reserve(entries.size());
    for (const auto& entry : entries) {
        if (!entry.worldBounds.valid() || !entry.pages.valid()
            || entry.pages.heightPage != heightPages_->id().value
            || entry.pages.weightPageA != weightPageA_->id().value
            || entry.pages.weightPageB != weightPageB_->id().value
            || entry.pages.weightArrayLayer >= desc_.maxTilePages) {
            return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
                "TerrainAsset page table contains a foreign page or invalid bounds");
        }
        records.push_back({entry.worldBounds.minX,
            entry.worldBounds.maxX,
            entry.worldBounds.minZ,
            entry.worldBounds.maxZ,
            entry.pages.weightArrayLayer,
            static_cast<std::uint32_t>(entry.resourceGeneration),
            static_cast<std::uint32_t>(entry.resourceGeneration >> 32u),
            0u});
    }
    // Capacity includes the published snapshot, every in-flight retired
    // snapshot, and this candidate. Reject before resource allocation so an
    // unavailable descriptor generation cannot be mistaken for publication.
    if (activePageTable_.generation != 0u
        && retiredPageTables_.size() + 2u > desc_.maxPageTableSnapshots) {
        return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
            "TerrainAsset page-table snapshot capacity is exhausted; wait for completed submissions");
    }
    if (activePageTable_.generation != 0u && !retiredPageTables_.canRetire()) {
        return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
            "TerrainAsset page-table retirement capacity is exhausted");
    }

    // An empty snapshot is represented by entryCount == 0. Do not issue a
    // zero-byte write with a null data pointer: no shader may address stale
    // records once the count is published, and several RHI backends reject
    // that invalid host-write request by contract.
    OwnedPageTableSnapshot candidate;
    candidate.generation = nextPageTableGeneration_;
    auto bufferCreation0 = device_->createBuffer({
        desc_.label + "PageTableGeneration",
        static_cast<std::uint64_t>(desc_.maxTilePages) * sizeof(TerrainTilePageTableGpuRecord),
        rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::ShaderRead,
    });
    if (!bufferCreation0)
        return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
            bufferCreation0.status().diagnosticId());
    candidate.entries = std::move(bufferCreation0).takeValue();
    auto bufferCreation1 = device_->createBuffer({
        desc_.label + "PageTableParamsGeneration",
        sizeof(TerrainPageTableParamsGpu),
        rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::ShaderRead,
    });
    if (!bufferCreation1)
        return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
            bufferCreation1.status().diagnosticId());
    candidate.params = std::move(bufferCreation1).takeValue();
    auto tableWritten = rhi::Status::success();
    if (!records.empty()) {
        tableWritten = device_->writeBuffer(*candidate.entries,
            records.data(),
            records.size() * sizeof(TerrainTilePageTableGpuRecord));
    }
    const TerrainPageTableParamsGpu params{static_cast<std::uint32_t>(records.size()), 0u, 0u, 0u};
    auto paramsWritten = tableWritten;
    if (tableWritten.ok()) {
        paramsWritten = device_->writeBuffer(*candidate.params, &params, sizeof(params));
    }
    if (!paramsWritten.ok()) {
        return failure(
            TerrainGpuPageBackendStatus::DiagnosticFailure, paramsWritten.diagnosticId());
    }
    if (activePageTable_.generation != 0u) {
        if (!retiredPageTables_.retire(submissionSerial, std::move(activePageTable_))) {
            return failure(TerrainGpuPageBackendStatus::DiagnosticFailure,
                "TerrainAsset page-table retirement capacity is exhausted");
        }
    }
    activePageTable_ = std::move(candidate);
    ++nextPageTableGeneration_;
    TerrainGpuRhiUploaderResult result;
    result.success = true;
    result.status = status_;
    result.pageTableGeneration = activePageTable_.generation;
    return result;
}

TerrainGpuRhiUploader::PageTableSnapshot TerrainGpuRhiUploader::pageTableSnapshot() const noexcept
{
    return {
        activePageTable_.generation, activePageTable_.entries.get(), activePageTable_.params.get()};
}

void TerrainGpuRhiUploader::clear()
{
    heightPagesView_.reset();
    weightPageAView_.reset();
    weightPageBView_.reset();
    activePageTable_ = {};
    (void)retiredPageTables_.reapAll();
    nextPageTableGeneration_ = 1u;
    heightPages_.reset();
    weightPageA_.reset();
    weightPageB_.reset();
    device_ = nullptr;
    status_ = TerrainGpuPageBackendStatus::Uninitialized;
}

} // namespace arp::renderer
