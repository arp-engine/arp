#include "renderer/pipeline/scene_opaque_producer.h"

#include "core/ownership/shared_owner_projection.h"
#include "renderer/pipeline/detail/scene_raster_contract.h"
#include "renderer/pipeline/detail/surface_mesh_transform.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"

namespace arp::renderer {
namespace {
using namespace rhi;
using Lease = OriginalCommandBufferLease;

} // namespace

const char* SceneOpaqueGeometry::create(const RenderDrawPacket& packet,
    const resource::ShaderPackageResource& shader,
    std::string_view shaderId,
    const SceneOpaqueGeometryBudget& b,
    std::shared_ptr<const SceneOpaqueGeometry>& output)
try {
    if (b.contractVersion != 1u || !b.prototypeOptIn)
        return "SCENE-OPAQUE-GEOMETRY-OPT-IN";
    if (!b.maxItems || !b.maxExpandedVertices || !b.maxCpuBytes || !b.quota
        || b.quota->limitBytes() != b.maxCpuBytes)
        return "SCENE-OPAQUE-GEOMETRY-BUDGET";
    if (packet.proxies.empty() || packet.proxies.size() > b.maxItems)
        return "SCENE-OPAQUE-BINDING-COVERAGE";
    core::CpuMemoryQuotaScope scope(b.quota);
    auto next = core::makeShared<SceneOpaqueGeometry>();
    next->quota_ = b.quota;
    next->snapshots_.reserve(packet.proxies.size());
    for (const auto& item : packet.proxies) {
        if (const auto* id = detail::SceneMeshContract::validateItem(item))
            return id;
        const auto surface = detail::SceneMeshContract::surface(item);
        const auto& meshResource = static_cast<const SurfaceMeshResource&>(*surface.mesh->data);
        const auto& materialResource =
            static_cast<const SurfaceMaterialSetResource&>(*surface.material->data);
        const auto& profile = meshResource.profile();
        const auto& mesh = meshResource.mesh();
        const auto materials = materialResource.materials();
        if (materials.size() != profile.materialCount)
            return "SCENE-OPAQUE-BINDING-MISSING";
        if (profile.worldSpaceStatic)
            return "SCENE-OPAQUE-LOCAL-MESH-PROFILE";
        if (const auto* id = BasicForwardContract::meshData(mesh, profile))
            return id;
        if (mesh.indices.size() > b.maxExpandedVertices - next->vertices_.size())
            return "SCENE-OPAQUE-VERTEX-BUDGET";
        for (const auto& previous : next->snapshots_)
            if (previous.properties.id == item.properties.id)
                return "SCENE-OPAQUE-OBJECT-DUPLICATE";
        detail::SurfaceMeshTransform transform;
        if (const auto* id = transform.prepare(item.properties.worldTransform))
            return id;
        for (const auto& section : mesh.submeshes) {
            const auto& material = materials[section.materialSlot];
            if (!material)
                return "SCENE-OPAQUE-MATERIAL-MISSING";
            BasicForwardMaterialConstants constants;
            if (const auto* id =
                    BasicForwardContract::materialSurface(*material, shader, shaderId, constants))
                return id;
            if (constants.flags.x != 0.f || constants.flags.w != 0.f)
                return "SCENE-OPAQUE-MATERIAL-PROFILE";
            for (std::size_t i = section.firstIndex;
                i < std::size_t(section.firstIndex) + section.indexCount;
                ++i) {
                const auto& v = mesh.vertices[mesh.indices[i]];
                const auto p = transform.position(v.position);
                core::Vec3 n;
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)
                    || !transform.normal(v.normal, n))
                    return "SCENE-OPAQUE-TRANSFORM-RANGE";
                next->vertices_.push_back({{p.x, p.y, p.z, 1.f},
                    {n.x, n.y, n.z, constants.flags.y},
                    {constants.baseColor.x * surface.tint.x,
                        constants.baseColor.y * surface.tint.y,
                        constants.baseColor.z * surface.tint.z,
                        1.f}});
            }
        }
        next->snapshots_.push_back(item);
    }
    output = std::move(next);
    return nullptr;
} catch (const std::bad_alloc&) {
    return "SCENE-OPAQUE-GEOMETRY-CPU-BUDGET";
}

