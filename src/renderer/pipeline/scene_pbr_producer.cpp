#include "renderer/pipeline/scene_pbr_producer.h"

#include "renderer/pipeline/detail/scene_raster_contract.h"
#include "renderer/pipeline/detail/surface_mesh_transform.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/frontend/transfer/transfer_upload_recording_validation.h"
#include "rhi/semantics/ordinary_sampled_color.h"

namespace arp::renderer {
namespace {
using namespace rhi;
using Buffer = OriginalCommandBufferLease;
using MeshContract = detail::SceneMeshContract;
using RasterContract = detail::SceneRasterContract;

std::array<std::string_view, 5u> textureIds(const resource::MaterialResource& m) noexcept
{
    return {m.baseColorTextureId,
        m.normalTextureId,
        m.metallicRoughnessTextureId,
        m.occlusionTextureId,
        m.emissiveTextureId};
}

constexpr std::array<DescriptorType, 9u> descriptorTypes{DescriptorType::UniformBuffer,
    DescriptorType::ReadOnlyStorageBuffer,
    DescriptorType::UniformBuffer,
    DescriptorType::SampledTexture,
    DescriptorType::SampledTexture,
    DescriptorType::SampledTexture,
    DescriptorType::SampledTexture,
    DescriptorType::SampledTexture,
    DescriptorType::Sampler};

DescriptorType descriptorType(std::size_t binding) noexcept
{
    return binding < descriptorTypes.size() ? descriptorTypes[binding]
                                            : DescriptorType::ReadOnlyStorageBuffer;
}

ShaderStage descriptorStages(std::size_t binding) noexcept
{
    return binding == 0u                 ? ShaderStage::Vertex | ShaderStage::Fragment
        : binding == 1u || binding >= 9u ? ShaderStage::Vertex
                                         : ShaderStage::Fragment;
}

PipelineStage accessStages(std::size_t binding) noexcept
{
    return binding == 0u ? PipelineStage::VertexShader | PipelineStage::FragmentShader
        : binding == 1u || binding >= 9u ? PipelineStage::VertexShader
                                         : PipelineStage::FragmentShader;
}

const char* validateSkinItem(const RenderProxy& item) noexcept
{
    const auto* skin = std::get_if<SkinnedMeshProxy>(&item.payload);
    if (!skin)
        return MeshContract::validateItem(item);
    if (!item.properties.id.valid() || !skin->mesh.valid(RenderResourceKind::Mesh)
        || !skin->material.valid(RenderResourceKind::Material)
        || !skin->pose.valid(RenderResourceKind::Pose))
        return "SCENE-PBR-SKIN-IDENTITY";
    if (!validSkinResources(skin->mesh, skin->pose)
        || !dynamic_cast<const SurfaceMaterialSetResource*>(skin->material.data.get()))
        return "SCENE-PBR-SKIN-RESOURCE";
    return nullptr;
}

// Admission follows the shader's float arithmetic too. The general surface
// validator uses double intermediates and alone cannot establish GPU range.
bool gpuSkinVertex(const core::Mat4& matrix, const ScenePbrVertex& vertex) noexcept
{
    const auto& m = matrix.m;
    const core::Vec3 rows[]{{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}};
    const core::Vec3 cofactors[]{core::cross(rows[1], rows[2]),
        core::cross(rows[2], rows[0]),
        core::cross(rows[0], rows[1])};
    const float determinant = core::dot(rows[0], cofactors[0]);
    if (!std::isfinite(determinant) || determinant == 0)
        return false;
    const core::Vec3 sourceNormal{vertex.normal.x, vertex.normal.y, vertex.normal.z};
    core::Vec3 normal{core::dot(cofactors[0], sourceNormal) / determinant,
        core::dot(cofactors[1], sourceNormal) / determinant,
        core::dot(cofactors[2], sourceNormal) / determinant};
    const auto unit = [](core::Vec3& value) {
        const float lengthSquared = core::dot(value, value);
        if (!std::isfinite(lengthSquared) || lengthSquared <= 0)
            return false;
        value = core::scale(value, 1.f / std::sqrt(lengthSquared));
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    };
    if (!unit(normal))
        return false;
    const core::Vec3 sourceTangent{vertex.tangent.x, vertex.tangent.y, vertex.tangent.z};
    core::Vec3 tangent{core::dot(rows[0], sourceTangent),
        core::dot(rows[1], sourceTangent),
        core::dot(rows[2], sourceTangent)};
    tangent = tangent - core::scale(normal, core::dot(tangent, normal));
    if (!unit(tangent))
        return false;
    const core::Vec3 point{vertex.position.x, vertex.position.y, vertex.position.z};
    return std::isfinite(core::dot(rows[0], point) + m[3])
        && std::isfinite(core::dot(rows[1], point) + m[7])
        && std::isfinite(core::dot(rows[2], point) + m[11]);
}

bool sameLease(const RenderResourceLease& a, const RenderResourceLease& b) noexcept
{
    return a.id.slot == b.id.slot && a.id.generation == b.id.generation
        && a.id.version == b.id.version && core::SharedOwnerProjection::sameOwner(a.data, b.data);
}
} // namespace

const char* ScenePbrGeometry::material(const resource::MaterialResource& m,
    const resource::ShaderPackageResource& shader,
    std::string_view shaderId,
    ScenePbrMaterialConstants& output)
{
    if (!resource::validateMaterialContract(m, shader).valid())
        return "SCENE-PBR-MATERIAL-CONTRACT";
    if (!resource::isResourceUuid(shaderId) || std::string_view(m.shaderPackageId) != shaderId)
        return "SCENE-PBR-MATERIAL-SHADER";
    if (m.alphaMode != "OPAQUE" && m.alphaMode != "MASK")
        return "SCENE-PBR-ALPHA-PROFILE";
    if (m.textureBindingCount != 5)
        return "SCENE-PBR-TEXTURE-COUNT";
    for (auto id : textureIds(m))
        if (!resource::isResourceUuid(id))
            return "SCENE-PBR-TEXTURE-IDENTITY";
    for (auto e : {m.emissiveR, m.emissiveG, m.emissiveB})
        if (e > SceneOpaqueProducer::maxLinearColor)
            return "SCENE-PBR-EMISSIVE-RANGE";
    output = {{m.baseColorR, m.baseColorG, m.baseColorB, m.baseColorA},
        {m.emissiveR, m.emissiveG, m.emissiveB, 0.f},
        {m.metallicFactor, m.roughnessFactor, m.alphaCutoff, m.alphaMode == "MASK" ? 1.f : 0.f},
        {m.doubleSided ? 1.f : 0.f, 0.f, 0.f, 0.f}};
    return nullptr;
}

const char* ScenePbrGeometry::create(const RenderDrawPacket& packet,
    const resource::ShaderPackageResource& shader,
    std::string_view shaderId,
    const ScenePbrGeometryBudget& b,
    std::shared_ptr<const ScenePbrGeometry>& output)
try {
    if (b.contractVersion != 1u || !b.prototypeOptIn)
        return "SCENE-PBR-GEOMETRY-OPT-IN";
    if (!b.maxItems || !b.maxExpandedVertices || !b.maxSections || !b.maxCpuBytes || !b.quota
        || b.quota->limitBytes() != b.maxCpuBytes || (b.skinning && !b.maxPaletteMatrices))
        return "SCENE-PBR-GEOMETRY-BUDGET";
    if (packet.proxies.empty() || packet.proxies.size() > b.maxItems)
        return "SCENE-PBR-BINDING-COVERAGE";
    core::CpuMemoryQuotaScope scope(b.quota);
    auto next = core::makeShared<ScenePbrGeometry>();
    next->quota_ = b.quota;
    next->skinning_ = b.skinning;
    next->snapshots_.reserve(packet.proxies.size());
    for (std::size_t itemIndex = 0; itemIndex < packet.proxies.size(); ++itemIndex) {
        const auto& item = packet.proxies[itemIndex];
        if (const auto* id = b.skinning ? validateSkinItem(item) : MeshContract::validateItem(item))
            return id;
        const auto* skin = std::get_if<SkinnedMeshProxy>(&item.payload);
        auto surface = MeshContract::surface(item);
        if (skin)
            surface = {&skin->mesh, &skin->material, {1, 1, 1, 1}};
        const auto* skinnedResource =
            skin ? static_cast<const SkinMeshResource*>(skin->mesh.data.get()) : nullptr;
        const auto& meshResource = skinnedResource
            ? skinnedResource->surface()
            : static_cast<const SurfaceMeshResource&>(*surface.mesh->data);
        const auto& materialResource =
            static_cast<const SurfaceMaterialSetResource&>(*surface.material->data);
        const auto& profile = meshResource.profile();
        const auto& mesh = meshResource.mesh();
        const auto materials = materialResource.materials();
        if (materials.size() != profile.materialCount)
            return "SCENE-PBR-BINDING-MISSING";
        if (profile.worldSpaceStatic)
            return "SCENE-PBR-LOCAL-MESH-PROFILE";
        if (const auto* id = BasicForwardContract::meshData(mesh, profile))
            return id;
        if (b.skinning) {
            const auto count = skin ? skinnedResource->jointCount() : 1;
            if (count > b.maxPaletteMatrices - next->paletteSize_)
                return "SCENE-PBR-SKIN-PALETTE-BUDGET";
            next->paletteOffsets_.push_back(next->paletteSize_);
            next->paletteSize_ += count;
        }
        if (mesh.indices.size() > b.maxExpandedVertices - next->vertices_.size()
            || mesh.submeshes.size() > b.maxSections - next->sections_.size())
            return "SCENE-PBR-GEOMETRY-BUDGET";
        for (const auto& prior : next->snapshots_)
            if (prior.properties.id == item.properties.id)
                return "SCENE-PBR-OBJECT-DUPLICATE";
        for (const auto& m : materials) {
            ScenePbrMaterialConstants constants;
            if (!m)
                return "SCENE-PBR-MATERIAL-MISSING";
            if (const auto* id = material(*m, shader, shaderId, constants))
                return id;
        }
        detail::SurfaceMeshTransform transform;
        if (const auto* id = transform.prepare(
                b.skinning ? core::Mat4::identity() : item.properties.worldTransform))
            return id;
        for (const auto& section : mesh.submeshes) {
            Section draw{static_cast<std::uint32_t>(next->vertices_.size()),
                section.indexCount,
                itemIndex,
                section.materialSlot,
                {},
                materials[section.materialSlot]};
            if (const auto* id = material(*draw.material, shader, shaderId, draw.constants))
                return id;
            for (std::size_t i = section.firstIndex;
                i < std::size_t(section.firstIndex) + section.indexCount;
                ++i) {
                const auto& v = mesh.vertices[mesh.indices[i]];
                for (float f : v.tangent)
                    if (!std::isfinite(f))
                        return "SCENE-PBR-TANGENT-NONFINITE";
                if (v.tangent[3] != 1.f && v.tangent[3] != -1.f)
                    return "SCENE-PBR-TANGENT-SIGN";
                const auto p = transform.position(v.position);
                core::Vec3 n, tangent;
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)
                    || !transform.normal(v.normal, n))
                    return "SCENE-PBR-TRANSFORM-RANGE";
                if (!transform.tangent(v.tangent, n, tangent))
                    return "SCENE-PBR-TANGENT-SINGULAR";
                next->vertices_.push_back({{p.x, p.y, p.z, 1.f},
                    {n.x, n.y, n.z, 0.f},
                    {tangent.x, tangent.y, tangent.z, v.tangent[3] * transform.handedness()},
                    {v.uv[0], v.uv[1], 0.f, 0.f},
                    surface.tint});
                if (b.skinning) {
                    ScenePbrInfluences influence;
                    const auto offset = next->paletteOffsets_.back();
                    if (skin) {
                        const auto& source = skinnedResource->influences()[mesh.indices[i]];
                        for (unsigned lane = 0; lane < 4; ++lane) {
                            influence.joints[lane] =
                                std::uint32_t(offset) + std::uint32_t(source.joints[lane]);
                            influence.weights[lane] = source.weights[lane];
                        }
                    } else {
                        influence.joints.fill(std::uint32_t(offset));
                        influence.weights[0] = 1;
                    }
                    next->influences_.push_back(influence);
                }
            }
            next->sections_.push_back(std::move(draw));
        }
        next->snapshots_.push_back(item);
        if (skin)
            std::get<SkinnedMeshProxy>(next->snapshots_.back().payload).pose = {};
    }
    output = std::move(next);
    return nullptr;
} catch (const std::bad_alloc&) {
    return "SCENE-PBR-GEOMETRY-CPU-BUDGET";
}

