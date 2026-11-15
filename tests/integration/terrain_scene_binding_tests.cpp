#include "3d/terrain/integration/scene_terrain_preparation.h"
#include "3d/terrain/integration/terrain_scene_binding.h"
#include "renderer/gi/ddgi_renderer.h"
#include "renderer/gi/ddgi_terrain_surface.h"
#include "renderer/gi/ddgi_terrain_surface_gpu.h"
#include "renderer/terrain_gpu_rhi_uploader.h"
#include "renderer/terrain_gpu_runtime.h"
#include "renderer/terrain_pbr_page_descriptors.h"
#include "renderer/terrain_vegetation_runtime.h"
#include "resource/vegetation_catalog_resource.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/command_record_failure.h"
#include "tests/fixtures/terrain_vegetation_delayed_queue.h"

#include <array>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace {

constexpr const char* kTerrainId = "a33e9a81-42fc-4a58-bc67-7001c1b3a206";
constexpr const char* kCatalogId = "cd1c92aa-f94d-4d74-bdba-9d279d5069f0";
constexpr const char* kMaterialId = "66a905e8-dc1d-4dcf-b503-2d3b185a9705";

arp::core::pmr::String text(const char* value)
{
    return arp::core::pmr::String(value, &arp::core::defaultCpuMemoryResource());
}

arp::resource::TerrainAssetBuildDesc makeAsset()
{
    arp::resource::TerrainAssetBuildDesc asset;
    asset.resourceId = text(kTerrainId);
    asset.alias = text("terrain/scene-binding");
    asset.bounds = {10.0f, 12.0f, -4.0f, -2.0f};
    asset.tileCountX = 1u;
    asset.tileCountZ = 1u;
    asset.samplesPerEdge = 2u;
    asset.tileWorldSize = 2.0f;
    asset.vegetationCatalogResourceId = text(kCatalogId);
    for (std::uint32_t index = 0u; index < asset.layers.size(); ++index) {
        asset.layers[index].layerId = text(("layer" + std::to_string(index)).c_str());
        asset.layers[index].semantic = text(("semantic" + std::to_string(index)).c_str());
        asset.layers[index].materialResourceId = text(kMaterialId);
        asset.layers[index].page = index < 4u ? 0u : 1u;
        asset.layers[index].channel = index < 4u ? index : index - 4u;
    }
    arp::resource::TerrainAssetBuildTile tile;
    tile.coord = {0, 0};
    tile.heights = {2.0f, 2.0f, 2.0f, 2.0f};
    tile.weightPageA.resize(16u, 0u);
    tile.weightPageA[0] = tile.weightPageA[4] = tile.weightPageA[8] = tile.weightPageA[12] = 255u;
    tile.weightPageB.resize(16u, 0u);
    arp::resource::TerrainStaticVegetationInstance vegetation;
    vegetation.prototypeId = 9u;
    vegetation.position = {11.0f, 2.0f, -3.0f};
    vegetation.variationSeed = 41u;
    tile.vegetation.push_back(vegetation);
    asset.tiles.push_back(std::move(tile));
    return asset;
}

arp::resource::ResourceReference reference()
{
    arp::resource::ResourceReference result;
    result.id = text(kTerrainId);
    result.type = text("TerrainAssetResource");
    result.alias = text("terrain/scene-binding");
    result.status = text("Contract Complete");
    return result;
}

class TestCatalog final : public arp::resource::VegetationCatalogResource {
public:
    TestCatalog() : arp::resource::VegetationCatalogResource(makeDesc()) {}

    arp::resource::ResourceLoadResult load(arp::resource::ResourceManager& manager,
        const arp::resource::ResourceLoadContext& context) override
    {
        data = arp::core::makeShared<arp::resource::VegetationCatalogResourceData>();
        arp::resource::VegetationCatalogAssetEntry asset;
        asset.id = text("scene-binding-plant");
        asset.templateId = 9u;
        data->assets.push_back(std::move(asset));
        return arp::resource::ResourceBase::load(manager, context);
    }

private:
    static arp::resource::VegetationCatalogResourceLoadDesc makeDesc()
    {
        arp::resource::VegetationCatalogResourceLoadDesc desc;
        desc.resourceId = text(kCatalogId);
        desc.status = text("Contract Complete");
        return desc;
    }
};

bool resolveMaterial(void* context,
    const arp::resource::TerrainAssetResource&,
    arp::renderer::MaterialHandle& out,
    arp::core::pmr::String&)
{
    out = *static_cast<arp::renderer::MaterialHandle*>(context);
    return true;
}

