#include "renderer/pipeline/scene_pbr_texture_publication.h"

#include "core/io/filesystem_path.h"
#include "renderer/pipeline/scene_pbr_producer.h"
#include "renderer/renderer_common.h"
#include "resource/mesh_asset_resources.h"
#include "rhi/frontend/command/ordinary_sampled_color.h"

#include <algorithm>
#include <cstring>

namespace arp::renderer {

RendererResult ScenePbrWindowAssets::capture(const resource::ResourceManager& resources,
    const core::SharedPtr<const ScenePbrGeometry>& geometry,
    const Budget& b,
    core::SharedPtr<const ScenePbrWindowAssets>& output)
try {
    if (b.contractVersion != 2 || !b.prototypeOptIn)
        return {false, "SCENE-PBR-WINDOW-OPT-IN"};
    if (!geometry || geometry->sections().empty() || geometry->vertices().empty())
        return {false, "SCENE-PBR-WINDOW-PROFILE"};
    const auto bindingCount = geometry->skinning() ? 11u : 9u;
    if (!b.frameSlots || !b.maxTextureBytes || !b.maxStagingBytes || !b.quota
        || !b.quota->limitBytes() || geometry->sections().size() > b.maxSections
        || b.maxSections > UINT32_MAX / b.frameSlots / bindingCount)
        return {false, "SCENE-PBR-WINDOW-BUDGET"};
    const auto vertexBytes = geometry->vertices().size() * sizeof(ScenePbrVertex)
        + geometry->influences().size() * sizeof(ScenePbrInfluences);
    const auto paletteBytes = geometry->paletteBytes();
    const auto uniformBytes = geometry->sections().size() * sizeof(ScenePbrMaterialConstants)
        + std::uint64_t(b.frameSlots) * sizeof(ScenePbrFrameConstants);
    if (uniformBytes > b.maxBufferBytes || vertexBytes > b.maxBufferBytes - uniformBytes
        || paletteBytes > (b.maxBufferBytes - uniformBytes - vertexBytes) / b.frameSlots)
        return {false, "SCENE-PBR-WINDOW-BUFFER-BUDGET"};
    core::CpuMemoryQuotaScope scope(b.quota);
    const auto& shaderId = geometry->sections()[0].material->shaderPackageId;
    const auto handle = resources.find<resource::ShaderPackageResource>(shaderId);
    const auto* shader = handle.get();
    if (!shader || !handle.generation() || shader->reference().id != shaderId
        || shader->materialInterfaceContract != resource::kPbrMetallicRoughnessContract
        || shader->materialInterfaceVersion != resource::kPbrMetallicRoughnessContractVersion
        || !detail::hasSuffix(shader->slangPath, ".slang"))
        return {false, "SCENE-PBR-WINDOW-SHADER"};
    auto next = core::makeShared<ScenePbrWindowAssets>(Key{});
    next->budget_ = b;
    next->geometry_ = geometry;
    next->shaderIdentity_ = shader;
    next->shaderGeneration_ = handle.generation();
    next->slangPath_ = shader->slangPath;
    next->spirvPath_ = shader->spirvPath;
    next->mslPath_ = shader->mslPath;
    next->reflectionPath_ = shader->reflectionPath;
    auto remaining = b.maxTextureBytes;
    auto staging = b.maxStagingBytes;
    next->bindings_.reserve(geometry->sections().size());
    for (const auto& section : geometry->sections()) {
        const auto& material = *section.material;
        if (material.shaderPackageId != shaderId)
            return {false, "SCENE-PBR-MATERIAL-SHADER"};
        const auto meshHandle = resources.find<resource::ResourceBase>(material.sourceResourceId);
        const auto* mesh = dynamic_cast<const resource::MeshAssetResource*>(meshHandle.get());
        const auto* rig =
            dynamic_cast<const resource::AnimatedMeshSourceResource*>(meshHandle.get());
        if ((!mesh && !rig) || !meshHandle.generation()
            || meshHandle.get()->reference().id != material.sourceResourceId)
            return {false, "SCENE-PBR-DECODED-SOURCE-METADATA"};
        const auto ids = ScenePbrGeometry::textureIds(material);
        auto& indices = next->bindings_.emplace_back();
        for (std::size_t i = 0; i < ids.size(); ++i) {
            const auto id = ids[i];
            const bool srgb = i == 0 || i == 4;
            auto& textures = next->textures_;
            const auto prior =
                std::find_if(textures.begin(), textures.end(), [&](const auto& value) {
                    return value.id == id;
                });
            indices[i] = static_cast<std::size_t>(prior - textures.begin());
            if (prior != textures.end()) {
                if (prior->srgb != srgb || prior->sourceId != material.sourceResourceId)
                    return {false, "SCENE-PBR-TEXTURE-IDENTITY"};
                continue;
            }
            const auto texture = resources.find<resource::TextureResource>(id);
            const auto* source = texture.get();
            if (!source || !texture.generation() || source->reference().id != id
                || source->sourceResourceId != material.sourceResourceId
                || source->sourceGeneration != meshHandle.generation() || source->sourcePath.empty()
                || (mesh && source->sourcePath != core::FilePath::utf8(mesh->sourcePath()))
                || (rig && source->sourcePath != rig->sourcePath()) || source->srgb != srgb
                || source->decodedSrgb != srgb || source->alpha != source->decodedHasAlpha
                || !source->decodedWidth || !source->decodedHeight)
                return {false, "SCENE-PBR-DECODED-SOURCE-METADATA"};
            if (source->decodedRgba8.size() > remaining)
                return {false, "SCENE-PBR-WINDOW-TEXTURE-BUDGET"};
            if (!staging)
                return {false, "SCENE-PBR-WINDOW-STAGING-BUDGET"};
            auto& value = textures.emplace_back();
            value.id = id;
            value.sourceId = material.sourceResourceId;
            value.generation = texture.generation();
            value.sourceGeneration = meshHandle.generation();
            value.identity = source;
            value.sourceIdentity = meshHandle.get();
            value.width = source->decodedWidth;
            value.height = source->decodedHeight;
            value.srgb = srgb;
            value.rows = packRgba8TextureRows(source->decodedRgba8.data(),
                source->decodedRgba8.size(),
                value.width,
                value.height,
                staging);
            if (!value.rows.success())
                return {false, value.rows.diagnostics};
            remaining -= source->decodedRgba8.size();
            staging -= value.rows.pixels.size();
        }
    }
    output = std::move(next);
    return {true, {}};
} catch (const std::bad_alloc&) {
    return {false, "SCENE-PBR-WINDOW-CPU-BUDGET"};
}

const char* ScenePbrWindowAssets::validateCurrent(const resource::ResourceManager& resources) const
try {
    core::CpuMemoryQuotaScope scope(budget_.quota);
    const auto shader = resources.find<resource::ShaderPackageResource>(
        geometry_->sections()[0].material->shaderPackageId);
    if (shader.get() != shaderIdentity_ || shader.generation() != shaderGeneration_)
        return "SCENE-PBR-WINDOW-SHADER-STALE";
    for (const auto& value : textures_) {
        const auto texture = resources.find<resource::TextureResource>(value.id);
        const auto mesh = resources.find<resource::ResourceBase>(value.sourceId);
        if (texture.get() != value.identity || texture.generation() != value.generation
            || mesh.get() != value.sourceIdentity || mesh.generation() != value.sourceGeneration)
            return "SCENE-PBR-TEXTURE-GENERATION-OWNER";
    }
    return nullptr;
} catch (const std::bad_alloc&) {
    return "SCENE-PBR-WINDOW-CPU-BUDGET";
}

const char* ScenePbrTexturePublication::compare(
    const resource::TextureResource& texture) const noexcept
{
    using namespace rhi;
    const auto& input = *upload_->originalPacking()->originalSource()->originalInput();
    UploadTextureDesc fields;
    input.scalarFields().writeScalarFields(fields);
    const auto& target = view_->originalParentLease()->originalObject();
    const auto& desc = target->desc();
    const auto expectedFormat = srgb_ ? TextureFormat::Rgba8UnormSrgb : TextureFormat::Rgba8Unorm;
    const auto pixels = std::uint64_t(texture.decodedWidth) * texture.decodedHeight;
    if (texture.reference().id != id_
        || texture.reference().type != resource::TextureResource::resourceTypeName()
        || !texture.decodedWidth || !texture.decodedHeight || pixels > budget_.maxPixelBytes / 4u
        || texture.decodedRgba8.size() != pixels * 4u
        || texture.sourceGeneration != sourceGeneration_ || !sourceGeneration_
        || texture.sourceResourceId != sourceId_ || texture.sourcePath != sourcePath_
        || texture.usage != usage_ || texture.srgb != srgb_ || texture.decodedSrgb != srgb_
        || texture.alpha != alpha_ || texture.decodedHasAlpha != alpha_
        || fields.destinationTexture != target->id() || fields.extent != desc.extent
        || fields.extent.width != texture.decodedWidth
        || fields.extent.height != texture.decodedHeight || fields.extent.depth != 1u
        || fields.destinationOffset != Extent3D{0u, 0u, 0u} || fields.format != expectedFormat
        || desc.format != expectedFormat || fields.mipLevel || fields.arrayLayer
        || fields.subresources != defaultTextureSubresourceRange(desc)
        || fields.bytesPerRow != std::uint64_t(texture.decodedWidth) * 4u
        || fields.rowsPerImage != texture.decodedHeight || input.mipLayouts().size() != 1u
        || input.pixelBytes().size() != texture.decodedRgba8.size())
        return "SCENE-PBR-DECODED-UPLOAD-METADATA";
    const auto& mip = input.mipLayouts()[0];
    if (mip.mipLevel || mip.extent != fields.extent || mip.bytesPerRow != fields.bytesPerRow
        || mip.rowsPerImage != fields.rowsPerImage || mip.bufferOffsetBytes
        || std::memcmp(
            input.pixelBytes().data(), texture.decodedRgba8.data(), input.pixelBytes().size()))
        return "SCENE-PBR-DECODED-UPLOAD-BYTES";
    return nullptr;
}

const char* ScenePbrTexturePublication::create(const resource::ResourceManager& resources,
    std::string_view resourceId,
    const std::shared_ptr<const rhi::OriginalTextureUploadPublication>& upload,
    const std::shared_ptr<const rhi::OriginalCommandTextureViewSource>& view,
    const Budget& budget,
    std::shared_ptr<const ScenePbrTexturePublication>& output)
try {
    if (budget.contractVersion != 1u || !budget.prototypeOptIn)
        return "SCENE-PBR-TEXTURE-PUBLICATION-OPT-IN";
    if (!budget.maxReferenceBytes || !budget.maxPixelBytes || !budget.maxCpuBytes || !budget.quota
        || budget.quota->limitBytes() != budget.maxCpuBytes)
        return "SCENE-PBR-TEXTURE-PUBLICATION-QUOTA";
    if (!resource::isResourceUuid(resourceId) || resourceId.size() > budget.maxReferenceBytes)
        return "SCENE-PBR-TEXTURE-IDENTITY";
    if (const auto* id = rhi::OriginalTextureUploadPublication::validateOriginal(upload))
        return id;
    if (const auto* id = upload->validateView(view))
        return id;
    if (const auto* id = upload->validateReadVisibility(rhi::PipelineStage::FragmentShader))
        return id;
    rhi::OriginalOrdinarySampledColorRead::Snapshot completed;
    if (const auto* id = rhi::OriginalOrdinarySampledColorRead::capture(*view, completed))
        return id;
    core::CpuMemoryQuotaScope scope(budget.quota);
    if (resources.stateOf(resourceId) != resource::ResourceState::Ready)
        return "SCENE-PBR-TEXTURE-NOT-READY";
    const auto handle = resources.find<resource::TextureResource>(resourceId);
    if (!handle.ready() || !handle.generation())
        return "SCENE-PBR-TEXTURE-TYPE";
    const auto& texture = *handle.get();
    if (texture.reference().id != resourceId
        || texture.reference().type != resource::TextureResource::resourceTypeName()
        || !resource::isResourceUuid(texture.sourceResourceId) || texture.sourcePath.empty()
        || texture.sourcePath.size() > budget.maxReferenceBytes
        || texture.sourceResourceId.size() > budget.maxReferenceBytes || texture.usage.empty()
        || texture.usage.size() > budget.maxReferenceBytes)
        return "SCENE-PBR-DECODED-SOURCE-METADATA";
    auto next = core::makeShared<ScenePbrTexturePublication>(Key{});
    next->budget_ = budget;
    next->owner_ = std::this_thread::get_id();
    next->id_ = resourceId;
    next->sourceId_ = texture.sourceResourceId;
    next->sourcePath_ = texture.sourcePath;
    next->usage_ = texture.usage;
    next->identity_ = handle.get();
    next->generation_ = handle.generation();
    next->sourceGeneration_ = texture.sourceGeneration;
    next->srgb_ = texture.srgb;
    next->alpha_ = texture.alpha;
    next->upload_ = upload;
    next->view_ = view;
    if (const auto* id = next->compare(texture))
        return id;
    output = std::move(next);
    return nullptr;
} catch (const std::bad_alloc&) {
    return "SCENE-PBR-TEXTURE-PUBLICATION-BUDGET";
}

const char* ScenePbrTexturePublication::validate() const noexcept
{
    if (owner_ != std::this_thread::get_id())
        return "SCENE-PBR-TEXTURE-PUBLICATION-THREAD";
    if (!budget_.quota || budget_.quota->limitBytes() != budget_.maxCpuBytes || !identity_
        || !generation_)
        return "SCENE-PBR-TEXTURE-PUBLICATION-OWNER";
    if (const auto* id = rhi::OriginalTextureUploadPublication::validateOriginal(upload_))
        return id;
    return upload_->validateView(view_);
}

const char* ScenePbrTexturePublication::validateCurrent(
    const resource::ResourceManager& resources) const
try {
    if (const auto* id = validate())
        return id;
    core::CpuMemoryQuotaScope scope(budget_.quota);
    if (resources.stateOf(id_) != resource::ResourceState::Ready)
        return "SCENE-PBR-TEXTURE-NOT-READY";
    const auto handle = resources.find<resource::TextureResource>(id_);
    if (!handle.ready())
        return "SCENE-PBR-TEXTURE-TYPE";
    if (handle.generation() != generation_ || handle.get() != identity_)
        return "SCENE-PBR-TEXTURE-GENERATION-OWNER";
    return compare(*handle.get());
} catch (const std::bad_alloc&) {
    return "SCENE-PBR-TEXTURE-PUBLICATION-BUDGET";
}

} // namespace arp::renderer