const char* ScenePbrGeometry::validateCurrent(const RenderDrawPacket& packet) const noexcept
{
    if (packet.proxies.size() != snapshots_.size())
        return "SCENE-PBR-SNAPSHOT-CHANGED";
    for (std::size_t i = 0; i < snapshots_.size(); ++i) {
        if (skinning_) {
            const auto& a = packet.proxies[i];
            const auto& b = snapshots_[i];
            if (a.payload.index() != b.payload.index() || a.properties.id != b.properties.id)
                return "SCENE-PBR-SNAPSHOT-CHANGED";
            if (const auto* issue = validateSkinItem(a))
                return issue;
            if (const auto* skin = std::get_if<SkinnedMeshProxy>(&a.payload)) {
                const auto& previous = std::get<SkinnedMeshProxy>(b.payload);
                if (!sameLease(skin->mesh, previous.mesh)
                    || !sameLease(skin->material, previous.material))
                    return "SCENE-PBR-SNAPSHOT-OWNER";
            } else if (!MeshContract::sameResources(a, b))
                return "SCENE-PBR-SNAPSHOT-OWNER";
            const auto x = MeshContract::surface(a), y = MeshContract::surface(b);
            if (x.mesh
                && (x.tint.x != y.tint.x || x.tint.y != y.tint.y || x.tint.z != y.tint.z
                    || x.tint.w != y.tint.w))
                return "SCENE-PBR-SNAPSHOT-CHANGED";
            continue;
        }
        if (!MeshContract::sameItem(packet.proxies[i], snapshots_[i]))
            return "SCENE-PBR-SNAPSHOT-CHANGED";
        if (!MeshContract::sameResources(packet.proxies[i], snapshots_[i]))
            return "SCENE-PBR-SNAPSHOT-OWNER";
    }
    return nullptr;
}

