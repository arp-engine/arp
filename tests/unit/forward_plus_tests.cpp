#include "renderer/lighting/forward_plus.h"
#include "renderer/lighting/forward_plus_feature.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/capability_override_device.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string_view>

using namespace arp::renderer::lighting;

namespace {

ForwardPlusDeviceLimits testLimits()
{
    return {
        ForwardPlusCapabilityMode::Native,
        true,
        true,
        true,
        256u,
        256u,
        256u,
        32768u,
        8u,
        128u * 1024u * 1024u,
    };
}

ForwardPlusFeatureOutputs contributeFrame(
    arp::render_graph::FrameGraph& graph, ForwardPlusFeature& feature, const RenderLightPlan& plan)
{
    using namespace arp;
    rhi::TextureDesc depth;
    depth.label = "ForwardPlusFailure.Depth";
    depth.extent = {32u, 16u, 1u};
    depth.format = rhi::TextureFormat::D32Float;
    depth.usage = rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled;
    depth.memory = rhi::MemoryUsage::Transient;
    const auto source = graph.createTransientTexture(depth);
    graph.addPass("ForwardPlusFailure.DepthPrepass")
        .writeAttachment(
            source, rhi::ResourceState::DepthAttachment, rhi::LoadOp::Clear, rhi::StoreOp::Store)
        .execute([](render_graph::RenderContext&) {});
    ForwardPlusCullView view;
    for (auto i : {0u, 5u, 10u, 15u})
        view.viewRows[i] = 1.0f;
    view.projectionScale[0] = 1.0f;
    view.projectionScale[1] = -1.0f;
    view.depthScale = 1.01f;
    view.depthBias = -0.1f;
    ForwardPlusFeatureOutputs outputs;
    assert(feature.contributeGraph({graph, source, plan, view, 0u}, outputs).success);
    graph.addPass("ForwardPlusFailure.Consumer")
        .read(outputs.opaqueHeaders, rhi::ResourceState::ShaderRead)
        .read(outputs.opaqueIndices, rhi::ResourceState::ShaderRead)
        .execute([](render_graph::RenderContext&) {});
    return outputs;
}

void failureRecovery()
{
    using namespace arp;
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice proxy(*device, nullptr);
    proxy.observeDescriptorWrites();
    ForwardPlusFeature feature;
    ForwardPlusConfig config;
    config.maxDirectionalLights = 1u;
    config.maxLocalLights = 8u;
    config.maxLocalLightsPerTile = 8u;
    const auto create = [&] {
        return feature.create(
            {proxy, {32u, 16u}, config, ARP_SHADER_DIR "/forward_plus_cull.slang"});
    };
    for (const auto* label : {"ForwardPlusCullPipeline",
             "ForwardPlusDescriptorArena",
             "ForwardPlusCullConstants0",
             "ForwardPlusShadingConstants0",
             "ForwardPlusDirectionalUpload0",
             "ForwardPlusLocalUpload0",
             "ForwardPlusCullConstants1",
             "ForwardPlusShadingConstants1",
             "ForwardPlusDirectionalUpload1",
             "ForwardPlusLocalUpload1"}) {
        const auto before = device->memoryStats();
        proxy.failObjectCreation(label);
        const auto failed = create();
        assert(!failed.success && failed.cause.diagnosticIdView() == "TEST-OBJECT-CREATE-FAILED");
        assert(failed.diagnostic.code == ForwardPlusDiagnosticCode::CapabilityUnavailable
            && failed.diagnostic.message == "TEST-OBJECT-CREATE-FAILED");
        assert(failed.diagnostic.id
            == (std::string_view(label) == "ForwardPlusCullPipeline"
                    ? "ARP-FORWARD-PLUS-COMPUTE-PIPELINE"
                    : std::string_view(label) == "ForwardPlusDescriptorArena"
                    ? "ARP-FORWARD-PLUS-DESCRIPTOR-ARENA"
                    : "ARP-FORWARD-PLUS-FRAME-RESOURCES"));
        assert(!feature.created() && proxy.objectCreationsAfterFailure() == 0u);
        assert(device->memoryStats().allocatedBytes == before.allocatedBytes
            && device->memoryStats().liveResourceCount == before.liveResourceCount);
        proxy.failObjectCreation({});
        assert(create().success);
        feature.release();
    }
    assert(create().success);
    RenderLightPlan plan;
    plan.path = LightingPath::ForwardPlus;
    plan.directionalLights.push_back({});
    GpuLocalLight light;
    light.positionAndRange = {0.0f, 0.0f, 2.0f, 0.25f};
    plan.localLights.push_back(light);
    {
        render_graph::FrameGraph graph(proxy);
        contributeFrame(graph, feature, plan);
        rhi::DescriptorLayoutDesc layout;
        layout.name = "ForwardPlusFailure.Shading";
        appendForwardPlusShadingBindings(layout);
        auto arena = proxy.createDescriptorArena({"ForwardPlusFailure.Arena", 1u, 5u}).takeValue();
        auto set = arena->allocateDescriptorSet({"ForwardPlusFailure.Set", layout}).takeValue();
        const auto submitted = device->queue().submitCount();
        for (std::uint32_t binding = 6u; binding != 11u; ++binding) {
            proxy.failDescriptorWrites(binding);
            const auto failed =
                feature.writeShadingDescriptors(*set, ForwardPlusLightList::OpaqueDepthBounded, 0u);
            assert(!failed.success && failed.diagnostic.id == "ARP-FORWARD-PLUS-DESCRIPTOR-WRITE"
                && failed.diagnostic.message == "TEST-DESCRIPTOR-WRITE-FAILED");
            assert(proxy.descriptorWriteMask()
                == ((std::uint64_t{1u} << binding) - (std::uint64_t{1u} << 6u)));
            assert(device->queue().submitCount() == submitted);
            proxy.failDescriptorWrites();
            assert(
                feature.writeShadingDescriptors(*set, ForwardPlusLightList::OpaqueDepthBounded, 0u)
                    .success);
            assert(proxy.descriptorWriteMask()
                == ((std::uint64_t{1u} << 11u) - (std::uint64_t{1u} << 6u)));
        }
        proxy.failBufferWrites("ForwardPlusShadingConstants0");
        const auto failed =
            feature.writeShadingDescriptors(*set, ForwardPlusLightList::OpaqueDepthBounded, 0u);
        assert(!failed.success && failed.diagnostic.id == "ARP-FORWARD-PLUS-SHADING-CONSTANT-UPLOAD"
            && failed.cause.diagnosticIdView() == "TEST-BUFFER-UPLOAD-FAILED");
        proxy.failBufferWrites({});
        graph.execute();
    }
    using Point = tests::CommandRecordFailure::Point;
    for (auto point :
        {Point::Begin, Point::Pipeline, Point::Descriptor, Point::Dispatch, Point::End}) {
        proxy.failComputeRecording("ForwardPlus.Cull", point);
        const auto submitted = device->queue().submitCount();
        {
            render_graph::FrameGraph graph(proxy);
            contributeFrame(graph, feature, plan);
            bool rejected = false;
            try {
                graph.execute();
            } catch (const core::DiagnosticError& error) {
                rejected = std::string_view(error.what()) == "TEST-COMPUTE-RECORD-FIRST-FAILURE";
            }
            assert(rejected && device->queue().submitCount() == submitted);
            assert(proxy.computeRecordingFailureStats().targetMatched
                && proxy.computeRecordingFailureStats().failed);
        }
        proxy.clearComputeRecordingFailure();
        render_graph::FrameGraph retry(proxy);
        contributeFrame(retry, feature, plan);
        retry.execute();
    }
    feature.release();
    assert(device->memoryStats().allocatedBytes == 0u);
}

} // namespace

