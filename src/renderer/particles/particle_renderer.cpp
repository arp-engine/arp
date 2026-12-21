#include "renderer/particles/particle_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

namespace arp::renderer {

void PreparedParticleFrame::declareSampledReads(
    render_graph::FrameGraph& graph, render_graph::PassBuilder& pass) const
{
    if (!storage_)
        return;
    // Preparation deduplicates bindings and pins the exact parents of the sampled views.
    for (const auto& binding : storage_->textures)
        pass.read(graph.importTextureRef(binding->image), rhi::ResourceState::ShaderRead);
    if (storage_->depthImage)
        pass.read(graph.importTextureRef(storage_->depthImage), rhi::ResourceState::ShaderRead);
}

RendererResult ParticleRenderer::prepareFrame(const particles::ParticleSceneDrawInput& input,
    const ParticleFramePreparationDesc& desc,
    PreparedParticleFrame& output,
    const core::SharedPtr<rhi::GpuTexture>& depthTexture,
    bool sortBackToFront)
try {
    if (std::this_thread::get_id() != ownerThread_)
        return {false, "PARTICLE-PREPARE-WRONG-THREAD"};
    if (!input.valid())
        return {false, "PARTICLE-PREPARE-INPUT"};
    if (!desc.valid())
        return {false, "PARTICLE-PREPARE-BUDGET"};
    if (!generation_ || !pipelineAlpha_)
        return {false, "PARTICLE-PREPARE-RENDERER"};
    if (input.blocks().size() > desc.maxProxies || input.particleCount() > desc.maxParticles
        || input.particleCount() > maxParticles_)
        return {false, "PARTICLE-PREPARE-CAPACITY"};

    core::CpuMemoryQuotaScope quota(desc.quota);
    using Storage = PreparedParticleFrame::Storage;
    using Draw = PreparedParticleFrame::Draw;

    struct PendingDraw {
        ParticleVisualFamily family;
        decltype(Draw::push) push;
        core::pmr::Vector<std::byte> vertices{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<std::uint32_t> indices{&core::defaultCpuMemoryResource()};
        core::SharedPtr<const particles::ParticleTextureImage> image;
        std::uint32_t count = 0;
    };

    core::pmr::Vector<PendingDraw> pending{&core::defaultCpuMemoryResource()};
    auto next = core::makeShared<Storage>();
    next->generation = generation_;
    next->revision = input.revision();
    std::size_t vertexBytes = 0, indexBytes = 0, textureBytes = 0, textureUploads = 0;
    bool needsDepth = false, hasSprites = false;
    const auto sprite = [](ParticleVisualFamily family) {
        return family != ParticleVisualFamily::Trail && family != ParticleVisualFamily::Beam
            && family != ParticleVisualFamily::MeshParticle;
    };
    const auto sameState = [](const ParticleInstance& a, const ParticleInstance& b) {
        return a.visualFamily == b.visualFamily && a.isTextured == b.isTextured
            && a.billboardMode == b.billboardMode && a.flipbookTilesX == b.flipbookTilesX
            && a.flipbookTilesY == b.flipbookTilesY && a.depthFadeEnabled == b.depthFadeEnabled
            && (!a.depthFadeEnabled || a.depthFadeDistance == b.depthFadeDistance);
    };
    const auto append =
        [&](ParticleVisualFamily family,
            const auto& push,
            const auto& vertices,
            const core::pmr::Vector<std::uint32_t>& indices,
            core::SharedPtr<const particles::ParticleTextureImage> image) -> RendererResult {
        using Vertex = typename std::decay_t<decltype(vertices)>::value_type;
        if (vertices.empty())
            return {true, {}};
        if (pending.size() == desc.maxDraws || vertices.size() > UINT32_MAX
            || indices.size() > UINT32_MAX)
            return {false, "PARTICLE-PREPARE-DRAW-CAPACITY"};
        if (!pipelineForFamily(family))
            return {false, "PARTICLE-PREPARE-PIPELINE"};
        const auto bytes = vertices.size() * sizeof(Vertex);
        const auto drawIndexBytes = indices.size() * sizeof(std::uint32_t);
        if (bytes > desc.maxVertexBytes - vertexBytes
            || drawIndexBytes > desc.maxIndexBytes - indexBytes)
            return {false, "PARTICLE-PREPARE-GEOMETRY-BUDGET"};
        PendingDraw draw;
        draw.family = family;
        draw.push = push;
        draw.vertices.resize(bytes);
        std::memcpy(draw.vertices.data(), vertices.data(), bytes);
        draw.indices = indices;
        draw.image = std::move(image);
        draw.count = static_cast<std::uint32_t>(indices.empty() ? vertices.size() : indices.size());
        pending.push_back(std::move(draw));
        vertexBytes += bytes;
        indexBytes += drawIndexBytes;
        return {true, {}};
    };
    const core::pmr::Vector<std::uint32_t> noIndices{&core::defaultCpuMemoryResource()};
    for (const auto& block : input.blocks()) {
        const auto& values = block.particles->values();
        core::SharedPtr<const particles::ParticleTextureImage> image;
        if (block.material->texture())
            image = std::dynamic_pointer_cast<const particles::ParticleTextureImage>(
                block.material->texture()->data);
        core::pmr::Vector<const ParticleInstance*> ordered{&core::defaultCpuMemoryResource()};
        ordered.reserve(values.size());
        for (const auto& value : values)
            if (sprite(value.visualFamily))
                ordered.push_back(&value);
        if (sortBackToFront)
            std::sort(ordered.begin(), ordered.end(), [&](const auto* a, const auto* b) {
                const auto da = particleSortDistanceSq(*a, input.scene());
                const auto db = particleSortDistanceSq(*b, input.scene());
                return da != db ? da > db : a < b;
            });
        for (std::size_t begin = 0; begin < ordered.size();) {
            auto end = begin + 1;
            while (end < ordered.size() && sameState(*ordered[begin], *ordered[end]))
                ++end;
            // Runs follow final transparency order. A later state change must
            // not move geometry across an intervening draw merely to batch it.
            const auto& first = *ordered[begin];
            ParticlePushConstants push{};
            std::copy_n(input.scene().viewProjection, 16, push.viewProjection);
            push.visualFamily = static_cast<std::uint32_t>(first.visualFamily);
            push.isTextured = first.isTextured;
            push.billboardMode = first.billboardMode;
            push.flipbookTilesX = first.flipbookTilesX;
            push.flipbookTilesY = first.flipbookTilesY;
            push.depthFadeEnabled = first.depthFadeEnabled;
            push.depthFadeDistance = first.depthFadeDistance;
            needsDepth |= first.depthFadeEnabled;
            hasSprites = true;
            core::pmr::Vector<ParticleVertex> vertices{&core::defaultCpuMemoryResource()};
            vertices.reserve((end - begin) * 6);
            for (auto i = begin; i < end; ++i)
                appendParticleBillboardVertices(vertices, *ordered[i]);
            const auto result = append(
                first.visualFamily, push, vertices, noIndices, first.isTextured ? image : nullptr);
            if (!result.success)
                return result;
            begin = end;
        }

        ordered.clear();
        for (const auto& value : values)
            if (!sprite(value.visualFamily))
                ordered.push_back(&value);
        std::sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) {
            if (a->visualFamily != b->visualFamily)
                return a->visualFamily < b->visualFamily;
            if (a->emitterIndex != b->emitterIndex)
                return a->emitterIndex < b->emitterIndex;
            return a < b;
        });
        for (std::size_t begin = 0; begin < ordered.size();) {
            auto end = begin + 1;
            const auto& first = *ordered[begin];
            while (end < ordered.size() && ordered[end]->visualFamily == first.visualFamily
                && ordered[end]->emitterIndex == first.emitterIndex)
                ++end;
            core::pmr::Vector<ParticleInstance> chain{&core::defaultCpuMemoryResource()};
            chain.reserve(end - begin);
            for (auto i = begin; i < end; ++i) {
                const auto& value = *ordered[i];
                if (value.depthFadeEnabled || value.isTextured != first.isTextured)
                    return {false, "PARTICLE-PREPARE-CHAIN-STATE"};
                chain.push_back(value);
            }
            if (first.visualFamily == ParticleVisualFamily::MeshParticle) {
                if (!desc.allowPrototypeMesh)
                    return {false, "PARTICLE-PREPARE-MESH-PROTOTYPE-OPT-IN"};
                if (!pipelineMeshParticle_)
                    return {false,
                        meshParticleUnavailableDiagnostics_.empty()
                            ? "PARTICLE-PREPARE-PIPELINE"
                            : meshParticleUnavailableDiagnostics_.c_str()};
                core::pmr::Vector<const ParticleInstance*> references{
                    &core::defaultCpuMemoryResource()};
                for (const auto& value : chain) {
                    if (value.isTextured || !value.meshMaterialId.empty()
                        || value.meshAssetId != first.meshAssetId
                        || value.meshMaterialId != first.meshMaterialId)
                        return {false, "PARTICLE-PREPARE-MESH-MATERIAL"};
                    references.push_back(&value);
                }
                const auto plan = buildMeshParticleDrawPlan(references, input.scene());
                if (!plan.success)
                    return {false, plan.diagnostics};
                core::pmr::Vector<MeshParticleVertex> vertices{&core::defaultCpuMemoryResource()};
                core::pmr::Vector<std::uint32_t> indices{&core::defaultCpuMemoryResource()};
                const auto built = buildMeshParticleGeometry(plan, vertices, indices);
                if (!built.success)
                    return built;
                MeshParticlePushConstants push;
                std::copy_n(input.scene().viewProjection, 16, push.viewProjection);
                const auto result = append(first.visualFamily, push, vertices, indices, nullptr);
                if (!result.success)
                    return result;
            } else if (chain.size() > 1) {
                if (first.visualFamily == ParticleVisualFamily::Beam && chain.size() != 2)
                    return {false, "PARTICLE-PREPARE-BEAM-ENDPOINTS"};
                auto plan = buildTrailBeamDrawPlan(chain, input.scene(), first.visualFamily);
                if (!plan.success)
                    return {false, plan.diagnostics};
                plan.pushConstants.isTextured = first.isTextured;
                const auto result = append(first.visualFamily,
                    plan.pushConstants,
                    plan.vertices,
                    noIndices,
                    first.isTextured ? image : nullptr);
                if (!result.success)
                    return result;
            }
            begin = end;
        }
    }
    if (needsDepth && !depthTexture)
        return {false, "PARTICLE-PREPARE-DEPTH-REQUIRED"};
    // Pin all hits before pruning. Published binding contents are immutable;
    // neither a new candidate nor a rejected preparation can rewrite them.
    using Texture = PreparedParticleFrame::Texture;
    core::pmr::Vector<core::SharedPtr<Texture>> newTextures{&core::defaultCpuMemoryResource()};
    for (const auto& draw : pending) {
        if (draw.family == ParticleVisualFamily::MeshParticle)
            continue;
        const auto found =
            std::find_if(next->textures.begin(), next->textures.end(), [&](const auto& value) {
                return core::SharedOwnerProjection::sameOwner(value->source, draw.image);
            });
        if (found != next->textures.end())
            continue;
        const auto cached =
            std::find_if(textureCache_.begin(), textureCache_.end(), [&](const auto& value) {
                return core::SharedOwnerProjection::sameOwner(value->source, draw.image);
            });
        if (cached != textureCache_.end()) {
            next->textures.push_back(*cached);
            continue;
        }
        if (draw.image) {
            if (textureUploads == desc.maxTextureUploads
                || draw.image->bytes().size() > desc.maxTextureBytes - textureBytes)
                return {false, "PARTICLE-PREPARE-TEXTURE-BUDGET"};
            textureBytes += draw.image->bytes().size();
            ++textureUploads;
        }
        auto texture = core::makeShared<Texture>();
        texture->source = draw.image;
        next->textures.push_back(texture);
        newTextures.push_back(std::move(texture));
    }
    if (newTextures.size() > desc.maxResidentTextureBindings
        || textureBytes > desc.maxResidentTextureBytes)
        return {false, "PARTICLE-PREPARE-TEXTURE-RESIDENCY"};
    const auto fits = [&] {
        return textureCache_.size() <= desc.maxResidentTextureBindings - newTextures.size()
            && textureCacheBytes_ <= desc.maxResidentTextureBytes - textureBytes;
    };
    while (!fits()) {
        const auto unused =
            std::find_if(textureCache_.begin(), textureCache_.end(), [](const auto& value) {
                return value.use_count() == 1;
            });
        if (unused == textureCache_.end())
            return {false, "PARTICLE-PREPARE-TEXTURE-RESIDENCY"};
        if ((*unused)->source)
            textureCacheBytes_ -= (*unused)->source->bytes().size();
        textureCache_.erase(unused);
    }
    // Reserve publication storage before GPU work; successful publication cannot
    // allocate or fail halfway through adding immutable cache entries.
    textureCache_.reserve(textureCache_.size() + newTextures.size());
    if (hasSprites) {
        auto arena = device_.createDescriptorArena({"PreparedParticleArena", 1, 2});
        if (!arena)
            return {false, arena.status().diagnosticId()};
        next->arena = std::move(arena).takeValue();
    }
    const auto layout = detail::particlePipelineLayoutDesc();
    for (const auto& owner : newTextures) {
        auto& texture = *owner;
        auto arena = device_.createDescriptorArena({"PreparedParticleTextureArena", 1, 2});
        if (!arena)
            return {false, arena.status().diagnosticId()};
        texture.arena = std::move(arena).takeValue();
        if (texture.source) {
            const auto& metadata = texture.source->desc();
            auto created = device_.createTexture({"PreparedParticleImage",
                {metadata.width, metadata.height, 1},
                metadata.format,
                rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined});
            if (!created)
                return {false, created.status().diagnosticId()};
            texture.image = core::shareUnique(std::move(created).takeValue());
            const auto uploaded = uploadTextureRgba8Graph(device_,
                texture.image,
                texture.source->bytes(),
                metadata.width,
                metadata.height,
                metadata.bytesPerRow,
                metadata.rowsPerImage);
            if (!uploaded.success)
                return uploaded;
        } else {
            texture.image = fallbackTexture_;
        }
        auto view = device_.createTextureView(*texture.image,
            {"PreparedParticleView",
                texture.image->desc().format,
                rhi::TextureUsage::Sampled,
                rhi::TextureViewDimension::Texture2D});
        if (!view)
            return {false, view.status().diagnosticId()};
        texture.view = std::move(view).takeValue();
        auto set = texture.arena->allocateDescriptorSet(
            {"ParticleTextureSet", layout.descriptorLayouts[0]});
        if (!set)
            return {false, set.status().diagnosticId()};
        texture.descriptors = std::move(set).takeValue();
        for (const auto& write : {rhi::DescriptorBindingWrite{0,
                                      rhi::DescriptorType::SampledTexture,
                                      texture.view->id(),
                                      rhi::DescriptorResourceKind::TextureView},
                 rhi::DescriptorBindingWrite{1,
                     rhi::DescriptorType::Sampler,
                     sampler_->id(),
                     rhi::DescriptorResourceKind::Sampler}}) {
            const auto written = texture.descriptors->write(write);
            if (!written.success)
                return {false, written.diagnostics};
        }
    }
    if (hasSprites) {
        auto set =
            next->arena->allocateDescriptorSet({"ParticleDepthSet", layout.descriptorLayouts[1]});
        if (!set)
            return {false, set.status().diagnosticId()};
        next->depthSet = std::move(set).takeValue();
        next->depthImage = needsDepth ? depthTexture : depthFallbackTexture_;
        auto view = device_.createTextureView(*next->depthImage,
            {"PreparedParticleDepth",
                next->depthImage->desc().format,
                rhi::TextureUsage::Sampled,
                rhi::TextureViewDimension::Texture2D,
                0,
                1,
                0,
                1,
                rhi::TextureAspect::Depth});
        if (!view)
            return {false, view.status().diagnosticId()};
        next->depthView = std::move(view).takeValue();
        for (const auto& write : {rhi::DescriptorBindingWrite{0,
                                      rhi::DescriptorType::SampledTexture,
                                      next->depthView->id(),
                                      rhi::DescriptorResourceKind::TextureView},
                 rhi::DescriptorBindingWrite{1,
                     rhi::DescriptorType::Sampler,
                     depthSampler_->id(),
                     rhi::DescriptorResourceKind::Sampler}}) {
            const auto written = next->depthSet->write(write);
            if (!written.success)
                return {false, written.diagnostics};
        }
    }
    next->draws.reserve(pending.size());
    for (auto& draw : pending) {
        Draw prepared;
        prepared.family = draw.family;
        prepared.push = draw.push;
        prepared.count = draw.count;
        if (draw.family != ParticleVisualFamily::MeshParticle) {
            const auto texture =
                std::find_if(next->textures.begin(), next->textures.end(), [&](const auto& value) {
                    return core::SharedOwnerProjection::sameOwner(value->source, draw.image);
                });
            prepared.texture = static_cast<std::size_t>(texture - next->textures.begin());
        }
        auto buffer = device_.createBuffer({"PreparedParticleVertices",
            draw.vertices.size(),
            rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu,
            rhi::ResourceState::ShaderRead});
        if (!buffer)
            return {false, buffer.status().diagnosticId()};
        prepared.vertices = std::move(buffer).takeValue();
        const auto written =
            device_.writeBuffer(*prepared.vertices, draw.vertices.data(), draw.vertices.size());
        if (!written.ok())
            return {false, written.diagnosticId()};
        prepared.vertices->sealWrites();
        if (!draw.indices.empty()) {
            auto index = device_.createBuffer({"PreparedParticleIndices",
                draw.indices.size() * sizeof(std::uint32_t),
                rhi::ResourceUsage::IndexBuffer | rhi::ResourceUsage::CopyDst,
                rhi::MemoryUsage::CpuToGpu,
                rhi::ResourceState::ShaderRead});
            if (!index)
                return {false, index.status().diagnosticId()};
            prepared.indices = std::move(index).takeValue();
            const auto written = device_.writeIndexBuffer(*prepared.indices,
                draw.indices.data(),
                draw.indices.size() * sizeof(std::uint32_t),
                rhi::IndexFormat::Uint32,
                draw.indices.size());
            if (!written.ok())
                return {false, written.diagnosticId()};
            prepared.indices->sealWrites();
        }
        next->draws.push_back(std::move(prepared));
    }
    for (const auto& texture : newTextures)
        textureCache_.push_back(texture);
    textureCacheBytes_ += textureBytes;
    output.storage_ = std::move(next);
    return {true, {}};
} catch (const std::bad_alloc&) {
    return {false, "PARTICLE-PREPARE-CPU-BUDGET"};
}

