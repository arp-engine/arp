#include "../fixtures/null_hidden_frame_fixture.h"
#include "renderer/pipeline/scene_pbr_cloud_composition.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/resource/resource_device_validation.h"
#include "tests/fixtures/generated_shader_package_fixture.h"
#include "tests/fixtures/scene_pbr_fixture.h"

#include <cassert>
#include <cstring>
#include <iostream>
#include <limits>

using namespace arp;
using namespace arp::renderer;

namespace {
void expect(const char* actual, const char* expected)
{
    if (!actual || std::strcmp(actual, expected)) {
        std::cerr << "Expected " << expected << ", got " << (actual ? actual : "success") << '\n';
        std::abort();
    }
}

void geometryAndMaterials()
{
    tests::ScenePbrFixture f;
    auto& m = *f.opaque.material;
    m.metallicFactor = .4f;
    m.sourceResourceId = "dd543b6c-a07c-4ade-a271-8a4f1750f53f";
    m.roughnessFactor = .7f;
    m.alphaMode = "MASK";
    m.doubleSided = true;
    m.emissiveR = 2.f;
    auto& source = f.opaque.mesh->vertices[0];
    const std::array p{1.f, 2.f, 3.f}, n{1.f, 1.f, 0.f};
    const std::array t{1.f, -1.f, 0.f, 1.f};
    std::copy(p.begin(), p.end(), source.position);
    std::copy(n.begin(), n.end(), source.normal);
    std::copy(t.begin(), t.end(), source.tangent);
    source.uv[0] = .25f;
    source.uv[1] = .75f;
    f.opaque.item.worldTransform.scale = {-2.f, 1.f, 3.f};
    f.opaque.item.worldTransform.translation = {10.f, 0.f, 0.f};
    std::shared_ptr<const ScenePbrGeometry> original;
    assert(!f.create(original));
    const auto originalPacket = f.opaque.publishedPacket;
    const auto& v = original->vertices()[0];
    assert(v.position.x == 8.f && v.position.y == 2.f && v.position.z == 9.f);
    assert(std::fabs(v.normal.x + 1.f / std::sqrt(5.f)) < 1.e-6f);
    assert(std::fabs(v.normal.y - 2.f / std::sqrt(5.f)) < 1.e-6f);
    assert(std::fabs(core::dot(core::Vec3{v.normal.x, v.normal.y, v.normal.z},
               core::Vec3{v.tangent.x, v.tangent.y, v.tangent.z}))
        < 1.e-6f);
    assert(v.tangent.w == -1.f && v.uv.x == .25f && v.uv.y == .75f);
    const auto& constants = original->sections()[0].constants;
    assert(constants.factors.x == .4f && constants.factors.y == .7f && constants.factors.w == 1.f
        && constants.flags.x == 1.f && constants.emissive.x == 2.f);
    assert(!original->validateCurrent(originalPacket));
    source.uv[0] = .5f;
    m.roughnessFactor = .6f;
    // The published version has no mutable alias back to either source.
    assert(!original->validateCurrent(originalPacket));
    assert(original->vertices()[0].uv.x == .25f);
    assert(original->sections()[0].material->roughnessFactor == .7f);
    assert(original->sections()[0].material->sourceResourceId
        == "dd543b6c-a07c-4ade-a271-8a4f1750f53f");
    auto changed = originalPacket;
    std::get<MeshProxy>(changed.proxies[0].payload).mesh =
        std::get<MeshProxy>(f.opaque.packet().proxies[0].payload).mesh;
    expect(original->validateCurrent(changed), "SCENE-PBR-SNAPSHOT-OWNER");
    source.uv[0] = .25f;
    m.roughnessFactor = .7f;
    const auto fail = [&](const char* id) {
        auto output = original;
        const auto live = f.budget.quota->liveBytes();
        expect(f.create(output), id);
        assert(output == original && f.budget.quota->liveBytes() == live);
    };
    m.alphaMode = "BLEND";
    fail("SCENE-PBR-ALPHA-PROFILE");
    m.alphaMode = "MASK";
    m.normalTextureId.clear();
    fail("SCENE-PBR-TEXTURE-IDENTITY");
    m.normalTextureId = tests::ScenePbrFixture::textureIds[1];
    m.textureBindingCount = 4;
    fail("SCENE-PBR-TEXTURE-COUNT");
    m.textureBindingCount = 5;
    m.surfaceModel = "unsupported";
    fail("SCENE-PBR-MATERIAL-CONTRACT");
    m.surfaceModel = resource::kPbrMetallicRoughnessContract;
    source.tangent[3] = 0.f;
    fail("SCENE-PBR-TANGENT-SIGN");
    source.tangent[3] = 1.f;
    std::fill_n(source.tangent, 3u, 0.f);
    fail("SCENE-PBR-TANGENT-SINGULAR");
    std::copy(t.begin(), t.end(), source.tangent);
    source.tangent[0] = std::numeric_limits<float>::quiet_NaN();
    fail("SCENE-PBR-TANGENT-NONFINITE");
    source.tangent[0] = t[0];
    f.budget.maxExpandedVertices = 2u;
    fail("SCENE-PBR-GEOMETRY-BUDGET");
    f.budget.maxExpandedVertices = 12u;
    f.budget.prototypeOptIn = false;
    fail("SCENE-PBR-GEOMETRY-OPT-IN");
    f.budget.prototypeOptIn = true;
    assert(!original->validateCurrent(originalPacket));

    // Two visible items, multiple authored sections; canonical queue order.
    f.opaque.mesh->indices = {0u, 1u, 2u, 0u, 2u, 1u};
    f.opaque.mesh->submeshes = {{0u, 3u, 0u}, {3u, 3u, 1u}};
    f.opaque.profile.maxIndices = 6u;
    f.opaque.profile.maxIndexBytes = 12u;
    f.opaque.profile.maxSections = f.opaque.profile.materialCount = 2u;
    auto second = core::makeShared<resource::MaterialResource>(m);
    second->roughnessFactor = .2f;
    const std::array<std::shared_ptr<const resource::MaterialResource>, 2u> materials{
        f.opaque.material, second};
    auto packet = f.opaque.packet();
    auto& firstSurface = std::get<MeshProxy>(packet.proxies[0].payload);
    firstSurface.material.data = core::makeShared<SurfaceMaterialSetResource>(materials);
    packet.proxies.push_back(packet.proxies[0]);
    packet.proxies[1].properties.id = {1u, 1u};
    packet.proxies[1].properties.worldTransform.m[3] = 20.f;
    std::shared_ptr<const ScenePbrGeometry> multi;
    assert(!ScenePbrGeometry::create(packet, f.opaque.shader, f.opaque.shaderId, f.budget, multi));
    assert(multi->vertices().size() == 12u && multi->sections().size() == 4u);
    for (std::size_t i = 0; i < 4u; ++i) {
        const auto& section = multi->sections()[i];
        assert(section.firstVertex == i * 3u && section.vertexCount == 3u);
        assert(section.itemIndex == i / 2u && section.materialSlot == i % 2u);
        assert(section.constants.factors.y == (i % 2u ? .2f : .7f));
    }
    assert(!multi->validateCurrent(packet));
    packet.proxies[1].properties.id = packet.proxies[0].properties.id;
    auto preserved = multi;
    expect(
        ScenePbrGeometry::create(packet, f.opaque.shader, f.opaque.shaderId, f.budget, preserved),
        "SCENE-PBR-OBJECT-DUPLICATE");
    assert(preserved == multi);
}

void skinningGeometry()
{
    tests::ScenePbrFixture f;
    auto packet = f.opaque.packet();
    const auto surface = std::get<MeshProxy>(packet.proxies[0].payload);
    auto quota = core::makeShared<core::CpuMemoryQuota>(65536);
    const std::array<SkinRigJointView, 2> joints{{{"root", -1}, {"child", 0}}};
    core::SharedPtr<const SkinRigResource> rig;
    assert(!SkinRigResource::capture(joints, {1, 2, 64, 65536, quota}, rig));
    std::array<core::Mat4, 2> matrices{core::Mat4::identity(), core::Mat4::translation({2, 3, 0})};
    core::SharedPtr<const SkinPoseResource> pose;
    assert(!SkinPoseResource::capture(matrices, {1, 2, 65536, quota, rig}, pose));
    std::array<GpuSkinningInfluenceVertex, 3> influences;
    for (auto& value : influences) {
        value.joints = {0, 1, 0, 0};
        value.weights = {.25f, .75f, 0, 0};
    }
    core::SharedPtr<const SkinMeshResource> skin;
    assert(!SkinMeshResource::capture(
        std::dynamic_pointer_cast<const SurfaceMeshResource>(surface.mesh.data),
        influences,
        2,
        {1, 3, 2, 65536, quota, rig},
        skin));
    packet.proxies.push_back(packet.proxies.front());
    packet.proxies[1].properties.id = {1, 1};
    packet.proxies[1].payload =
        SkinnedMeshProxy{{{4, 1, 1}, skin}, surface.material, {{5, 1, 1}, pose}};
    packet.proxies[1].properties.worldTransform = core::Mat4::translation({10, 20, 30});
    std::shared_ptr<const ScenePbrGeometry> geometry;
    assert(
        ScenePbrGeometry::create(packet, f.opaque.shader, f.opaque.shaderId, f.budget, geometry));
    f.budget.skinning = true;
    expect(ScenePbrGeometry::create(packet, f.opaque.shader, f.opaque.shaderId, f.budget, geometry),
        "SCENE-PBR-GEOMETRY-BUDGET");
    f.budget.maxPaletteMatrices = 2;
    expect(ScenePbrGeometry::create(packet, f.opaque.shader, f.opaque.shaderId, f.budget, geometry),
        "SCENE-PBR-SKIN-PALETTE-BUDGET");
    f.budget.maxPaletteMatrices = 3;
    assert(
        !ScenePbrGeometry::create(packet, f.opaque.shader, f.opaque.shaderId, f.budget, geometry));
    assert(geometry->paletteSize() == 3 && geometry->influences().size() == 6);
    auto nullDevice = rhi::createNullDevice();
    resource::ResourceManager resources;
    ScenePbrWindowPipeline window;
    core::SharedPtr<const ScenePbrWindowAssets> assets;
    ScenePbrWindowPipeline::Budget windowBudget{2,
        true,
        2,
        2,
        4096,
        4096,
        6 * sizeof(ScenePbrVertex) + 6 * sizeof(ScenePbrInfluences)
            + 2 * sizeof(ScenePbrMaterialConstants) + 2 * sizeof(ScenePbrFrameConstants)
            + 6 * sizeof(core::Mat4) - 1,
        core::makeShared<core::CpuMemoryQuota>(65536)};
    RenderPipelineCreateContext context{
        *nullDevice, rhi::TextureFormat::Rgba16Float, rhi::TextureFormat::D32Float, {32, 24}};
    assert(ScenePbrWindowAssets::capture(resources, geometry, windowBudget, assets).diagnostics
        == "SCENE-PBR-WINDOW-BUFFER-BUDGET");
    ++windowBudget.maxBufferBytes;
    assert(ScenePbrWindowAssets::capture(resources, geometry, windowBudget, assets).diagnostics
        == "SCENE-PBR-WINDOW-SHADER");
    assert(!assets && !window.frameInputsReady(0));
    assert(window.create(context, assets).diagnostics == "SCENE-PBR-WINDOW-PROFILE");
    assert(geometry->influences()[0].weights[0] == 1 && geometry->influences()[0].joints[0] == 0);
    assert(geometry->influences()[3].joints[0] == 1 && geometry->influences()[3].joints[1] == 2);
    // Cold geometry holds bind data, never the first live pose version.
    std::weak_ptr<const SkinPoseResource> originalPose = pose;
    core::pmr::Vector<core::Mat4> palette;
    expect(geometry->prepareSkinMatrices(packet, palette), "SCENE-PBR-SKIN-PALETTE-BUDGET");
    palette.reserve(3);
    assert(!geometry->prepareSkinMatrices(packet, palette));
    assert(palette.size() == 3 && palette[1].m[3] == 10 && palette[2].m[7] == 23);
    assert(geometry->vertices()[3].position.x == geometry->vertices()[0].position.x);
    matrices[1].m[3] = 8;
    assert(!SkinPoseResource::capture(matrices, {1, 2, 65536, quota, rig}, pose));
    std::get<SkinnedMeshProxy>(packet.proxies[1].payload).pose = {{5, 1, 2}, pose};
    assert(originalPose.expired());
    packet.proxies[0].properties.worldTransform.m[3] = -5;
    packet.proxies[1].properties.worldTransform.m[1] = .25f;
    assert(!geometry->prepareSkinMatrices(packet, palette));
    assert(palette[0].m[3] == -5 && palette[2].m[3] == 18.75f);
    // Source authoring can disappear; all required versions remain owned.
    f.opaque.mesh.reset();
    f.opaque.material.reset();
    assert(!geometry->prepareSkinMatrices(packet, palette));
    auto wrong = packet;
    std::get<SkinnedMeshProxy>(wrong.proxies[1].payload).mesh.id.version++;
    expect(geometry->validateCurrent(wrong), "SCENE-PBR-SNAPSHOT-OWNER");
    wrong = packet;
    wrong.proxies.pop_back();
    expect(geometry->validateCurrent(wrong), "SCENE-PBR-SNAPSHOT-CHANGED");
    core::SharedPtr<const SkinRigResource> foreignRig;
    assert(!SkinRigResource::capture(joints, {1, 2, 64, 65536, quota}, foreignRig));
    assert(!SkinPoseResource::capture(matrices, {1, 2, 65536, quota, foreignRig}, pose));
    wrong = packet;
    std::get<SkinnedMeshProxy>(wrong.proxies[1].payload).pose.data = pose;
    expect(geometry->prepareSkinMatrices(wrong, palette), "SCENE-PBR-SKIN-RESOURCE");
    // Individually invertible bones can still blend to a singular matrix.
    matrices = {core::Mat4::scale({-3, 1, 1}), core::Mat4::identity()};
    assert(!SkinPoseResource::capture(matrices, {1, 2, 65536, quota, rig}, pose));
    std::get<SkinnedMeshProxy>(packet.proxies[1].payload).pose.data = pose;
    expect(geometry->prepareSkinMatrices(packet, palette), "SCENE-OPAQUE-TRANSFORM-SINGULAR");
    matrices = {
        core::Mat4::scale({1.e30f, 1.e30f, 1.e30f}), core::Mat4::scale({1.e30f, 1.e30f, 1.e30f})};
    assert(!SkinPoseResource::capture(matrices, {1, 2, 65536, quota, rig}, pose));
    std::get<SkinnedMeshProxy>(packet.proxies[1].payload).pose.data = pose;
    expect(geometry->prepareSkinMatrices(packet, palette), "SCENE-PBR-SKIN-GPU-RANGE");
    const auto retained = geometry;
    auto tiny = f.budget;
    tiny.maxCpuBytes = 1;
    tiny.quota = core::makeShared<core::CpuMemoryQuota>(1);
    expect(ScenePbrGeometry::create(packet, f.opaque.shader, f.opaque.shaderId, tiny, geometry),
        "SCENE-PBR-GEOMETRY-CPU-BUDGET");
    assert(geometry == retained);
}

void camerasAndHdr()
{
    tests::ScenePbrFixture fixture;
    std::shared_ptr<const ScenePbrGeometry> geometry;
    assert(!fixture.create(geometry));
    const BasicForwardLighting light{
        1u, 1u, 1u, {0.f, 0.f, -1.f}, 1.f, {1.f, 1.f, 1.f}, {.1f, .1f, .1f}};
    for (bool orthographic : {false, true}) {
        cloud::CloudFrameState pending;
        const auto camera = core::Vec3{3.f, 5.f, -7.f};
        const auto vp = core::multiply(orthographic ? core::orthographic(10.f, 8.f, .1f, 50.f)
                                                    : core::perspective(1.f, 1.25f, .1f, 50.f),
            core::lookAt(camera, {1.f, 2.f, 3.f}));
        pending.parameters.inverseViewProjection = core::inverse(vp);
        pending.parameters.cameraTime = {camera.x, camera.y, camera.z, 0.f};
        pending.parameters.jitter.w = orthographic ? 1.f : 0.f;
        ScenePbrView view;
        assert(!ScenePbrCloudComposition::view(pending, view));
        ScenePbrFrameConstants frame;
        assert(!ScenePbrProducer::frameConstants(vp, light, view, *geometry, frame));
        assert(!ScenePbrCloudComposition::validateView(pending, frame));
        assert(frame.cameraPosition.w == (orthographic ? 0.f : 1.f));
        frame.cameraPosition.x += .125f;
        expect(
            ScenePbrCloudComposition::validateView(pending, frame), "SCENE-CLOUD-COMPOSITION-VIEW");
        pending.parameters.jitter.w = .5f;
        expect(ScenePbrCloudComposition::view(pending, view), "SCENE-CLOUD-COMPOSITION-VIEW");
    }
    core::Vec4 sentinel{1.f, 2.f, 3.f, 4.f};
    expect(ScenePbrProducer::viewConstants({}, sentinel), "SCENE-PBR-CAMERA");
    assert(sentinel.w == 4.f);
    expect(ScenePbrProducer::viewConstants({ScenePbrView::Kind::Orthographic, {}}, sentinel),
        "SCENE-PBR-CAMERA");
    auto excessive = light;
    excessive.intensity = SceneOpaqueProducer::maxLinearColor;
    ScenePbrFrameConstants frame;
    expect(ScenePbrProducer::frameConstants(core::Mat4::identity(),
               excessive,
               {ScenePbrView::Kind::Perspective, {}},
               *geometry,
               frame),
        "SCENE-PBR-RGBA16F-RANGE");
}

void pipelineAndPayload()
{
    auto device = rhi::createNullDevice();
    rhi::DescriptorLayoutDesc bindings;
    bindings.name = "ScenePbr.Contract";
    for (std::uint32_t i = 0; i < 9u; ++i)
        bindings.bindings.push_back({i,
            i == 0u || i == 2u ? rhi::DescriptorType::UniformBuffer
                : i == 1u      ? rhi::DescriptorType::ReadOnlyStorageBuffer
                : i == 8u      ? rhi::DescriptorType::Sampler
                               : rhi::DescriptorType::SampledTexture,
            i == 0u       ? rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment
                : i == 1u ? rhi::ShaderStage::Vertex
                          : rhi::ShaderStage::Fragment});
    rhi::PipelineLayoutDesc ld;
    ld.descriptorLayouts.push_back(bindings);
    ld.descriptorSets.push_back({0u, bindings.name});
    auto layout = device->createPipelineLayout(ld).takeValue();
    assert(layout);
    rhi::ShaderPackageDesc shader;
    for (const auto& b : bindings.bindings)
        shader.reflection.descriptorBindings.push_back(rhi::makeShaderReflectionBinding(0u, b));
    rhi::RenderPipelineDesc d;
    d.layout = layout.get();
    d.shaderPackage = &shader;
    d.vertexShader.entryPoint = "vertexMain";
    d.fragmentShader.entryPoint = "fragmentMain";
    d.dynamicViewportScissor = true;
    d.cullMode = rhi::CullMode::None;
    d.colorFormat = rhi::TextureFormat::Rgba16Float;
    d.colorTargets = {{d.colorFormat}};
    d.depthFormat = rhi::TextureFormat::D32Float;
    d.depthStencil.depthTestEnabled = d.depthStencil.depthWriteEnabled = true;
    d.depthStencil.depthCompare = rhi::CompareOp::Less;
    assert(!ScenePbrProducer::validatePipeline(d));
    shader.reflection.descriptorBindings[0].stages = rhi::ShaderStage::Fragment;
    expect(ScenePbrProducer::validatePipeline(d), "SCENE-PBR-SHADER-ABI");
    shader.reflection.descriptorBindings[0].stages = bindings.bindings[0].stages;
    d.depthStencil.depthWriteEnabled = false;
    assert(ScenePbrProducer::validatePipeline(d));
    d.depthStencil.depthWriteEnabled = true;
    for (std::uint32_t i : {9u, 10u}) {
        rhi::DescriptorBindingDesc b{
            i, rhi::DescriptorType::ReadOnlyStorageBuffer, rhi::ShaderStage::Vertex};
        ld.descriptorLayouts[0].bindings.push_back(b);
        shader.reflection.descriptorBindings.push_back(rhi::makeShaderReflectionBinding(0u, b));
    }
    auto skinLayout = device->createPipelineLayout(ld).takeValue();
    assert(skinLayout);
    d.layout = skinLayout.get();
    assert(!ScenePbrProducer::validatePipeline(d, true));
    assert(ScenePbrProducer::validatePipeline(d));
    shader.reflection.descriptorBindings.back().stages = rhi::ShaderStage::Fragment;
    expect(ScenePbrProducer::validatePipeline(d, true), "SCENE-PBR-SHADER-ABI");
    for (auto backend :
        {rhi::Backend::Null, rhi::Backend::Vulkan, rhi::Backend::Metal, rhi::Backend::WebGPU})
        assert(bool(ScenePbrProducer::textureExecutionDiagnostic(backend, 5u, 65536u))
            == (backend != rhi::Backend::Vulkan));
}

void nullSmoke()
{
    tests::ScenePbrFixture f;
    std::shared_ptr<const ScenePbrGeometry> geometry;
    assert(!f.create(geometry));
    auto device = rhi::createNullDevice();
    ScenePbrProducer producer;
    ScenePbrWindowPipeline window;
    core::SharedPtr<const ScenePbrWindowAssets> assets;
    resource::ResourceManager resources;
    RenderPipelineCreateContext context{
        *device, rhi::TextureFormat::Rgba16Float, rhi::TextureFormat::D32Float, {32, 24}};
    ScenePbrWindowPipeline::Budget windowBudget{
        2, false, 2, 1, 4096, 4096, 65536, core::makeShared<core::CpuMemoryQuota>(65536)};
    assert(!window.frameInputsReady(0));
    assert(ScenePbrWindowAssets::capture(resources, geometry, windowBudget, assets).diagnostics
        == "SCENE-PBR-WINDOW-OPT-IN");
    windowBudget.prototypeOptIn = true;
    windowBudget.contractVersion = 1;
    assert(ScenePbrWindowAssets::capture(resources, geometry, windowBudget, assets).diagnostics
        == "SCENE-PBR-WINDOW-OPT-IN");
    windowBudget.contractVersion = 2;
    windowBudget.maxBufferBytes = 1;
    assert(ScenePbrWindowAssets::capture(resources, geometry, windowBudget, assets).diagnostics
        == "SCENE-PBR-WINDOW-BUFFER-BUDGET");
    windowBudget.maxBufferBytes = 65536;
    assert(ScenePbrWindowAssets::capture(resources, geometry, windowBudget, assets).diagnostics
        == "SCENE-PBR-WINDOW-SHADER");
    assert(!assets && !window.frameInputsReady(0));
    assert(window.create(context, assets).diagnostics == "SCENE-PBR-WINDOW-PROFILE");
    SceneOpaqueProducerBudget b;
    b.contractVersion = 1u;
    b.prototypeOptIn = true;
    b.maxCpuBytes = b.maxGpuBytes = 65536u;
    b.quota = core::makeShared<core::CpuMemoryQuota>(b.maxCpuBytes);
    b.sourceQuota = core::makeShared<core::CpuMemoryQuota>(65536u);
    b.retainedGpuBytes = core::makeShared<core::AtomicCapacityBudget>(b.maxGpuBytes);
    b.shaderSourceSha256.fill('a');
    std::array<ScenePbrMaterialBinding, 1u> bindings;
    expect(producer.create(*device, geometry, bindings, b).diagnosticId(),
        "RHI-ORIGINAL-DEVICE-LIFETIME-EXPIRED");
    auto lifetimeQuota = core::makeShared<core::CpuMemoryQuota>(b.maxCpuBytes);
    assert(device
            ->prepareOriginalDeviceLifetime(
                {1u,
                    true,
                    1u,
                    rhi::OriginalDeviceLifetimeContract::retainedOwnerCount,
                    b.maxCpuBytes},
                lifetimeQuota)
            .ok());
    expect(producer.create(*device, geometry, bindings, b).diagnosticId(),
        "RHI-ORDINARY-TEXTURE-UPLOAD-NULL-VALIDATOR");
    assert(!producer.geometryBuffer() && !producer.geometry() && b.retainedGpuBytes->used() == 0u);
    const auto package = rhi::test::GeneratedShaderPackageFixture::nullHiddenFrame();
    arp::test::NullHiddenFrameSmokeConfig config{
        "ScenePbr.NullContract", {32u, 24u}, rhi::TextureFormat::Bgra8Unorm, 2u};
    config.shaderPackage = &package;
    const auto smoke = arp::test::NullHiddenFrameFixture(*device).run(config);
    assert(smoke.success && smoke.submittedFrameCount == 2u);
    std::cout << "ScenePbr Null hidden-frame; native sampled content remains fail-closed\n";
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--null-hidden-frame")
        nullSmoke();
    else {
        geometryAndMaterials();
        skinningGeometry();
        camerasAndHdr();
        pipelineAndPayload();
    }
    std::cout << "ScenePbrProducer/1 CPU contract passed; no native authority\n";
}