std::uint32_t floatBits(float value)
{
    std::uint32_t result = 0u;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

void validatesDdgiBakedTerrainHierarchy()
{
    arp::renderer::DdgiBakedTerrainGrid grid;
    grid.bounds = {-7.0f, 3.0f, 8.0f, 11.0f};
    grid.samplesX = 3u;
    grid.samplesZ = 2u;
    grid.heights = {5.0f, -4.0f, 8.0f, 3.0f, 12.0f, 1.0f};
    assert(grid.valid());

    const auto hierarchy = arp::renderer::buildDdgiTerrainMinMaxHierarchy(grid);
    const arp::renderer::DdgiTerrainMinMaxHierarchyLayout layout;
    assert(hierarchy.size() == layout.totalRecordCount());
    assert(hierarchy[0][0] == -7.0f && hierarchy[0][1] == 8.0f);
    assert(hierarchy[0][2] == 3.0f && hierarchy[0][3] == 11.0f);
    assert(floatBits(hierarchy[1][0]) == 3u);
    assert(floatBits(hierarchy[1][1]) == 2u);
    assert(floatBits(hierarchy[1][2]) == layout.levelCount);
    assert(floatBits(hierarchy[1][3]) == layout.totalRecordCount());

    const auto baseOffset = layout.levelOffset(0u);
    for (std::uint32_t z = 0u; z < layout.levelResolution(0u); ++z) {
        for (std::uint32_t x = 0u; x < layout.levelResolution(0u); ++x) {
            const auto& record = hierarchy[baseOffset + z * layout.levelResolution(0u) + x];
            assert(record[0] <= -4.0f);
            assert(record[1] >= 12.0f);
        }
    }
    const auto topOffset = layout.levelOffset(layout.levelCount - 1u);
    assert(hierarchy[topOffset][0] == -4.0f);
    assert(hierarchy[topOffset][1] == 12.0f);

    grid.heights.pop_back();
    assert(!grid.valid());
    assert(arp::renderer::buildDdgiTerrainMinMaxHierarchy(grid).empty());
}

void preservesRhiUploadFailures()
{
    using namespace arp;

    class FailureDevice final : public tests::CapabilityOverrideDevice {
    public:
        enum class Point { None, Texture, View, Encoder, Finish };

        FailureDevice(rhi::GpuDevice& source, Point point)
            : CapabilityOverrideDevice(source, nullptr), source_(source), point_(point)
        {}

        void failAt(Point point) { point_ = point; }

    private:
        rhi::Result<core::UniquePtr<rhi::GpuTexture>> executeTextureCreation(
            const rhi::TextureDesc& desc) override
        {
            using Output = rhi::Result<core::UniquePtr<rhi::GpuTexture>>;
            return point_ == Point::Texture ? Output::failure("TEST-TERRAIN-TEXTURE-REFUSED")
                                            : source_.createTexture(desc);
        }

        rhi::Result<core::UniquePtr<rhi::GpuTextureView>> executeTextureViewCreation(
            const rhi::GpuTexture& texture, const rhi::TextureViewDesc& desc) override
        {
            using Output = rhi::Result<core::UniquePtr<rhi::GpuTextureView>>;
            return point_ == Point::View ? Output::failure("TEST-TERRAIN-VIEW-REFUSED")
                                         : source_.createTextureView(texture, desc);
        }

        rhi::Result<core::UniquePtr<rhi::CommandEncoder>> executeCommandEncoderCreation(
            const rhi::CommandEncoderDesc& desc) override
        {
            using Output = rhi::Result<core::UniquePtr<rhi::CommandEncoder>>;
            if (point_ == Point::Encoder)
                return Output::failure("TEST-TERRAIN-ENCODER-REFUSED");
            auto encoder = source_.createCommandEncoder(desc);
            if (!encoder)
                return encoder;
            return Output::success(
                core::makeUnique<tests::CommandRecordFailure>(std::move(encoder).takeValue(),
                    point_ == Point::Finish ? tests::CommandRecordFailure::Point::Finish
                                            : tests::CommandRecordFailure::Point::None,
                    ""));
        }

        rhi::GpuDevice& source_;
        Point point_;
    };

    auto device = rhi::createNullDevice();
    assert(device->capabilities().explicitFeatures.ordinaryResourceOwnerReservation);
    renderer::DdgiBakedTerrainGrid grid;
    grid.bounds = {-1.0f, 1.0f, -1.0f, 1.0f};
    grid.samplesX = grid.samplesZ = 2u;
    grid.heights.assign(4u, 2.0f);
    renderer::TerrainGpuRhiUploaderDesc desc;
    desc.samplesPerEdge = 2u;
    desc.maxTilePages = desc.maxPageTableSnapshots = 2u;
    const std::array<std::uint8_t, 16u> weights{};
    renderer::TerrainGpuTilePayload tile;
    tile.worldBounds = grid.bounds;
    tile.samplesPerEdge = 2u;
    tile.resourceGeneration = 1u;
    tile.heights = grid.heights.data();
    tile.heightCount = grid.heights.size();
    tile.weightPageA = tile.weightPageB = weights.data();
    tile.weightPageAByteCount = tile.weightPageBByteCount = weights.size();
    assert(tile.valid());

    for (auto point : {FailureDevice::Point::Texture,
             FailureDevice::Point::View,
             FailureDevice::Point::Encoder,
             FailureDevice::Point::Finish}) {
        FailureDevice proxy(*device, point);
        const auto expected = point == FailureDevice::Point::Texture
            ? "TEST-TERRAIN-TEXTURE-REFUSED"
            : point == FailureDevice::Point::View    ? "TEST-TERRAIN-VIEW-REFUSED"
            : point == FailureDevice::Point::Encoder ? "TEST-TERRAIN-ENCODER-REFUSED"
                                                     : "TEST-COMMAND-FINISH-FAILED";
        const auto submissions = device->queue().submitCount();
        renderer::DdgiTerrainSurfaceGpuPayload ddgi;
        const auto uploaded = ddgi.create(proxy, grid, 1u);
        assert(!uploaded.success && uploaded.diagnostics == expected);
        assert(!ddgi.ready() && !ddgi.texture() && !ddgi.view());
        renderer::TerrainGpuRhiUploader terrain;
        const auto created = terrain.create(proxy, desc);
        assert(!created.success && created.diagnostics == expected && !terrain.ready());
        assert(
            !terrain.heightPagesView() && !terrain.weightPageAView() && !terrain.weightPageBView());
        assert(device->queue().submitCount() == submissions);
    }

    // Explicit validator failure injection: no claim about native retention.
    for (bool accepted : {false, true}) {
        for (unsigned path = 0u; path < 3u; ++path) {
            tests::DelayedValidatorQueue queue;
            queue.rejected = !accepted;
            queue.acceptedError = accepted;
            FailureDevice proxy(*device, FailureDevice::Point::None);
            const auto expected = accepted ? "FIXTURE-ACCEPTED-ERROR" : "FIXTURE-REJECTED";
            if (path == 0u) {
                proxy.overrideQueue(&queue);
                renderer::DdgiTerrainSurfaceGpuPayload payload;
                const auto result = payload.create(proxy, grid, 1u);
                assert(!result.success && result.diagnostics == expected && !payload.ready());
            } else {
                renderer::TerrainGpuRhiUploader payload;
                if (path == 2u)
                    assert(payload.create(proxy, desc).success);
                proxy.overrideQueue(&queue);
                const auto result =
                    path == 1u ? payload.create(proxy, desc) : payload.upload(tile, 0u, 1u);
                assert(!result.success && result.diagnostics == expected);
                assert(!result.pages.valid() && payload.ready() == (path == 2u));
            }
            if (accepted) {
                assert(queue.pending && !queue.pending->completed());
                queue.complete();
            } else {
                assert(!queue.pending);
            }
        }
    }

    FailureDevice proxy(*device, FailureDevice::Point::None);
    renderer::TerrainGpuRhiUploader terrain;
    assert(terrain.create(proxy, desc).success);
    for (auto point : {FailureDevice::Point::Encoder, FailureDevice::Point::Finish}) {
        proxy.failAt(point);
        const auto submissions = device->queue().submitCount();
        const auto uploaded = terrain.upload(tile, 0u, 1u);
        assert(!uploaded.success && !uploaded.pages.valid() && terrain.ready());
        assert(uploaded.diagnostics
            == (point == FailureDevice::Point::Encoder ? "TEST-TERRAIN-ENCODER-REFUSED"
                                                       : "TEST-COMMAND-FINISH-FAILED"));
        assert(device->queue().submitCount() == submissions);
    }
    proxy.failAt(FailureDevice::Point::None);
    assert(terrain.upload(tile, 0u, 1u).success);
    core::pmr::Vector<renderer::TerrainGpuPageTableEntry> entries{
        &core::defaultCpuMemoryResource()};
    assert(terrain.writePageTable(entries, 1u).success);
    const auto previous = terrain.pageTableSnapshot();
    for (const auto* label :
        {"TerrainAssetPagesPageTableGeneration", "TerrainAssetPagesPageTableParamsGeneration"}) {
        proxy.failBufferCreation(label);
        const auto failed = terrain.writePageTable(entries, 2u);
        assert(!failed.success && failed.diagnostics == "TEST-BUFFER-CREATE-FAILED");
        const auto current = terrain.pageTableSnapshot();
        assert(current.generation == previous.generation && current.entries == previous.entries
            && current.params == previous.params);
    }
    proxy.failBufferCreation("");
    proxy.failBufferWritesWithDiagnostic(
        "TerrainAssetPagesPageTableParamsGeneration", true, "TEST-TERRAIN-WRITE-AFTER-FAILURE");
    const auto written = terrain.writePageTable(entries, 2u);
    assert(!written.success && written.diagnostics == "TEST-TERRAIN-WRITE-AFTER-FAILURE");
    assert(terrain.pageTableSnapshot().generation == previous.generation);
}

struct UploadTelemetry final {
    std::size_t count = 0u;
};

bool uploadVegetationPage(
    void* context, const arp::renderer::TerrainVegetationPage& page, arp::core::pmr::String&)
{
    auto& telemetry = *static_cast<UploadTelemetry*>(context);
    ++telemetry.count;
    return page.prototypes.size() == 1u && page.prototypes.front().prototypeId == 9u
        && page.prototypes.front().instances.size() == 1u;
}

void bindsOnlyResolvedRuntimeState()
{
    const auto path = std::filesystem::temp_directory_path() / "arp_terrain_scene_binding";
    assert(arp::resource::writeTerrainAsset(makeAsset(), path).success);

    arp::resource::ResourceManager resources;
    assert(resources.load<TestCatalog>(arp::resource::ResourceLoadContext{}).success);
    assert(resources.declareResource(kMaterialId, "MaterialResource").success);
    assert(
        arp::resource::loadTerrainAssetResource(resources, reference(), path / "terrain.asset.yaml")
            .success);
    const auto terrainResource = resources.find<arp::resource::TerrainAssetResource>(kTerrainId);
    assert(terrainResource.ready());

    arp::resource::TerrainAssetTileReadView tileView;
    assert(terrainResource.get()->tileReadView({0, 0}, tileView));
    assert(tileView.valid() && tileView.heights[0] == 2.0f);
    arp::renderer::DdgiTerrainSurfaceInput ddgiSurfaceInput;
    ddgiSurfaceInput.surface = terrainResource.get()->snapshotSurface();
    ddgiSurfaceInput.samplesX = 2u;
    ddgiSurfaceInput.samplesZ = 2u;
    arp::core::pmr::Vector<float> ddgiSurfaceGrid{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String ddgiSurfaceDiagnostics{&arp::core::defaultCpuMemoryResource()};
    assert(arp::renderer::buildDdgiTerrainSurfaceGrid(
        ddgiSurfaceInput, ddgiSurfaceGrid, ddgiSurfaceDiagnostics));
    assert(ddgiSurfaceGrid.size() == 4u && ddgiSurfaceGrid.front() == 2.0f);
    arp::renderer::DdgiBakedTerrainGrid ddgiBakedGrid;
    assert(arp::renderer::buildDdgiBakedTerrainGrid(
        ddgiSurfaceInput, ddgiBakedGrid, ddgiSurfaceDiagnostics));
    assert(ddgiBakedGrid.valid());
    assert(ddgiBakedGrid.bounds.minX == 10.0f && ddgiBakedGrid.bounds.maxZ == -2.0f);
    assert(ddgiBakedGrid.samplesX == 2u && ddgiBakedGrid.samplesZ == 2u);
    assert(ddgiBakedGrid.heights == ddgiSurfaceGrid);
    arp::renderer::TerrainGpuTilePayload tilePayload;
    assert(
        arp::renderer::terrainGpuTilePayloadFromAsset(*terrainResource.get(), {0, 0}, tilePayload));
    assert(tilePayload.valid());
    assert(tilePayload.worldBounds.minX == 10.0f && tilePayload.worldBounds.maxZ == -2.0f);
    arp::renderer::TerrainGpuRuntime gpuRuntime;
    std::size_t tileUploads = 0u;
    const auto uploadTile = [&tileUploads](const arp::renderer::TerrainGpuTilePayload& payload,
                                arp::renderer::TerrainGpuTileBackendPayload& pages) {
        ++tileUploads;
        if (!payload.valid())
            return false;
        pages = {101u, 102u, 103u};
        return true;
    };
    const auto replaceTile = [&tileUploads](const arp::renderer::TerrainGpuTilePayload& payload,
                                 arp::renderer::TerrainGpuTileBackendPayload& pages) {
        ++tileUploads;
        if (!payload.valid())
            return false;
        pages = {201u, 202u, 203u};
        return true;
    };
    assert(gpuRuntime.syncTile(tilePayload, 7u, uploadTile, replaceTile));
    assert(gpuRuntime.activeTileCount() == 1u && tileUploads == 1u);
    assert(gpuRuntime.pageTable().front().pages.heightPage == 101u);
    assert(gpuRuntime.syncTile(tilePayload, 7u, uploadTile, replaceTile));
    assert(tileUploads == 1u);
    auto reloadedPayload = tilePayload;
    ++reloadedPayload.resourceGeneration;
    assert(gpuRuntime.syncTile(reloadedPayload, 7u, uploadTile, replaceTile));
    assert(tileUploads == 2u && gpuRuntime.pageTable().front().pages.heightPage == 201u);
    assert(gpuRuntime.retiredSlotCount() == 1u);
    assert(gpuRuntime.reapCompleted(7u) == 0u);
    assert(gpuRuntime.reapCompleted(8u) == 1u);

    auto nullDevice = arp::rhi::createNullDevice();
    assert(nullDevice);
    arp::renderer::DdgiTerrainSurfaceGpuPayload ddgiTerrainPayload;
    const auto ddgiTerrainUploaded =
        ddgiTerrainPayload.create(*nullDevice, ddgiBakedGrid, terrainResource.get()->generation());
    assert(ddgiTerrainUploaded.success);
    assert(
        ddgiTerrainUploaded.status == arp::renderer::DdgiTerrainSurfaceGpuStatus::NullValidation);
    assert(ddgiTerrainPayload.ready() && ddgiTerrainPayload.view() != nullptr);
    arp::renderer::TerrainGpuRhiUploader uploader;
    arp::renderer::TerrainGpuRhiUploaderDesc uploaderDesc;
    uploaderDesc.samplesPerEdge = 2u;
    uploaderDesc.maxTilePages = 2u;
    uploaderDesc.maxPageTableSnapshots = 2u;
    const auto createdUploader = uploader.create(*nullDevice, uploaderDesc);
    assert(createdUploader.success);
    assert(createdUploader.status == arp::renderer::TerrainGpuPageBackendStatus::NullValidation);
    assert(uploader.heightPagesView() != nullptr && uploader.weightPageAView() != nullptr
        && uploader.weightPageBView() != nullptr);
    const auto pageUploaded = uploader.upload(tilePayload, 0u, 7u);
    assert(pageUploaded.success && pageUploaded.pages.valid());
    assert(pageUploaded.pages.weightArrayLayer == 0u);
    arp::core::pmr::Vector<arp::renderer::TerrainGpuPageTableEntry> uploadedEntries{
        &arp::core::defaultCpuMemoryResource()};
    uploadedEntries.push_back({tilePayload.coord,
        tilePayload.worldBounds,
        tilePayload.resourceGeneration,
        pageUploaded.pages});
    const auto pageTableWritten = uploader.writePageTable(uploadedEntries, 7u);
    assert(pageTableWritten.success && pageTableWritten.pageTableGeneration == 1u);
    assert(uploader.pageTableBuffer() != nullptr && uploader.pageTableParamsBuffer() != nullptr);
    const auto firstPageTableSnapshot = uploader.pageTableSnapshot();
    assert(firstPageTableSnapshot.valid() && firstPageTableSnapshot.generation == 1u);
    auto terrainDescriptorArena =
        nullDevice->createDescriptorArena({"TerrainAssetDescriptorArena", 1u, 4u}).takeValue();
    assert(terrainDescriptorArena);
    arp::rhi::DescriptorLayoutDesc terrainPageLayout;
    terrainPageLayout.name = "TerrainAssetPbrPages";
    terrainPageLayout.bindings = {
        {arp::renderer::TerrainPbrPageBindings::weightPageA,
            arp::rhi::DescriptorType::SampledTexture,
            arp::rhi::ShaderStage::Fragment},
        {arp::renderer::TerrainPbrPageBindings::weightPageB,
            arp::rhi::DescriptorType::SampledTexture,
            arp::rhi::ShaderStage::Fragment},
        {arp::renderer::TerrainPbrPageBindings::pageTable,
            arp::rhi::DescriptorType::ReadOnlyStorageBuffer,
            arp::rhi::ShaderStage::Fragment},
        {arp::renderer::TerrainPbrPageBindings::pageTableParams,
            arp::rhi::DescriptorType::UniformBuffer,
            arp::rhi::ShaderStage::Fragment},
    };
    terrainPageLayout.bindings[0].textureViewDimensionConstrained = true;
    terrainPageLayout.bindings[0].textureViewDimension =
        arp::rhi::TextureViewDimension::Texture2DArray;
    terrainPageLayout.bindings[1].textureViewDimensionConstrained = true;
    terrainPageLayout.bindings[1].textureViewDimension =
        arp::rhi::TextureViewDimension::Texture2DArray;
    auto terrainPageSet =
        terrainDescriptorArena->allocateDescriptorSet({"TerrainAssetPbrPageSet", terrainPageLayout})
            .takeValue();
    assert(terrainPageSet);
    const auto firstDescriptorWrite = arp::renderer::writeTerrainPbrPageDescriptors(
        *terrainPageSet, uploader, firstPageTableSnapshot);
    assert(firstDescriptorWrite.success && firstDescriptorWrite.pageTableGeneration == 1u);
    assert(terrainPageSet->hasWrittenBinding(arp::renderer::TerrainPbrPageBindings::weightPageA));
    assert(terrainPageSet->hasWrittenBinding(arp::renderer::TerrainPbrPageBindings::weightPageB));
    assert(terrainPageSet->hasWrittenBinding(arp::renderer::TerrainPbrPageBindings::pageTable));
    assert(
        terrainPageSet->hasWrittenBinding(arp::renderer::TerrainPbrPageBindings::pageTableParams));

    // Page-table descriptors bind an immutable snapshot, not whichever
    // generation happens to be active by the time a reload is published.
    auto reloadedEntries = uploadedEntries;
    reloadedEntries.front().resourceGeneration = tilePayload.resourceGeneration + 1u;
    const auto secondPageTableWritten = uploader.writePageTable(reloadedEntries, 8u);
    assert(secondPageTableWritten.success && secondPageTableWritten.pageTableGeneration == 2u);
    const auto secondPageTableSnapshot = uploader.pageTableSnapshot();
    assert(secondPageTableSnapshot.valid() && secondPageTableSnapshot.generation == 2u);
    assert(firstPageTableSnapshot.entries != secondPageTableSnapshot.entries);
    assert(firstPageTableSnapshot.params != secondPageTableSnapshot.params);
    const auto retainedFirstDescriptorWrite = arp::renderer::writeTerrainPbrPageDescriptors(
        *terrainPageSet, uploader, firstPageTableSnapshot);
    assert(retainedFirstDescriptorWrite.success
        && retainedFirstDescriptorWrite.pageTableGeneration == firstPageTableSnapshot.generation);
    const auto exhaustedPageTableWrite = uploader.writePageTable(uploadedEntries, 8u);
    assert(!exhaustedPageTableWrite.success
        && exhaustedPageTableWrite.status
            == arp::renderer::TerrainGpuPageBackendStatus::DiagnosticFailure);
    assert(uploader.reapCompletedPageTableSnapshots(8u) == 0u);
    assert(uploader.reapCompletedPageTableSnapshots(9u) == 1u);
    const auto thirdPageTableWritten = uploader.writePageTable(uploadedEntries, 9u);
    assert(thirdPageTableWritten.success && thirdPageTableWritten.pageTableGeneration == 3u);

    // RHI publication owns array-layer leases. A replacement must receive a
    // distinct layer until the old frame's strict retirement serial completes;
    // otherwise an old draw could observe new terrain data through its old
    // page-table entry.
    arp::renderer::TerrainGpuRhiUploader tileUploader;
    auto tileUploaderDesc = uploaderDesc;
    tileUploaderDesc.maxPageTableSnapshots = 3u;
    assert(tileUploader.create(*nullDevice, tileUploaderDesc).success);
    arp::renderer::TerrainGpuRuntime rhiGpuRuntime;
    arp::core::pmr::String rhiDiagnostics{&arp::core::defaultCpuMemoryResource()};
    assert(rhiGpuRuntime.syncTileWithRhi(tilePayload, 7u, tileUploader, rhiDiagnostics));
    assert(rhiGpuRuntime.pageTable().front().pages.weightArrayLayer == 0u);
    assert(rhiGpuRuntime.syncTileWithRhi(tilePayload, 7u, tileUploader, rhiDiagnostics));
    assert(rhiGpuRuntime.activeTileCount() == 1u);
    assert(rhiGpuRuntime.syncTileWithRhi(reloadedPayload, 7u, tileUploader, rhiDiagnostics));
    assert(rhiGpuRuntime.pageTable().front().pages.weightArrayLayer == 1u);
    auto thirdGenerationPayload = reloadedPayload;
    ++thirdGenerationPayload.resourceGeneration;
    assert(
        !rhiGpuRuntime.syncTileWithRhi(thirdGenerationPayload, 7u, tileUploader, rhiDiagnostics));
    assert(rhiGpuRuntime.reapCompleted(7u) == 0u);
    assert(rhiGpuRuntime.reapCompleted(8u) == 1u);
    assert(tileUploader.reapCompletedPageTableSnapshots(8u) == 1u);
    assert(rhiGpuRuntime.syncTileWithRhi(thirdGenerationPayload, 8u, tileUploader, rhiDiagnostics));
    assert(rhiGpuRuntime.pageTable().front().pages.weightArrayLayer == 0u);
    assert(tileUploader.reapCompletedPageTableSnapshots(9u) == 1u);
    arp::core::pmr::Vector<arp::terrain::TerrainTileCoord> noActiveTerrainTiles{
        &arp::core::defaultCpuMemoryResource()};
    assert(rhiGpuRuntime.retireInactiveTilesWithRhi(
        noActiveTerrainTiles, 9u, tileUploader, rhiDiagnostics));
    assert(rhiGpuRuntime.activeTileCount() == 0u);
    assert(rhiGpuRuntime.reapCompleted(10u) == 2u);

    // Production streaming stages every visible tile before publishing one
    // complete table. Two staged tiles must consume only one snapshot
    // generation; per-tile publication previously exhausted the snapshot
    // budget and left later visible chunks absent.
    arp::renderer::TerrainGpuRhiUploader batchUploader;
    assert(batchUploader.create(*nullDevice, uploaderDesc).success);
    arp::renderer::TerrainGpuRuntime batchRuntime;
    auto adjacentPayload = tilePayload;
    adjacentPayload.coord = {1, 0};
    adjacentPayload.worldBounds = {1.0f, 2.0f, 0.0f, 1.0f};
    assert(batchRuntime.syncTileWithRhi(tilePayload, 11u, batchUploader, rhiDiagnostics, false));
    assert(
        batchRuntime.syncTileWithRhi(adjacentPayload, 11u, batchUploader, rhiDiagnostics, false));
    assert(!batchUploader.pageTableSnapshot().valid());
    assert(batchRuntime.activeTileCount() == 2u);
    assert(batchRuntime.publishPageTableWithRhi(11u, batchUploader, rhiDiagnostics));
    assert(batchUploader.pageTableSnapshot().valid());
    assert(batchUploader.pageTableSnapshot().generation == 1u);

    arp::renderer::TerrainVegetationRuntime vegetationRuntime;
    UploadTelemetry uploadTelemetry;
    const auto catalog = resources.find<arp::resource::VegetationCatalogResource>(kCatalogId);
    assert(catalog.ready());
    arp::resource::VegetationCatalogResourceLoadDesc wrongCatalogDesc;
    wrongCatalogDesc.resourceId = text("2a39d9f4-245d-4dac-8b75-cbd856544a5a");
    wrongCatalogDesc.status = text("Contract Complete");
    arp::resource::VegetationCatalogResource wrongCatalog(wrongCatalogDesc);
    wrongCatalog.data = arp::core::makeShared<arp::resource::VegetationCatalogResourceData>();
    arp::resource::VegetationCatalogAssetEntry wrongCatalogAsset;
    wrongCatalogAsset.id = text("wrong-catalog-plant");
    wrongCatalogAsset.templateId = 9u;
    wrongCatalog.data->assets.push_back(std::move(wrongCatalogAsset));
    const auto rejectedCatalog = vegetationRuntime.activate(
        *terrainResource.get(), wrongCatalog, {0, 0}, 7u, uploadVegetationPage, &uploadTelemetry);
    assert(!rejectedCatalog.success);
    assert(rejectedCatalog.diagnostics.find("declared ready") != arp::core::pmr::String::npos);
    const auto activated = vegetationRuntime.activate(
        *terrainResource.get(), *catalog.get(), {0, 0}, 7u, uploadVegetationPage, &uploadTelemetry);
    assert(activated.success && !activated.unchanged && uploadTelemetry.count == 1u);
    assert(vegetationRuntime.activePageCount() == 1u);
    assert(vegetationRuntime.page({0, 0}) != nullptr);
    arp::core::pmr::Vector<arp::renderer::TerrainVegetationGpuInstance> gpuVegetationInstances{
        &arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String gpuVegetationDiagnostics{&arp::core::defaultCpuMemoryResource()};
    const auto* activeVegetationPage = vegetationRuntime.page({0, 0});
    assert(activeVegetationPage != nullptr && !activeVegetationPage->prototypes.empty());
    assert(
        arp::renderer::buildTerrainVegetationGpuInstances(activeVegetationPage->prototypes.front(),
            gpuVegetationInstances,
            gpuVegetationDiagnostics));
    assert(!gpuVegetationInstances.empty()
        && gpuVegetationInstances.front().prototypeId
            == activeVegetationPage->prototypes.front().prototypeId);
    arp::core::pmr::Vector<arp::vegetation::InstanceDataGpu> cullVegetationInstances{
        &arp::core::defaultCpuMemoryResource()};
    assert(arp::renderer::lowerTerrainVegetationInstancesForCull(
        activeVegetationPage->prototypes.front(),
        cullVegetationInstances,
        gpuVegetationDiagnostics));
    assert(cullVegetationInstances.size() == 1u);
    assert(cullVegetationInstances.front().positionScale[0] == 11.0f);
    assert(cullVegetationInstances.front().positionScale[3] == 1.0f);
    assert(cullVegetationInstances.front().yawPhaseIdLod[2] == 0.0f);
    auto nonRepresentableVegetation = activeVegetationPage->prototypes.front();
    nonRepresentableVegetation.instances.front().scale.z = 2.0f;
    assert(!arp::renderer::lowerTerrainVegetationInstancesForCull(
        nonRepresentableVegetation, cullVegetationInstances, gpuVegetationDiagnostics));
    assert(gpuVegetationDiagnostics.find("cannot be represented") != arp::core::pmr::String::npos);
    const auto unchanged = vegetationRuntime.activate(
        *terrainResource.get(), *catalog.get(), {0, 0}, 7u, uploadVegetationPage, &uploadTelemetry);
    assert(unchanged.success && unchanged.unchanged && uploadTelemetry.count == 1u);
    assert(vegetationRuntime.deactivate({0, 0}, 7u));
    assert(vegetationRuntime.retiredPageCount() == 1u);
    assert(vegetationRuntime.reapCompleted(7u) == 0u);
    assert(vegetationRuntime.reapCompleted(8u) == 1u);

    arp::scene3d::TerrainComponent component;
    component.set_resource_id(text(kTerrainId));
    arp::scene::SceneResourceBindings runtimeScene;
    auto material = runtimeScene.addMaterial("terrain/pbr");
    arp::renderer::TerrainSceneBinding::Desc desc;
    desc.runtime.worldHalfExtent = 1.0f;
    desc.runtime.chunkSize = 1.0f;
    desc.runtime.samplesPerChunk = 2u;
    desc.runtime.activeRadius = 1u;
    desc.useAssetTileLayout = true;
    desc.resolveMaterial = resolveMaterial;
    desc.context = &material;

    const auto bound =
        arp::renderer::TerrainSceneBinding().bind(component, resources, runtimeScene, desc);
    assert(bound.success);
    assert(component.resource_id() == text(kTerrainId));
    assert(component.desc().terrain.valid());
    assert(component.desc().material == material);
    assert(component.desc().metadata.valid());
    assert(component.desc().localBounds.valid());
    const auto* runtime = runtimeScene.terrain({component.desc().terrain.id});
    assert(runtime != nullptr && (*runtime)->terrainSurface() != nullptr);
    assert((*runtime)->desc().chunkSize == 2.0f);
    assert((*runtime)->desc().samplesPerChunk == 2u);
    assert((*runtime)->update(11.0f, -3.0f, 0.0f, 1.0f, 0.016f));
    assert((*runtime)->visibleChunkCount() > 0u);
    for (const auto& [coord, chunk] : (*runtime)->streamer().activeChunks()) {
        (void)coord;
        for (const auto& vertex : chunk.mesh.vertices) {
            assert(vertex.position[0] >= 10.0f && vertex.position[0] <= 12.0f);
            assert(vertex.position[2] >= -4.0f && vertex.position[2] <= -2.0f);
        }
    }

    const auto previous = component.desc().terrain;
    const auto rebound =
        arp::renderer::TerrainSceneBinding().bind(component, resources, runtimeScene, desc);
    assert(rebound.success);
    assert(component.desc().terrain == previous);
    arp::renderer::TerrainSceneBinding::Desc incomplete;
    incomplete.runtime = desc.runtime;
    const auto rejected =
        arp::renderer::TerrainSceneBinding().bind(component, resources, runtimeScene, incomplete);
    assert(!rejected.success);
    assert(component.desc().terrain == previous);

    arp::terrain::TerrainStreamer invalidGrid;
    arp::terrain::TerrainStreamerDesc invalidGridDesc;
    invalidGridDesc.worldBounds = {0.0f, 2.5f, 0.0f, 2.0f};
    invalidGridDesc.chunkSize = 1.0f;
    invalidGridDesc.heightSampler = [](float, float) {
        return 0.0f;
    };
    assert(!invalidGrid.initialize(invalidGridDesc));
}

void preparesStandardSceneLifecycle()
{
    using namespace arp;
    const auto path = std::filesystem::temp_directory_path() / "arp_terrain_scene_preparation";
    assert(resource::writeTerrainAsset(makeAsset(), path).success);
    resource::ResourceManager resources;
    assert(resources.load<TestCatalog>(resource::ResourceLoadContext{}).success);
    assert(resources.declareResource(kMaterialId, "MaterialResource").success);
    assert(resource::loadTerrainAssetResource(resources, reference(), path / "terrain.asset.yaml")
            .success);
    scene::SceneResourceBindings runtime;
    auto material = runtime.addMaterial("terrain/standard");
    scene::Scene scene(text("terrain-standard"));
    auto& object = scene.createObject(text("Terrain"));
    object.set_local_transform(scene::Transform::fromTranslation({100.0f, 5.0f, 200.0f}));
    auto& component = object.addComponent<scene3d::TerrainComponent>();
    component.set_resource_id(text(kTerrainId));
    renderer::SceneTerrainPreparation preparation;
    renderer::SceneTerrainPreparation::Desc desc;
    desc.maxObjects = 8u;
    desc.maxTerrains = 1u;
    desc.binding.useAssetTileLayout = true;
    desc.binding.resolveMaterial = resolveMaterial;
    desc.binding.context = &material;

    struct GateProbe final {
        bool allow = false;
        std::size_t calls = 0u;
        std::size_t expectedTerrains = 1u;
        std::uint64_t allocations = 0u;
    } probe;

    const auto gate = [](void* context,
                          const renderer::SceneTerrainPreparation& candidate,
                          core::pmr::String& diagnostics) {
        auto& probe = *static_cast<GateProbe*>(context);
        ++probe.calls;
        assert(candidate.terrainCount() == probe.expectedTerrains);
        assert(bool(candidate.singleWorldSurface()) == (probe.expectedTerrains == 1u));
        if (!probe.allow)
            diagnostics = "explicit-test-gate-rejection";
        probe.allocations = core::defaultCpuAllocator().stats().allocationCount;
        return probe.allow;
    };
    const auto rejected =
        preparation.synchronizeWithGate(scene, resources, runtime, desc, gate, &probe);
    assert(!rejected.success && rejected.bound == 0u && probe.calls == 1u);
    assert(rejected.diagnostics == "explicit-test-gate-rejection");
    assert(!component.desc().terrain.valid() && preparation.terrainCount() == 0u);
    probe.allow = true;
    const auto first =
        preparation.synchronizeWithGate(scene, resources, runtime, desc, gate, &probe);
    assert(core::defaultCpuAllocator().stats().allocationCount == probe.allocations);
    assert(first.success && first.bound == 1u);
    const auto beforeForeignHandle = component.desc().terrain;
    const auto beforeForeignGateCalls = probe.calls;
    unsigned foreignRejected = 0u;
    std::thread foreign([&] {
        const auto rejects = [&](auto operation) {
            try {
                operation();
            } catch (const std::runtime_error& error) {
                assert(std::string_view(error.what()) == "SCENE-RESOURCE-BINDINGS-WRONG-THREAD");
                ++foreignRejected;
            }
        };
        rejects([&] {
            (void)preparation.synchronizeWithGate(scene, resources, runtime, desc, gate, &probe);
        });
        rejects([&] {
            preparation.clear(scene, runtime);
        });
        rejects([&] {
            (void)renderer::TerrainSceneBinding().bind(component, resources, runtime, desc.binding);
        });
        rejects([&] {
            renderer::TerrainSceneBinding().clear(component, runtime);
        });
    });
    foreign.join();
    assert(foreignRejected == 4u && probe.calls == beforeForeignGateCalls);
    assert(preparation.terrainCount() == 1u && component.desc().terrain == beforeForeignHandle);
    assert(component.desc().terrain.id == 1u); // Rejected candidate did not consume a handle.
    const auto surface = preparation.worldSurface(component.id());
    assert(surface && surface->bounds().minX == 110.0f);
    assert(surface->sample(111.0f, 197.0f).sample.height == 7.0f);
    assert(preparation.synchronize(scene, resources, runtime, desc).reused == 1u);
    const renderer::TerrainHandle handle{component.desc().terrain.id};
    const auto rendererGeneration = *runtime.terrain(handle);
    const auto authoredTransform = object.local_transform();
    object.set_local_transform(scene::Transform::fromTranslation({100, 9, 200}));
    probe.allow = false;
    assert(!preparation.synchronizeWithGate(scene, resources, runtime, desc, gate, &probe).success);
    assert(*runtime.terrain(handle) == rendererGeneration);
    assert(preparation.singleWorldSurface() == surface);
    object.set_local_transform(authoredTransform);
    component.set_enabled(false);
    probe.expectedTerrains = 0u;
    assert(!preparation.synchronizeWithGate(scene, resources, runtime, desc, gate, &probe).success);
    assert(*runtime.terrain(handle) == rendererGeneration && component.desc().terrain.valid());
    assert(preparation.terrainCount() == 1u);
    component.set_enabled(true);
    auto badTransform = object.local_transform();
    badTransform.scale.x = 2.0f;
    object.set_local_transform(badTransform);
    const auto failed = preparation.synchronize(scene, resources, runtime, desc);
    assert(!failed.success && failed.failed == 1u);
    assert(runtime.terrain(handle) && preparation.worldSurface(component.id()) == surface);
    component.set_enabled(false);
    probe.allow = true;
    const auto disabled =
        preparation.synchronizeWithGate(scene, resources, runtime, desc, gate, &probe);
    assert(core::defaultCpuAllocator().stats().allocationCount == probe.allocations);
    assert(disabled.success && disabled.released == 1u && !runtime.terrain(handle));
    assert(!component.desc().terrain.valid());
    assert(surface->sample(111.0f, 197.0f).sample.height == 7.0f);
    component.set_enabled(true);
    object.set_local_transform(scene::Transform::identity());
    assert(preparation.synchronize(scene, resources, runtime, desc).success);
    const renderer::TerrainHandle currentHandle{component.desc().terrain.id};
    const auto currentRuntime = *runtime.terrain(currentHandle);
    auto& extraObject = scene.createObject(text("second-candidate"));
    auto& extra = extraObject.addComponent<scene3d::TerrainComponent>();
    extra.set_resource_id(text("3f6fbcca-17d2-46a6-9817-2af357399302"));
    desc.maxTerrains = 2u;
    object.set_local_transform(scene::Transform::fromTranslation({0, 3, 0}));
    const auto callsBeforeFailure = probe.calls;
    const auto partiallyInvalid =
        preparation.synchronizeWithGate(scene, resources, runtime, desc, gate, &probe);
    assert(!partiallyInvalid.success && partiallyInvalid.failed == 1u
        && partiallyInvalid.bound == 0u && probe.calls == callsBeforeFailure);
    assert(*runtime.terrain(currentHandle) == currentRuntime && !extra.desc().terrain.valid());
    extra.set_resource_id(text(kTerrainId));
    probe.expectedTerrains = 2u;
    probe.allow = false;
    const auto rejectedPair =
        preparation.synchronizeWithGate(scene, resources, runtime, desc, gate, &probe);
    assert(!rejectedPair.success && rejectedPair.bound == 0u);
    assert(*runtime.terrain(currentHandle) == currentRuntime && !extra.desc().terrain.valid());
    probe.allow = true;
    const auto publishedPair =
        preparation.synchronizeWithGate(scene, resources, runtime, desc, gate, &probe);
    assert(core::defaultCpuAllocator().stats().allocationCount == probe.allocations);
    assert(publishedPair.success && publishedPair.bound == 2u && preparation.terrainCount() == 2u);
    assert(*runtime.terrain(currentHandle) != currentRuntime);
    assert(extra.desc().terrain.valid() && extra.desc().terrain.id != currentHandle.id);
    preparation.clear(scene, runtime);
    assert(!preparation.worldSurface(component.id()) && !component.desc().terrain.valid()
        && !extra.desc().terrain.valid());
}

} // namespace

int main()
{
    validatesDdgiBakedTerrainHierarchy();
    preservesRhiUploadFailures();
    bindsOnlyResolvedRuntimeState();
    preparesStandardSceneLifecycle();
    return 0;
}
