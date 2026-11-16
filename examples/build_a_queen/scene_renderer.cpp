#include "scene_renderer.h"

#include "assets/glb_static_mesh_importer.h"
#include "core/encoding/yaml_contract.h"
#include "core/math/math.h"
#include "hud_renderer.h"
#include "renderer/mesh/gpu_skinning_contract.h"
#include "renderer/renderer_common.h"
#include "rhi/semantics/render_target_coordinates.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>

namespace arp::build_a_queen {
namespace {

constexpr std::array<core::Vec4, 5> kStyleColors{{
    {0.92f, 0.18f, 0.42f, 1.0f},
    {0.12f, 0.62f, 0.84f, 1.0f},
    {0.44f, 0.76f, 0.18f, 1.0f},
    {0.52f, 0.30f, 0.84f, 1.0f},
    {0.96f, 0.64f, 0.12f, 1.0f},
}};
constexpr core::Vec4 kTrackColor{0.98f, 0.89f, 0.94f, 1.0f};
constexpr core::Vec4 kTrackEdgeColor{0.86f, 0.42f, 0.66f, 1.0f};
constexpr core::Vec4 kWhite{1.0f, 0.98f, 1.0f, 1.0f};
constexpr core::Vec3 kLightDirection{0.42f, 0.78f, -0.46f};
constexpr float kPi = 3.14159265358979323846f;

renderer::RendererResult fail(const char* diagnostic)
{
    return {false, diagnostic};
}

core::Vec3 add(core::Vec3 lhs, core::Vec3 rhs)
{
    return {lhs.x + rhs.x, lhs.y + rhs.y, lhs.z + rhs.z};
}

core::Vec3 multiply(core::Vec3 value, float scale)
{
    return {value.x * scale, value.y * scale, value.z * scale};
}

} // namespace

SceneRenderer::FrameSlot::FrameSlot()
    : playerAppearanceVertices(&core::defaultCpuMemoryResource()),
      targetAppearanceVertices(&core::defaultCpuMemoryResource())
{}

SceneRenderer::SceneRenderer(rhi::GpuDevice& device) : device_(device)
{
    slots_.reserve(kFrameSlots);
}

SceneRenderer::~SceneRenderer()
{
    for (auto& slot : slots_)
        if (slot.pending)
            slot.completion->wait().requireSuccess();
}

renderer::RendererResult SceneRenderer::create(const core::pmr::String& shaderPath,
    const core::pmr::String& characterDirectory,
    rhi::TextureFormat colorFormat,
    rhi::Extent2D extent)
{
    return createImpl(shaderPath, characterDirectory, nullptr, colorFormat, extent);
}

renderer::RendererResult SceneRenderer::create(const core::pmr::String& shaderPath,
    const CharacterSources& sources,
    rhi::TextureFormat colorFormat,
    rhi::Extent2D extent)
{
    return createImpl(shaderPath, {}, &sources, colorFormat, extent);
}

renderer::RendererResult SceneRenderer::create(const NativeShaderSources& shaders,
    const CharacterSources& sources,
    rhi::TextureFormat colorFormat,
    rhi::Extent2D extent)
{
    if (!shaders.valid())
        return fail("ARP-QUEEN-SHADER-SOURCES-INCOMPLETE");
    return createImpl("queen_scene.slang", {}, &sources, colorFormat, extent, &shaders);
}

renderer::RendererResult SceneRenderer::createImpl(const core::pmr::String& shaderPath,
    const core::pmr::String& characterDirectory,
    const CharacterSources* sources,
    rhi::TextureFormat colorFormat,
    rhi::Extent2D extent,
    const NativeShaderSources* shaders)
{
    if (pipeline_ || shaderPath.empty() || colorFormat == rhi::TextureFormat::Unknown
        || extent.width == 0 || extent.height == 0)
        return fail("ARP-QUEEN-3D-RENDERER-CONFIG");
    if (device_.backend() == rhi::Backend::Null)
        return fail("ARP-QUEEN-3D-NULL-VALIDATOR-ONLY");
    const auto preparePackage = [&](rhi::ShaderPackageDesc& output,
                                    std::size_t index,
                                    const core::pmr::String& label,
                                    const core::pmr::String& path,
                                    std::uint32_t bytes) {
        if (shaders) {
            renderer::ShaderPackagePreparationDesc preparation;
            preparation.publication = NativeShaderSources::publications[index];
            preparation.prepared = shaders->programs[index];
            return renderer::detail::prepareGraphicsShaderPackage(
                output, label, path, bytes, preparation);
        }
        output = renderer::detail::makeGraphicsShaderPackage(label, path, bytes);
        return renderer::detail::validateGeneratedReflectionHydration(output);
    };
    const auto content = sources ? createContent(*sources) : createContent(characterDirectory);
    if (!content.success)
        return content;
    const auto& capabilities = device_.capabilities();
    if (!capabilities.core.graphics)
        return fail("ARP-QUEEN-3D-EXECUTION-CAPABILITY");

    colorFormat_ = colorFormat;
    rhi::DescriptorLayoutDesc shadowReceiverLayout;
    shadowReceiverLayout.name = "QueenShadowReceiverSet";
    rhi::DescriptorBindingDesc shadowTextureBinding{
        0u, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment};
    shadowTextureBinding.depthTexture = true;
    shadowReceiverLayout.bindings.push_back(shadowTextureBinding);
    rhi::DescriptorBindingDesc shadowSamplerBinding{
        1u, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment};
    shadowSamplerBinding.sampledTextureFilterable = false;
    shadowReceiverLayout.bindings.push_back(shadowSamplerBinding);
    rhi::PipelineLayoutDesc layoutDesc;
    extent_ = extent;
    layoutDesc.descriptorLayouts.push_back(shadowReceiverLayout);
    layoutDesc.pushConstantRanges.push_back(
        {rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, sizeof(core::Mat4) * 2u});
    layoutDesc.descriptorSets.push_back({0u, shadowReceiverLayout.name});
    auto objectCreation0 = device_.createPipelineLayout(layoutDesc);
    layout_ = (objectCreation0 ? std::move(objectCreation0).takeValue()
                               : decltype(std::move(objectCreation0).takeValue()){});
    if (!layout_)
        return fail("ARP-QUEEN-3D-PIPELINE-LAYOUT");

    const auto preparedProgram0 = preparePackage(shaderPackage_,
        0,
        core::pmr::String("BuildAQueen3D", &core::defaultCpuMemoryResource()),
        shaderPath,
        sizeof(core::Mat4) * 2u);
    if (!preparedProgram0.success)
        return preparedProgram0;
    if (!shaderPackage_.generatedReflectionHydrated
        || shaderPackage_.reflection.pushConstantByteCount != sizeof(core::Mat4) * 2u)
        return fail("ARP-QUEEN-3D-SHADER-REFLECTION");
    shaderPackage_.reflection.descriptorBindings.push_back({0u,
        0u,
        rhi::DescriptorType::SampledTexture,
        rhi::ShaderStage::Fragment,
        1u,
        UINT32_MAX,
        true});
    shaderPackage_.reflection.descriptorBindings.push_back(
        {0u, 1u, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment, 1u});

    auto pipelineDesc = renderer::detail::makeRenderPipelineDesc(
        core::pmr::String("BuildAQueen3D", &core::defaultCpuMemoryResource()),
        *layout_,
        shaderPackage_,
        colorFormat_,
        extent_);
    pipelineDesc.hasViewport = false;
    pipelineDesc.hasScissor = false;
    pipelineDesc.dynamicViewportScissor = true;
    pipelineDesc.cullMode = rhi::CullMode::None;
    pipelineDesc.frontFace = rhi::FrontFace::CounterClockwise;
    pipelineDesc.topology = rhi::PrimitiveTopology::TriangleList;
    pipelineDesc.depthFormat = rhi::TextureFormat::D32Float;
    pipelineDesc.depthStencil = {rhi::TextureFormat::D32Float,
        true,
        true,
        rhi::CompareOp::LessEqual,
        false,
        {},
        {},
        0xffu,
        0xffu,
        false,
        0.0f,
        0.0f,
        0.0f};
    rhi::ColorTargetState color;
    color.format = colorFormat_;
    color.blendEnabled = false;
    color.writeMask = rhi::ColorWriteMask::All;
    pipelineDesc.colorTargets.push_back(color);
    rhi::VertexBufferLayoutDesc stream;
    stream.slot = 0;
    stream.strideBytes = sizeof(Vertex);
    stream.attributes.push_back({0, offsetof(Vertex, position), rhi::VertexFormat::Float32x3});
    stream.attributes.push_back({1, offsetof(Vertex, normal), rhi::VertexFormat::Float32x3});
    stream.attributes.push_back({2, offsetof(Vertex, color), rhi::VertexFormat::Float32x4});
    pipelineDesc.vertexBuffers.push_back(std::move(stream));
    auto objectCreation1 = device_.createRenderPipeline(pipelineDesc);
    pipeline_ = (objectCreation1 ? std::move(objectCreation1).takeValue()
                                 : decltype(std::move(objectCreation1).takeValue()){});
    if (!pipeline_)
        return fail("ARP-QUEEN-3D-PIPELINE");

    core::pmr::String skyShaderPath = shaderPath;
    const auto sceneShaderName = skyShaderPath.find("queen_scene");
    if (sceneShaderName == core::pmr::String::npos)
        return fail("ARP-QUEEN-3D-SKY-SHADER-PATH");
    skyShaderPath.replace(sceneShaderName, 11u, "queen_sky");
    rhi::PipelineLayoutDesc skyLayoutDesc;
    auto objectCreation2 = device_.createPipelineLayout(skyLayoutDesc);
    skyLayout_ = (objectCreation2 ? std::move(objectCreation2).takeValue()
                                  : decltype(std::move(objectCreation2).takeValue()){});
    if (!skyLayout_)
        return fail("ARP-QUEEN-3D-SKY-PIPELINE-LAYOUT");
    const auto preparedProgram1 = preparePackage(skyShaderPackage_,
        1,
        core::pmr::String("BuildAQueenSky", &core::defaultCpuMemoryResource()),
        skyShaderPath,
        0u);
    if (!preparedProgram1.success)
        return preparedProgram1;
    if (!skyShaderPackage_.generatedReflectionHydrated
        || skyShaderPackage_.reflection.pushConstantByteCount != 0u
        || !skyShaderPackage_.reflection.descriptorBindings.empty())
        return fail("ARP-QUEEN-3D-SKY-SHADER-REFLECTION");
    auto skyPipelineDesc = renderer::detail::makeRenderPipelineDesc(
        core::pmr::String("BuildAQueenSky", &core::defaultCpuMemoryResource()),
        *skyLayout_,
        skyShaderPackage_,
        colorFormat_,
        extent_);
    skyPipelineDesc.hasViewport = false;
    skyPipelineDesc.hasScissor = false;
    skyPipelineDesc.dynamicViewportScissor = true;
    skyPipelineDesc.cullMode = rhi::CullMode::None;
    skyPipelineDesc.frontFace = rhi::FrontFace::CounterClockwise;
    skyPipelineDesc.topology = rhi::PrimitiveTopology::TriangleList;
    skyPipelineDesc.depthFormat = rhi::TextureFormat::D32Float;
    skyPipelineDesc.depthStencil = {rhi::TextureFormat::D32Float,
        false,
        false,
        rhi::CompareOp::Always,
        false,
        {},
        {},
        0xffu,
        0xffu,
        false,
        0.0f,
        0.0f,
        0.0f};
    skyPipelineDesc.colorTargets.push_back(color);
    auto objectCreation3 = device_.createRenderPipeline(skyPipelineDesc);
    skyPipeline_ = (objectCreation3 ? std::move(objectCreation3).takeValue()
                                    : decltype(std::move(objectCreation3).takeValue()){});
    if (!skyPipeline_)
        return fail("ARP-QUEEN-3D-SKY-PIPELINE");

    core::pmr::String skinnedShaderPath = shaderPath;
    const auto shaderName = skinnedShaderPath.find("queen_scene");
    if (shaderName == core::pmr::String::npos)
        return fail("ARP-QUEEN-3D-SKINNED-SHADER-PATH");
    skinnedShaderPath.replace(shaderName, 11u, "queen_skinned");
    rhi::DescriptorLayoutDesc skinningLayoutDesc;
    skinningLayoutDesc.name = "QueenSkinningSet";
    skinningLayoutDesc.bindings.push_back(
        {0u, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex});
    rhi::PipelineLayoutDesc skinnedPipelineLayoutDesc;
    skinnedPipelineLayoutDesc.descriptorLayouts.push_back(skinningLayoutDesc);
    skinnedPipelineLayoutDesc.descriptorSets.push_back({0u, skinningLayoutDesc.name});
    skinnedPipelineLayoutDesc.descriptorLayouts.push_back(shadowReceiverLayout);
    skinnedPipelineLayoutDesc.descriptorSets.push_back({1u, shadowReceiverLayout.name});
    skinnedPipelineLayoutDesc.pushConstantRanges.push_back(
        {rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0u, 160u});
    auto objectCreation4 = device_.createPipelineLayout(skinnedPipelineLayoutDesc);
    skinnedLayout_ = (objectCreation4 ? std::move(objectCreation4).takeValue()
                                      : decltype(std::move(objectCreation4).takeValue()){});
    if (!skinnedLayout_)
        return fail("ARP-QUEEN-3D-SKINNED-PIPELINE-LAYOUT");
    const auto preparedProgram2 = preparePackage(skinnedShaderPackage_,
        2,
        core::pmr::String("BuildAQueenSkinned", &core::defaultCpuMemoryResource()),
        skinnedShaderPath,
        160u);
    if (!preparedProgram2.success)
        return preparedProgram2;
    if (!skinnedShaderPackage_.generatedReflectionHydrated
        || skinnedShaderPackage_.reflection.pushConstantByteCount != 160u)
        return fail("ARP-QUEEN-3D-SKINNED-SHADER-REFLECTION");
    skinnedShaderPackage_.reflection.descriptorBindings.push_back(
        {0u, 0u, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex, 1u});
    skinnedShaderPackage_.reflection.descriptorBindings.push_back({1u,
        0u,
        rhi::DescriptorType::SampledTexture,
        rhi::ShaderStage::Fragment,
        1u,
        UINT32_MAX,
        true});
    skinnedShaderPackage_.reflection.descriptorBindings.push_back(
        {1u, 1u, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment, 1u});
    auto skinnedPipelineDesc = renderer::detail::makeRenderPipelineDesc(
        core::pmr::String("BuildAQueenSkinned", &core::defaultCpuMemoryResource()),
        *skinnedLayout_,
        skinnedShaderPackage_,
        colorFormat_,
        extent_);
    skinnedPipelineDesc.hasViewport = false;
    skinnedPipelineDesc.hasScissor = false;
    skinnedPipelineDesc.dynamicViewportScissor = true;
    skinnedPipelineDesc.cullMode = rhi::CullMode::Back;
    skinnedPipelineDesc.frontFace = rhi::FrontFace::CounterClockwise;
    skinnedPipelineDesc.topology = rhi::PrimitiveTopology::TriangleList;
    skinnedPipelineDesc.depthFormat = rhi::TextureFormat::D32Float;
    skinnedPipelineDesc.depthStencil = pipelineDesc.depthStencil;
    skinnedPipelineDesc.colorTargets.push_back(color);
    rhi::VertexBufferLayoutDesc skinnedStream;
    skinnedStream.slot = 0;
    skinnedStream.strideBytes = sizeof(Vertex);
    skinnedStream.attributes.push_back(
        {0, offsetof(Vertex, position), rhi::VertexFormat::Float32x3});
    skinnedStream.attributes.push_back({1, offsetof(Vertex, normal), rhi::VertexFormat::Float32x3});
    skinnedStream.attributes.push_back({2, offsetof(Vertex, color), rhi::VertexFormat::Float32x4});
    skinnedStream.attributes.push_back({3, offsetof(Vertex, joints), rhi::VertexFormat::Float32x4});
    skinnedStream.attributes.push_back(
        {4, offsetof(Vertex, weights), rhi::VertexFormat::Float32x4});
    skinnedPipelineDesc.vertexBuffers.push_back(std::move(skinnedStream));
    auto objectCreation5 = device_.createRenderPipeline(skinnedPipelineDesc);
    skinnedPipeline_ = (objectCreation5 ? std::move(objectCreation5).takeValue()
                                        : decltype(std::move(objectCreation5).takeValue()){});
    if (!skinnedPipeline_)
        return fail("ARP-QUEEN-3D-SKINNED-PIPELINE");

    core::pmr::String skinnedShadowPath = skinnedShaderPath;
    const auto skinnedShadowName = skinnedShadowPath.find("queen_skinned");
    if (skinnedShadowName == core::pmr::String::npos)
        return fail("ARP-QUEEN-SKINNED-SHADOW-SHADER-PATH");
    skinnedShadowPath.replace(skinnedShadowName, 13u, "queen_skinned_shadow");
    const auto preparedProgram3 = preparePackage(skinnedShadowShaderPackage_,
        3,
        core::pmr::String("BuildAQueenSkinnedShadow", &core::defaultCpuMemoryResource()),
        skinnedShadowPath,
        160u);
    if (!preparedProgram3.success)
        return preparedProgram3;
    if (!skinnedShadowShaderPackage_.generatedReflectionHydrated
        || skinnedShadowShaderPackage_.reflection.pushConstantByteCount != 160u)
        return fail("ARP-QUEEN-SKINNED-SHADOW-REFLECTION");
    skinnedShadowShaderPackage_.reflection.descriptorBindings.push_back(
        {0u, 0u, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex, 1u});
    rhi::PipelineLayoutDesc skinnedShadowLayoutDesc;
    skinnedShadowLayoutDesc.descriptorLayouts.push_back(skinningLayoutDesc);
    skinnedShadowLayoutDesc.descriptorSets.push_back({0u, skinningLayoutDesc.name});
    skinnedShadowLayoutDesc.pushConstantRanges.push_back(
        {rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0u, 160u});
    auto objectCreation6 = device_.createPipelineLayout(skinnedShadowLayoutDesc);
    skinnedShadowLayout_ = (objectCreation6 ? std::move(objectCreation6).takeValue()
                                            : decltype(std::move(objectCreation6).takeValue()){});
    if (!skinnedShadowLayout_)
        return fail("ARP-QUEEN-SKINNED-SHADOW-PIPELINE-LAYOUT");
    auto skinnedShadowDesc = renderer::detail::makeRenderPipelineDesc(
        core::pmr::String("BuildAQueenSkinnedShadow", &core::defaultCpuMemoryResource()),
        *skinnedShadowLayout_,
        skinnedShadowShaderPackage_,
        colorFormat_,
        extent_);
    skinnedShadowDesc.colorTargets.clear();
    skinnedShadowDesc.colorFormat = rhi::TextureFormat::Unknown;
    skinnedShadowDesc.hasViewport = false;
    skinnedShadowDesc.hasScissor = false;
    skinnedShadowDesc.dynamicViewportScissor = true;
    skinnedShadowDesc.cullMode = rhi::CullMode::Back;
    skinnedShadowDesc.frontFace = rhi::FrontFace::CounterClockwise;
    skinnedShadowDesc.topology = rhi::PrimitiveTopology::TriangleList;
    skinnedShadowDesc.depthFormat = rhi::TextureFormat::D32Float;
    skinnedShadowDesc.depthStencil = pipelineDesc.depthStencil;
    skinnedShadowDesc.vertexBuffers = skinnedPipelineDesc.vertexBuffers;
    auto objectCreation7 = device_.createRenderPipeline(skinnedShadowDesc);
    skinnedShadowPipeline_ = (objectCreation7 ? std::move(objectCreation7).takeValue()
                                              : decltype(std::move(objectCreation7).takeValue()){});
    if (!skinnedShadowPipeline_)
        return fail("ARP-QUEEN-SKINNED-SHADOW-PIPELINE");

    core::pmr::String shadowShaderPath = shaderPath;
    const auto shadowSourceName = shadowShaderPath.find("queen_scene");
    if (shadowSourceName == core::pmr::String::npos)
        return fail("ARP-QUEEN-SHADOW-SHADER-PATH");
    shadowShaderPath.replace(shadowSourceName, 11u, "queen_shadow");
    rhi::PipelineLayoutDesc shadowLayoutDesc;
    shadowLayoutDesc.pushConstantRanges.push_back(
        {rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0u, 64u});
    auto objectCreation8 = device_.createPipelineLayout(shadowLayoutDesc);
    shadowLayout_ = (objectCreation8 ? std::move(objectCreation8).takeValue()
                                     : decltype(std::move(objectCreation8).takeValue()){});
    if (!shadowLayout_)
        return fail("ARP-QUEEN-SHADOW-PIPELINE-LAYOUT");
    const auto preparedProgram4 = preparePackage(shadowShaderPackage_,
        4,
        core::pmr::String("BuildAQueenShadow", &core::defaultCpuMemoryResource()),
        shadowShaderPath,
        64u);
    if (!preparedProgram4.success)
        return preparedProgram4;
    if (!shadowShaderPackage_.generatedReflectionHydrated
        || shadowShaderPackage_.reflection.pushConstantByteCount != 64u
        || !shadowShaderPackage_.reflection.descriptorBindings.empty())
        return fail("ARP-QUEEN-SHADOW-SHADER-REFLECTION");
    auto shadowPipelineDesc = renderer::detail::makeRenderPipelineDesc(
        core::pmr::String("BuildAQueenShadow", &core::defaultCpuMemoryResource()),
        *shadowLayout_,
        shadowShaderPackage_,
        colorFormat_,
        extent_);
    shadowPipelineDesc.colorTargets.clear();
    shadowPipelineDesc.colorFormat = rhi::TextureFormat::Unknown;
    shadowPipelineDesc.hasViewport = false;
    shadowPipelineDesc.hasScissor = false;
    shadowPipelineDesc.dynamicViewportScissor = true;
    shadowPipelineDesc.cullMode = rhi::CullMode::None;
    shadowPipelineDesc.frontFace = rhi::FrontFace::CounterClockwise;
    shadowPipelineDesc.topology = rhi::PrimitiveTopology::TriangleList;
    shadowPipelineDesc.depthFormat = rhi::TextureFormat::D32Float;
    shadowPipelineDesc.depthStencil = pipelineDesc.depthStencil;
    shadowPipelineDesc.vertexBuffers.push_back(pipelineDesc.vertexBuffers[0]);
    auto objectCreation9 = device_.createRenderPipeline(shadowPipelineDesc);
    shadowPipeline_ = (objectCreation9 ? std::move(objectCreation9).takeValue()
                                       : decltype(std::move(objectCreation9).takeValue()){});
    if (!shadowPipeline_)
        return fail("ARP-QUEEN-SHADOW-PIPELINE");

    auto objectCreation10 = device_.createDescriptorArena(
        {"QueenSkinningDescriptors", kFrameSlots * 3u, kFrameSlots * 3u});
    skinningDescriptorArena_ =
        (objectCreation10 ? std::move(objectCreation10).takeValue()
                          : decltype(std::move(objectCreation10).takeValue()){});
    if (!skinningDescriptorArena_)
        return fail("ARP-QUEEN-3D-SKINNED-DESCRIPTOR-ARENA");

    for (auto& character : animatedCharacters_) {
        if (!character.player || !character.player->valid())
            return fail("ARP-QUEEN-3D-SKINNED-PLAYER");
        auto bufferCreation0 = device_.createBuffer({"QueenSkinnedCharacterVertices",
            character.vertices.size() * sizeof(Vertex),
            rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu,
            rhi::ResourceState::ShaderRead});
        character.vertexBuffer =
            (bufferCreation0 ? std::move(bufferCreation0).takeValue()
                             : decltype(std::move(bufferCreation0).takeValue()){});
        if (!character.vertexBuffer
            || !device_
                .writeBuffer(*character.vertexBuffer,
                    character.vertices.data(),
                    character.vertices.size() * sizeof(Vertex))
                .ok())
            return fail("ARP-QUEEN-3D-SKINNED-VERTEX-BUFFER");
    }
    auto textureCreation0 = device_.createTexture({"QueenDepth",
        {extent.width, extent.height, 1},
        rhi::TextureFormat::D32Float,
        rhi::TextureUsage::RenderAttachment,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined});
    depth_ = (textureCreation0 ? std::move(textureCreation0).takeValue()
                               : decltype(std::move(textureCreation0).takeValue()){});
    if (!depth_)
        return fail("ARP-QUEEN-3D-DEPTH-TARGET");

    auto textureCreation1 = device_.createTexture({"QueenShadowDepth",
        {extent.width, extent.height, 1u},
        rhi::TextureFormat::D32Float,
        rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined});
    shadowDepth_ = (textureCreation1 ? std::move(textureCreation1).takeValue()
                                     : decltype(std::move(textureCreation1).takeValue()){});
    if (!shadowDepth_)
        return fail("ARP-QUEEN-SHADOW-DEPTH-TARGET");
    auto textureCreation2 = device_.createTextureView(*shadowDepth_,
        {"QueenShadowDepthView",
            rhi::TextureFormat::D32Float,
            rhi::TextureUsage::Sampled,
            rhi::TextureViewDimension::Texture2D,
            0u,
            1u,
            0u,
            1u,
            rhi::TextureAspect::Depth});
    shadowView_ = (textureCreation2 ? std::move(textureCreation2).takeValue()
                                    : decltype(std::move(textureCreation2).takeValue()){});
    rhi::SamplerDesc shadowSamplerDesc;
    shadowSamplerDesc.label = "QueenShadowSampler";
    shadowSamplerDesc.minFilter = rhi::SamplerFilter::Nearest;
    shadowSamplerDesc.magFilter = rhi::SamplerFilter::Nearest;
    shadowSamplerDesc.mipFilter = rhi::SamplerMipFilter::None;
    auto shadowSamplerCreation = device_.createSampler(shadowSamplerDesc);
    if (!shadowSamplerCreation)
        return fail(shadowSamplerCreation.status().diagnosticId());
    shadowSampler_ = std::move(shadowSamplerCreation).takeValue();
    auto objectCreation11 = device_.createDescriptorArena({"QueenShadowDescriptors", 2u, 2u});
    shadowDescriptorArena_ =
        (objectCreation11 ? std::move(objectCreation11).takeValue()
                          : decltype(std::move(objectCreation11).takeValue()){});
    if (!shadowView_ || !shadowSampler_ || !shadowDescriptorArena_)
        return fail("ARP-QUEEN-SHADOW-RESOURCES");
    auto descriptorCreation0 = shadowDescriptorArena_->allocateDescriptorSet(
        {"QueenShadowReceiverSet", shadowReceiverLayout});
    shadowDescriptorSet_ =
        (descriptorCreation0 ? std::move(descriptorCreation0).takeValue()
                             : decltype(std::move(descriptorCreation0).takeValue()){});
    if (!shadowDescriptorSet_
        || !shadowDescriptorSet_
            ->write({0u,
                rhi::DescriptorType::SampledTexture,
                shadowView_->id(),
                rhi::DescriptorResourceKind::TextureView})
            .success
        || !shadowDescriptorSet_
            ->write({1u,
                rhi::DescriptorType::Sampler,
                shadowSampler_->id(),
                rhi::DescriptorResourceKind::Sampler})
            .success)
        return fail("ARP-QUEEN-SHADOW-DESCRIPTOR-WRITE");

    for (std::uint32_t index = 0; index < kFrameSlots; ++index) {
        FrameSlot slot;
        auto bufferCreation1 = device_.createBuffer({"Queen3DVertices",
            std::uint64_t(vertexCapacity_) * sizeof(Vertex),
            rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu,
            rhi::ResourceState::ShaderRead});
        slot.vertices = (bufferCreation1 ? std::move(bufferCreation1).takeValue()
                                         : decltype(std::move(bufferCreation1).takeValue()){});
        if (!slot.vertices)
            return fail("ARP-QUEEN-3D-FRAME-SLOT");
        const auto& playerVertices = animatedCharacters_[0].vertices;
        slot.playerAppearanceVertices.assign(playerVertices.begin(), playerVertices.end());
        auto bufferCreation2 = device_.createBuffer({"QueenPlayerAppearanceVertices",
            std::uint64_t(playerVertices.size()) * sizeof(Vertex),
            rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu,
            rhi::ResourceState::ShaderRead});
        slot.playerAppearanceBuffer =
            (bufferCreation2 ? std::move(bufferCreation2).takeValue()
                             : decltype(std::move(bufferCreation2).takeValue()){});
        if (!slot.playerAppearanceBuffer)
            return fail("ARP-QUEEN-PLAYER-APPEARANCE-BUFFER");
        slot.targetAppearanceVertices.assign(playerVertices.begin(), playerVertices.end());
        auto bufferCreation3 = device_.createBuffer({"QueenTargetAppearanceVertices",
            std::uint64_t(playerVertices.size()) * sizeof(Vertex),
            rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu,
            rhi::ResourceState::ShaderRead});
        slot.targetAppearanceBuffer =
            (bufferCreation3 ? std::move(bufferCreation3).takeValue()
                             : decltype(std::move(bufferCreation3).takeValue()){});
        if (!slot.targetAppearanceBuffer)
            return fail("ARP-QUEEN-TARGET-APPEARANCE-BUFFER");
        for (std::size_t characterIndex = 0; characterIndex < 3u; ++characterIndex) {
            auto& palette = slot.skinningPalettes[characterIndex];
            auto bufferCreation4 = device_.createBuffer({"QueenSkinningPalette",
                sizeof(renderer::GpuSkinningPalette),
                rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst,
                rhi::MemoryUsage::CpuToGpu,
                rhi::ResourceState::ShaderRead});
            palette = (bufferCreation4 ? std::move(bufferCreation4).takeValue()
                                       : decltype(std::move(bufferCreation4).takeValue()){});
            if (!palette)
                return fail("ARP-QUEEN-3D-SKINNED-PALETTE");
            auto descriptorCreation1 = skinningDescriptorArena_->allocateDescriptorSet(
                {"QueenSkinningPaletteSet", skinningLayoutDesc});
            slot.skinningSets[characterIndex] =
                (descriptorCreation1 ? std::move(descriptorCreation1).takeValue()
                                     : decltype(std::move(descriptorCreation1).takeValue()){});
            if (!slot.skinningSets[characterIndex]
                || !slot.skinningSets[characterIndex]
                    ->write({0u,
                        rhi::DescriptorType::UniformBuffer,
                        palette->id(),
                        rhi::DescriptorResourceKind::Buffer})
                    .success)
                return fail("ARP-QUEEN-3D-SKINNED-DESCRIPTOR-WRITE");
        }
        slots_.push_back(std::move(slot));
    }
    return {true, {}};
}

renderer::RendererResult SceneRenderer::resize(rhi::Extent2D extent)
{
    if (!pipeline_ || extent.width == 0 || extent.height == 0)
        return fail("ARP-QUEEN-3D-RESIZE-CONFIG");
    if (extent.width == extent_.width && extent.height == extent_.height)
        return {true, {}};
    for (const auto& slot : slots_)
        if (slot.pending && !slot.completion->completed())
            return renderer::RendererResult::deferred(
                "Queen depth target resize waits for in-flight frames",
                "ARP-QUEEN-3D-RESIZE-PENDING");
    auto textureCreation3 = device_.createTexture({"QueenDepth",
        {extent.width, extent.height, 1},
        rhi::TextureFormat::D32Float,
        rhi::TextureUsage::RenderAttachment,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined});
    auto depth = (textureCreation3 ? std::move(textureCreation3).takeValue()
                                   : decltype(std::move(textureCreation3).takeValue()){});
    if (!depth)
        return fail("ARP-QUEEN-3D-DEPTH-RESIZE");
    auto textureCreation4 = device_.createTexture({"QueenShadowDepth",
        {extent.width, extent.height, 1u},
        rhi::TextureFormat::D32Float,
        rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined});
    auto shadowDepth = (textureCreation4 ? std::move(textureCreation4).takeValue()
                                         : decltype(std::move(textureCreation4).takeValue()){});
    if (!shadowDepth)
        return fail("ARP-QUEEN-SHADOW-DEPTH-RESIZE");
    auto textureCreation5 = device_.createTextureView(*shadowDepth,
        {"QueenShadowDepthView",
            rhi::TextureFormat::D32Float,
            rhi::TextureUsage::Sampled,
            rhi::TextureViewDimension::Texture2D,
            0u,
            1u,
            0u,
            1u,
            rhi::TextureAspect::Depth});
    auto shadowView = (textureCreation5 ? std::move(textureCreation5).takeValue()
                                        : decltype(std::move(textureCreation5).takeValue()){});
    if (!shadowView
        || !shadowDescriptorSet_
            ->write({0u,
                rhi::DescriptorType::SampledTexture,
                shadowView->id(),
                rhi::DescriptorResourceKind::TextureView})
            .success)
        return fail("ARP-QUEEN-SHADOW-DESCRIPTOR-RESIZE");
    depth_ = std::move(depth);
    shadowView_ = std::move(shadowView);
    shadowDepth_ = std::move(shadowDepth);
    extent_ = extent;
    return {true, {}};
}

bool SceneRenderer::readyForFrame(std::uint64_t frameIndex) const
{
    if (slots_.empty())
        return false;
    const auto& slot = slots_[frameIndex % slots_.size()];
    return !slot.pending || slot.completion->completed();
}

renderer::RendererResult SceneRenderer::draw(rhi::GpuTexture& target,
    const rhi::AcquiredFrame& acquiredFrame,
    const Snapshot& state,
    const LevelDesc& level,
    const Pickup* pickups,
    const bool* resolvedPickups,
    std::uint32_t pickupCount,
    HudRenderer& hud,
    std::uint64_t frameIndex)
{
    lastVertexCount_ = 0;
    if (!pipeline_ || !depth_ || !shadowDepth_ || !shadowDescriptorSet_
        || target.desc().format != colorFormat_ || target.desc().extent.width != extent_.width
        || target.desc().extent.height != extent_.height || pickupCount > Game::kMaxPickups
        || (pickupCount > 0 && (pickups == nullptr || resolvedPickups == nullptr)))
        return fail("ARP-QUEEN-3D-DRAW-CONFIG");
    auto& slot = slots_[frameIndex % slots_.size()];
    if (slot.pending && !slot.completion->completed())
        return renderer::RendererResult::deferred(
            "Queen vertex frame slot is still in flight", "ARP-QUEEN-3D-FRAME-PENDING");
    slot.commands.reset();
    slot.completion.reset();
    slot.pending = false;
    if (!buildScene(state, pickups, resolvedPickups, pickupCount))
        return fail("ARP-QUEEN-3D-SCENE-VERTEX-BUDGET");
    if (vertices_.empty())
        return fail("ARP-QUEEN-3D-SCENE-EMPTY");
    const auto& playerVertices = animatedCharacters_[0].vertices;
    std::copy(playerVertices.begin(), playerVertices.end(), slot.playerAppearanceVertices.begin());
    for (auto& vertex : slot.playerAppearanceVertices) {
        const auto outfitSlot = slotIndex(static_cast<MaterialRole>(vertex.materialRole));
        if (outfitSlot >= state.equipped.size() || !state.equipped[outfitSlot])
            continue;
        const auto color = kStyleColors[static_cast<std::size_t>(state.outfit[outfitSlot])];
        vertex.color[0] = color.x;
        vertex.color[1] = color.y;
        vertex.color[2] = color.z;
    }
    std::copy(playerVertices.begin(), playerVertices.end(), slot.targetAppearanceVertices.begin());
    for (auto& vertex : slot.targetAppearanceVertices) {
        const auto outfitSlot = slotIndex(static_cast<MaterialRole>(vertex.materialRole));
        if (outfitSlot >= state.equipped.size())
            continue;
        if (state.phase == Phase::Result && !state.equipped[outfitSlot])
            continue;
        const auto style =
            state.phase == Phase::Result ? state.outfit[outfitSlot] : level.target[outfitSlot];
        const auto color = kStyleColors[static_cast<std::size_t>(style)];
        vertex.color[0] = color.x;
        vertex.color[1] = color.y;
        vertex.color[2] = color.z;
    }
    const auto appearanceUpload = device_.writeBuffer(*slot.playerAppearanceBuffer,
        slot.playerAppearanceVertices.data(),
        slot.playerAppearanceVertices.size() * sizeof(Vertex));
    if (!appearanceUpload.ok())
        return {false, appearanceUpload.diagnosticId()};
    const auto targetAppearanceUpload = device_.writeBuffer(*slot.targetAppearanceBuffer,
        slot.targetAppearanceVertices.data(),
        slot.targetAppearanceVertices.size() * sizeof(Vertex));
    if (!targetAppearanceUpload.ok())
        return {false, targetAppearanceUpload.diagnosticId()};
    const auto written =
        device_.writeBuffer(*slot.vertices, vertices_.data(), vertices_.size() * sizeof(Vertex));
    if (!written.ok())
        return {false, written.diagnosticId()};

    const bool showRival = state.phase == Phase::RunwayBattle || state.phase == Phase::Result;
    const bool showFinalLooks = state.phase == Phase::Result;
    auto& playerModel = animatedCharacters_[0];
    const float playerX = (static_cast<float>(state.lane) - 1.0f) * 1.88f;
    const float playerDrawX = showFinalLooks ? -1.15f : playerX;
    const float playerDrawZ = showFinalLooks ? 2.0f : 0.0f;
    const float characterScale = showFinalLooks ? 1.35f : 1.0f;
    const auto animationTime = static_cast<float>(frameIndex) / 60.0f;
    // Shadow and main passes consume one pose. The preview has its own Idle
    // palette; finish every CPU write before any of these buffers is recorded.
    for (std::size_t paletteIndex = 0; paletteIndex < slot.skinningPalettes.size();
        ++paletteIndex) {
        if (paletteIndex == 1u && !showRival)
            continue;
        auto& character = paletteIndex == 1u ? animatedCharacters_[1] : playerModel;
        const auto* failure = paletteIndex == 0u ? "ARP-QUEEN-PLAYER-SHADOW-DRAW"
            : paletteIndex == 1u                 ? "ARP-QUEEN-RIVAL-SHADOW-DRAW"
                                                 : "ARP-QUEEN-3D-TARGET-PREVIEW-DRAW";
        const core::pmr::String clip(paletteIndex == 0u && state.phase == Phase::Running ? "Run"
                : paletteIndex == 1u && showFinalLooks                                   ? "Wave"
                                                                                         : "Idle",
            &core::defaultCpuMemoryResource());
        if (!character.player)
            return fail(failure);
        const bool poseUpdated = clip == "Run" || clip == "Idle"
            ? character.player->updateLooping(clip, animationTime)
            : character.player->update(clip, animationTime);
        if (!poseUpdated)
            return fail(failure);
        const auto& matrices = character.player->skinMatrices();
        if (matrices.empty() || matrices.size() > renderer::kMaxGpuSkinningJoints)
            return fail(failure);
        renderer::GpuSkinningPalette palette{};
        palette.jointCount = static_cast<std::uint32_t>(matrices.size());
        for (std::size_t joint = 0; joint < matrices.size(); ++joint)
            renderer::packColumnMajorMatrixForShader(
                palette.skinMatrices[joint], matrices[joint].m);
        const auto written =
            device_.writeBuffer(*slot.skinningPalettes[paletteIndex], &palette, sizeof(palette));
        if (!written.ok())
            return fail(written.diagnosticId());
    }
    const std::uint32_t characters = showRival ? 2u : 1u;
    rhi::CommandEncoderDesc recording{"BuildAQueen3D"};
    recording.maxVertexBufferSlots = 1u;
    // Five transitions + shadow/main scaffolding (8/15), five commands per
    // shadow character, six per main character and the target-look preview.
    recording.maxRecordedCommandCount = 28u + 5u * characters + 6u * (characters + 1u);
    recording.maxDescriptorStorageBytes = 0u;
    // Three attachments, five pipelines, three appearance/scene streams,
    // two player/preview palettes, shadow view/sampler; rival adds stream/palette.
    if (device_.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
        recording.maxResourceOwners = 15u + (showRival ? 2u : 0u);
    const auto hudPrepared = hud.prepareFrame(state, level, recording);
    if (!hudPrepared.success)
        return hudPrepared;
    auto objectCreation13 = device_.createCommandEncoder(recording);
    if (!objectCreation13)
        return fail(objectCreation13.status().diagnosticId());
    auto encoder = std::move(objectCreation13).takeValue();
    const auto eye = core::Vec3{0.0f, 4.8f, -7.5f};
    const auto focus = core::Vec3{0.0f, 1.0f, 3.0f};
    const auto view = core::lookAt(eye, focus);
    auto projection =
        core::perspective(50.0f, float(extent_.width) / float(extent_.height), 0.1f, 60.0f);
    if (rhi::semantics::projectionRequiresYFlip(device_.backend()))
        projection.m[5] = -projection.m[5];
    const auto viewProjection = core::multiply(projection, view);
    const auto lightPosition = add(focus, multiply(core::normalize(kLightDirection), 18.0f));
    const auto lightView = core::lookAt(lightPosition, focus);
    const auto lightProjection = core::orthographic(8.0f, 12.0f, 0.1f, 40.0f);
    lightViewProjection_ = core::multiply(lightProjection, lightView);

    const auto drawCharacter = [&](rhi::RenderPassEncoder& pass,
                                   const AnimatedCharacter& character,
                                   rhi::GpuBuffer& appearance,
                                   std::size_t paletteIndex,
                                   float x,
                                   float z,
                                   float scale,
                                   float yaw,
                                   const core::Mat4& projection,
                                   bool shadow) {
        struct SkinnedPushConstants {
            core::Mat4 viewProjection;
            core::Mat4 lightViewProjection;
            float modelTranslationScale[4];
            float modelOriginYaw[4];
        } push{projection,
            lightViewProjection_,
            {x, 0.0f, z, character.scale * scale},
            {character.origin.x, character.origin.y, character.origin.z, yaw}};
        static_assert(sizeof(SkinnedPushConstants) == 160u);
        auto status = pass.setPipeline(shadow ? *skinnedShadowPipeline_ : *skinnedPipeline_);
        if (status.ok())
            status = pass.bindVertexBuffer(0u, appearance, 0u);
        if (status.ok())
            status = pass.bindDescriptorSet(0u, *slot.skinningSets[paletteIndex]);
        if (status.ok() && !shadow)
            status = pass.bindDescriptorSet(1u, *shadowDescriptorSet_);
        if (status.ok())
            status =
                pass.pushConstants(shadow ? rhi::ShaderStage::Vertex
                                          : rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
                    0u,
                    sizeof(push),
                    &push);
        if (status.ok())
            status = pass.draw(character.vertexCount, 1u, 0u, 0u);
        return status;
    };

    if (target.state() != rhi::ResourceState::ColorAttachment) {
        const auto transition =
            encoder->transition(target, target.state(), rhi::ResourceState::ColorAttachment);
        if (!transition.ok())
            return {false,
                arp::core::pmr::String(transition.status().diagnosticIdView(),
                    &arp::core::defaultCpuMemoryResource())};
    }
    if (depth_->state() != rhi::ResourceState::DepthAttachment) {
        const auto transition =
            encoder->transition(*depth_, depth_->state(), rhi::ResourceState::DepthAttachment);
        if (!transition.ok())
            return {false,
                arp::core::pmr::String(transition.status().diagnosticIdView(),
                    &arp::core::defaultCpuMemoryResource())};
    }
    if (shadowDepth_->state() != rhi::ResourceState::DepthAttachment) {
        const auto transition = encoder->transition(
            *shadowDepth_, shadowDepth_->state(), rhi::ResourceState::DepthAttachment);
        if (!transition.ok())
            return {false,
                arp::core::pmr::String(transition.status().diagnosticIdView(),
                    &arp::core::defaultCpuMemoryResource())};
    }

    rhi::RenderPassDesc shadowPassDesc;
    shadowPassDesc.label = "BuildAQueenShadowDepth";
    shadowPassDesc.hasDepthStencilAttachment = true;
    shadowPassDesc.depthStencilAttachment = {"QueenShadowDepth",
        shadowDepth_->id(),
        rhi::TextureFormat::D32Float,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store,
        1.0f,
        0};
    auto shadowPass = encoder->beginRenderPass(shadowPassDesc);
    if (!shadowPass)
        return {false,
            arp::core::pmr::String(
                shadowPass.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    auto shadowStatus = shadowPass.value()->setPipeline(*shadowPipeline_);
    if (shadowStatus.ok())
        shadowStatus = shadowPass.value()->setViewport(
            {0.0f, 0.0f, float(extent_.width), float(extent_.height), 0.0f, 1.0f});
    if (shadowStatus.ok())
        shadowStatus = shadowPass.value()->setScissor({0u, 0u, extent_.width, extent_.height});
    if (shadowStatus.ok())
        shadowStatus = shadowPass.value()->bindVertexBuffer(0u, *slot.vertices, 0u);
    if (shadowStatus.ok())
        shadowStatus = shadowPass.value()->pushConstants(
            rhi::ShaderStage::Vertex, 0u, sizeof(lightViewProjection_), &lightViewProjection_);
    if (shadowStatus.ok())
        shadowStatus =
            shadowPass.value()->draw(static_cast<std::uint32_t>(vertices_.size()), 1u, 0u, 0u);
    if (!shadowStatus.ok())
        return {false,
            arp::core::pmr::String(
                shadowStatus.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};

    if (shadowStatus.ok())
        shadowStatus = drawCharacter(*shadowPass.value(),
            playerModel,
            *slot.playerAppearanceBuffer,
            0u,
            playerDrawX,
            playerDrawZ,
            characterScale,
            showFinalLooks ? kPi : 0.0f,
            viewProjection,
            true);
    if (shadowStatus.ok() && showRival)
        shadowStatus = drawCharacter(*shadowPass.value(),
            animatedCharacters_[1],
            *animatedCharacters_[1].vertexBuffer,
            1u,
            showFinalLooks ? 1.15f : 1.2f,
            showFinalLooks ? 2.0f : 1.8f,
            characterScale,
            kPi,
            viewProjection,
            true);
    const auto shadowEnded = shadowPass.value()->end();
    if (!shadowStatus.ok())
        return {false,
            arp::core::pmr::String(
                shadowStatus.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    if (!shadowEnded.ok())
        return {false,
            arp::core::pmr::String(
                shadowEnded.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    auto transition = encoder->transition(
        *shadowDepth_, rhi::ResourceState::DepthAttachment, rhi::ResourceState::ShaderRead);
    if (!transition.ok())
        return {false,
            arp::core::pmr::String(
                transition.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};

    rhi::RenderPassDesc passDesc;
    passDesc.label = "BuildAQueen3D";
    passDesc.colorTargetName = target.desc().label;
    passDesc.colorAttachments.push_back({"QueenColor",
        target.id(),
        target.desc().format,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store,
        false,
        {},
        {0.96f, 0.78f, 0.90f, 1.0f}});
    passDesc.hasDepthStencilAttachment = true;
    passDesc.depthStencilAttachment = {"QueenDepth",
        depth_->id(),
        rhi::TextureFormat::D32Float,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store,
        1.0f,
        0};
    auto pass = encoder->beginRenderPass(passDesc);
    if (!pass)
        return {false,
            arp::core::pmr::String(
                pass.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};

    auto status = pass.value()->setPipeline(*skyPipeline_);
    if (status.ok())
        status = pass.value()->setViewport(
            {0.0f, 0.0f, float(extent_.width), float(extent_.height), 0.0f, 1.0f});
    if (status.ok())
        status = pass.value()->setScissor({0, 0, extent_.width, extent_.height});
    if (status.ok())
        status = pass.value()->draw(3u, 1u, 0u, 0u);
    if (!status.ok())
        return {false,
            arp::core::pmr::String(
                status.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};

    status = pass.value()->setPipeline(*pipeline_);
    if (status.ok())
        status = pass.value()->setViewport(
            {0.0f, 0.0f, float(extent_.width), float(extent_.height), 0.0f, 1.0f});
    if (status.ok())
        status = pass.value()->setScissor({0, 0, extent_.width, extent_.height});
    if (status.ok())
        status = pass.value()->bindVertexBuffer(0, *slot.vertices, 0);
    if (status.ok())
        status = pass.value()->bindDescriptorSet(0u, *shadowDescriptorSet_);

    struct ScenePushConstants {
        core::Mat4 viewProjection;
        core::Mat4 lightViewProjection;
    } scenePush{viewProjection, lightViewProjection_};

    if (status.ok())
        status = pass.value()->pushConstants(rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
            0u,
            sizeof(scenePush),
            &scenePush);
    if (status.ok())
        status = pass.value()->draw(static_cast<std::uint32_t>(vertices_.size()), 1, 0, 0);
    if (status.ok())
        status = drawCharacter(*pass.value(),
            playerModel,
            *slot.playerAppearanceBuffer,
            0u,
            playerDrawX,
            playerDrawZ,
            characterScale,
            showFinalLooks ? kPi : 0.0f,
            viewProjection,
            false);
    if (status.ok() && showRival)
        status = drawCharacter(*pass.value(),
            animatedCharacters_[1],
            *animatedCharacters_[1].vertexBuffer,
            1u,
            showFinalLooks ? 1.15f : 1.2f,
            showFinalLooks ? 2.0f : 1.8f,
            characterScale,
            kPi,
            viewProjection,
            false);
    if (status.ok()) {
        const auto previewViewport = hud.targetPreviewViewport();
        const auto previewScissor = hud.targetPreviewScissor();
        const auto previewEye = core::Vec3{0.0f, 1.4f, -3.4f};
        const auto previewFocus = core::Vec3{0.0f, 0.9f, 0.0f};
        const auto previewView = core::lookAt(previewEye, previewFocus);
        auto previewProjection =
            core::perspective(38.0f, previewViewport.width / previewViewport.height, 0.1f, 12.0f);
        if (rhi::semantics::projectionRequiresYFlip(device_.backend()))
            previewProjection.m[5] = -previewProjection.m[5];
        const auto previewViewProjection = core::multiply(previewProjection, previewView);
        status = pass.value()->setViewport(previewViewport);
        if (status.ok())
            status = pass.value()->setScissor(previewScissor);
        if (status.ok())
            status = drawCharacter(*pass.value(),
                playerModel,
                *slot.targetAppearanceBuffer,
                2u,
                0.0f,
                0.0f,
                1.0f,
                kPi,
                previewViewProjection,
                false);
    }
    const auto ended = pass.value()->end();
    if (!status.ok())
        return {false,
            arp::core::pmr::String(
                status.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    if (!ended.ok())
        return {false,
            arp::core::pmr::String(
                ended.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    const auto hudResult = hud.record(*encoder, target, acquiredFrame);
    if (!hudResult.success)
        return hudResult;
    transition = encoder->transition(
        target, rhi::ResourceState::ColorAttachment, rhi::ResourceState::Present);
    if (!transition.ok())
        return {false,
            arp::core::pmr::String(
                transition.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};

    auto finished = encoder->finish();
    if (!finished)
        return {false, finished.status().diagnosticId()};
    slot.commands = std::move(finished).takeValue();
    const auto submitted = device_.queue().submit(*slot.commands);
    slot.pending = submitted.accepted();
    if (slot.pending)
        slot.completion = submitted.completion();
    lastVertexCount_ = static_cast<std::uint32_t>(vertices_.size());
    return {submitted.success,
        core::pmr::String(submitted.diagnostics, &core::defaultCpuMemoryResource())};
}

} // namespace arp::build_a_queen