const char* ScenePbrGeometry::prepareSkinMatrices(
    const RenderDrawPacket& packet, core::pmr::Vector<core::Mat4>& output) const
{
    if (!skinning_ || output.capacity() < paletteSize_)
        return "SCENE-PBR-SKIN-PALETTE-BUDGET";
    if (const auto* issue = validateCurrent(packet))
        return issue;
    output.clear();
    for (const auto& item : packet.proxies) {
        detail::SurfaceMeshTransform transform;
        if (const auto* issue = transform.prepare(item.properties.worldTransform))
            return issue;
        if (const auto* skin = std::get_if<SkinnedMeshProxy>(&item.payload)) {
            const auto& pose = static_cast<const SkinPoseResource&>(*skin->pose.data);
            for (const auto& local : pose.matrices()) {
                if (const auto* issue = transform.prepare(local))
                    return issue;
                const auto combined = core::multiply(item.properties.worldTransform, local);
                if (const auto* issue = transform.prepare(combined))
                    return issue;
                output.push_back(combined);
            }
        } else
            output.push_back(item.properties.worldTransform);
    }
    for (std::size_t vertex = 0; vertex < vertices_.size(); ++vertex) {
        core::Mat4 blended{};
        blended.m.fill(0);
        const auto& influence = influences_[vertex];
        for (unsigned lane = 0; lane < 4; ++lane)
            for (unsigned scalar = 0; scalar < 16; ++scalar)
                blended.m[scalar] +=
                    output[influence.joints[lane]].m[scalar] * influence.weights[lane];
        // The admitted weight sum can differ by its source-format tolerance;
        // LBS position xyz is used directly and affine w remains exactly one.
        blended.m[12] = blended.m[13] = blended.m[14] = 0;
        blended.m[15] = 1;
        detail::SurfaceMeshTransform transform;
        if (const auto* issue = transform.prepare(blended))
            return issue;
        const auto& source = vertices_[vertex];
        if (!gpuSkinVertex(blended, source))
            return "SCENE-PBR-SKIN-GPU-RANGE";
        const float p[]{source.position.x, source.position.y, source.position.z};
        const float n[]{source.normal.x, source.normal.y, source.normal.z};
        const float t[]{source.tangent.x, source.tangent.y, source.tangent.z};
        const auto position = transform.position(p);
        core::Vec3 normal, tangent;
        if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)
            || !transform.normal(n, normal) || !transform.tangent(t, normal, tangent))
            return "SCENE-PBR-SKIN-TRANSFORM-RANGE";
    }
    return nullptr;
}

