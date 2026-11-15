#include "source_renderer.h"

#include "core/diagnostics/diagnostic_error.h"
#include "renderer/renderer_common.h"
#include "rhi/frontend/transfer/cold_texture_initialization.h"
#include "rhi/semantics/command_lowering.h"
#include "rhi/semantics/render_target_coordinates.h"

#include <cmath>
#include <cstring>
#include <emscripten.h>

namespace arp::jimao {
namespace {
template <class T> void check(const T& r)
{
    if (!r.success)
        throw core::DiagnosticError(r.diagnostics);
}

void check(const rhi::Status& status)
{
    status.requireSuccess();
}

void need(bool value, const char* diagnostic)
{
    if (!value)
        throw core::DiagnosticError(diagnostic);
}

constexpr unsigned stride = 96;
} // namespace

SourceRenderer::SourceRenderer(platform::RenderSystem& system, native::SourceScene& source)
    : system_(system), source_(source), device_(*system.gpuDevice())
{
    rhi::SamplerDesc sampler;
    sampler.label = "Jimao.Source.RepeatLinear";
    sampler.minFilter = sampler.magFilter = rhi::SamplerFilter::Linear;
    sampler.addressU = sampler.addressV = sampler.addressW = rhi::SamplerAddressMode::Repeat;
    auto samplerCreation = device_.createSampler(sampler);
    samplerCreation.status().requireSuccess();
    sampler_ = std::move(samplerCreation).takeValue();
    need(bool(sampler_), "JIMAO-SOURCE-SAMPLER");
    sampler.addressU = sampler.addressV = sampler.addressW = rhi::SamplerAddressMode::ClampToEdge;
    auto postSamplerCreation = device_.createSampler(sampler);
    postSamplerCreation.status().requireSuccess();
    postSampler_ = std::move(postSamplerCreation).takeValue();
    need(bool(postSampler_), "JIMAO-SOURCE-POST-SAMPLER");
    auto bufferCreation0 = device_.createBuffer({"Jimao.Source.Fullscreen",
        48,
        rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::ShaderRead});
    corners_ = (bufferCreation0 ? std::move(bufferCreation0).takeValue()
                                : decltype(std::move(bufferCreation0).takeValue()){});
    const float corners[] = {0, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 1};
    need(bool(corners_), "JIMAO-SOURCE-CORNERS");
    check(device_.writeBuffer(*corners_, corners, sizeof(corners)));
}

SourceRenderer::Pipeline SourceRenderer::pipeline(const char* name,
    unsigned bytes,
    unsigned vertexStride,
    bool depth,
    bool blend,
    bool additive,
    rhi::TextureFormat format,
    unsigned targets,
    unsigned sourceState)
{
    const core::pmr::String root = core::pmr::String("/artifacts/") + name;
    renderer::ShaderPackagePreparationDesc prep;
    prep.publication = root + ".artifact-set.yaml";
    const shader::GeneratedShaderArtifactSetBudget budget{
        4 * 1024 * 1024, 16 * 1024 * 1024, 16 * 1024 * 1024, 64, 8};
    core::pmr::String diagnostic;
    prep.prepared = shader::GeneratedShaderArtifactSet::load(prep.publication,
        budget,
        core::makeShared<core::CpuMemoryQuota>(budget.maxCpuMetadataBytes),
        diagnostic);
    if (!prep.prepared)
        throw core::DiagnosticError(diagnostic);
    rhi::ShaderPackageDesc package;
    check(renderer::detail::prepareGraphicsShaderPackage(
        package, name, root + ".slang", bytes, prep));
    // The conventional hydration entry owns push ABI; descriptor intent is projected
    // explicitly from the same immutable compiler artifact, never guessed by the sample.
    package.reflection.descriptorBindings.clear();
    for (const auto& binding : prep.prepared->module().reflection.bindings) {
        const auto type = rhi::descriptorTypeFromShaderBinding(binding.type);
        need(bool(type), "JIMAO-SOURCE-DESCRIPTOR-TYPE");
        package.reflection.descriptorBindings.push_back({binding.set,
            binding.binding,
            *type,
            static_cast<rhi::ShaderStage>(binding.stageMask),
            binding.arrayCount,
            binding.subpassAttachmentIndex,
            binding.depthTexture});
    }
    Pipeline result;
    auto objectCreation0 = device_.createPipelineLayout(
        rhi::buildPipelineLayoutDescFromShaderReflection(package.reflection));
    result.layout = (objectCreation0 ? std::move(objectCreation0).takeValue()
                                     : decltype(std::move(objectCreation0).takeValue()){});
    need(bool(result.layout), "JIMAO-SOURCE-LAYOUT");
    if (format == rhi::TextureFormat::Unknown)
        format = system_.colorFormat();
    auto desc = renderer::detail::makeRenderPipelineDesc(
        name, *result.layout, package, format, system_.extent());
    desc.dynamicViewportScissor = true;
    desc.hasViewport = false;
    desc.hasScissor = false;
    rhi::VertexBufferLayoutDesc vb;
    vb.slot = 0;
    vb.strideBytes = vertexStride;
    if (vertexStride == stride)
        vb.attributes = {{0, 0, rhi::VertexFormat::Float32x3},
            {1, 12, rhi::VertexFormat::Float32x3},
            {2, 24, rhi::VertexFormat::Float32x2},
            {3, 32, rhi::VertexFormat::Float32x4},
            {4, 48, rhi::VertexFormat::Float32x3},
            {5, 60, rhi::VertexFormat::Float32x3},
            {6, 72, rhi::VertexFormat::Float32x3},
            {7, 84, rhi::VertexFormat::Float32x3}};
    else
        vb.attributes = {{0, 0, rhi::VertexFormat::Float32x2}};
    if (vertexStride == 24)
        vb.attributes = {{0, 0, rhi::VertexFormat::Float32x3},
            {1, 12, rhi::VertexFormat::Float32x2},
            {2, 20, rhi::VertexFormat::Float32x1}};
    desc.vertexBuffers.push_back(vb);
    desc.cullMode = rhi::CullMode::None;
    rhi::ColorTargetState color;
    color.format = format;
    desc.colorTargets.assign(targets, color);
    if (depth) {
        desc.depthFormat = rhi::TextureFormat::D32Float;
        desc.depthStencil.format = desc.depthFormat;
        desc.depthStencil.depthTestEnabled = true;
        desc.depthStencil.depthWriteEnabled = !blend;
        desc.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
    }
    if (blend) {
        auto& b = desc.colorTargets[0];
        b.blendEnabled = true;
        b.colorBlend.sourceFactor = rhi::BlendFactor::SrcAlpha;
        b.colorBlend.destinationFactor =
            additive ? rhi::BlendFactor::One : rhi::BlendFactor::OneMinusSrcAlpha;
        b.alphaBlend.sourceFactor = rhi::BlendFactor::One;
        b.alphaBlend.destinationFactor = rhi::BlendFactor::OneMinusSrcAlpha;
    }
    if (sourceState != 0xffffffffu) {
        const rhi::BlendFactor factors[] = {rhi::BlendFactor::Zero,
            rhi::BlendFactor::One,
            rhi::BlendFactor::SrcAlpha,
            rhi::BlendFactor::OneMinusSrcAlpha,
            rhi::BlendFactor::DstAlpha,
            rhi::BlendFactor::OneMinusDstAlpha,
            rhi::BlendFactor::SrcColor,
            rhi::BlendFactor::OneMinusSrcColor,
            rhi::BlendFactor::DstColor,
            rhi::BlendFactor::OneMinusDstColor};
        const rhi::CullMode culls[] = {
            rhi::CullMode::Back, rhi::CullMode::Front, rhi::CullMode::None};
        need((sourceState & 3) < 3, "JIMAO-SOURCE-CULL-CONTRACT");
        desc.cullMode = culls[sourceState & 3];
        desc.frontFace = rhi::FrontFace::CounterClockwise;
        desc.depthStencil.depthTestEnabled = bool(sourceState & 4);
        desc.depthStencil.depthWriteEnabled = bool(sourceState & 8);
        desc.depthStencil.depthBiasEnabled = bool(sourceState & (1u << 21));
        need(!(sourceState & (1u << 23))
                || ((sourceState & (1u << 21)) && !(sourceState & (1u << 22))),
            "JIMAO-SOURCE-DEPTH-BIAS-CONTRACT");
        desc.depthStencil.depthBiasConstantFactor = desc.depthStencil.depthBiasEnabled
            ? (sourceState & (1u << 23)          ? -4.f
                      : sourceState & (1u << 22) ? -3.f
                                                 : -2.f)
            : 0.f;
        desc.depthStencil.depthBiasSlopeFactor = desc.depthStencil.depthBiasConstantFactor;
        desc.depthStencil.depthBiasClamp = 0;
        auto& color = desc.colorTargets[0];
        color.blendEnabled = bool(sourceState & 16);
        unsigned indices[4];
        for (unsigned i = 0; i < 4; i++) {
            indices[i] = (sourceState >> (5 + i * 4)) & 15;
            need(indices[i] < 10, "JIMAO-SOURCE-BLEND-CONTRACT");
        }
        color.colorBlend = {factors[indices[0]], factors[indices[1]], rhi::BlendOp::Add};
        color.alphaBlend = {factors[indices[2]], factors[indices[3]], rhi::BlendOp::Add};
    }
    if (core::StringView(name) == "jimao_shadow")
        desc.vertexBuffers[0].attributes = {{0, 0, rhi::VertexFormat::Float32x3},
            {1, 12, rhi::VertexFormat::Float32x3},
            {2, 32, rhi::VertexFormat::Float32x4}};
    if (core::StringView(name) == "jimao_source_effect")
        desc.vertexBuffers[0].attributes = {{0, 0, rhi::VertexFormat::Float32x4},
            {1, 16, rhi::VertexFormat::Float32x4},
            {2, 32, rhi::VertexFormat::Float32x4},
            {3, 48, rhi::VertexFormat::Float32x4},
            {4, 64, rhi::VertexFormat::Float32x4},
            {5, 80, rhi::VertexFormat::Float32x4}};
    const auto validation = device_.validateRenderPipeline(desc);
    if (!validation.success)
        throw core::DiagnosticError(core::pmr::String(name) + ": " + validation.diagnostics);
    auto objectCreation1 = device_.createRenderPipeline(desc);
    result.object = (objectCreation1 ? std::move(objectCreation1).takeValue()
                                     : decltype(std::move(objectCreation1).takeValue()){});
    need(bool(result.object), "JIMAO-SOURCE-PIPELINE");
    return result;
}

SourceRenderer::Texture SourceRenderer::texture(
    unsigned w, unsigned h, bool srgb, bool depth, bool repeat, rhi::TextureFormat overrideFormat)
{
    const auto format = overrideFormat != rhi::TextureFormat::Unknown ? overrideFormat
        : depth                                                       ? rhi::TextureFormat::D32Float
                : (srgb ? rhi::TextureFormat::Rgba8UnormSrgb : rhi::TextureFormat::Rgba8Unorm);
    Texture result;
    result.repeat = repeat;
    result.sampling = {float(w), float(h), 0, repeat ? 1.f : 0.f};
    auto textureCreation0 = device_.createTexture({"Jimao.Source.Texture",
        {w, h, 1},
        format,
        rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined});
    result.object = (textureCreation0 ? std::move(textureCreation0).takeValue()
                                      : decltype(std::move(textureCreation0).takeValue()){});
    need(bool(result.object), "JIMAO-SOURCE-TEXTURE");
    {
        rhi::TextureViewDesc view;
        view.label = "Jimao.Source.View";
        view.format = format;
        view.usage = rhi::TextureUsage::Sampled;
        view.aspect = depth ? rhi::TextureAspect::Depth : rhi::TextureAspect::Color;
        auto textureCreation1 = device_.createTextureView(*result.object, view);
        result.view = (textureCreation1 ? std::move(textureCreation1).takeValue()
                                        : decltype(std::move(textureCreation1).takeValue()){});
        need(bool(result.view), "JIMAO-SOURCE-TEXTURE-VIEW");
    }
    return result;
}

core::UniquePtr<rhi::CommandEncoder> SourceRenderer::encoder(unsigned commands, std::uint64_t bytes)
{
    rhi::CommandEncoderDesc desc{"Jimao.NativeRuntime/1.Prototype"};
    desc.prototypeBatch =
        rhi::PrototypeCommandBatchBudget{rhi::PrototypeCommandBatchContract::version,
            true,
            commands,
            std::uint64_t(commands) * 8192,
            bytes,
            10000000000ull};
    auto objectCreation2 = device_.createCommandEncoder(desc);
    auto result = (objectCreation2 ? std::move(objectCreation2).takeValue()
                                   : decltype(std::move(objectCreation2).takeValue()){});
    need(bool(result), "JIMAO-SOURCE-ENCODER");
    return result;
}

void SourceRenderer::transition(
    rhi::CommandEncoder& encoder, rhi::GpuTexture& texture, rhi::ResourceState state)
{
    if (texture.state() != state)
        check(encoder.transition(texture, texture.state(), state));
}

void SourceRenderer::submit(core::UniquePtr<rhi::CommandEncoder> e, bool wait)
{
    pending_.reset();
    pendingEncoder_.reset();
    completion_.reset();
    auto finished = e->finish();
    finished.status().requireSuccess();
    pending_ = std::move(finished).takeValue();
    const auto submitted = device_.queue().submit(*pending_);
    completion_ = submitted.completion();
    pendingEncoder_ = std::move(e);
    check(submitted);
    need(bool(completion_), "JIMAO-SOURCE-COMPLETION");
    if (wait)
        check(completion_->wait());
}

core::UniquePtr<rhi::DescriptorSet> SourceRenderer::binding(
    const Pipeline& p, const Texture& texture)
{
    auto descriptorCreation0 = arena_->allocateDescriptorSet(
        {"Jimao.Source.Generation.Binding", p.layout->desc().descriptorLayouts[0]});
    auto result = (descriptorCreation0 ? std::move(descriptorCreation0).takeValue()
                                       : decltype(std::move(descriptorCreation0).takeValue()){});
    need(bool(result), "JIMAO-SOURCE-GENERATOR-SET");
    check(result->write({0,
        rhi::DescriptorType::SampledTexture,
        texture.view->id(),
        rhi::DescriptorResourceKind::TextureView}));
    check(result->write(
        {1, rhi::DescriptorType::Sampler, sampler_->id(), rhi::DescriptorResourceKind::Sampler}));
    return result;
}

void SourceRenderer::fullscreen(rhi::CommandEncoder& encoder,
    rhi::GpuTexture& target,
    const Pipeline& pipeline,
    const void* push,
    unsigned bytes,
    const rhi::DescriptorSet* set)
{
    transition(encoder, target, rhi::ResourceState::ColorAttachment);
    rhi::RenderPassDesc desc;
    desc.label = "Jimao.Source.ProceduralPass";
    desc.colorAttachments.push_back({"Jimao.Source.Output",
        target.id(),
        target.desc().format,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store});
    auto pass = encoder.beginRenderPass(desc);
    need(bool(pass), "JIMAO-SOURCE-PROCEDURAL-PASS");
    check(pass.value()->setPipeline(*pipeline.object));
    check(pass.value()->setViewport(
        {0, 0, float(target.desc().extent.width), float(target.desc().extent.height), 0, 1}));
    check(
        pass.value()->setScissor({0, 0, target.desc().extent.width, target.desc().extent.height}));
    if (set)
        check(pass.value()->bindDescriptorSet(0, *set));
    check(pass.value()->bindVertexBuffer(0, *corners_, 0));
    check(pass.value()->pushConstants(
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, bytes, push));
    check(pass.value()->draw(6, 1, 0, 0));
    check(pass.value()->end());
    if ((target.desc().usage & rhi::TextureUsage::Sampled) != rhi::TextureUsage::None)
        transition(encoder, target, rhi::ResourceState::ShaderRead);
}

void SourceRenderer::generate(unsigned index)
{
    const auto& recipe = source_.data().recipes[index];
    const float* values = recipe.push.data();
    need(values[6] >= 0 && values[6] < 27, "JIMAO-SOURCE-GENERATOR-ID");
    const auto size = recipe.size;
    auto base = texture(size, size, false, false, true),
         height = texture(size, size, false, false, true);
    auto& orm = textures_[recipe.textures[1]];
    auto& albedo = textures_[recipe.textures[0]];
    auto& normal = textures_[recipe.textures[2]];
    const auto bytes = std::uint64_t(size) * size * 4;
    auto e = encoder(64, bytes * 24 + 4096);
    for (auto* t : {base.object.get(), orm.object.get(), height.object.get()})
        transition(*e, *t, rhi::ResourceState::ColorAttachment);
    rhi::RenderPassDesc desc;
    desc.label = "Jimao.Source.Generate.AlbedoORMHeight";
    for (auto* t : {base.object.get(), orm.object.get(), height.object.get()})
        desc.colorAttachments.push_back({"Jimao.Source.Generated",
            t->id(),
            t->desc().format,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store});
    auto pass = e->beginRenderPass(desc);
    need(bool(pass), "JIMAO-SOURCE-GENERATOR-PASS");
    check(pass.value()->setPipeline(*generator_.object));
    check(pass.value()->setViewport({0, 0, float(size), float(size), 0, 1}));
    check(pass.value()->setScissor({0, 0, size, size}));
    check(pass.value()->bindVertexBuffer(0, *corners_, 0));
    check(pass.value()->pushConstants(
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 32, values));
    check(pass.value()->draw(6, 1, 0, 0));
    check(pass.value()->end());
    for (auto* t : {base.object.get(), orm.object.get(), height.object.get()})
        transition(*e, *t, rhi::ResourceState::ShaderRead);
    auto baseSet = binding(postSrgb_, base), heightSet = binding(postLinear_, height);
    const core::Vec4 copy{values[5], 0, 0, 0}, nrm{values[5], values[8], values[9], 1};
    fullscreen(*e, *albedo.object, postSrgb_, &copy, sizeof(copy), baseSet.get());
    fullscreen(*e, *normal.object, postLinear_, &nrm, sizeof(nrm), heightSet.get());
    submit(std::move(e));
}

void SourceRenderer::upload(Texture& target, const void* pixels, unsigned bytes)
{
    auto desc = target.object->desc();
    need(bytes == std::uint64_t(desc.extent.width) * desc.extent.height * 4,
        "JIMAO-SOURCE-PIXEL-SIZE");
    const unsigned row = desc.extent.width * 4, alignedRow = (row + 255u) & ~255u;
    core::pmr::Vector<std::uint8_t> padded(std::uint64_t(alignedRow) * desc.extent.height, 0);
    for (unsigned y = 0; y < desc.extent.height; y++)
        std::memcpy(padded.data() + std::uint64_t(y) * alignedRow,
            static_cast<const std::uint8_t*>(pixels) + std::uint64_t(y) * row,
            row);
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    auto initialized = rhi::ColdTextureInitializationFactory::create(
        device_, desc, {2, alignedRow, padded.size(), padded});
    initialized.status().requireSuccess();
    target.view.reset();
    target.object = std::move(initialized).takeValue();
    rhi::TextureViewDesc view;
    view.label = "Jimao.Source.RuntimePixels.View";
    view.format = desc.format;
    view.usage = rhi::TextureUsage::Sampled;
    auto textureCreation2 = device_.createTextureView(*target.object, view);
    target.view = (textureCreation2 ? std::move(textureCreation2).takeValue()
                                    : decltype(std::move(textureCreation2).takeValue()){});
    need(bool(target.view), "JIMAO-SOURCE-TEXTURE-VIEW");
}

void SourceRenderer::generateMaterialMips(Texture& source)
{
    // RuntimeMipAtlas/1 is an explicit game Prototype representation of the
    // original generated texture's mip chain. It uses existing L2 attachments;
    // it never creates native handles or extends backend subresource semantics.
    const auto desc = source.object->desc();
    const auto width = desc.extent.width, height = desc.extent.height;
    unsigned atlasHeight = 0;
    core::pmr::Vector<Texture> levels;
    core::pmr::Vector<core::UniquePtr<rhi::DescriptorSet>> bindings;
    for (unsigned w = width, h = height;; w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
        atlasHeight += h + 2;
        if (w == 1 && h == 1)
            break;
    }
    need(width + 2 <= device_.capabilities().computeResources.maxTexture2DDimension
            && atlasHeight <= device_.capabilities().computeResources.maxTexture2DDimension,
        "JIMAO-SOURCE-MIP-ATLAS-EXTENT");
    auto atlas = texture(width + 2, atlasHeight, false, false, false, desc.format);
    const auto& pipeline =
        desc.format == rhi::TextureFormat::Rgba8UnormSrgb ? materialMipSrgb_ : materialMipLinear_;
    auto makeBinding = [&](const Texture& input) {
        auto descriptorCreation1 = arena_->allocateDescriptorSet(
            {"Jimao.Source.MaterialMip", pipeline.layout->desc().descriptorLayouts[0]});
        auto set = (descriptorCreation1 ? std::move(descriptorCreation1).takeValue()
                                        : decltype(std::move(descriptorCreation1).takeValue()){});
        need(bool(set), "JIMAO-SOURCE-MIP-SET");
        check(set->write({0,
            rhi::DescriptorType::SampledTexture,
            input.view->id(),
            rhi::DescriptorResourceKind::TextureView}));
        check(set->write({1,
            rhi::DescriptorType::Sampler,
            source.repeat ? sampler_->id() : postSampler_->id(),
            rhi::DescriptorResourceKind::Sampler}));
        return set;
    };
    bindings.push_back(makeBinding(source));
    auto e = encoder(32 * (unsigned(std::log2(std::max(width, height))) + 1),
        std::uint64_t(width + 2) * atlasHeight * 4 * 16);
    unsigned w = width, h = height;
    while (w != 1 || h != 1) {
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
        levels.push_back(texture(w, h, false, false, source.repeat, desc.format));
        const core::Vec4 reduction{};
        fullscreen(*e, *levels.back().object, pipeline, &reduction, 16, bindings.back().get());
        bindings.push_back(makeBinding(levels.back()));
    }
    transition(*e, *atlas.object, rhi::ResourceState::ColorAttachment);
    unsigned top = 0;
    for (unsigned level = 0; level < bindings.size(); ++level) {
        const auto size = level ? levels[level - 1].object->desc().extent : desc.extent;
        rhi::RenderPassDesc pass;
        pass.label = "Jimao.Source.RuntimeMaterialMipAtlas";
        pass.colorAttachments.push_back({"Jimao.Source.MaterialMipAtlas",
            atlas.object->id(),
            desc.format,
            level ? rhi::LoadOp::Load : rhi::LoadOp::Clear,
            rhi::StoreOp::Store});
        auto p = e->beginRenderPass(pass);
        need(bool(p), "JIMAO-SOURCE-MIP-ATLAS-PASS");
        check(p.value()->setPipeline(*pipeline.object));
        check(p.value()->setViewport(
            {0, float(top), float(size.width + 2), float(size.height + 2), 0, 1}));
        check(p.value()->setScissor({0, int(top), size.width + 2, size.height + 2}));
        check(p.value()->bindDescriptorSet(0, *bindings[level]));
        check(p.value()->bindVertexBuffer(0, *corners_, 0));
        const core::Vec4 gutter{
            float(size.width), float(size.height), 1, source.repeat ? 1.f : 0.f};
        check(p.value()->pushConstants(
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 16, &gutter));
        check(p.value()->draw(6, 1, 0, 0));
        check(p.value()->end());
        top += size.height + 2;
    }
    transition(*e, *atlas.object, rhi::ResourceState::ShaderRead);
    submit(std::move(e));
    source.sampling = {float(width), float(height), float(atlasHeight), source.repeat ? 1.f : 0.f};
    retainedBytes_ += std::uint64_t(width + 2) * atlasHeight * 4;
    source.mipObject = std::move(atlas.object);
    source.mipView = std::move(atlas.view);
}

void SourceRenderer::prepare()
{
    source_.data().validate();
    unsigned mipDescriptorCount = 0;
    for (const auto& texture : source_.data().textures)
        if (texture.materialMipmaps)
            for (unsigned extent = std::max(texture.width, texture.height);; extent /= 2) {
                ++mipDescriptorCount;
                if (extent == 1)
                    break;
            }
    const auto hdrFormat = rhi::TextureFormat::Rgba16Float;
    generator_ =
        pipeline("jimao_generate", 32, 8, false, false, false, rhi::TextureFormat::Rgba8Unorm, 3);
    postLinear_ =
        pipeline("jimao_generate_post", 16, 8, false, false, false, rhi::TextureFormat::Rgba8Unorm);
    postSrgb_ = pipeline(
        "jimao_generate_post", 16, 8, false, false, false, rhi::TextureFormat::Rgba8UnormSrgb);
    sky_ = pipeline("jimao_source_sky", 48, 8, true, false, false, hdrFormat);
    shadow_ =
        pipeline("jimao_shadow", 64, stride, true, false, false, rhi::TextureFormat::Rgba8Unorm);
    postHdr_ = pipeline("jimao_source_post", 64, 8, false, false, false, hdrFormat);
    postPresent_ = pipeline("jimao_source_post", 64, 8, false);
    depthCopy_ = pipeline(
        "jimao_source_depth_copy", 16, 8, false, false, false, rhi::TextureFormat::Rgba8Unorm);
    materialMipLinear_ =
        pipeline("jimao_reflection", 16, 8, false, false, false, rhi::TextureFormat::Rgba8Unorm);
    materialMipSrgb_ = pipeline(
        "jimao_reflection", 16, 8, false, false, false, rhi::TextureFormat::Rgba8UnormSrgb);
    const unsigned count = source_.data().textures.size(),
                   materialCount = source_.data().materials.size();
    const unsigned recipeCount = source_.data().recipes.size();
    const unsigned mipSets = mipDescriptorCount;
    const unsigned sets = materialCount * 2 + recipeCount * 2 + 80 + mipSets;
    auto objectCreation3 =
        device_.createDescriptorArena({"Jimao.Source.Descriptors", sets, sets * 16});
    arena_ = (objectCreation3 ? std::move(objectCreation3).takeValue()
                              : decltype(std::move(objectCreation3).takeValue()){});
    need(bool(arena_), "JIMAO-SOURCE-DESCRIPTOR-ARENA");
    textures_.reserve(count);
    for (unsigned i = 0; i < count; i++) {
        const auto& input = source_.data().textures[i];
        textures_.push_back(texture(input.width, input.height, input.srgb, false, input.repeat));
        if (!input.generated)
            upload(textures_.back(), input.pixels, input.byteCount);
        retainedBytes_ += std::uint64_t(input.width) * input.height * 4;
    }
    for (unsigned i = 0; i < recipeCount; i++) {
        generate(i);
    }
    for (unsigned i = 0; i < count; ++i) {
        const bool mipmaps = source_.data().textures[i].materialMipmaps;
        if (mipmaps)
            generateMaterialMips(textures_[i]);
    }
    const unsigned noiseId = source_.data().noiseTexture;
    need(noiseId < textures_.size(), "JIMAO-SOURCE-SKY-NOISE");
    skySet_ = binding(sky_, textures_[noiseId]);
    const auto extent = system_.extent();
    depth_ = texture(extent.width, extent.height, false, true);
    opaqueDepthBits_ = texture(extent.width, extent.height, false, false);
    retainedBytes_ += std::uint64_t(extent.width) * extent.height * 4;
    auto depthCopySetCreation = arena_->allocateDescriptorSet(
        {"Jimao.SoftDepth.Copy", depthCopy_.layout->desc().descriptorLayouts[0]});
    depthCopySetCreation.status().requireSuccess();
    depthCopySet_ = std::move(depthCopySetCreation).takeValue();
    check(depthCopySet_->write({0,
        rhi::DescriptorType::SampledTexture,
        depth_.view->id(),
        rhi::DescriptorResourceKind::TextureView}));
    shadowSize_ = std::min(unsigned(source_.data().shadowSize),
        device_.capabilities().computeResources.maxTexture2DDimension);
    need(shadowSize_ > 0, "JIMAO-SOURCE-SHADOW-SIZE");
    shadowColor_ = texture(shadowSize_, shadowSize_, false, false);
    shadowDepth_ = texture(shadowSize_, shadowSize_, false, true);
    prepareEnvironment();
    prepareInterior();
    prepareReflection();
    auto bufferCreation1 = device_.createBuffer({"Jimao.Source.Lighting",
        256,
        rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::ShaderRead});
    lightingUniforms_ = (bufferCreation1 ? std::move(bufferCreation1).takeValue()
                                         : decltype(std::move(bufferCreation1).takeValue()){});
    need(bool(lightingUniforms_), "JIMAO-SOURCE-LIGHTING-UNIFORMS");
    materials_.reserve(materialCount);
    for (unsigned i = 0; i < materialCount; i++) {
        const auto& input = source_.data().materials[i];
        Material m;
        m.payload = input.payload.data();
        m.transparent = input.transparent;
        m.depthWrite = input.depthWrite;
        m.additive = input.additive;
        m.effect = input.effect;
        m.effectUniforms = input.effectUniforms.data();
        const unsigned key = input.pipelineState | (m.effect ? 1u << 24 : 0);
        unsigned selected = 0;
        for (; selected < materialPipelines_.size(); selected++)
            if (materialPipelines_[selected].key == key)
                break;
        if (selected == materialPipelines_.size())
            materialPipelines_.push_back({key,
                pipeline(m.effect ? "jimao_source_effect" : "jimao_source",
                    256,
                    stride,
                    true,
                    false,
                    false,
                    hdrFormat,
                    1,
                    input.pipelineState)});
        m.pipelineIndex = selected;
        const auto& pipeline = materialPipelines_[selected].pipeline;
        auto descriptorCreation2 = arena_->allocateDescriptorSet(
            {"Jimao.Source.Material", pipeline.layout->desc().descriptorLayouts[0]});
        m.set = (descriptorCreation2 ? std::move(descriptorCreation2).takeValue()
                                     : decltype(std::move(descriptorCreation2).takeValue()){});
        need(bool(m.set), "JIMAO-SOURCE-MATERIAL-SET");
        if (m.effect) {
            auto bufferCreation2 = device_.createBuffer({"Jimao.Source.EffectUniforms",
                704,
                rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst,
                rhi::MemoryUsage::CpuToGpu,
                rhi::ResourceState::ShaderRead});
            m.uniforms = (bufferCreation2 ? std::move(bufferCreation2).takeValue()
                                          : decltype(std::move(bufferCreation2).takeValue()){});
            need(bool(m.uniforms), "JIMAO-SOURCE-EFFECT-UNIFORMS");
        } else {
            auto bufferCreation3 = device_.createBuffer({"Jimao.Source.MaterialProperties",
                80,
                rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst,
                rhi::MemoryUsage::CpuToGpu,
                rhi::ResourceState::ShaderRead});
            m.uniforms = (bufferCreation3 ? std::move(bufferCreation3).takeValue()
                                          : decltype(std::move(bufferCreation3).takeValue()){});
            need(bool(m.uniforms), "JIMAO-SOURCE-MATERIAL-UNIFORMS");
            std::array<float, 20> properties{};
            std::memcpy(properties.data(), m.payload + 28, 16);
            for (unsigned j = 0; j < 4; ++j)
                std::memcpy(
                    properties.data() + 4 + j * 4, &textures_[input.textures[j]].sampling, 16);
            check(device_.writeBuffer(*m.uniforms, properties.data(), 80));
        }
        auto hasBinding = [&](unsigned index) {
            for (const auto& b : pipeline.layout->desc().descriptorLayouts[0].bindings)
                if (b.binding == index)
                    return true;
            return false;
        };
        for (unsigned j = 0; j < 4; j++) {
            need(input.textures[j] < textures_.size(), "JIMAO-SOURCE-TEXTURE-BINDING");
            if (hasBinding(j))
                check(m.set->write({j,
                    rhi::DescriptorType::SampledTexture,
                    !m.effect && textures_[input.textures[j]].mipView
                        ? textures_[input.textures[j]].mipView->id()
                        : textures_[input.textures[j]].view->id(),
                    rhi::DescriptorResourceKind::TextureView}));
        }
        if (hasBinding(4))
            check(m.set->write({4,
                rhi::DescriptorType::SampledTexture,
                m.effect ? opaqueDepthBits_.view->id() : shadowColor_.view->id(),
                rhi::DescriptorResourceKind::TextureView}));
        if (hasBinding(5))
            check(m.set->write({5,
                rhi::DescriptorType::Sampler,
                sampler_->id(),
                rhi::DescriptorResourceKind::Sampler}));
        check(m.set->write({6,
            rhi::DescriptorType::UniformBuffer,
            m.effect ? m.uniforms->id() : lightingUniforms_->id(),
            rhi::DescriptorResourceKind::Buffer}));
        if (!m.effect) {
            check(m.set->write({7,
                rhi::DescriptorType::SampledTexture,
                environments_[0].view->id(),
                rhi::DescriptorResourceKind::TextureView}));
            check(m.set->write({8,
                rhi::DescriptorType::Sampler,
                postSampler_->id(),
                rhi::DescriptorResourceKind::Sampler}));
            check(m.set->write({9,
                rhi::DescriptorType::UniformBuffer,
                m.uniforms->id(),
                rhi::DescriptorResourceKind::Buffer}));
            check(m.set->write({10,
                rhi::DescriptorType::SampledTexture,
                interior_.targets[0].view->id(),
                rhi::DescriptorResourceKind::TextureView}));
            check(m.set->write({11,
                rhi::DescriptorType::SampledTexture,
                reflectionAtlas_.view->id(),
                rhi::DescriptorResourceKind::TextureView}));
            check(m.set->write({12,
                rhi::DescriptorType::UniformBuffer,
                reflectionUniforms_->id(),
                rhi::DescriptorResourceKind::Buffer}));
            auto descriptorCreation3 = arena_->allocateDescriptorSet(
                {"Jimao.Source.ProbeMaterial", pipeline.layout->desc().descriptorLayouts[0]});
            m.probeSet =
                (descriptorCreation3 ? std::move(descriptorCreation3).takeValue()
                                     : decltype(std::move(descriptorCreation3).takeValue()){});
            need(bool(m.probeSet), "JIMAO-SOURCE-PROBE-MATERIAL-SET");
            for (unsigned j = 0; j < 4; j++)
                check(m.probeSet->write({j,
                    rhi::DescriptorType::SampledTexture,
                    textures_[input.textures[j]].mipView
                        ? textures_[input.textures[j]].mipView->id()
                        : textures_[input.textures[j]].view->id(),
                    rhi::DescriptorResourceKind::TextureView}));
            check(m.probeSet->write({4,
                rhi::DescriptorType::SampledTexture,
                shadowColor_.view->id(),
                rhi::DescriptorResourceKind::TextureView}));
            check(m.probeSet->write({5,
                rhi::DescriptorType::Sampler,
                sampler_->id(),
                rhi::DescriptorResourceKind::Sampler}));
            check(m.probeSet->write({6,
                rhi::DescriptorType::UniformBuffer,
                lightingUniforms_->id(),
                rhi::DescriptorResourceKind::Buffer}));
            check(m.probeSet->write({7,
                rhi::DescriptorType::SampledTexture,
                environments_[0].view->id(),
                rhi::DescriptorResourceKind::TextureView}));
            check(m.probeSet->write({8,
                rhi::DescriptorType::Sampler,
                postSampler_->id(),
                rhi::DescriptorResourceKind::Sampler}));
            check(m.probeSet->write({9,
                rhi::DescriptorType::UniformBuffer,
                m.uniforms->id(),
                rhi::DescriptorResourceKind::Buffer}));
            check(m.probeSet->write({10,
                rhi::DescriptorType::SampledTexture,
                environments_[0].view->id(),
                rhi::DescriptorResourceKind::TextureView}));
            check(m.probeSet->write({11,
                rhi::DescriptorType::SampledTexture,
                environments_[0].view->id(),
                rhi::DescriptorResourceKind::TextureView}));
            check(m.probeSet->write({12,
                rhi::DescriptorType::UniformBuffer,
                reflectionUniforms_->id(),
                rhi::DescriptorResourceKind::Buffer}));
        }
        materials_.push_back(std::move(m));
    }
    const unsigned bucketCount = source_.data().buckets.size();
    buckets_.reserve(bucketCount);
    for (unsigned i = 0; i < bucketCount; i++) {
        const auto& input = source_.data().buckets[i];
        Bucket b;
        b.material = input.material;
        b.capacity = input.capacity;
        b.view = input.view;
        b.planar = input.planar;
        b.castShadow = input.castShadow;
        b.receiveShadow = input.receiveShadow;
        b.sourceIndex = i;
        auto bufferCreation4 = device_.createBuffer({"Jimao.Source.ExactGeometry",
            std::uint64_t(b.capacity) * stride,
            rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu,
            rhi::ResourceState::ShaderRead});
        b.buffer = (bufferCreation4 ? std::move(bufferCreation4).takeValue()
                                    : decltype(std::move(bufferCreation4).takeValue()){});
        need(bool(b.buffer), "JIMAO-SOURCE-GEOMETRY-BUFFER");
        retainedBytes_ += std::uint64_t(b.capacity) * stride;
        buckets_.push_back(std::move(b));
    }
    camera_ = source_.data().camera.data();
    post_ = source_.data().post.data();
    shadowCamera_ = source_.data().shadow.data();
    lighting_ = source_.data().lighting.data();
    reflection_ = source_.data().reflection.data();
    preparePost();
    // References are charged per bind and attachment in PrototypeCommandBatch/3.
    // Each bucket can occur in caster, world and view passes; four material textures and shadow are retained.
    retainedBytes_ = retainedBytes_ * 4
        + std::uint64_t(bucketCount)
            * (6ull * extent.width * extent.height * 8 + shadowSize_ * shadowSize_ * 4ull
                + 768ull * 1024 * 8 + 384ull * 512 * 8)
        + std::uint64_t(postPasses_.size() + reflectionMips_.size() * 2) * extent.width
            * extent.height * 8 * 10
        + 1024 * 1024;
}

void SourceRenderer::prepareEnvironment()
{
    environmentPipeline_ = pipeline(
        "jimao_environment", 128, 24, false, false, false, rhi::TextureFormat::Rgba16Float);
    for (auto& env : environments_)
        env = texture(768, 1024, false, false, false, rhi::TextureFormat::Rgba16Float);
    const unsigned count = source_.data().exterior.geometry.size();
    core::pmr::Vector<unsigned> counts;
    for (unsigned i = 0; i < count; i++) {
        const float* pointer = source_.data().exterior.geometry[i].vertices.data();
        unsigned vertices = 36;
        counts.push_back(vertices);
        auto bufferCreation5 = device_.createBuffer({"Jimao.Source.PMREM.Lod",
            std::uint64_t(vertices) * 24,
            rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu,
            rhi::ResourceState::ShaderRead});
        auto buffer = (bufferCreation5 ? std::move(bufferCreation5).takeValue()
                                       : decltype(std::move(bufferCreation5).takeValue()){});
        need(bool(buffer), "JIMAO-SOURCE-PMREM-GEOMETRY");
        check(device_.writeBuffer(
            *buffer, reinterpret_cast<const void*>(pointer), std::uint64_t(vertices) * 24));
        environmentGeometry_.push_back(std::move(buffer));
    }
    std::array<core::UniquePtr<rhi::DescriptorSet>, 2> sets;
    const unsigned noise = source_.data().noiseTexture;
    for (unsigned i = 0; i < 2; i++) {
        auto descriptorCreation4 = arena_->allocateDescriptorSet(
            {"Jimao.Source.PMREM.Pass", environmentPipeline_.layout->desc().descriptorLayouts[0]});
        sets[i] = (descriptorCreation4 ? std::move(descriptorCreation4).takeValue()
                                       : decltype(std::move(descriptorCreation4).takeValue()){});
        need(bool(sets[i]), "JIMAO-SOURCE-PMREM-SET");
        check(sets[i]->write({0,
            rhi::DescriptorType::SampledTexture,
            environments_[i].view->id(),
            rhi::DescriptorResourceKind::TextureView}));
        check(sets[i]->write({1,
            rhi::DescriptorType::Sampler,
            postSampler_->id(),
            rhi::DescriptorResourceKind::Sampler}));
        check(sets[i]->write({2,
            rhi::DescriptorType::SampledTexture,
            textures_[noise].view->id(),
            rhi::DescriptorResourceKind::TextureView}));
        check(sets[i]->write({3,
            rhi::DescriptorType::Sampler,
            sampler_->id(),
            rhi::DescriptorResourceKind::Sampler}));
    }
    const unsigned passes = source_.data().exterior.passes.size();
    // Each source pass records up to sixteen commands including both transitions.
    const auto noiseExtent = textures_[noise].object->desc().extent;
    const std::uint64_t passInputs =
        std::uint64_t(noiseExtent.width) * noiseExtent.height * 4 + 36 * 24;
    // Two clear/transition sequences (six atlas references), then two transitions,
    // one attachment and one sampled atlas per pass, plus source noise and geometry.
    auto e = encoder((passes + 1) * 16 + 16,
        768ull * 1024 * 8 * (6 + (passes + 1) * 4) + (passes + 1) * passInputs);
    for (auto& env : environments_) {
        transition(*e, *env.object, rhi::ResourceState::ColorAttachment);
        rhi::RenderPassDesc clear;
        clear.colorAttachments.push_back({"Jimao.Source.PMREM.Clear",
            env.object->id(),
            rhi::TextureFormat::Rgba16Float,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store});
        auto p = e->beginRenderPass(clear);
        need(bool(p), "JIMAO-SOURCE-PMREM-CLEAR");
        check(p.value()->end());
        transition(*e, *env.object, rhi::ResourceState::ShaderRead);
    }
    for (unsigned i = 0; i <= passes; i++) {
        std::array<unsigned, 7> input{};
        std::array<float, 32> constants{};
        if (i == 0) {
            input = {0, 0, 0, 0, 0, 768, 512};
            constants[28] = 1.f / 254;
            constants[29] = 8;
            constants[30] = 1.f / 768;
            constants[31] = 1.f / 1024;
        } else {
            const auto& planned = source_.data().exterior.passes[i - 1];
            input = {planned.geometry,
                0,
                planned.target,
                planned.viewport[0],
                planned.viewport[1],
                planned.viewport[2],
                planned.viewport[3]};
            std::memcpy(constants.data(), planned.constants.data(), 128);
        }
        need(input[0] < environmentGeometry_.size() && input[2] < 2, "JIMAO-SOURCE-PMREM-PLAN");
        auto& target = *environments_[input[2]].object;
        transition(*e, target, rhi::ResourceState::ColorAttachment);
        rhi::RenderPassDesc desc;
        desc.colorAttachments.push_back({"Jimao.Source.PMREM",
            target.id(),
            rhi::TextureFormat::Rgba16Float,
            rhi::LoadOp::Load,
            rhi::StoreOp::Store});
        auto p = e->beginRenderPass(desc);
        if (!p)
            throw core::DiagnosticError(p.status().diagnosticId());
        check(p.value()->setPipeline(*environmentPipeline_.object));
        const unsigned top = 1024 - input[4] - input[6];
        check(p.value()->setViewport(
            {float(input[3]), float(top), float(input[5]), float(input[6]), 0, 1}));
        check(p.value()->setScissor({int(input[3]), int(top), input[5], input[6]}));
        check(p.value()->bindVertexBuffer(0, *environmentGeometry_[input[0]], 0));
        check(p.value()->bindDescriptorSet(0, *sets[1 - input[2]]));
        check(p.value()->pushConstants(
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 128, constants.data()));
        check(p.value()->draw(counts[input[0]], 1, 0, 0));
        check(p.value()->end());
        transition(*e, target, rhi::ResourceState::ShaderRead);
    }
    submit(std::move(e));
}

void SourceRenderer::prepareInterior()
{
    environmentDepthPipeline_ =
        pipeline("jimao_environment", 128, 24, true, false, false, rhi::TextureFormat::Rgba16Float);
    for (auto& target : interior_.targets)
        target = texture(384, 512, false, false, false, rhi::TextureFormat::Rgba16Float);
    interior_.depth = texture(384, 512, false, true);
    const unsigned count = source_.data().interior.geometry.size();
    for (unsigned i = 0; i < count; i++) {
        const float* pointer = source_.data().interior.geometry[i].vertices.data();
        auto bufferCreation6 = device_.createBuffer({"Jimao.Source.Interior.Lod",
            36 * 24,
            rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu,
            rhi::ResourceState::ShaderRead});
        auto buffer = (bufferCreation6 ? std::move(bufferCreation6).takeValue()
                                       : decltype(std::move(bufferCreation6).takeValue()){});
        need(bool(buffer), "JIMAO-SOURCE-INTERIOR-GEOMETRY");
        check(device_.writeBuffer(*buffer, reinterpret_cast<const void*>(pointer), 36 * 24));
        interior_.geometry.push_back(std::move(buffer));
    }
    const unsigned noise = source_.data().noiseTexture;
    for (unsigned i = 0; i < 2; i++) {
        auto& set = interior_.sets[i];
        auto descriptorCreation5 =
            arena_->allocateDescriptorSet({"Jimao.Source.Interior.Convolution",
                environmentPipeline_.layout->desc().descriptorLayouts[0]});
        set = (descriptorCreation5 ? std::move(descriptorCreation5).takeValue()
                                   : decltype(std::move(descriptorCreation5).takeValue()){});
        need(bool(set), "JIMAO-SOURCE-INTERIOR-SET");
        check(set->write({0,
            rhi::DescriptorType::SampledTexture,
            interior_.targets[i].view->id(),
            rhi::DescriptorResourceKind::TextureView}));
        check(set->write({1,
            rhi::DescriptorType::Sampler,
            postSampler_->id(),
            rhi::DescriptorResourceKind::Sampler}));
        check(set->write({2,
            rhi::DescriptorType::SampledTexture,
            textures_[noise].view->id(),
            rhi::DescriptorResourceKind::TextureView}));
        check(set->write({3,
            rhi::DescriptorType::Sampler,
            sampler_->id(),
            rhi::DescriptorResourceKind::Sampler}));
    }
}

void SourceRenderer::prepareReflection()
{
    const unsigned w = source_.data().reflectionExtent[0], h = source_.data().reflectionExtent[1];
    unsigned height = 0;
    for (unsigned mw = w, mh = h;; mw = std::max(1u, mw / 2), mh = std::max(1u, mh / 2)) {
        reflectionMips_.push_back(
            texture(mw, mh, false, false, false, rhi::TextureFormat::Rgba16Float));
        height += mh + 2;
        if (mw == 1 && mh == 1)
            break;
    }
    reflectionAtlas_ = texture(w + 2, height, false, false, false, rhi::TextureFormat::Rgba16Float);
    reflectionDepth_ = texture(w, h, false, true);
    auto bufferCreation7 = device_.createBuffer({"Jimao.Source.PlanarUniforms",
        96,
        rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::ShaderRead});
    reflectionUniforms_ = (bufferCreation7 ? std::move(bufferCreation7).takeValue()
                                           : decltype(std::move(bufferCreation7).takeValue()){});
    need(bool(reflectionUniforms_), "JIMAO-SOURCE-PLANAR-UNIFORMS");
    reflectionPipeline_ =
        pipeline("jimao_reflection", 16, 8, false, false, false, rhi::TextureFormat::Rgba16Float);
    for (const auto& mip : reflectionMips_) {
        auto descriptorCreation6 = arena_->allocateDescriptorSet(
            {"Jimao.Source.PlanarMip", reflectionPipeline_.layout->desc().descriptorLayouts[0]});
        auto set = (descriptorCreation6 ? std::move(descriptorCreation6).takeValue()
                                        : decltype(std::move(descriptorCreation6).takeValue()){});
        need(bool(set), "JIMAO-SOURCE-PLANAR-MIP-SET");
        check(set->write({0,
            rhi::DescriptorType::SampledTexture,
            mip.view->id(),
            rhi::DescriptorResourceKind::TextureView}));
        check(set->write({1,
            rhi::DescriptorType::Sampler,
            postSampler_->id(),
            rhi::DescriptorResourceKind::Sampler}));
        reflectionSets_.push_back(std::move(set));
    }
    auto e = encoder(8, std::uint64_t(w + 2) * height * 8 * 3);
    transition(*e, *reflectionAtlas_.object, rhi::ResourceState::ColorAttachment);
    rhi::RenderPassDesc clear;
    clear.colorAttachments.push_back({"Jimao.Source.Planar.Initial",
        reflectionAtlas_.object->id(),
        rhi::TextureFormat::Rgba16Float,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store});
    auto p = e->beginRenderPass(clear);
    need(bool(p), "JIMAO-SOURCE-PLANAR-INITIAL");
    check(p.value()->end());
    transition(*e, *reflectionAtlas_.object, rhi::ResourceState::ShaderRead);
    submit(std::move(e));
}

void SourceRenderer::drawReflection(
    rhi::CommandEncoder& e, const core::Mat4& light, const core::pmr::Vector<Draw>& draws)
{
    const float* camera = reflection_;
    if (camera[55] <= 0)
        return;
    const auto extent = reflectionMips_[0].object->desc().extent;
    need(camera[56] == extent.width && camera[57] == extent.height,
        "JIMAO-SOURCE-PLANAR-RESIZE-REQUIRES-PREPARE");
    core::Mat4 view, projection;
    std::memcpy(view.m.data(), camera, 64);
    std::memcpy(projection.m.data(), camera + 16, 64);
    // Explicit OpenGL [-w,+w] to the engine's [0,+w] clip-depth boundary.
    auto remap = core::Mat4::identity();
    remap.m[10] = .5f;
    remap.m[11] = .5f;
    projection = core::multiply(remap, projection);
    rhi::semantics::applyProjectionYConvention(projection.m.data(), device_.backend());
    const auto vp = core::multiply(projection, view);
    auto& target = *reflectionMips_[0].object;
    transition(e, target, rhi::ResourceState::ColorAttachment);
    transition(e, *reflectionDepth_.object, rhi::ResourceState::DepthAttachment);
    rhi::RenderPassDesc desc;
    desc.label = "Jimao.Source.PlanarWorld";
    desc.colorAttachments.push_back({"Jimao.Source.Planar",
        target.id(),
        rhi::TextureFormat::Rgba16Float,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store});
    desc.hasDepthStencilAttachment = true;
    desc.depthStencilAttachment.target = reflectionDepth_.object->id();
    desc.depthStencilAttachment.format = rhi::TextureFormat::D32Float;
    desc.depthStencilAttachment.depthLoadOp = rhi::LoadOp::Clear;
    desc.depthStencilAttachment.depthStoreOp = rhi::StoreOp::Store;
    auto p = e.beginRenderPass(desc);
    need(bool(p), "JIMAO-SOURCE-PLANAR-PASS");
    auto bind = [&](const Pipeline& pipeline) {
        check(p.value()->setPipeline(*pipeline.object));
        check(p.value()->setViewport({0, 0, float(extent.width), float(extent.height), 0, 1}));
        check(p.value()->setScissor({0, 0, extent.width, extent.height}));
    };
    bind(sky_);
    const float tanX = 1 / std::abs(camera[16]), tanY = 1 / std::abs(camera[21]);
    const core::Vec4 sky[3] = {{view.m[0] * tanX, view.m[1] * tanX, view.m[2] * tanX, 0},
        {view.m[4] * tanY, view.m[5] * tanY, view.m[6] * tanY, 0},
        {-view.m[8], -view.m[9], -view.m[10], camera[35]}};
    check(p.value()->bindDescriptorSet(0, *skySet_));
    check(p.value()->bindVertexBuffer(0, *corners_, 0));
    check(p.value()->pushConstants(
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 48, sky));
    check(p.value()->draw(6, 1, 0, 0));
    for (unsigned i = 0; i < buckets_.size(); i++) {
        const auto& b = buckets_[i];
        if (b.view || !b.planar || !draws[i].count || materials_[b.material].effect)
            continue;
        const auto& m = materials_[b.material];
        bind(materialPipelines_[m.pipelineIndex].pipeline);
        check(p.value()->bindDescriptorSet(0, *m.set));
        check(p.value()->bindVertexBuffer(0, *b.buffer, 0));
        Constants push;
        push.viewProjection = vp;
        push.lightViewProjection = light;
        push.eyeTime = {camera[32], camera[33], camera[34], camera[35]};
        std::memcpy(push.material.data(), m.payload, 112);
        check(p.value()->pushConstants(
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 256, &push));
        check(p.value()->draw(draws[i].count, 1, 0, 0));
    }
    check(p.value()->end());
    transition(e, target, rhi::ResourceState::ShaderRead);
    for (unsigned level = 1; level < reflectionMips_.size(); level++) {
        const core::Vec4 settings{};
        fullscreen(e,
            *reflectionMips_[level].object,
            reflectionPipeline_,
            &settings,
            16,
            reflectionSets_[level - 1].get());
    }
    transition(e, *reflectionAtlas_.object, rhi::ResourceState::ColorAttachment);
    unsigned top = 0;
    for (unsigned level = 0; level < reflectionMips_.size(); level++) {
        const auto size = reflectionMips_[level].object->desc().extent;
        rhi::RenderPassDesc copy;
        copy.colorAttachments.push_back({"Jimao.Source.PlanarMipAtlas",
            reflectionAtlas_.object->id(),
            rhi::TextureFormat::Rgba16Float,
            rhi::LoadOp::Load,
            rhi::StoreOp::Store});
        p = e.beginRenderPass(copy);
        need(bool(p), "JIMAO-SOURCE-PLANAR-ATLAS");
        check(p.value()->setPipeline(*reflectionPipeline_.object));
        check(p.value()->setViewport(
            {0, float(top), float(size.width + 2), float(size.height + 2), 0, 1}));
        check(p.value()->setScissor({0, int(top), size.width + 2, size.height + 2}));
        check(p.value()->bindDescriptorSet(0, *reflectionSets_[level]));
        check(p.value()->bindVertexBuffer(0, *corners_, 0));
        const core::Vec4 settings{float(size.width), float(size.height), 1, 0};
        check(p.value()->pushConstants(
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 16, &settings));
        check(p.value()->draw(6, 1, 0, 0));
        check(p.value()->end());
        top += size.height + 2;
    }
    transition(e, *reflectionAtlas_.object, rhi::ResourceState::ShaderRead);
}

void SourceRenderer::captureInterior(const core::Mat4& light, const core::pmr::Vector<Draw>& draws)
{
    auto e = encoder(unsigned(buckets_.size()) * 12 + 512, retainedBytes_);
    for (auto& target : interior_.targets) {
        transition(*e, *target.object, rhi::ResourceState::ColorAttachment);
        rhi::RenderPassDesc clear;
        clear.colorAttachments.push_back({"Jimao.Source.Interior.Clear",
            target.object->id(),
            rhi::TextureFormat::Rgba16Float,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store});
        auto p = e->beginRenderPass(clear);
        need(bool(p), "JIMAO-SOURCE-INTERIOR-CLEAR");
        check(p.value()->end());
        transition(*e, *target.object, rhi::ResourceState::ShaderRead);
    }
    transition(*e, *interior_.targets[0].object, rhi::ResourceState::ColorAttachment);
    transition(*e, *interior_.depth.object, rhi::ResourceState::DepthAttachment);
    rhi::RenderPassDesc desc;
    desc.label = "Jimao.Source.InteriorProbe";
    desc.colorAttachments.push_back({"Jimao.Source.Interior",
        interior_.targets[0].object->id(),
        rhi::TextureFormat::Rgba16Float,
        rhi::LoadOp::Load,
        rhi::StoreOp::Store});
    desc.hasDepthStencilAttachment = true;
    desc.depthStencilAttachment.target = interior_.depth.object->id();
    desc.depthStencilAttachment.format = rhi::TextureFormat::D32Float;
    desc.depthStencilAttachment.depthLoadOp = rhi::LoadOp::Clear;
    desc.depthStencilAttachment.depthStoreOp = rhi::StoreOp::Store;
    auto p = e->beginRenderPass(desc);
    need(bool(p), "JIMAO-SOURCE-INTERIOR-SKY");
    check(p.value()->setPipeline(*environmentDepthPipeline_.object));
    check(p.value()->setViewport({0, 256, 384, 256, 0, 1}));
    check(p.value()->setScissor({0, 256, 384, 256}));
    std::array<float, 32> sky{};
    sky[28] = 1.f / 126;
    sky[29] = 7;
    sky[30] = 1.f / 384;
    sky[31] = 1.f / 512;
    check(p.value()->bindDescriptorSet(0, *interior_.sets[1]));
    check(p.value()->bindVertexBuffer(0, *interior_.geometry[0], 0));
    check(p.value()->pushConstants(
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 128, sky.data()));
    check(p.value()->draw(36, 1, 0, 0));
    check(p.value()->end());
    desc.depthStencilAttachment.depthLoadOp = rhi::LoadOp::Load;
    need(source_.data().interior.cameras.size() == 6, "JIMAO-SOURCE-INTERIOR-CAMERAS");
    submit(std::move(e));
    for (unsigned face = 0; face < 6; face++) {
        e = encoder(unsigned(buckets_.size()) * 12 + 512, retainedBytes_);
        std::array<unsigned, 5> input{};
        const auto& plannedCamera = source_.data().interior.cameras[face];
        input = {0,
            plannedCamera.viewport[0],
            plannedCamera.viewport[1],
            plannedCamera.viewport[2],
            plannedCamera.viewport[3]};
        const float* camera = plannedCamera.constants.data();
        core::Mat4 view;
        std::memcpy(view.m.data(), camera, 64);
        auto projection = core::perspectiveRightHanded(90, 1, .15f, 300);
        rhi::semantics::applyProjectionYConvention(projection.m.data(), device_.backend());
        const auto vp = core::multiply(projection, view);
        p = e->beginRenderPass(desc);
        need(bool(p), "JIMAO-SOURCE-INTERIOR-FACE");
        for (unsigned i = 0; i < buckets_.size(); i++) {
            const auto& b = buckets_[i];
            if (b.view || !draws[i].count || materials_[b.material].effect)
                continue;
            const auto& m = materials_[b.material];
            const auto& pipeline = materialPipelines_[m.pipelineIndex].pipeline;
            check(p.value()->setPipeline(*pipeline.object));
            const unsigned top = 512 - input[2] - input[4];
            check(p.value()->setViewport(
                {float(input[1]), float(top), float(input[3]), float(input[4]), 0, 1}));
            check(p.value()->setScissor({int(input[1]), int(top), input[3], input[4]}));
            check(p.value()->bindDescriptorSet(0, *m.probeSet));
            check(p.value()->bindVertexBuffer(0, *b.buffer, 0));
            Constants push;
            push.viewProjection = vp;
            push.lightViewProjection = light;
            push.eyeTime = {camera[16], camera[17], camera[18], 0};
            std::memcpy(push.material.data(), m.payload, 112);
            // Probe capture samples the exterior environment, avoiding recursive feedback.
            push.material[27] = 2;
            check(p.value()->pushConstants(
                rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 256, &push));
            check(p.value()->draw(draws[i].count, 1, 0, 0));
        }
        check(p.value()->end());
        submit(std::move(e));
    }
    e = encoder(512, retainedBytes_);
    transition(*e, *interior_.targets[0].object, rhi::ResourceState::ShaderRead);
    const unsigned passes = source_.data().interior.passes.size();
    for (unsigned i = 0; i < passes; i++) {
        std::array<unsigned, 7> input{};
        const auto& planned = source_.data().interior.passes[i];
        input = {planned.geometry,
            0,
            planned.target,
            planned.viewport[0],
            planned.viewport[1],
            planned.viewport[2],
            planned.viewport[3]};
        auto& target = *interior_.targets[input[2]].object;
        transition(*e, target, rhi::ResourceState::ColorAttachment);
        rhi::RenderPassDesc blur;
        blur.colorAttachments.push_back({"Jimao.Source.Interior.PMREM",
            target.id(),
            rhi::TextureFormat::Rgba16Float,
            rhi::LoadOp::Load,
            rhi::StoreOp::Store});
        p = e->beginRenderPass(blur);
        need(bool(p), "JIMAO-SOURCE-INTERIOR-BLUR");
        check(p.value()->setPipeline(*environmentPipeline_.object));
        const unsigned top = 512 - input[4] - input[6];
        check(p.value()->setViewport(
            {float(input[3]), float(top), float(input[5]), float(input[6]), 0, 1}));
        check(p.value()->setScissor({int(input[3]), int(top), input[5], input[6]}));
        check(p.value()->bindDescriptorSet(0, *interior_.sets[1 - input[2]]));
        check(p.value()->bindVertexBuffer(0, *interior_.geometry[input[0]], 0));
        check(p.value()->pushConstants(rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
            0,
            128,
            planned.constants.data()));
        check(p.value()->draw(36, 1, 0, 0));
        check(p.value()->end());
        transition(*e, target, rhi::ResourceState::ShaderRead);
    }
    submit(std::move(e));
}

void SourceRenderer::preparePost()
{
    const auto extent = system_.extent();
    const unsigned w = extent.width, h = extent.height, hw = (w + 1) / 2, hh = (h + 1) / 2;
    auto hdr = [&](unsigned width, unsigned height) {
        return texture(width, height, false, false, false, rhi::TextureFormat::Rgba16Float);
    };
    hdr_ = hdr(w, h);
    scene_ = hdr(w, h);
    motion_ = hdr(w, h);
    ldr_ = hdr(w, h);
    depthHalf_ = hdr(hw, hh);
    aoA_ = hdr(hw, hh);
    aoB_ = hdr(hw, hh);
    volA_ = hdr(hw, hh);
    volB_ = hdr(hw, hh);
    unsigned dw = hw, dh = hh;
    for (unsigned i = 0; i < 6; i++) {
        down_[i] = hdr(dw, dh);
        if (i < 5)
            up_[i] = hdr(dw, dh);
        dw = std::max(2u, dw / 2);
        dh = std::max(2u, dh / 2);
    }
    streakA_ = hdr(down_[2].object->desc().extent.width, down_[2].object->desc().extent.height);
    streakB_ = hdr(streakA_.object->desc().extent.width, streakA_.object->desc().extent.height);
    dirt_ = hdr(512, 288);
    adapt_[0] = hdr(1, 1);
    adapt_[1] = hdr(1, 1);
    auto bufferCreation8 = device_.createBuffer({"Jimao.Source.PostUniforms",
        512,
        rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::ShaderRead});
    postUniforms_ = (bufferCreation8 ? std::move(bufferCreation8).takeValue()
                                     : decltype(std::move(bufferCreation8).takeValue()){});
    need(bool(postUniforms_), "JIMAO-SOURCE-POST-UNIFORMS");
    const auto whiteId = source_.data().whiteTexture;
    const auto noiseId = source_.data().noiseTexture;
    auto add = [&](unsigned kind,
                   Texture* target,
                   std::array<const Texture*, 8> inputs,
                   core::Vec4 dimensions,
                   core::Vec4 direction = {},
                   core::Vec4 settings = {},
                   core::Vec4 options = {},
                   unsigned parity = 2) {
        PostPass pass;
        pass.target = target;
        pass.parity = parity;
        settings.x = float(kind);
        pass.constants = {settings, dimensions, direction, options};
        auto descriptorCreation7 = arena_->allocateDescriptorSet(
            {"Jimao.Source.PostPass", postHdr_.layout->desc().descriptorLayouts[0]});
        pass.set = (descriptorCreation7 ? std::move(descriptorCreation7).takeValue()
                                        : decltype(std::move(descriptorCreation7).takeValue()){});
        need(bool(pass.set), "JIMAO-SOURCE-POST-SET");
        for (unsigned j = 0; j < 8; j++) {
            const Texture* input = j == 2 ? &depth_ : inputs[j] ? inputs[j] : &textures_[whiteId];
            need(!target || input->object.get() != target->object.get(),
                "JIMAO-SOURCE-POST-FEEDBACK");
            check(pass.set->write({j,
                rhi::DescriptorType::SampledTexture,
                input->view->id(),
                rhi::DescriptorResourceKind::TextureView}));
        }
        check(pass.set->write({8,
            rhi::DescriptorType::Sampler,
            postSampler_->id(),
            rhi::DescriptorResourceKind::Sampler}));
        check(pass.set->write({9,
            rhi::DescriptorType::UniformBuffer,
            postUniforms_->id(),
            rhi::DescriptorResourceKind::Buffer}));
        postPasses_.push_back(std::move(pass));
    };
    const core::Vec4 half{1.f / hw, 1.f / hh, float(hw), float(hh)},
        full{1.f / w, 1.f / h, float(hw), float(hh)};
    add(9,
        &dirt_,
        {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &textures_[noiseId]},
        {1.f / 512, 1.f / 288, 0, 0});
    add(0, &depthHalf_, {}, half);
    add(1, &aoA_, {nullptr, nullptr, nullptr, &depthHalf_}, half, {}, {}, {.9f, 1.6f, .95f, 0});
    add(3,
        &aoB_,
        {&aoA_, nullptr, nullptr, &depthHalf_},
        half,
        {1.f / hw, 0, 0, 0},
        {0, 0, .04f, 0});
    add(3,
        &aoA_,
        {&aoB_, nullptr, nullptr, &depthHalf_},
        half,
        {0, 1.f / hh, 0, 0},
        {0, 0, .04f, 0});
    add(2,
        &volA_,
        {nullptr, nullptr, nullptr, &depthHalf_, nullptr, nullptr, nullptr, &shadowColor_},
        half,
        {0, 0, 1, 0});
    add(3,
        &volB_,
        {&volA_, nullptr, nullptr, &depthHalf_},
        half,
        {1.f / hw, 0, 0, 0},
        {0, 0, .30f, 0});
    add(3,
        &volA_,
        {&volB_, nullptr, nullptr, &depthHalf_},
        half,
        {0, 1.f / hh, 0, 0},
        {0, 0, .30f, 0});
    add(4,
        &scene_,
        {&hdr_, nullptr, nullptr, &depthHalf_, &aoA_, &volA_, &adapt_[0]},
        full,
        {},
        {},
        {.9f, 1.6f, .95f, 0});
    add(12, &motion_, {&scene_}, full);
    Texture* input = &motion_;
    for (unsigned i = 0; i < 6; i++) {
        const auto e = input->object->desc().extent;
        add(5,
            &down_[i],
            {input},
            {1.f / e.width, 1.f / e.height, 0, 0},
            {},
            {0, i == 0 ? 1.f : 0.f, 0, 0});
        input = &down_[i];
    }
    input = &down_[5];
    for (int i = 4; i >= 0; i--) {
        const auto e = input->object->desc().extent;
        add(6,
            &up_[i],
            {input, &down_[i]},
            {1.f / e.width, 1.f / e.height, 0, 0},
            {},
            {0, 0, 0, .62f});
        input = &up_[i];
    }
    add(7,
        &streakA_,
        {&down_[2]},
        full,
        {1.5f / streakA_.object->desc().extent.width, 0, 0, 0},
        {},
        {0, 0, 0, 2.2f});
    add(7, &streakB_, {&streakA_}, full, {5.f / streakA_.object->desc().extent.width, 0, 0, 0});
    for (unsigned parity = 0; parity < 2; parity++) {
        add(8, &adapt_[1 - parity], {&adapt_[parity], &down_[5]}, full, {}, {}, {}, parity);
        add(10,
            &ldr_,
            {&motion_, &up_[0], nullptr, &down_[1], &streakB_, &dirt_, &adapt_[1 - parity]},
            full,
            {},
            {},
            {},
            parity);
    }
    add(11, nullptr, {&ldr_}, full);
    core::pmr::Vector<Texture*> initialized;
    std::uint64_t initBytes = 0;
    for (auto& pass : postPasses_)
        if (pass.target
            && std::find(initialized.begin(), initialized.end(), pass.target)
                == initialized.end()) {
            initialized.push_back(pass.target);
            const auto e = pass.target->object->desc().extent;
            initBytes += std::uint64_t(e.width) * e.height * 8;
        }
    auto e = encoder(unsigned(initialized.size()) * 4 + 8, initBytes * 4 + 4096);
    for (auto* target : initialized) {
        transition(*e, *target->object, rhi::ResourceState::ColorAttachment);
        rhi::RenderPassDesc desc;
        desc.label = "Jimao.Source.PostHistory.Initialization";
        desc.colorAttachments.push_back({"Jimao.Source.PostHistory",
            target->object->id(),
            target->object->desc().format,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store});
        if (target == &aoA_ || target == &aoB_)
            desc.colorAttachments[0].clearColor = {1, 1, 1, 1};
        auto pass = e->beginRenderPass(desc);
        need(bool(pass), "JIMAO-SOURCE-POST-INITIALIZATION");
        check(pass.value()->end());
        transition(*e, *target->object, rhi::ResourceState::ShaderRead);
    }
    submit(std::move(e));
}

void SourceRenderer::runPost(
    rhi::CommandEncoder& encoder, rhi::GpuTexture& present, const core::Mat4& light)
{
    std::array<float, 128> uniforms;
    std::memcpy(uniforms.data(), reinterpret_cast<const void*>(post_), sizeof(uniforms));
    core::Mat4 textureSpace = core::Mat4::identity();
    textureSpace.m[0] = .5f;
    textureSpace.m[3] = .5f;
    textureSpace.m[5] = .5f;
    textureSpace.m[7] = .5f;
    const auto shadow = core::multiply(textureSpace, light);
    std::memcpy(uniforms.data(), shadow.m.data(), 64);
    check(device_.writeBuffer(*postUniforms_, uniforms.data(), sizeof(uniforms)));
    for (auto& pass : postPasses_) {
        if (pass.parity != 2 && pass.parity != (frame_ % 2))
            continue;
        if (pass.constants[0].x == 9 && frame_ != 0)
            continue;
        if (pass.constants[0].x == 1 && uniforms[81] < .5f)
            continue;
        if (pass.constants[0].x == 2 && uniforms[82] < .5f)
            continue;
        auto& target = pass.target ? *pass.target->object : present;
        fullscreen(encoder,
            target,
            pass.target ? postHdr_ : postPresent_,
            pass.constants.data(),
            64,
            pass.set.get());
    }
}

void SourceRenderer::draw()
{
    if (completion_) {
        const auto observed = completion_->poll();
        check(observed.status);
        if (observed.state == rhi::GpuCompletionState::Failed)
            throw core::DiagnosticError("JIMAO-SOURCE-COMPLETION-FAILED");
        if (observed.state == rhi::GpuCompletionState::Pending)
            return;
    }
    completion_.reset();
    pending_.reset();
    pendingEncoder_.reset();

    source_.step();
    for (auto& material : materials_)
        check(device_.writeBuffer(*material.uniforms,
            material.effect ? material.effectUniforms : material.payload + 28,
            material.effect ? 704 : 16));
    check(device_.writeBuffer(*lightingUniforms_, lighting_, 256));
    std::array<float, 24> reflectionFrame{};
    std::memcpy(reflectionFrame.data(), reflection_ + 36, 96);
    reflectionFrame[22] = float(reflectionAtlas_.object->desc().extent.width);
    reflectionFrame[23] = float(reflectionAtlas_.object->desc().extent.height);
    check(device_.writeBuffer(*reflectionUniforms_, reflectionFrame.data(), 96));
    const float* camera = camera_;
    const auto extent = system_.extent();
    core::pmr::Vector<Draw> draws;
    draws.resize(buckets_.size());
    for (unsigned i = 0; i < buckets_.size(); i++) {

        const auto& sourceBucket = source_.data().buckets[i];
        draws[i] = {sourceBucket.vertices, sourceBucket.count, sourceBucket.dirty};
        need(draws[i].count <= buckets_[i].capacity, "JIMAO-SOURCE-VERTEX-ADMISSION");
        if (draws[i].count && (draws[i].dirty || frame_ == 0))
            check(device_.writeBuffer(
                *buckets_[i].buffer, draws[i].vertices, std::uint64_t(draws[i].count) * stride));
    }
    const float* shadowCamera = shadowCamera_;
    auto lightProjection =
        core::orthographicRightHanded((shadowCamera[17] - shadowCamera[16]) * .5f,
            (shadowCamera[19] - shadowCamera[18]) * .5f,
            shadowCamera[20],
            shadowCamera[21]);
    lightProjection.m[3] =
        -(shadowCamera[17] + shadowCamera[16]) / (shadowCamera[17] - shadowCamera[16]);
    lightProjection.m[7] =
        -(shadowCamera[19] + shadowCamera[18]) / (shadowCamera[19] - shadowCamera[18]);
    rhi::semantics::applyProjectionYConvention(lightProjection.m.data(), device_.backend());
    core::Mat4 lightView;
    std::memcpy(lightView.m.data(), shadowCamera, 64);
    const auto light = core::multiply(lightProjection, lightView);
    if (frame_ == 0)
        captureInterior(light, draws);
    auto e = encoder(unsigned(buckets_.size()) * 20 + 512, retainedBytes_);
    const bool updateShadow =
        frame_ == 0 || (frame_ & 1) == 0 || source_.data().updateShadowEveryFrame;
    if (updateShadow) {
        transition(*e, *shadowColor_.object, rhi::ResourceState::ColorAttachment);
        transition(*e, *shadowDepth_.object, rhi::ResourceState::DepthAttachment);
        rhi::RenderPassDesc shadow;
        shadow.label = "Jimao.Source.ExactCaster";
        shadow.colorAttachments.push_back({"Jimao.Source.ShadowRG16",
            shadowColor_.object->id(),
            rhi::TextureFormat::Rgba8Unorm,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store});
        shadow.colorAttachments[0].clearColor = {1, 1, 0, 1};
        shadow.hasDepthStencilAttachment = true;
        shadow.depthStencilAttachment.target = shadowDepth_.object->id();
        shadow.depthStencilAttachment.format = rhi::TextureFormat::D32Float;
        shadow.depthStencilAttachment.depthLoadOp = rhi::LoadOp::Clear;
        shadow.depthStencilAttachment.depthStoreOp = rhi::StoreOp::Store;
        auto caster = e->beginRenderPass(shadow);
        need(bool(caster), "JIMAO-SOURCE-CASTER-PASS");
        check(caster.value()->setPipeline(*shadow_.object));
        check(caster.value()->setViewport({0, 0, float(shadowSize_), float(shadowSize_), 0, 1}));
        check(caster.value()->setScissor({0, 0, shadowSize_, shadowSize_}));
        check(caster.value()->pushConstants(
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 64, &light));
        for (unsigned i = 0; i < buckets_.size(); i++)
            if (!buckets_[i].view && buckets_[i].castShadow && draws[i].count
                && !materials_[buckets_[i].material].transparent
                && !materials_[buckets_[i].material].effect) {
                check(caster.value()->bindVertexBuffer(0, *buckets_[i].buffer, 0));
                check(caster.value()->draw(draws[i].count, 1, 0, 0));
            }
        check(caster.value()->end());
        transition(*e, *shadowColor_.object, rhi::ResourceState::ShaderRead);
    }
    drawReflection(*e, light, draws);
    // Separate offscreen and presentation workloads keep each command encoder within
    // the declared push-upload capacity. Prototype waits retire retained resources
    // before reuse; no acquired canvas image may survive an asynchronous wait.
    submit(std::move(e), true);
    e = encoder(unsigned(buckets_.size()) * 20 + 512, retainedBytes_);
    auto frame = system_.swapchain()->acquireNextFrame();
    check(frame);
    auto image = system_.swapchain()->acquiredImage(frame);
    check(image);
    transition(*e, *hdr_.object, rhi::ResourceState::ColorAttachment);
    transition(*e, *depth_.object, rhi::ResourceState::DepthAttachment);
    rhi::RenderPassDesc desc;
    desc.label = "Jimao.Source.Harbor";
    desc.colorAttachments.push_back({"Jimao.Source.Color",
        hdr_.object->id(),
        hdr_.object->desc().format,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store});
    desc.colorAttachments[0].clearColor = {.22f, .27f, .32f, 1};
    desc.hasDepthStencilAttachment = true;
    desc.depthStencilAttachment.target = depth_.object->id();
    desc.depthStencilAttachment.format = rhi::TextureFormat::D32Float;
    desc.depthStencilAttachment.depthLoadOp = rhi::LoadOp::Clear;
    desc.depthStencilAttachment.depthStoreOp = rhi::StoreOp::Store;
    auto pass = e->beginRenderPass(desc);
    need(bool(pass), "JIMAO-SOURCE-WORLD-PASS");
    auto bind = [&](const Pipeline& p) {
        check(pass.value()->setPipeline(*p.object));
        check(pass.value()->setViewport({0, 0, float(extent.width), float(extent.height), 0, 1}));
        check(pass.value()->setScissor({0, 0, extent.width, extent.height}));
    };
    bind(sky_);
    const float tangent = std::tan(camera[36] * 3.14159265f / 360);
    const core::Vec4 sky[3] = {{camera[0] * tangent * camera[38],
                                   camera[1] * tangent * camera[38],
                                   camera[2] * tangent * camera[38],
                                   camera[44]},
        {camera[4] * tangent, camera[5] * tangent, camera[6] * tangent, 0},
        {-camera[8], -camera[9], -camera[10], camera[35]}};
    check(pass.value()->bindDescriptorSet(0, *skySet_));
    check(pass.value()->bindVertexBuffer(0, *corners_, 0));
    check(pass.value()->pushConstants(
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 48, sky));
    check(pass.value()->draw(6, 1, 0, 0));
    check(pass.value()->end());
    desc.colorAttachments[0].loadOp = rhi::LoadOp::Load;
    desc.depthStencilAttachment.depthLoadOp = rhi::LoadOp::Load;
    bool view = false, depthCopied = false;
    pass = e->beginRenderPass(desc);
    need(bool(pass), "JIMAO-SOURCE-WORLD-GEOMETRY");
    for (unsigned i = 0; i < buckets_.size(); i++) {
        const auto& b = buckets_[i];
        if (!draws[i].count)
            continue;
        const auto& material = materials_[b.material];
        if (!depthCopied && (b.view || material.transparent)) {
            check(pass.value()->end());
            transition(*e, *depth_.object, rhi::ResourceState::ShaderRead);
            const core::Vec4 copyExtent{float(extent.width), float(extent.height), 0, 0};
            fullscreen(*e,
                *opaqueDepthBits_.object,
                depthCopy_,
                &copyExtent,
                sizeof(copyExtent),
                depthCopySet_.get());
            transition(*e, *depth_.object, rhi::ResourceState::DepthAttachment);
            pass = e->beginRenderPass(desc);
            need(bool(pass), "JIMAO-SOFT-DEPTH-RESUME");
            depthCopied = true;
        }
        if (b.view && !view) {
            check(pass.value()->end());
            desc.label = "Jimao.Source.PAC9";
            desc.depthStencilAttachment.depthLoadOp = rhi::LoadOp::Load;
            pass = e->beginRenderPass(desc);
            need(bool(pass), "JIMAO-SOURCE-WEAPON-PASS");
            view = true;
        }
        const auto& pipeline = materialPipelines_[material.pipelineIndex].pipeline;
        bind(pipeline);
        check(pass.value()->bindDescriptorSet(0, *material.set));
        check(pass.value()->bindVertexBuffer(0, *b.buffer, 0));
        check(pass.value()->setViewport(
            {0, 0, float(extent.width), float(extent.height), 0, view ? .05f : 1.f}));
        Constants push;
        auto projection = core::perspectiveRightHanded(
            camera[view ? 37 : 36], camera[38], view ? .01f : .08f, view ? 10.f : 900.f);
        rhi::semantics::applyProjectionYConvention(projection.m.data(), device_.backend());
        core::Mat4 matrix;
        std::memcpy(matrix.m.data(), camera + (view ? 16 : 0), 64);
        push.viewProjection = core::multiply(projection, matrix);
        push.lightViewProjection = light;
        push.eyeTime = {camera[32], camera[33], camera[34], camera[35]};
        std::memcpy(push.material.data(), material.payload, 112);
        push.material[27] = view ? -(camera[43] + .000001f) : b.receiveShadow ? camera[43] : 3;
        check(pass.value()->pushConstants(
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, sizeof(push), &push));
        check(pass.value()->draw(draws[i].count, 1, 0, 0));
    }
    check(pass.value()->end());
    transition(*e, *hdr_.object, rhi::ResourceState::ShaderRead);
    transition(*e, *depth_.object, rhi::ResourceState::ShaderRead);
    runPost(*e, *image.texture, light);
    transition(*e, *image.texture, rhi::ResourceState::Present);
    // The exact accepted completion is retained and passed to presentation.
    submit(std::move(e), false);
    check(system_.swapchain()->present(frame, {completion_}));
    ++frame_;

    // clang-format off
EM_ASM({Module.jimaoSourceFrames=$0;},frame_)
    // clang-format on
    ;
}
} // namespace arp::jimao
