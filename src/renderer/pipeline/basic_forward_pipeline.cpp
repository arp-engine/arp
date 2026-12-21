#include "renderer/pipeline/basic_forward_pipeline.h"

#include "core/diagnostics/diagnostic_error.h"
#include "renderer/renderer_common.h"
#include "rhi/frontend/descriptor/descriptor_set_validation.h"

namespace arp::renderer {
struct BasicForwardRenderPipeline::State {
    // Matches BasicShadowFrameConstants_std140. Both passes share this exact light matrix.
    struct ShadowFrame {
        core::Mat4 viewProjection, lightViewProjection;
        core::Vec4 parameters;
    };

    static_assert(sizeof(ShadowFrame) == 144 && offsetof(ShadowFrame, lightViewProjection) == 64
        && offsetof(ShadowFrame, parameters) == 128);

    struct Material {
        BasicForwardMaterialConstants constants;
        std::uint32_t variant = 0;
        std::shared_ptr<rhi::GpuTexture> texture;
        core::UniquePtr<rhi::GpuTextureView> view;
        core::UniquePtr<rhi::DescriptorArena> arena;
        core::pmr::Vector<core::UniquePtr<rhi::DescriptorSet>> sets{
            &core::defaultCpuMemoryResource()};
    };

    struct Mesh {
        std::shared_ptr<rhi::GpuBuffer> vertices, indices;
        rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
        core::pmr::Vector<assets::Submesh> sections{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<Material> materials{&core::defaultCpuMemoryResource()};
    };

    struct Draw {
        std::shared_ptr<Mesh> mesh;
        std::uint32_t section = 0;
        BasicForwardMaterialConstants constants;
    };

    struct Slot final : render_graph::PassSubmissionObserver {
        std::shared_ptr<rhi::GpuBuffer> camera;
        std::shared_ptr<rhi::GpuTexture> shadow;
        core::UniquePtr<rhi::GpuTextureView> shadowView;
        core::pmr::Vector<Draw> draws{&core::defaultCpuMemoryResource()};
        std::shared_ptr<const rhi::GpuCompletion> completion;

        void onSubmitted(render_graph::PassSubmissionToken,
            const std::shared_ptr<const rhi::GpuCompletion>& submitted) noexcept override
        {
            completion = submitted;
        }
    };