const char* ScenePbrProducer::validateMaterialBinding(
    const resource::MaterialResource& material, const ScenePbrMaterialBinding& binding)
{
    const auto ids = textureIds(material);
    for (std::size_t i = 0u; i < ids.size(); ++i) {
        const auto& b = binding.textures[i];
        if (std::string_view(b.resourceId) != ids[i] || !resource::isResourceUuid(b.resourceId))
            return "SCENE-PBR-TEXTURE-IDENTITY";
        if (const auto* id = OriginalCommandTextureViewSource::validateOriginal(b.view))
            return id;
        if (!b.publication || b.publication->resourceId() != b.resourceId
            || b.publication->view().get() != b.view.get()
            || !core::SharedOwnerProjection::sameOwner(b.publication->view(), b.view))
            return "SCENE-PBR-TEXTURE-PUBLICATION";
        if (const auto* id = b.publication->validate())
            return id;
        const auto& view = b.view->originalObject()->desc();
        const auto& parent = b.view->originalParentLease()->originalObject()->desc();
        const auto format =
            i == 0u || i == 4u ? TextureFormat::Rgba8UnormSrgb : TextureFormat::Rgba8Unorm;
        if (view.format != format || parent.format != format || view.usage != TextureUsage::Sampled
            || view.dimension != TextureViewDimension::Texture2D
            || view.aspect != TextureAspect::Color || view.baseMipLevel || view.mipLevelCount != 1u
            || view.baseArrayLayer || view.arrayLayerCount != 1u || parent.sampleCount != 1u
            || parent.mipLevelCount != 1u || !parent.extent.width || !parent.extent.height
            || parent.extent.depth != 1u || parent.arrayLayerCount != 1u || parent.cubeCompatible)
            return "SCENE-PBR-TEXTURE-PROFILE";
    }
    if (const auto* id = OriginalCommandSamplerLease::validateOriginal(binding.sampler))
        return id;
    const auto& s = binding.sampler->originalObject()->desc();
    // This version uses explicit LOD0. Anisotropy/mip selection need another profile.
    if (s.compareOp != CompareOp::Never || s.mipFilter != SamplerMipFilter::None
        || s.maxAnisotropy != 0.f)
        return "SCENE-PBR-SAMPLER-PROFILE";
    return nullptr;
}

Status ScenePbrProducer::create(GpuDevice& device,
    const std::shared_ptr<const ScenePbrGeometry>& geometry,
    core::ArrayView<ScenePbrMaterialBinding> bindings,
    const SceneOpaqueProducerBudget& b)