RendererResult ParticleRenderer::recordPass(render_graph::RenderContext& context,
    const RenderFrameContext& frame,
    const PreparedParticleFrame& prepared)
{
    if (std::this_thread::get_id() != ownerThread_)
        return {false, "PARTICLE-PREPARE-WRONG-THREAD"};
    if (!prepared.storage_ || prepared.storage_->generation != generation_ || !generation_)
        return {false, "PARTICLE-PREPARED-GENERATION"};
    const auto valid = detail::validateFrameTarget(frame);
    if (!valid.success)
        return valid;
    if (frame.colorTarget.format != colorFormat_
        || frame.colorTarget.format != frame.colorTexture->desc().format
        || frame.colorTarget.extent.width != frame.colorTexture->desc().extent.width
        || frame.colorTarget.extent.height != frame.colorTexture->desc().extent.height)
        return {false, "PARTICLE-PREPARED-TARGET"};
    // Preparation admits each pipeline; the generation check above invalidates
    // every frame when create/reset can replace those pipelines. RHI binding
    // still checks live device availability and actual payloads.
    const auto& storage = *prepared.storage_;
    for (const auto& draw : storage.draws) {
        rhi::RenderPassDesc desc;
        desc.label = "PreparedParticles";
        desc.colorTargetName = frame.colorTexture->desc().label;
        desc.colorAttachments.push_back({"PreparedParticleColor",
            frame.colorTexture->id(),
            frame.colorTexture->desc().format,
            rhi::LoadOp::Load,
            rhi::StoreOp::Store});
        auto pass = context.commands().beginRenderPass(desc);
        if (!pass)
            return {false, pass.status().diagnosticId()};
        const auto checked = [](const auto& result) -> RendererResult {
            return {result.ok(),
                core::pmr::String(
                    result.status().diagnosticIdView(), &core::defaultCpuMemoryResource())};
        };
        auto result = checked(bindRasterPipeline(
            *pass.value(), *pipelineForFamily(draw.family), frame.colorTarget.extent));
        if (!result.success)
            return result;
        result = checked(pass.value()->bindVertexBuffer(0, *draw.vertices, 0));
        if (!result.success)
            return result;
        if (draw.texture != SIZE_MAX) {
            result = checked(pass.value()->bindDescriptorSet(
                kParticleTextureSetIndex, *storage.textures[draw.texture]->descriptors));
            if (!result.success)
                return result;
        }
        if (std::holds_alternative<ParticlePushConstants>(draw.push)) {
            result =
                checked(pass.value()->bindDescriptorSet(kParticleDepthSetIndex, *storage.depthSet));
            if (!result.success)
                return result;
        }
        result = std::visit(
            [&](const auto& push) {
                return checked(pass.value()->pushConstants(
                    rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, sizeof(push), &push));
            },
            draw.push);
        if (!result.success)
            return result;
        if (draw.indices) {
            result =
                checked(pass.value()->bindIndexBuffer(*draw.indices, rhi::IndexFormat::Uint32, 0));
            if (!result.success)
                return result;
            result = checked(pass.value()->drawIndexed(draw.count, 1, 0, 0, 0));
        } else {
            result = checked(pass.value()->draw(draw.count, 1, 0, 0));
        }
        if (!result.success)
            return result;
        result = checked(pass.value()->end());
        if (!result.success)
            return result;
    }
    return {true, {}};
}