const char* SceneOpaqueGeometry::validateCurrent(const RenderDrawPacket& packet) const noexcept
{
    if (packet.proxies.size() != snapshots_.size())
        return "SCENE-OPAQUE-SNAPSHOT-CHANGED";
    for (std::size_t i = 0; i < snapshots_.size(); ++i) {
        if (!detail::SceneMeshContract::sameItem(packet.proxies[i], snapshots_[i]))
            return "SCENE-OPAQUE-SNAPSHOT-CHANGED";
        if (!detail::SceneMeshContract::sameResources(packet.proxies[i], snapshots_[i]))
            return "SCENE-OPAQUE-SNAPSHOT-OWNER";
    }
    return nullptr;
}

Status SceneOpaqueProducer::create(GpuDevice& device,
    const std::shared_ptr<const SceneOpaqueGeometry>& geometry,
    const SceneOpaqueProducerBudget& b)
try {
    if (device_ || b.contractVersion != 1u || !b.prototypeOptIn || !geometry
        || geometry->vertices().empty())
        return Status::failure("SCENE-OPAQUE-PRODUCER-PROFILE");
    if (!b.quota || !b.maxCpuBytes || b.quota->limitBytes() != b.maxCpuBytes || !b.sourceQuota
        || !b.sourceQuota->limitBytes() || !b.maxGpuBytes || !b.retainedGpuBytes
        || b.retainedGpuBytes->capacity() != b.maxGpuBytes)
        return Status::failure("SCENE-OPAQUE-PRODUCER-BUDGET");
    for (const char c : b.shaderSourceSha256)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return Status::failure("SCENE-OPAQUE-SHADER-IDENTITY");
    if (const auto* id = device.originalDeviceLifetimeTicket().diagnostic())
        return Status::failure(id);
    const auto size = geometry->vertices().size() * sizeof(SceneOpaqueVertex);
    if (size > b.maxGpuBytes || sizeof(SceneOpaqueFrameConstants) > b.maxGpuBytes - size)
        return Status::failure("SCENE-OPAQUE-GPU-BUDGET");
    core::CpuMemoryQuotaScope scope(b.quota);
    // Publish device/geometry only after a complete original sealed owner exists.
    auto buffer = detail::SceneRasterContract::makeBuffer(
        device, geometry->vertices().data(), size, ResourceUsage::StorageBuffer, b);
    if (!buffer)
        return buffer.status();
    device_ = &device;
    lifetime_ = device.originalDeviceLifetimeTicket();
    owner_ = std::this_thread::get_id();
    budget_ = b;
    geometry_ = geometry;
    geometryBuffer_ = std::move(buffer).takeValue();
    return Status::success();
} catch (const std::bad_alloc&) {
    return Status::failure("SCENE-OPAQUE-CPU-BUDGET");
}

Status SceneOpaqueProducer::prepareFrame(const core::Mat4& vp,
    const BasicForwardLighting& light,
    std::shared_ptr<const SceneOpaqueFrame>& output) const
try {
    if (!device_)
        return Status::failure("SCENE-OPAQUE-NOT-CREATED");
    if (owner_ != std::this_thread::get_id())
        return Status::failure("SCENE-OPAQUE-OWNER-THREAD");
    if (const auto* id = lifetime_.diagnostic())
        return Status::failure(id);
    SceneOpaqueFrameConstants values{vp, {}};
    if (const auto* id = BasicForwardContract::camera(vp))
        return Status::failure(id);
    if (const auto* id = BasicForwardContract::lighting(
            light, BasicForwardLightingRange::LinearHdr1, values.lighting))
        return Status::failure(id);
    if (light.ambient.x + light.color.x * light.intensity > maxLinearColor
        || light.ambient.y + light.color.y * light.intensity > maxLinearColor
        || light.ambient.z + light.color.z * light.intensity > maxLinearColor)
        return Status::failure("SCENE-OPAQUE-RGBA16F-RANGE");
    core::CpuMemoryQuotaScope scope(budget_.quota);
    auto constants = detail::SceneRasterContract::makeBuffer(
        *device_, &values, sizeof(values), ResourceUsage::UniformBuffer, budget_);
    if (!constants)
        return constants.status();
    output = core::makeShared<SceneOpaqueFrame>(
        SceneOpaqueFrame::Key{}, geometryBuffer_, std::move(constants).takeValue(), values);
    return Status::success();
} catch (const std::bad_alloc&) {
    return Status::failure("SCENE-OPAQUE-CPU-BUDGET");
}