    resource::ResourceHandle<resource::ShaderPackageResource> shader;
    rhi::ShaderPackageDesc package;
    rhi::ShaderPackageDesc casterPackage;
    core::UniquePtr<rhi::PipelineLayout> casterLayout;
    core::UniquePtr<rhi::RenderPipeline> caster;
    core::UniquePtr<rhi::PipelineLayout> layout;
    BasicForwardPipelineDesc desc;
    std::shared_ptr<rhi::GpuSampler> sampler;
    core::pmr::Vector<std::shared_ptr<Mesh>> meshes{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::shared_ptr<Slot>> slots{&core::defaultCpuMemoryResource()};
};

RendererResult BasicForwardRenderPipeline::create(const RenderPipelineCreateContext& context)
{
    return createImpl(context, nullptr);
}

RendererResult BasicForwardRenderPipeline::createGraph(const RenderPipelineCreateContext& context,
    const resource::ResourceHandle<resource::ShaderPackageResource>& shader)
{
    return createImpl(context, &shader);
}

RendererResult BasicForwardRenderPipeline::createImpl(const RenderPipelineCreateContext& context,
    const resource::ResourceHandle<resource::ShaderPackageResource>* shader)
try {
    const auto& d = config_;
    if (d.shadows) {
        const auto& sh = *d.shadows;
        if (!shader || sh.contractVersion != 1 || !sh.resolution || !d.frameSlots
            || d.frameSlots > UINT32_MAX / 4
            || sh.resolution > sh.maxDepthBytes / 4 / d.frameSlots / sh.resolution)
            return {false, "BASIC-FORWARD-SHADOW-BUDGET"};
        const auto* caster = sh.caster.get();
        if (!caster || caster->reference().id == d.shaderPackageId
            || caster->materialInterfaceVersion != 1
            || caster->materialInterfaceContract != "arp/depth/basic-shadow"
            || !detail::hasSuffix(caster->slangPath, ".slang"))
            return {false, "BASIC-FORWARD-SHADOW-CASTER"};
    }
    if (state_ || d.contractVersion != 1 || bool(shader) == bool(d.execution) || !d.maxMeshes
        || !d.maxMaterialsPerMesh || !d.maxSectionsPerFrame || !d.frameSlots
        || d.frameSlots > UINT32_MAX / 3 || !resource::isResourceUuid(d.shaderPackageId)
        || !d.maxCpuMetadataBytes || !d.quota || d.quota->limitBytes() != d.maxCpuMetadataBytes
        || !context.extent.width || !context.extent.height
        || (context.colorFormat != rhi::TextureFormat::Rgba8Unorm
            && !(shader && context.colorFormat == rhi::TextureFormat::Bgra8Unorm))
        || context.depthFormat
            != (shader ? rhi::TextureFormat::D32Float : rhi::TextureFormat::Depth24Stencil8))
        return {false, "BASIC-FORWARD-CONFIG"};
    if (d.execution) {
        if (const auto* id = d.execution->diagnostic(context.device))
            return {false, id};
        if (const auto* id = d.execution->metadataQuotaDiagnostic(d.quota))
            return {false, id};
    }
    core::CpuMemoryQuotaScope scope(d.quota);
    auto state = core::makeShared<State>();
    state->desc = d;
    rhi::DescriptorLayoutDesc set{"BasicForwardSet",
        {{0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
            {1, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment},
            {2, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment}}};
    if (shader) {
        const auto* resource = shader->get();
        if (!resource || resource->reference().id != d.shaderPackageId
            || resource->materialInterfaceContract != kBasicForwardMaterialContract
            || resource->materialInterfaceVersion != 1
            || !detail::hasSuffix(resource->slangPath, ".slang"))
            return {false, "BASIC-FORWARD-SHADER-RESOURCE"};
        for (const auto& pipeline : d.pipelines)
            if (pipeline)
                return {false, "BASIC-FORWARD-PIPELINE-OWNER"};
        state->shader = *shader;
        auto& package = state->package;
        package = detail::makeGraphicsShaderPackage(
            "BasicForward", resource->slangPath, sizeof(BasicForwardMaterialConstants));
        if (!package.generatedReflectionHydrated
            || package.artifacts.spirvPath != resource->spirvPath
            || package.artifacts.mslPath != resource->mslPath
            || package.artifacts.reflectionPath != resource->reflectionPath
            || (!d.shaderSourceSha256.empty()
                && package.reflection.sourceSha256 != d.shaderSourceSha256))
            return {false, "BASIC-FORWARD-SOURCE-IDENTITY"};
        package.reflection.descriptorBindings = {
            {0, 0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
            {0, 1, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment},
            {0, 2, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment}};
        if (d.shadows) {
            set.bindings.push_back(
                {3, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment});
            set.bindings.back().depthTexture = true;
            package.reflection.descriptorBindings.push_back(
                {0, 3, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment});
            package.reflection.descriptorBindings.back().depthTexture = true;
        }
        rhi::PipelineLayoutDesc definition;
        definition.descriptorLayouts.push_back(set);
        definition.descriptorSets.push_back({0, set.name});
        definition.pushConstantRanges.push_back(
            {rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
                0,
                sizeof(BasicForwardMaterialConstants)});
        auto layout = context.device.createPipelineLayout(definition);
        if (!layout)
            return {false, layout.status().diagnosticId()};
        state->layout = std::move(layout).takeValue();
        auto desc = detail::makeRenderPipelineDesc(
            "BasicForward", *state->layout, package, context.colorFormat, context.extent);
        desc.hasViewport = desc.hasScissor = false;
        desc.dynamicViewportScissor = true;
        desc.frontFace = rhi::FrontFace::CounterClockwise;
        desc.topology = rhi::PrimitiveTopology::TriangleList;
        desc.depthFormat = desc.depthStencil.format = context.depthFormat;
        desc.depthStencil.depthTestEnabled = true;
        desc.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
        desc.depthStencil.stencilEnabled = desc.depthStencil.depthBiasEnabled = false;
        desc.multisample.sampleCount = 1;
        desc.multisample.alphaToCoverageEnabled = false;
        rhi::VertexBufferLayoutDesc stream;
        stream.slot = 0;
        stream.strideBytes = sizeof(assets::MeshVertex);
        stream.inputRate = rhi::VertexInputRate::Vertex;
        stream.attributes = {
            {0, offsetof(assets::MeshVertex, position), rhi::VertexFormat::Float32x3},
            {1, offsetof(assets::MeshVertex, normal), rhi::VertexFormat::Float32x3},
            {2, offsetof(assets::MeshVertex, uv), rhi::VertexFormat::Float32x2}};
        desc.vertexBuffers.push_back(std::move(stream));
        auto& color = desc.colorTargets.emplace_back();
        color.format = context.colorFormat;
        color.writeMask = rhi::ColorWriteMask::All;
        color.colorBlend = {
            rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        color.alphaBlend = color.colorBlend;
        for (unsigned i = 0; i < (d.shadows ? 2u : 4u); ++i) {
            desc.cullMode = i % 2 ? rhi::CullMode::None : rhi::CullMode::Back;
            desc.depthStencil.depthWriteEnabled = i < 2;
            color.blendEnabled = i >= 2;
            auto pipeline = context.device.createRenderPipeline(desc);
            if (!pipeline)
                return {false, pipeline.status().diagnosticId()};
            state->desc.pipelines[i] = core::shareUnique(std::move(pipeline).takeValue());
        }
        if (d.shadows) {
            const auto* caster = d.shadows->caster.get();
            auto& cp = state->casterPackage;
            cp = detail::makeGraphicsShaderPackage(
                "BasicShadowDepth", caster->slangPath, sizeof(core::Mat4));
            if (!cp.generatedReflectionHydrated || cp.artifacts.spirvPath != caster->spirvPath
                || cp.artifacts.mslPath != caster->mslPath
                || cp.artifacts.reflectionPath != caster->reflectionPath)
                return {false, "BASIC-FORWARD-SHADOW-SOURCE"};
            rhi::PipelineLayoutDesc casterDefinition;
            casterDefinition.pushConstantRanges.push_back(
                {rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, sizeof(core::Mat4)});
            auto casterLayout = context.device.createPipelineLayout(casterDefinition);
            if (!casterLayout)
                return {false, casterLayout.status().diagnosticId()};
            state->casterLayout = std::move(casterLayout).takeValue();
            auto depth = detail::makeRenderPipelineDesc("BasicShadowDepth",
                *state->casterLayout,
                cp,
                rhi::TextureFormat::Unknown,
                {d.shadows->resolution, d.shadows->resolution});
            depth.hasViewport = depth.hasScissor = false;
            depth.dynamicViewportScissor = true;
            depth.frontFace = desc.frontFace;
            depth.cullMode = rhi::CullMode::None;
            depth.topology = desc.topology;
            depth.depthFormat = desc.depthFormat;
            depth.depthStencil = desc.depthStencil;
            depth.depthStencil.depthWriteEnabled = true;
            depth.multisample = desc.multisample;
            depth.vertexBuffers = desc.vertexBuffers;
            depth.vertexBuffers[0].attributes.resize(1);
            auto pipeline = context.device.createRenderPipeline(depth);
            if (!pipeline)
                return {false, pipeline.status().diagnosticId()};
            state->caster = std::move(pipeline).takeValue();
        }
    } else
        for (std::uint32_t i = 0; i < 4; ++i) {
            const auto& owner = d.pipelines[i];
            if (!owner)
                return {false, "BASIC-FORWARD-PIPELINE-OWNER"};
            const auto definition = d.execution->pipelineDefinition(*owner);
            if (!definition)
                return {false, definition.status().diagnosticId()};
            const auto* p = definition.value();
            const auto* layout = owner->layout();
            if (d.shaderSourceSha256.size() != 64
                || owner->shaderReflection().sourceSha256 != d.shaderSourceSha256)
                return {false, "BASIC-FORWARD-SOURCE-IDENTITY"};
            if (!layout || p->colorFormat != context.colorFormat || p->colorTargets.size() != 1
                || p->depthFormat != context.depthFormat
                || p->depthStencil.format != context.depthFormat
                || !p->depthStencil.depthTestEnabled || p->depthStencil.depthWriteEnabled != (i < 2)
                || p->depthStencil.depthCompare != rhi::CompareOp::LessEqual
                || p->depthStencil.stencilEnabled || p->depthStencil.depthBiasEnabled
                || p->topology != rhi::PrimitiveTopology::TriangleList
                || p->cullMode != (i % 2 ? rhi::CullMode::None : rhi::CullMode::Back)
                || p->frontFace != rhi::FrontFace::CounterClockwise || !p->dynamicViewportScissor
                || p->hasViewport || p->hasScissor || p->multisample.sampleCount != 1
                || p->multisample.alphaToCoverageEnabled
                || p->vertexShader.entryPoint != "vertexMain"
                || p->fragmentShader.entryPoint != "fragmentMain" || p->vertexBuffers.size() != 1
                || layout->desc().descriptorLayouts.size() != 1
                || layout->desc().descriptorSets.size() != 1
                || !layout->desc().descriptorTables.empty()
                || layout->desc().descriptorSets[0].set != 0
                || layout->desc().descriptorSets[0].layoutName != set.name
                || !rhi::descriptorLayoutDefinitionMatches(set, layout->desc().descriptorLayouts[0])
                || layout->desc().pushConstantRanges.size() != 1
                || layout->desc().pushConstantRanges[0].stages != rhi::ShaderStage::Fragment
                || layout->desc().pushConstantRanges[0].offsetBytes != 0
                || layout->pushConstantByteCount() != sizeof(BasicForwardMaterialConstants))
                return {false, "BASIC-FORWARD-PIPELINE-CONTRACT"};
            const auto& stream = p->vertexBuffers[0];
            if (stream.slot != 0 || stream.strideBytes != sizeof(assets::MeshVertex)
                || stream.inputRate != rhi::VertexInputRate::Vertex
                || stream.attributes.size() != 3)
                return {false, "BASIC-FORWARD-VERTEX-CONTRACT"};
            const std::array formats{rhi::VertexFormat::Float32x3,
                rhi::VertexFormat::Float32x3,
                rhi::VertexFormat::Float32x2};
            const std::array offsets{std::uint32_t(offsetof(assets::MeshVertex, position)),
                std::uint32_t(offsetof(assets::MeshVertex, normal)),
                std::uint32_t(offsetof(assets::MeshVertex, uv))};
            for (std::uint32_t n = 0; n < 3; ++n)
                if (stream.attributes[n].shaderLocation != n
                    || stream.attributes[n].offsetBytes != offsets[n]
                    || stream.attributes[n].format != formats[n])
                    return {false, "BASIC-FORWARD-VERTEX-CONTRACT"};
            const auto& color = p->colorTargets[0];
            if (color.format != p->colorFormat || color.blendEnabled != (i >= 2)
                || color.writeMask != rhi::ColorWriteMask::All || color.resolveTargetRequired)
                return {false, "BASIC-FORWARD-BLEND-CONTRACT"};
            for (auto blend : {color.colorBlend, color.alphaBlend})
                if (blend.sourceFactor != rhi::BlendFactor::One
                    || blend.destinationFactor != rhi::BlendFactor::OneMinusSrcAlpha
                    || blend.operation != rhi::BlendOp::Add)
                    return {false, "BASIC-FORWARD-BLEND-CONTRACT"};
        }
    state->meshes.reserve(d.maxMeshes);
    state->slots.reserve(d.frameSlots);
    rhi::SamplerDesc sampler;
    sampler.label = "BasicForwardNearest";
    sampler.minFilter = sampler.magFilter = rhi::SamplerFilter::Nearest;
    sampler.mipFilter = rhi::SamplerMipFilter::None;
    auto stateSamplerCreation = context.device.createSampler(sampler);
    if (!stateSamplerCreation)
        return {false, stateSamplerCreation.status().diagnosticId()};
    state->sampler = core::shareUnique(std::move(stateSamplerCreation).takeValue());
    for (std::uint32_t i = 0; i < d.frameSlots; ++i) {
        auto slot = core::makeShared<State::Slot>();
        slot->draws.reserve(d.maxSectionsPerFrame);
        auto bufferCreation0 = context.device.createBuffer({"BasicForwardCamera",
            d.shadows ? sizeof(State::ShadowFrame) : sizeof(core::Mat4),
            rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu,
            rhi::ResourceState::ShaderRead});
        if (!bufferCreation0)
            return {false, bufferCreation0.status().diagnosticId()};
        slot->camera = core::shareUnique(std::move(bufferCreation0).takeValue());
        if (d.shadows) {
            const auto n = d.shadows->resolution;
            auto shadow = context.device.createTexture({"DirectionalShadow",
                {n, n, 1},
                context.depthFormat,
                rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined});
            if (!shadow)
                return {false, shadow.status().diagnosticId()};
            slot->shadow = core::shareUnique(std::move(shadow).takeValue());
            auto view = context.device.createTextureView(*slot->shadow,
                {"DirectionalShadowView",
                    context.depthFormat,
                    rhi::TextureUsage::Sampled,
                    rhi::TextureViewDimension::Texture2D,
                    0,
                    1,
                    0,
                    1,
                    rhi::TextureAspect::Depth});
            if (!view)
                return {false, view.status().diagnosticId()};
            slot->shadowView = std::move(view).takeValue();
        }
        state->slots.push_back(std::move(slot));
    }
    desc_ = {
        "BasicForwardLambert/1", context.colorFormat, context.depthFormat, context.extent, true};
    device_ = &context.device;
    state_ = std::move(state);
    return {true, {}};
} catch (const std::bad_alloc&) {
    return {false, "BASIC-FORWARD-CPU-ALLOCATION"};
}

RendererResult BasicForwardRenderPipeline::resize(rhi::Extent2D extent)
{
    if (!state_ || !extent.width || !extent.height)
        return {false, "BASIC-FORWARD-EXTENT"};
    desc_.extent = extent;
    return {true, {}};
}

bool BasicForwardRenderPipeline::frameInputsReady(std::uint32_t frame) const
{
    if (!state_)
        return false;
    const auto& slot = state_->slots[frame % state_->slots.size()];
    if (slot.use_count() != 1)
        return false;
    if (const auto& execution = state_->desc.execution)
        return !execution->diagnostic(*device_)
            && !execution->resourceReuseDiagnostic(*slot->camera);
    return state_->shader.ready() && (!state_->desc.shadows || state_->desc.shadows->caster.ready())
        && (!slot->completion || slot->completion->completed());
}

RendererResult BasicForwardRenderPipeline::registerMesh(const assets::MeshAsset& source,
    const BasicWorldMeshProfile& profile,
    core::ArrayView<BasicForwardMaterialBinding> bindings,
    const resource::ShaderPackageResource& shader,
    std::string_view shaderId,
    const BasicForwardLighting& light,
    std::uint32_t& meshId)
try {
    meshId = UINT32_MAX;
    if (!state_)
        return {false, "BASIC-FORWARD-NOT-CREATED"};
    auto& s = *state_;
    if (s.desc.execution) {
        if (const auto* id = s.desc.execution->diagnostic(*device_))
            return {false, id};
    } else if (s.shader.get() != &shader)
        return {false, "BASIC-FORWARD-SHADER-RESOURCE"};
    if (shaderId != std::string_view(s.desc.shaderPackageId))
        return {false, "BASIC-FORWARD-SHADER-PACKAGE-IDENTITY"};
    if (s.meshes.size() >= s.desc.maxMeshes || bindings.size() != profile.materialCount
        || bindings.size() > s.desc.maxMaterialsPerMesh)
        return {false, "BASIC-FORWARD-MESH-CAPACITY"};
    if (const auto* id = BasicForwardContract::mesh(source, profile))
        return {false, id};
    core::CpuMemoryQuotaScope scope(s.desc.quota);
    auto mesh = core::makeShared<State::Mesh>();
    mesh->materials.reserve(bindings.size());
    for (const auto& b : bindings) {
        State::Material material;
        if (!b.material || !b.linearStraightAlphaTexture || b.textureId.empty())
            return {false, "BASIC-FORWARD-MATERIAL-SOURCE"};
        if (const auto* id = BasicForwardContract::material(
                *b.material, shader, shaderId, light, material.constants))
            return {false, id};
        if (!b.material->baseColorTextureId.empty()
            && b.material->baseColorTextureId != b.textureId)
            return {false, "BASIC-FORWARD-TEXTURE-IDENTITY"};
        material.texture = b.linearStraightAlphaTexture;
        const auto& td = material.texture->desc();
        if (td.format != rhi::TextureFormat::Rgba8Unorm || !td.extent.width || !td.extent.height
            || td.extent.depth != 1 || td.mipLevelCount != 1)
            return {false, "BASIC-FORWARD-TEXTURE-PROFILE"};
        material.variant =
            (b.material->alphaMode == "Blend" ? 2u : 0u) + (b.material->doubleSided ? 1u : 0u);
        if (s.desc.shadows && material.variant >= 2)
            return {false, "BASIC-FORWARD-SHADOW-OPAQUE-REQUIRED"};
        auto textureCreation0 = device_->createTextureView(*material.texture,
            {"BasicForwardColor",
                rhi::TextureFormat::Rgba8Unorm,
                rhi::TextureUsage::Sampled,
                rhi::TextureViewDimension::Texture2D});
        if (!textureCreation0)
            return {false, textureCreation0.status().diagnosticId()};
        material.view = std::move(textureCreation0).takeValue();
        auto objectCreation0 = device_->createDescriptorArena({"BasicForwardMaterials",
            s.desc.frameSlots,
            s.desc.frameSlots * (s.desc.shadows ? 4u : 3u)});
        if (!objectCreation0)
            return {false, objectCreation0.status().diagnosticId()};
        material.arena = std::move(objectCreation0).takeValue();
        material.sets.reserve(s.desc.frameSlots);
        for (const auto& slot : s.slots) {
            auto descriptorCreation0 = material.arena->allocateDescriptorSet({"BasicForwardSet",
                s.desc.pipelines[material.variant]->layout()->desc().descriptorLayouts[0]});
            if (!descriptorCreation0)
                return {false, descriptorCreation0.status().diagnosticId()};
            auto set = std::move(descriptorCreation0).takeValue();
            rhi::DescriptorBindingWrite buffer{0,
                rhi::DescriptorType::UniformBuffer,
                slot->camera->id(),
                rhi::DescriptorResourceKind::Buffer};
            buffer.bufferBindingRange = {1, 0, 0};
            for (const auto& write : {buffer,
                     rhi::DescriptorBindingWrite{1,
                         rhi::DescriptorType::SampledTexture,
                         material.view->id(),
                         rhi::DescriptorResourceKind::TextureView},
                     rhi::DescriptorBindingWrite{2,
                         rhi::DescriptorType::Sampler,
                         s.sampler->id(),
                         rhi::DescriptorResourceKind::Sampler}}) {
                const auto status = set->write(write);
                if (!status.success)
                    return {false, status.diagnostics};
            }
            if (slot->shadowView) {
                const auto status = set->write({3,
                    rhi::DescriptorType::SampledTexture,
                    slot->shadowView->id(),
                    rhi::DescriptorResourceKind::TextureView});
                if (!status.success)
                    return {false, status.diagnostics};
            }
            material.sets.push_back(std::move(set));
        }
        mesh->materials.push_back(std::move(material));
    }
    core::pmr::Vector<std::uint8_t> bytes{&core::defaultCpuMemoryResource()};
    const auto width = profile.indexPolicy == BasicWorldMeshIndexPolicy::Uint16Exact
        ? core::IndexElementWidth::Uint16
        : core::IndexElementWidth::Uint32;
    if (const auto* id = core::IndexBufferEncoding::encode(
            source.indices, source.vertices.size(), width, profile.maxIndexBytes, bytes))
        return {false, id};
    mesh->indexFormat = width == core::IndexElementWidth::Uint16 ? rhi::IndexFormat::Uint16
                                                                 : rhi::IndexFormat::Uint32;
    auto bufferCreation1 = device_->createBuffer({"BasicForwardVertices",
        source.vertices.size() * sizeof(assets::MeshVertex),
        rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::ShaderRead});
    if (!bufferCreation1)
        return {false, bufferCreation1.status().diagnosticId()};
    mesh->vertices = core::shareUnique(std::move(bufferCreation1).takeValue());
    auto bufferCreation2 = device_->createBuffer({"BasicForwardIndices",
        bytes.size(),
        rhi::ResourceUsage::IndexBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::ShaderRead});
    if (!bufferCreation2)
        return {false, bufferCreation2.status().diagnosticId()};
    mesh->indices = core::shareUnique(std::move(bufferCreation2).takeValue());
    const auto vertexWrite = device_->writeBuffer(*mesh->vertices,
        source.vertices.data(),
        source.vertices.size() * sizeof(assets::MeshVertex));
    if (!vertexWrite.ok())
        return {false, vertexWrite.diagnosticId()};
    const auto indexWrite = device_->writeIndexBuffer(
        *mesh->indices, bytes.data(), bytes.size(), mesh->indexFormat, source.indices.size());
    if (!indexWrite.ok())
        return {false, indexWrite.diagnosticId()};
    mesh->sections.assign(source.submeshes.begin(), source.submeshes.end());
    const auto candidateId = static_cast<std::uint32_t>(s.meshes.size());
    s.meshes.push_back(std::move(mesh));
    meshId = candidateId;
    return {true, {}};
} catch (const std::bad_alloc&) {
    return {false, "BASIC-FORWARD-CPU-ALLOCATION"};
}

RendererResult BasicForwardRenderPipeline::addPass(render_graph::FrameGraph& graph,
    render_graph::TextureHandle target,
    const BasicForwardFrame& frame)
{
    if (!state_ || frame.frameIndex > UINT32_MAX
        || !frameInputsReady(static_cast<std::uint32_t>(frame.frameIndex)))
        return {false, "BASIC-FORWARD-FRAME-RESERVED"};
    if (const auto* id = BasicForwardContract::camera(frame.viewProjection))
        return {false, id};
    const auto& color = graph.texture(target).desc();
    if ((!frame.depth && state_->desc.execution) || frame.meshes.empty()
        || color.format != desc_.colorFormat || color.extent.width != desc_.extent.width
        || color.extent.height != desc_.extent.height
        || (frame.depth
            && (frame.depth->desc().format != desc_.depthFormat
                || frame.depth->desc().extent.width != color.extent.width
                || frame.depth->desc().extent.height != color.extent.height))
        || (frame.colorLoad != rhi::LoadOp::Clear && frame.colorLoad != rhi::LoadOp::Load))
        return {false, "BASIC-FORWARD-FRAME-TARGET"};
    auto& s = *state_;
    std::uint64_t count = 0;
    for (const auto id : frame.meshes) {
        if (id >= s.meshes.size())
            return {false, "BASIC-FORWARD-MESH-ID"};
        count += s.meshes[id]->sections.size();
        if (count > s.desc.maxSectionsPerFrame)
            return {false, "BASIC-FORWARD-DRAW-BUDGET"};
    }
    BasicForwardLightingConstants lighting;
    State::ShadowFrame shadowData{frame.viewProjection, {}, {}};
    if (bool(s.desc.shadows) != bool(frame.shadowView) || (s.desc.shadows && !frame.lighting))
        return {false, "BASIC-FORWARD-SHADOW-FRAME"};
    if (frame.shadowView) {
        if (const auto* id = BasicForwardContract::shadowProjection(
                *frame.shadowView, *frame.lighting, lighting, shadowData.lightViewProjection))
            return {false, id};
        shadowData.parameters.x = frame.shadowView->depthBias;
    } else if (frame.lighting) {
        if (const auto* id = BasicForwardContract::lighting(
                *frame.lighting, BasicForwardLightingRange::Ldr1, lighting))
            return {false, id};
    }
    const auto slotIndex = frame.frameIndex % s.slots.size();
    auto slot = s.slots[slotIndex];
    slot->draws.clear();
    for (const auto id : frame.meshes) {
        const auto& mesh = s.meshes[id];
        for (std::uint32_t n = 0; n < mesh->sections.size(); ++n) {
            auto constants = mesh->materials[mesh->sections[n].materialSlot].constants;
            if (frame.lighting) {
                constants.directionIntensity = lighting.directionIntensity;
                constants.lightColor = lighting.lightColor;
                constants.ambientColor = lighting.ambientColor;
                constants.flags.z = float(frame.lighting->lightCount);
            }
            slot->draws.push_back({mesh, n, constants});
        }
    }
    const auto status =
        device_->writeBuffer(*slot->camera, &shadowData, slot->camera->desc().sizeBytes);
    if (!status.ok())
        return {false, status.diagnosticId()};
    const auto depth = frame.depth ? graph.importTextureRef(frame.depth)
                                   : graph.createTransientTexture({"BasicForwardDepth",
                                         color.extent,
                                         desc_.depthFormat,
                                         rhi::TextureUsage::RenderAttachment,
                                         rhi::MemoryUsage::GpuOnly,
                                         rhi::ResourceState::Undefined});
    const auto readGeometry = [&](render_graph::PassBuilder& pass) {
        for (const auto id : frame.meshes) {
            const auto& mesh = s.meshes[id];
            pass.access(graph.importBufferRef(mesh->vertices),
                {rhi::ResourceState::ShaderRead,
                    rhi::PipelineStage::VertexInput,
                    rhi::ResourceAccess::VertexAttributeRead},
                0,
                mesh->vertices->desc().sizeBytes);
            pass.access(graph.importBufferRef(mesh->indices),
                {rhi::ResourceState::ShaderRead,
                    rhi::PipelineStage::VertexInput,
                    rhi::ResourceAccess::IndexRead},
                0,
                mesh->indices->desc().sizeBytes);
        }
    };
    render_graph::TextureHandle shadowMap;
    if (s.desc.shadows) {
        shadowMap = graph.importTextureRef(slot->shadow);
        auto caster = graph.addPass("BasicShadowDepth");
        caster.writeAttachment(shadowMap,
            rhi::ResourceState::DepthAttachment,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store);
        readGeometry(caster);
        caster.executeRenderPass([state = state_, slot, matrix = shadowData.lightViewProjection](
                                     render_graph::RenderPassContext& context) {
            auto& encoder = context.renderPass();
            const auto n = state->desc.shadows->resolution;
            encoder.setPipeline(*state->caster).status().requireSuccess();
            encoder.setViewport({0, 0, float(n), float(n), 0, 1}).status().requireSuccess();
            encoder.setScissor({0, 0, n, n}).status().requireSuccess();
            encoder
                .pushConstants(rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
                    0,
                    sizeof(matrix),
                    &matrix)
                .status()
                .requireSuccess();
            for (const auto& draw : slot->draws) {
                const auto& section = draw.mesh->sections[draw.section];
                encoder.bindVertexBuffer(0, *draw.mesh->vertices).status().requireSuccess();
                encoder.bindIndexBuffer(*draw.mesh->indices, draw.mesh->indexFormat)
                    .status()
                    .requireSuccess();
                encoder.drawIndexed(section.indexCount, 1, section.firstIndex, 0, 0)
                    .status()
                    .requireSuccess();
            }
        });
    }
    auto pass = graph.addPass("BasicForwardLambert");
    if (s.desc.shadows)
        pass.access(shadowMap,
            {rhi::ResourceState::ShaderRead,
                rhi::PipelineStage::FragmentShader,
                rhi::ResourceAccess::ShaderRead},
            rhi::defaultTextureSubresourceRange(slot->shadow->desc()));
    if (!s.desc.execution)
        pass.onSubmitted(*slot);
    pass.writeAttachment(target,
            rhi::ResourceState::ColorAttachment,
            frame.colorLoad,
            rhi::StoreOp::Store,
            {},
            frame.clear)
        .writeAttachment(
            depth, rhi::ResourceState::DepthAttachment, rhi::LoadOp::Clear, rhi::StoreOp::Store);
    pass.access(graph.importBufferRef(slot->camera),
        {rhi::ResourceState::ShaderRead,
            rhi::PipelineStage::VertexShader,
            rhi::ResourceAccess::ShaderRead},
        0,
        slot->camera->desc().sizeBytes);
    readGeometry(pass);
    for (const auto& draw : slot->draws) {
        pass.read(graph.importTextureRef(
                      draw.mesh->materials[draw.mesh->sections[draw.section].materialSlot].texture),
            rhi::ResourceState::ShaderRead);
    }
    const auto stages = s.desc.execution ? rhi::ShaderStage::Fragment
                                         : rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment;
    pass.executeRenderPass(
        [slot = std::move(slot), state = state_, stages, slotIndex, extent = desc_.extent](
            render_graph::RenderPassContext& context) {
            auto& encoder = context.renderPass();
            for (const auto& draw : slot->draws) {
                const auto& section = draw.mesh->sections[draw.section];
                const auto& material = draw.mesh->materials[section.materialSlot];
                (encoder.setPipeline(*state->desc.pipelines[material.variant]))
                    .status()
                    .requireSuccess();
                (encoder.setViewport({0, 0, float(extent.width), float(extent.height), 0, 1}))
                    .status()
                    .requireSuccess();
                (encoder.setScissor({0, 0, extent.width, extent.height})).status().requireSuccess();
                (encoder.bindVertexBuffer(0, *draw.mesh->vertices)).status().requireSuccess();
                (encoder.bindIndexBuffer(*draw.mesh->indices, draw.mesh->indexFormat))
                    .status()
                    .requireSuccess();
                (encoder.bindDescriptorSet(0, *material.sets[slotIndex])).status().requireSuccess();
                (encoder.pushConstants(stages, 0, sizeof(draw.constants), &draw.constants))
                    .status()
                    .requireSuccess();
                (encoder.drawIndexed(section.indexCount, 1, section.firstIndex, 0, 0))
                    .status()
                    .requireSuccess();
            }
        });
    return {true, {}};
}

RendererResult BasicForwardRenderPipeline::render(RenderPipelineContext&)
{
    return {false, "BASIC-FORWARD-GRAPH-REQUIRED"};
}

RendererResult BasicForwardRenderPipeline::composeGraph(render_graph::FrameGraph&,
    render_graph::TextureHandle,
    const RenderPipelineGraphCompositionContext&,
    RenderPipelineFrameFeatures)
{
    return {false, "BASIC-FORWARD-TYPED-FRAME-REQUIRED"};
}
} // namespace arp::renderer