void ParticleRenderer::reset()
{
    generation_.reset();
    decltype(textureCache_) emptyTextureCache{&core::defaultCpuMemoryResource()};
    textureCache_.swap(emptyTextureCache);
    textureCacheBytes_ = 0;
    maxParticles_ = 0;
    colorFormat_ = rhi::TextureFormat::Unknown;
    pipelineAlpha_.reset();
    pipelineAdditive_.reset();
    pipelineTrailBeam_.reset();
    pipelineMeshParticle_.reset();
    pipelineLayout_.reset();
    pipelineLayoutTrailBeam_.reset();
    pipelineLayoutMeshParticle_.reset();
    sampler_.reset();
    depthSampler_.reset();
    fallbackTexture_.reset();
    depthFallbackTexture_.reset();
    shaderPackage_ = {};
    shaderPackageTrailBeam_ = {};
    shaderPackageMeshParticle_ = {};
    fallbackMeshParticleAsset_ = {};
    meshParticleUnavailableDiagnostics_.clear();
}

rhi::RenderPipeline* ParticleRenderer::pipelineForFamily(ParticleVisualFamily family) const
{
    switch (family) {
    case ParticleVisualFamily::SpriteAdditive:
    case ParticleVisualFamily::LightningThin:
        return pipelineAdditive_.get();
    case ParticleVisualFamily::Trail:
    case ParticleVisualFamily::Beam:
        return pipelineTrailBeam_.get();
    case ParticleVisualFamily::MeshParticle:
        return pipelineMeshParticle_.get();
    case ParticleVisualFamily::SpriteAlpha:
    case ParticleVisualFamily::FallbackLegacy:
    case ParticleVisualFamily::Unknown:
    default:
        return pipelineAlpha_.get();
    }
}