const char* SceneOpaqueProducer::validatePipeline(const rhi::RenderPipelineDesc& d)
{
    if (const auto* id = detail::SceneRasterContract::validateState(d))
        return id;
    const auto& reflection = d.shaderPackage->reflection;
    if (reflection.pushConstantByteCount || reflection.descriptorBindings.size() != 2u
        || d.vertexShader.entryPoint != "vertexMain"
        || d.fragmentShader.entryPoint != "fragmentMain"
        || d.layout->desc().descriptorSets.size() != 1u
        || d.layout->desc().descriptorSets[0].set != 0u
        || !d.layout->desc().pushConstantRanges.empty())
        return "SCENE-OPAQUE-SHADER-ABI";
    for (unsigned binding = 0u; binding < 2u; ++binding) {
        unsigned count = 0u;
        for (const auto& actual : reflection.descriptorBindings)
            if (actual.set == 0u && actual.binding == binding && actual.arrayCount == 1u
                && actual.type
                    == (binding ? DescriptorType::ReadOnlyStorageBuffer
                                : DescriptorType::UniformBuffer)
                && actual.stages
                    == (binding ? ShaderStage::Vertex
                                : ShaderStage::Vertex | ShaderStage::Fragment))
                ++count;
        if (count != 1u)
            return "SCENE-OPAQUE-SHADER-ABI";
    }
    return nullptr;
}

const char* SceneOpaqueProducer::validate(const SceneOpaqueGraphContext& c) const
try {
    if (!device_ || !core::SharedOwnerProjection::sameOwner(c.frame.geometry(), geometryBuffer_))
        return "SCENE-OPAQUE-FRAME-OWNER";
    if (owner_ != std::this_thread::get_id())
        return "SCENE-OPAQUE-OWNER-THREAD";
    if (const auto* id = lifetime_.diagnostic())
        return id;
    const auto& inventory = c.execution.sources();
    const auto& sources = inventory.sources();
    if (c.pipeline >= sources.size() || c.descriptors >= sources.size())
        return "SCENE-OPAQUE-SOURCE-INDEX";
    const auto* pipeline =
        std::get_if<std::shared_ptr<const OriginalCommandGraphicsPipelineSource>>(
            &sources[c.pipeline]);
    const auto* set = std::get_if<std::shared_ptr<const OriginalCommandDescriptorSetSource>>(
        &sources[c.descriptors]);
    if (!pipeline || !*pipeline || !set || !*set
        || (*set)->frozenPipelineSourceIndex() != c.pipeline || (*set)->frozenLogicalSet() != 0u
        || (*set)->frozenElements().size() != 2u
        || !(*pipeline)->originalObject()->originalGraphicsCreation())
        return "SCENE-OPAQUE-SOURCE-KIND";
    if (const auto* id = validatePipeline(
            (*pipeline)->originalObject()->originalGraphicsCreation()->definition()))
        return id;
    if ((*pipeline)->originalObject()->shaderReflection().sourceSha256
        != std::string_view(budget_.shaderSourceSha256.data(), budget_.shaderSourceSha256.size()))
        return "SCENE-OPAQUE-SHADER-IDENTITY";
    std::array<bool, 2u> found{};
    auto& graph = c.execution.graph();
    const auto& color = graph.texture(c.color).desc();
    const auto& depth = graph.texture(c.depth).desc();
    for (const auto* d : {&color, &depth})
        if (!d->extent.width || !d->extent.height || d->extent.depth != 1u
            || d->arrayLayerCount != 1u || d->mipLevelCount != 1u || d->sampleCount != 1u
            || (d->usage & TextureUsage::Sampled) == TextureUsage::None)
            return "SCENE-OPAQUE-ATTACHMENTS";
    if (color.format != TextureFormat::Rgba16Float || depth.format != TextureFormat::D32Float
        || color.extent != depth.extent || c.color.id == c.depth.id
        || (color.usage & TextureUsage::RenderAttachment) == TextureUsage::None
        || (depth.usage & TextureUsage::RenderAttachment) == TextureUsage::None)
        return "SCENE-OPAQUE-ATTACHMENTS";
    for (const auto value : {c.clear.r, c.clear.g, c.clear.b, c.clear.a})
        if (!std::isfinite(value) || value < 0.f || value > maxLinearColor)
            return "SCENE-OPAQUE-CLEAR";
    for (const auto& element : (*set)->frozenElements()) {
        const auto& e = element.declaration;
        const auto binding = e.write.binding;
        if (binding > 1u || found[binding] || e.sourceIndex >= sources.size())
            return "SCENE-OPAQUE-DESCRIPTOR";
        const auto* buffer = std::get_if<std::shared_ptr<const Lease>>(&sources[e.sourceIndex]);
        const auto& expected = binding ? geometryBuffer_ : c.frame.constants();
        if (!buffer || !*buffer || !core::SharedOwnerProjection::sameOwner(*buffer, expected)
            || e.write.bufferBindingRange.contractVersion != 2u
            || e.write.bufferBindingRange.offsetBytes != 0u
            || e.write.bufferBindingRange.sizeBytes != expected->originalObject()->desc().sizeBytes
            || e.bufferAccessOffset
            || e.bufferAccessBytes != expected->originalObject()->desc().sizeBytes
            || e.access != rhi::ResourceAccess::ShaderRead
            || e.stages
                != (binding ? PipelineStage::VertexShader
                            : PipelineStage::VertexShader | PipelineStage::FragmentShader))
            return "SCENE-OPAQUE-DESCRIPTOR";
        found[binding] = true;
    }
    if (!found[0] || !found[1])
        return "SCENE-OPAQUE-DESCRIPTOR";
    return nullptr;
} catch (const std::out_of_range&) {
    return "SCENE-OPAQUE-GRAPH-HANDLE";
}