try {
    if (device_ || b.contractVersion != 1u || !b.prototypeOptIn || !geometry
        || geometry->vertices().empty() || bindings.size() != geometry->sections().size())
        return Status::failure("SCENE-PBR-PRODUCER-PROFILE");
    if (!b.quota || !b.maxCpuBytes || b.quota->limitBytes() != b.maxCpuBytes || !b.sourceQuota
        || !b.sourceQuota->limitBytes() || !b.maxGpuBytes || !b.retainedGpuBytes
        || b.retainedGpuBytes->capacity() != b.maxGpuBytes)
        return Status::failure("SCENE-PBR-PRODUCER-BUDGET");
    for (char c : b.shaderSourceSha256)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return Status::failure("SCENE-PBR-SHADER-IDENTITY");
    if (const auto* id = device.originalDeviceLifetimeTicket().diagnostic())
        return Status::failure(id);
    if (bindings.size() > UINT64_MAX / 5u)
        return Status::failure("SCENE-PBR-TEXTURE-BUDGET");
    if (const auto* id =
            textureExecutionDiagnostic(device.backend(), bindings.size() * 5u, b.maxGpuBytes))
        return Status::failure(id);
    for (std::size_t i = 0; i < bindings.size(); ++i) {
        if (const auto* id =
                validateMaterialBinding(*geometry->sections()[i].material, bindings[i]))
            return Status::failure(id);
        for (const auto& t : bindings[i].textures) {
            if (const auto* id =
                    device.validateOriginalResourceRegistration(*t.view->originalObject()))
                return Status::failure(id);
            if (const auto* id = device.validateOriginalResourceRegistration(
                    *t.view->originalParentLease()->originalObject()))
                return Status::failure(id);
        }
        if (const auto* id =
                device.validateOriginalResourceRegistration(*bindings[i].sampler->originalObject()))
            return Status::failure(id);
    }
    const auto size = geometry->vertices().size() * sizeof(ScenePbrVertex);
    const auto materialBytes = geometry->sections().size() * sizeof(ScenePbrMaterialConstants);
    const auto skinBytes = geometry->influences().size() * sizeof(ScenePbrInfluences)
        + geometry->paletteSize() * sizeof(core::Mat4);
    if (size > b.maxGpuBytes || materialBytes > b.maxGpuBytes - size
        || skinBytes > b.maxGpuBytes - size - materialBytes
        || sizeof(ScenePbrFrameConstants) > b.maxGpuBytes - size - materialBytes - skinBytes)
        return Status::failure("SCENE-PBR-GPU-BUDGET");
    core::CpuMemoryQuotaScope scope(b.quota);
    core::pmr::Vector<std::shared_ptr<const Buffer>> materials;
    core::pmr::Vector<ScenePbrMaterialBinding> retained(bindings.begin(), bindings.end());
    auto vertices = RasterContract::makeBuffer(
        device, geometry->vertices().data(), size, ResourceUsage::StorageBuffer, b);
    if (!vertices)
        return vertices.status();
    std::shared_ptr<const Buffer> influences;
    core::pmr::Vector<core::Mat4> poseScratch{&core::defaultCpuMemoryResource()};
    if (geometry->skinning()) {
        auto prepared = RasterContract::makeBuffer(device,
            geometry->influences().data(),
            geometry->influences().size() * sizeof(ScenePbrInfluences),
            ResourceUsage::StorageBuffer,
            b);
        if (!prepared)
            return prepared.status();
        influences = std::move(prepared).takeValue();
        poseScratch.reserve(geometry->paletteSize());
    }
    materials.reserve(bindings.size());
    for (std::size_t i = 0; i < bindings.size(); ++i) {
        const auto& section = geometry->sections()[i];
        auto buffer = RasterContract::makeBuffer(
            device, &section.constants, sizeof(section.constants), ResourceUsage::UniformBuffer, b);
        if (!buffer)
            return buffer.status();
        materials.push_back(std::move(buffer).takeValue());
    }
    device_ = &device;
    lifetime_ = device.originalDeviceLifetimeTicket();
    owner_ = std::this_thread::get_id();
    budget_ = b;
    geometry_ = geometry;
    geometryBuffer_ = std::move(vertices).takeValue();
    influenceBuffer_ = std::move(influences);
    poseScratch_ = std::move(poseScratch);
    materialBuffers_ = std::move(materials);
    bindings_ = std::move(retained);
    return Status::success();
} catch (const std::bad_alloc&) {
    return Status::failure("SCENE-PBR-CPU-BUDGET");
}

const char* ScenePbrProducer::textureExecutionDiagnostic(
    Backend backend, std::uint64_t maxTextures, std::uint64_t maxPackedBytes) noexcept
{
    const OriginalOrdinaryTextureUploadContract::Budget budget{
        1u, true, maxTextures, maxTextures, maxPackedBytes};
    const auto decision = OriginalOrdinaryTextureUploadContract::lowering(backend, budget);
    if (!decision.privateRecordingAvailable)
        return decision.diagnostic;
    return semantics::OriginalOrdinarySampledColorContract::lowering(backend, {1u, true})
        .diagnostic;
}

const char* ScenePbrProducer::viewConstants(const ScenePbrView& view, core::Vec4& output) noexcept
{
    auto camera = view.positionOrDirection;
    if (!std::isfinite(camera.x) || !std::isfinite(camera.y) || !std::isfinite(camera.z)
        || (view.kind != ScenePbrView::Kind::Perspective
            && view.kind != ScenePbrView::Kind::Orthographic))
        return "SCENE-PBR-CAMERA";
    if (view.kind == ScenePbrView::Kind::Orthographic) {
        const auto length = core::length(camera);
        if (!std::isfinite(length) || length <= 0.f)
            return "SCENE-PBR-CAMERA";
        camera = core::scale(camera, 1.f / length);
    }
    output = {
        camera.x, camera.y, camera.z, view.kind == ScenePbrView::Kind::Perspective ? 1.f : 0.f};
    return nullptr;
}