RendererResult ParticleRenderer::buildMeshParticleGeometry(const MeshParticleDrawPlan& plan,
    core::pmr::Vector<MeshParticleVertex>& outVertices,
    core::pmr::Vector<std::uint32_t>& outIndices) const
{
    if (plan.meshAssetId != "debris_rock") {
        return RendererResult{
            false,
            "mesh particle renderer prototype only supports meshAssetId 'debris_rock'; other mesh assets require explicit renderer-owned mesh resource binding",
        };
    }
    const auto* meshAsset = &fallbackMeshParticleAsset_;
    if (!meshAsset->validForIndexedDraw()) {
        return RendererResult{
            false, "mesh particle prototype fallback mesh is not valid for indexed draw"};
    }

    const auto perParticleVertexCount = meshAsset->vertices.size();
    const auto perParticleIndexCount = meshAsset->indices.size();
    outVertices.clear();
    outIndices.clear();
    outVertices.reserve(plan.instances.size() * perParticleVertexCount);
    outIndices.reserve(plan.instances.size() * perParticleIndexCount);

    for (std::size_t instanceIndex = 0; instanceIndex < plan.instances.size(); ++instanceIndex) {
        const auto& inst = plan.instances[instanceIndex];
        const auto vertexBase = static_cast<std::uint32_t>(outVertices.size());
        const auto cosR = std::cos(inst.rotation);
        const auto sinR = std::sin(inst.rotation);

        for (const auto& srcVertex : meshAsset->vertices) {
            MeshParticleVertex dstVertex;
            const auto localX = srcVertex.position[0] * inst.scale;
            const auto localY = srcVertex.position[1] * inst.scale;
            const auto localZ = srcVertex.position[2] * inst.scale;
            dstVertex.worldPosition[0] = inst.position[0] + localX * cosR - localY * sinR;
            dstVertex.worldPosition[1] = inst.position[1] + localX * sinR + localY * cosR;
            dstVertex.worldPosition[2] = inst.position[2] + localZ;
            dstVertex.color[0] = inst.color[0];
            dstVertex.color[1] = inst.color[1];
            dstVertex.color[2] = inst.color[2];
            dstVertex.color[3] = inst.color[3];
            dstVertex.uv[0] = srcVertex.uv[0];
            dstVertex.uv[1] = srcVertex.uv[1];
            outVertices.push_back(dstVertex);
        }
        for (const auto index : meshAsset->indices) {
            outIndices.push_back(vertexBase + index);
        }
    }

    return RendererResult{true, ""};
}

} // namespace arp::renderer