const char* SceneOpaqueProducer::contribute(const SceneOpaqueGraphContext& c) const
try {
    if (const auto* id = validate(c))
        return id;
    auto& graph = c.execution.graph();
    const auto& color = graph.texture(c.color).desc();
    std::array<render_graph::BufferHandle, 2u> buffers;
    std::array<std::shared_ptr<const Lease>, 2u> retained{c.frame.constants(), geometryBuffer_};
    for (std::size_t binding = 0u; binding < retained.size(); ++binding)
        buffers[binding] = graph.importBufferRef(
            {retained[binding], const_cast<GpuBuffer*>(retained[binding]->originalObject())});
    auto pass = c.execution.graphics("SceneOpaque.HdrDepth",
        c.pipeline,
        c.descriptors,
        {0.f, 0.f, float(color.extent.width), float(color.extent.height), 0.f, 1.f},
        {0, 0, color.extent.width, color.extent.height},
        {static_cast<std::uint32_t>(geometry_->vertices().size()), 1u, 0u, 0u});
    pass.writeAttachment(
            c.color, ResourceState::ColorAttachment, LoadOp::Clear, StoreOp::Store, {}, c.clear)
        .writeAttachment(c.depth, ResourceState::DepthAttachment, LoadOp::Clear, StoreOp::Store);
    pass.access(buffers[0],
        {ResourceState::ShaderRead,
            PipelineStage::VertexShader | PipelineStage::FragmentShader,
            rhi::ResourceAccess::ShaderRead},
        0u,
        sizeof(SceneOpaqueFrameConstants));
    pass.access(buffers[1],
        {ResourceState::ShaderRead, PipelineStage::VertexShader, rhi::ResourceAccess::ShaderRead},
        0u,
        geometryBuffer_->originalObject()->desc().sizeBytes);
    return nullptr;
} catch (const std::bad_alloc&) {
    return "SCENE-OPAQUE-GRAPH-CPU-BUDGET";
} catch (const std::out_of_range&) {
    return "SCENE-OPAQUE-GRAPH-HANDLE";
}
} // namespace arp::renderer