int main()
{
    failureRecovery();
    ForwardPlusConfig config;
    assert(config.tileSize == 16u);
    assert(config.maxDirectionalLights == 4u);
    assert(config.maxLocalLights == 512u);
    assert(config.maxLocalLightsPerTile == 64u);
    assert(forwardPlusTileCount(33u, 16u) == 3u);

    assert(validateForwardPlusConfig(config, {1920u, 1080u}, testLimits()).success);
    auto insufficient = testLimits();
    insufficient.maxComputeWorkgroupInvocations = 128u;
    const auto rejected = validateForwardPlusConfig(config, {1920u, 1080u}, insufficient);
    assert(!rejected.success);
    assert(rejected.diagnostic.code == ForwardPlusDiagnosticCode::WorkgroupLimitExceeded);

    arp::core::pmr::Vector<RenderLight> lights;
    RenderLight sun;
    sun.type = RenderLightType::Directional;
    sun.castsShadow = true;
    lights.push_back(sun);
    for (std::uint32_t index = 0u; index < 12u; ++index) {
        RenderLight point;
        point.type = RenderLightType::Point;
        point.position = {static_cast<float>(index), 1.0f, 4.0f};
        point.range = 5.0f;
        lights.push_back(point);
    }
    RenderLightPlan plan;
    assert(buildRenderLightPlan(LightingPath::ForwardPlus, config, lights, plan).success);
    assert(plan.directionalLights.size() == 1u);
    assert(plan.localLights.size() == 12u);
    assert(plan.primaryDirectionalCastsShadow);
    const auto legacyTruncated =
        buildRenderLightPlan(LightingPath::LegacyForward8, config, lights, plan);
    assert(legacyTruncated.success);
    assert(plan.path == LightingPath::LegacyForward8);
    assert(plan.directionalLights.size() == 1u);
    assert(plan.localLights.size() == 7u);
    assert(buildRenderLightPlan(LightingPath::ForwardPlus, config, lights, plan).success);

    ForwardPlusConfig tinyConfig;
    tinyConfig.maxLocalLights = 8u;
    tinyConfig.maxLocalLightsPerTile = 2u;
    arp::core::pmr::Vector<ForwardPlusTileDepthRange> depths{
        {0.2f, 0.5f},
        {0.2f, 0.5f},
    };
    arp::core::pmr::Vector<ForwardPlusProjectedLight> projected{
        {0u, 0u, 0u, 15u, 15u, 0.25f, 0.30f},
        {1u, 0u, 0u, 31u, 15u, 0.70f, 0.80f},
    };
    ForwardPlusReferenceCuller culler;
    auto culled = culler.cull(tinyConfig, {32u, 16u}, depths, projected);
    assert(culled.success);
    assert(culled.opaqueHeaders[0].count == 1u);
    assert(culled.opaqueHeaders[1].count == 0u);
    assert(culled.conservativeHeaders[0].count == 2u);
    assert(culled.conservativeHeaders[1].count == 1u);
    assert(culled.opaqueIndices[0] == 0u);

    projected.push_back({2u, 0u, 0u, 15u, 15u, 0.25f, 0.30f});
    auto overflow = culler.cull(tinyConfig, {32u, 16u}, depths, projected);
    assert(!overflow.success);
    assert(overflow.overflow.overflowed);
    assert(overflow.overflow.tileX == 0u && overflow.overflow.tileY == 0u);
    assert(overflow.overflow.requiredCount == 3u);
    assert(overflow.overflow.capacity == 2u);
    assert(overflow.diagnostic.code == ForwardPlusDiagnosticCode::TileLightOverflow);

    ForwardPlusCullView view;
    view.viewRows[0] = 1.0f;
    view.viewRows[5] = 1.0f;
    view.viewRows[10] = 1.0f;
    view.viewRows[15] = 1.0f;
    view.projectionScale[0] = 1.0f;
    view.projectionScale[1] = 1.0f;
    arp::core::pmr::Vector<GpuLocalLight> preflightLights;
    for (std::uint32_t index = 0u; index < 3u; ++index) {
        GpuLocalLight light;
        light.positionAndRange = {0.0f, 0.0f, 2.0f, 0.25f};
        preflightLights.push_back(light);
    }
    std::uint16_t tileCounts[1]{};
    const auto preflight = preflightForwardPlusConservativeTileBudget(
        tinyConfig, {16u, 16u}, preflightLights, view, tileCounts, std::size(tileCounts));
    assert(!preflight.success);
    assert(preflight.overflow.overflowed);
    assert(preflight.overflow.tileX == 0u && preflight.overflow.tileY == 0u);
    assert(preflight.overflow.requiredCount == 3u);
    assert(preflight.overflow.conservativeList);

    auto device = arp::rhi::createNullDevice();
    assert(device);
    auto deviceLimits = forwardPlusDeviceLimits(device->capabilities());
    assert(deviceLimits.mode == ForwardPlusCapabilityMode::Equivalent);
    arp::render_graph::FrameGraph graph(*device);
    arp::rhi::TextureDesc depthDesc;
    depthDesc.label = "FeatureLab.ExactDepth";
    depthDesc.extent = {32u, 16u, 1u};
    depthDesc.format = arp::rhi::TextureFormat::D32Float;
    depthDesc.usage = arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled;
    depthDesc.memory = arp::rhi::MemoryUsage::Transient;
    const auto depth = graph.createTransientTexture(depthDesc);
    graph.addPass("FeatureLab.DepthPrepass")
        .writeAttachment(depth,
            arp::rhi::ResourceState::DepthAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});

    ForwardPlusFeature feature;
    tinyConfig.maxDirectionalLights = 1u;
    const auto shaderPath = std::filesystem::path(ARP_SHADER_DIR) / "forward_plus_cull.slang";
    const auto featureCreated = feature.create({
        *device,
        {32u, 16u},
        tinyConfig,
        shaderPath.string().c_str(),
    });
    if (!featureCreated.success) {
        std::fprintf(stderr,
            "%s: %s\n",
            featureCreated.diagnostic.id.c_str(),
            featureCreated.diagnostic.message.c_str());
    }
    assert(featureCreated.success);
    ForwardPlusFeatureOutputs outputs;
    ForwardPlusCullView cullView;
    cullView.viewRows[0] = 1.0f;
    cullView.viewRows[5] = 1.0f;
    cullView.viewRows[10] = 1.0f;
    cullView.viewRows[15] = 1.0f;
    cullView.projectionScale[0] = 1.0f;
    cullView.projectionScale[1] = -1.0f;
    cullView.depthScale = 1.01f;
    cullView.depthBias = -0.1f;
    arp::core::pmr::Vector<RenderLight> graphLights;
    graphLights.push_back(sun);
    graphLights.push_back(lights[1]);
    graphLights.push_back(lights[2]);
    RenderLightPlan graphPlan;
    assert(buildRenderLightPlan(LightingPath::ForwardPlus, tinyConfig, graphLights, graphPlan)
            .success);
    assert(feature
            .contributeGraph(
                {
                    graph,
                    depth,
                    graphPlan,
                    cullView,
                    0u,
                },
                outputs)
            .success);
    for (const auto handle : {outputs.directionalLights,
             outputs.localLights,
             outputs.opaqueHeaders,
             outputs.opaqueIndices,
             outputs.conservativeHeaders,
             outputs.conservativeIndices,
             outputs.overflowTelemetry}) {
        assert(graph.isTransient(handle));
        assert(graph.buffer(handle).desc().memory == arp::rhi::MemoryUsage::GpuOnly);
    }
    graph.addPass("FeatureLab.OpaqueConsumer")
        .read(outputs.opaqueHeaders, arp::rhi::ResourceState::ShaderRead)
        .read(outputs.opaqueIndices, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("FeatureLab.TransparentConsumer")
        .read(outputs.conservativeHeaders, arp::rhi::ResourceState::ShaderRead)
        .read(outputs.conservativeIndices, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});
    const auto compiled = graph.compile();
    bool depthToCull = false;
    bool uploadToCull = false;
    for (const auto& dependency : compiled.dependencies()) {
        const auto& from = compiled.passes()[dependency.fromPass].name;
        const auto& to = compiled.passes()[dependency.toPass].name;
        depthToCull =
            depthToCull || (from == "FeatureLab.DepthPrepass" && to == "ForwardPlus.Cull");
        uploadToCull =
            uploadToCull || (from == "ForwardPlus.LightUpload" && to == "ForwardPlus.Cull");
    }
    assert(depthToCull);
    assert(uploadToCull);
    graph.execute();
    const auto resized = feature.resize({64u, 32u});
    assert(resized.success);
    assert(feature.extent().width == 64u && feature.extent().height == 32u);
    const auto invalidResize = feature.resize({0u, 32u});
    assert(!invalidResize.success);
    assert(invalidResize.diagnostic.code == ForwardPlusDiagnosticCode::InvalidExtent);
    feature.release();
    assert(!feature.created());

    std::printf("forward_plus_tests: all assertions passed\n");
    return 0;
}