const char* ScenePbrProducer::frameConstants(const core::Mat4& vp,
    const BasicForwardLighting& light,
    const ScenePbrView& view,
    const ScenePbrGeometry& geometry,
    ScenePbrFrameConstants& output) noexcept
{
    if (const auto* id = BasicForwardContract::camera(vp))
        return id;
    ScenePbrFrameConstants values{vp, {}, {}};
    if (const auto* id = viewConstants(view, values.cameraPosition))
        return id;
    if (const auto* id = BasicForwardContract::lighting(
            light, BasicForwardLightingRange::LinearHdr1, values.lighting))
        return id;
    // Existing GGX denominator floor is .001; D <= sqrt(1/(pi*.001)).
    // Smith Gv <= NdotV/k, k >= 1/8, so direct response <= 1/pi + D/(4/8).
    const auto responseBound = 1.0 / 3.14159265 + 2.0 * std::sqrt(1.0 / (3.14159265 * .001));
    if (geometry.sections().empty())
        return "SCENE-PBR-GEOMETRY-EMPTY";
    const auto& l = values.lighting;
    for (const auto& section : geometry.sections())
        for (auto range : {std::array<double, 3>{l.ambientColor.x,
                               l.lightColor.x * double(l.directionIntensity.w),
                               section.constants.emissive.x},
                 std::array<double, 3>{l.ambientColor.y,
                     l.lightColor.y * double(l.directionIntensity.w),
                     section.constants.emissive.y},
                 std::array<double, 3>{l.ambientColor.z,
                     l.lightColor.z * double(l.directionIntensity.w),
                     section.constants.emissive.z}})
            if (range[0] + responseBound * range[1] + range[2]
                > SceneOpaqueProducer::maxLinearColor)
                return "SCENE-PBR-RGBA16F-RANGE";
    output = values;
    return nullptr;
}

Status ScenePbrProducer::prepareFrame(const RenderDrawPacket& packet,
    const core::Mat4& vp,
    const BasicForwardLighting& light,
    const ScenePbrView& view,
    std::shared_ptr<const ScenePbrFrame>& output) const
try {
    if (!device_)
        return Status::failure("SCENE-PBR-NOT-CREATED");
    if (owner_ != std::this_thread::get_id())
        return Status::failure("SCENE-PBR-OWNER-THREAD");
    if (const auto* issue = lifetime_.diagnostic())
        return Status::failure(issue);
    if (const auto* issue = geometry_->validateCurrent(packet))
        return Status::failure(issue);
    for (const auto& material : bindings_)
        for (const auto& texture : material.textures)
            if (const auto* issue = texture.publication->validate())
                return Status::failure(issue);
    ScenePbrFrameConstants values;
    if (const auto* issue = frameConstants(vp, light, view, *geometry_, values))
        return Status::failure(issue);
    core::CpuMemoryQuotaScope scope(budget_.quota);
    std::shared_ptr<const Buffer> poses;
    if (geometry_->skinning()) {
        if (const auto* issue = geometry_->prepareSkinMatrices(packet, poseScratch_))
            return Status::failure(issue);
        auto prepared = RasterContract::makeBuffer(*device_,
            poseScratch_.data(),
            poseScratch_.size() * sizeof(core::Mat4),
            ResourceUsage::StorageBuffer,
            budget_);
        if (!prepared)
            return prepared.status();
        poses = std::move(prepared).takeValue();
    }
    auto constants = RasterContract::makeBuffer(
        *device_, &values, sizeof(values), ResourceUsage::UniformBuffer, budget_);
    if (!constants)
        return constants.status();
    output = core::makeShared<ScenePbrFrame>(ScenePbrFrame::Key{},
        geometryBuffer_,
        std::move(constants).takeValue(),
        values,
        influenceBuffer_,
        std::move(poses),
        core::ArrayView<const RenderProxy>{packet.proxies.data(), packet.proxies.size()});
    return Status::success();
} catch (const std::bad_alloc&) {
    return Status::failure("SCENE-PBR-CPU-BUDGET");
}

const char* ScenePbrProducer::validatePipeline(const RenderPipelineDesc& d, bool skinning)
{
    if (const auto* id = RasterContract::validateState(d))
        return id;
    const auto bindingCount = skinning ? 11u : 9u;
    if (d.shaderPackage->reflection.pushConstantByteCount
        || d.shaderPackage->reflection.descriptorBindings.size() != bindingCount
        || d.vertexShader.entryPoint != "vertexMain"
        || d.fragmentShader.entryPoint != "fragmentMain"
        || d.layout->desc().descriptorSets.size() != 1u
        || d.layout->desc().descriptorSets[0].set != 0u
        || d.layout->desc().descriptorLayouts.size() != 1u
        || d.layout->desc().descriptorLayouts[0].bindings.size() != bindingCount
        || d.layout->desc().descriptorSets[0].layoutName
            != d.layout->desc().descriptorLayouts[0].name
        || !d.layout->desc().pushConstantRanges.empty())
        return "SCENE-PBR-SHADER-ABI";
    for (std::size_t i = 0; i < bindingCount; ++i) {
        std::size_t count = 0;
        for (const auto& b : d.shaderPackage->reflection.descriptorBindings)
            if (b.set == 0u && b.binding == i && b.arrayCount == 1u && b.type == descriptorType(i)
                && b.stages == descriptorStages(i))
                ++count;
        if (count != 1u)
            return "SCENE-PBR-SHADER-ABI";
        count = 0u;
        for (const auto& b : d.layout->desc().descriptorLayouts[0].bindings)
            if (b.binding == i && b.arrayCount == 1u && b.type == descriptorType(i)
                && b.stages == descriptorStages(i))
                ++count;
        if (count != 1u)
            return "SCENE-PBR-SHADER-ABI";
    }
    return nullptr;
}

const char* ScenePbrProducer::validate(const ScenePbrGraphContext& c) const
try {
    if (!device_ || !core::SharedOwnerProjection::sameOwner(c.frame.geometry(), geometryBuffer_))
        return "SCENE-PBR-FRAME-OWNER";
    if (geometry_->skinning()
        && (!core::SharedOwnerProjection::sameOwner(c.frame.influences(), influenceBuffer_)
            || !c.frame.poses()))
        return "SCENE-PBR-SKIN-FRAME-OWNER";
    if (owner_ != std::this_thread::get_id())
        return "SCENE-PBR-OWNER-THREAD";
    if (const auto* id = lifetime_.diagnostic())
        return id;
    const auto& sources = c.execution.sources().sources();
    if (c.pipeline >= sources.size() || c.sectionDescriptors.size() != bindings_.size())
        return "SCENE-PBR-SOURCE-INDEX";
    const auto* pipeline =
        std::get_if<std::shared_ptr<const OriginalCommandGraphicsPipelineSource>>(
            &sources[c.pipeline]);
    if (!pipeline || !*pipeline || !(*pipeline)->originalObject()->originalGraphicsCreation())
        return "SCENE-PBR-SOURCE-KIND";
    if (const auto* id = validatePipeline(
            (*pipeline)->originalObject()->originalGraphicsCreation()->definition(),
            geometry_->skinning()))
        return id;
    if ((*pipeline)->originalObject()->shaderReflection().sourceSha256
        != std::string_view(budget_.shaderSourceSha256.data(), budget_.shaderSourceSha256.size()))
        return "SCENE-PBR-SHADER-IDENTITY";
    const auto& color = c.execution.graph().texture(c.color).desc();
    const auto& depth = c.execution.graph().texture(c.depth).desc();
    for (const auto* d : {&color, &depth})
        if (!d->extent.width || !d->extent.height || d->extent.depth != 1u
            || d->arrayLayerCount != 1u || d->mipLevelCount != 1u || d->sampleCount != 1u
            || (d->usage & TextureUsage::Sampled) == TextureUsage::None
            || (d->usage & TextureUsage::RenderAttachment) == TextureUsage::None)
            return "SCENE-PBR-ATTACHMENTS";
    if (color.format != TextureFormat::Rgba16Float || depth.format != TextureFormat::D32Float
        || color.extent != depth.extent || c.color.id == c.depth.id)
        return "SCENE-PBR-ATTACHMENTS";
    for (float f : {c.clear.r, c.clear.g, c.clear.b, c.clear.a})
        if (!std::isfinite(f) || f < 0.f || f > SceneOpaqueProducer::maxLinearColor)
            return "SCENE-PBR-CLEAR";
    const auto bindingCount = geometry_->skinning() ? 11u : 9u;
    for (std::size_t section = 0; section < bindings_.size(); ++section) {
        const auto index = c.sectionDescriptors[section];
        if (index >= sources.size())
            return "SCENE-PBR-DESCRIPTOR";
        const auto* set =
            std::get_if<std::shared_ptr<const OriginalCommandDescriptorSetSource>>(&sources[index]);
        if (!set || !*set || (*set)->frozenPipelineSourceIndex() != c.pipeline
            || (*set)->frozenLogicalSet() != 0u || (*set)->frozenElements().size() != bindingCount)
            return "SCENE-PBR-DESCRIPTOR";
        std::array<bool, 11u> found{};
        for (const auto& item : (*set)->frozenElements()) {
            const auto& e = item.declaration;
            const auto b = e.write.binding;
            if (b >= bindingCount || found[b] || e.sourceIndex >= sources.size()
                || e.write.type != descriptorType(b) || e.stages != accessStages(b))
                return "SCENE-PBR-DESCRIPTOR";
            found[b] = true;
            if (b < 3u || b >= 9u) {
                const auto* owner =
                    std::get_if<std::shared_ptr<const Buffer>>(&sources[e.sourceIndex]);
                const auto& expected = b == 0u ? c.frame.constants()
                    : b == 1u                  ? geometryBuffer_
                    : b == 2u                  ? materialBuffers_[section]
                    : b == 9u                  ? influenceBuffer_
                                               : c.frame.poses();
                if (!owner || !core::SharedOwnerProjection::sameOwner(*owner, expected)
                    || e.write.bufferBindingRange.contractVersion != 2u
                    || e.write.bufferBindingRange.offsetBytes
                    || e.write.bufferBindingRange.sizeBytes
                        != expected->originalObject()->desc().sizeBytes
                    || e.bufferAccessOffset
                    || e.bufferAccessBytes != expected->originalObject()->desc().sizeBytes
                    || e.access != rhi::ResourceAccess::ShaderRead)
                    return "SCENE-PBR-DESCRIPTOR";
            } else if (b < 8u) {
                const auto* owner =
                    std::get_if<std::shared_ptr<const OriginalCommandTextureViewSource>>(
                        &sources[e.sourceIndex]);
                if (!owner
                    || !core::SharedOwnerProjection::sameOwner(
                        *owner, bindings_[section].textures[b - 3u].view)
                    || e.access != rhi::ResourceAccess::ShaderRead)
                    return "SCENE-PBR-DESCRIPTOR";
            } else {
                const auto* owner = std::get_if<std::shared_ptr<const OriginalCommandSamplerLease>>(
                    &sources[e.sourceIndex]);
                if (!owner
                    || !core::SharedOwnerProjection::sameOwner(*owner, bindings_[section].sampler)
                    || e.access != rhi::ResourceAccess::None
                    || e.write.resourceState != ResourceState::Undefined)
                    return "SCENE-PBR-DESCRIPTOR";
            }
        }
    }
    return nullptr;
} catch (const std::out_of_range&) {
    return "SCENE-PBR-GRAPH-HANDLE";
}

const char* ScenePbrProducer::contribute(const ScenePbrGraphContext& c) const
try {
    if (const auto* id = validate(c))
        return id;
    auto& graph = c.execution.graph();
    const auto& extent = graph.texture(c.color).desc().extent;
    const auto import = [&](const auto& owner) {
        return graph.importBufferRef({owner, const_cast<GpuBuffer*>(owner->originalObject())});
    };
    const auto frame = import(c.frame.constants()), vertices = import(geometryBuffer_);
    for (std::size_t i = 0; i < bindings_.size(); ++i) {
        const auto material = import(materialBuffers_[i]);
        const auto& section = geometry_->sections()[i];
        auto pass = c.execution.graphics("ScenePbr.HdrDepth",
            c.pipeline,
            c.sectionDescriptors[i],
            {0.f, 0.f, float(extent.width), float(extent.height), 0.f, 1.f},
            {0, 0, extent.width, extent.height},
            {section.vertexCount, 1u, section.firstVertex, 0u});
        pass.writeAttachment(c.color,
                ResourceState::ColorAttachment,
                i ? LoadOp::Load : LoadOp::Clear,
                StoreOp::Store,
                {},
                c.clear)
            .writeAttachment(c.depth,
                ResourceState::DepthAttachment,
                i ? LoadOp::Load : LoadOp::Clear,
                StoreOp::Store);
        for (auto b : {std::pair{frame, c.frame.constants()},
                 std::pair{vertices, geometryBuffer_},
                 std::pair{material, materialBuffers_[i]}})
            pass.access(b.first,
                {ResourceState::ShaderRead,
                    b.first.id == vertices.id ? PipelineStage::VertexShader
                        : b.first.id == frame.id
                        ? PipelineStage::VertexShader | PipelineStage::FragmentShader
                        : PipelineStage::FragmentShader,
                    rhi::ResourceAccess::ShaderRead},
                0u,
                b.second->originalObject()->desc().sizeBytes);
        if (geometry_->skinning())
            for (const auto& owner : {influenceBuffer_, c.frame.poses()})
                pass.access(import(owner),
                    {ResourceState::ShaderRead,
                        PipelineStage::VertexShader,
                        rhi::ResourceAccess::ShaderRead},
                    0u,
                    owner->originalObject()->desc().sizeBytes);
        for (const auto& t : bindings_[i].textures) {
            const auto handle = graph.importCompletedSampledTexture(
                t.publication->upload(), t.view, PipelineStage::FragmentShader);
            const auto& d = t.view->originalObject()->desc();
            pass.access(handle,
                {ResourceState::ShaderRead,
                    PipelineStage::FragmentShader,
                    rhi::ResourceAccess::ShaderRead},
                {d.baseMipLevel, d.mipLevelCount, d.baseArrayLayer, d.arrayLayerCount, d.aspect});
        }
    }
    return nullptr;
} catch (const std::bad_alloc&) {
    return "SCENE-PBR-GRAPH-CPU-BUDGET";
} catch (const std::out_of_range&) {
    return "SCENE-PBR-GRAPH-HANDLE";
}
} // namespace arp::renderer
