#include "renderer/render_graph/compiled_frame_graph.h"
#include "renderer/visibility/depth_pyramid_contract.h"
#include "renderer/visibility/depth_pyramid_renderer.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/capability_override_device.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string_view>

using arp::renderer::visibility::DepthPyramidExtent;
using arp::renderer::visibility::depthPyramidMipExtent;
using arp::renderer::visibility::depthPyramidMipLevelCount;
using arp::renderer::visibility::isConservativelyOccludedByMaxDepth;
using arp::renderer::visibility::validDepthPyramidExtent;

namespace {
using namespace arp;
using renderer::visibility::DepthPyramidRenderer;

void recordFrame(rhi::GpuDevice& device, DepthPyramidRenderer& renderer)
{
    render_graph::FrameGraph graph(device);
    rhi::TextureDesc depth;
    depth.label = "DepthPyramidFailure.SourceDepth";
    depth.extent = {renderer.extent().width, renderer.extent().height, 1u};
    depth.format = rhi::TextureFormat::D32Float;
    depth.usage = rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled;
    depth.memory = rhi::MemoryUsage::Transient;
    const auto source = graph.createTransientTexture(depth);
    graph.addPass("DepthPyramidFailure.DepthPrepass")
        .writeAttachment(
            source, rhi::ResourceState::DepthAttachment, rhi::LoadOp::Clear, rhi::StoreOp::Store)
        .execute([](render_graph::RenderContext&) {});
    renderer::visibility::DepthPyramidGraphOutputs outputs;
    assert(renderer.contributeGraph({graph, source, 0u}, outputs).success);
    graph.addPass("DepthPyramidFailure.Consumer")
        .read(outputs.texture, rhi::ResourceState::ShaderRead)
        .execute([](render_graph::RenderContext&) {});
    graph.execute();
}

void failureRecovery()
{
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice proxy(*device, nullptr);
    proxy.observeDescriptorWrites();
    DepthPyramidRenderer renderer;
    const auto create = [&] {
        return renderer.create({proxy, {33u, 17u}, ARP_SHADER_DIR "/depth_pyramid.slang"});
    };
    for (const auto* label : {"DepthPyramidCopyPipeline",
             "DepthPyramidReducePipeline",
             "DepthPyramidDescriptorArena",
             "DepthPyramid",
             "DepthPyramidSampled",
             "DepthPyramidSampledMip",
             "DepthPyramidStorageMip",
             "DepthPyramidCopyDummySampled",
             "DepthPyramidCopyDummySampledView"}) {
        const auto before = device->memoryStats();
        proxy.failObjectCreation(label);
        const auto failed = create();
        assert(!failed.success && failed.diagnostics == "TEST-OBJECT-CREATE-FAILED");
        assert(!renderer.created() && !renderer.texture() && !renderer.sampledView());
        assert(proxy.objectCreationsAfterFailure() == 0u);
        assert(device->memoryStats().allocatedBytes == before.allocatedBytes
            && device->memoryStats().liveResourceCount == before.liveResourceCount);
        proxy.failObjectCreation({});
        assert(create().success);
        renderer.release();
    }
    assert(create().success);
    {
        const auto old = renderer.texture();
        const auto* view = renderer.sampledView();
        const auto before = device->memoryStats();
        for (const auto* label : {"DepthPyramid",
                 "DepthPyramidSampled",
                 "DepthPyramidSampledMip",
                 "DepthPyramidStorageMip"}) {
            for (unsigned retry = 0; retry != 2u; ++retry) {
                proxy.failObjectCreation(label);
                const auto failed = renderer.resize({64u, 32u});
                assert(!failed.success && failed.diagnostics == "TEST-OBJECT-CREATE-FAILED");
                assert(renderer.created() && renderer.texture() == old
                    && renderer.sampledView() == view);
                assert((renderer.extent() == DepthPyramidExtent{33u, 17u}));
                assert(renderer.mipLevelCount() == 6u);
                assert(device->memoryStats().allocatedBytes == before.allocatedBytes
                    && device->memoryStats().liveResourceCount == before.liveResourceCount);
                assert(proxy.objectCreationsAfterFailure() == 0u);
            }
            assert(renderer.resize({33u, 17u}).success);
        }
        proxy.failObjectCreation({});
        assert(renderer.resize({64u, 32u}).success && renderer.texture() != old);
    }
    for (std::uint32_t binding = 0; binding != 3u; ++binding) {
        proxy.failDescriptorWrites(binding);
        const auto submitted = device->queue().submitCount();
        bool rejected = false;
        try {
            recordFrame(proxy, renderer);
        } catch (const core::DiagnosticError& error) {
            rejected = std::string_view(error.what()) == "TEST-DESCRIPTOR-WRITE-FAILED";
        }
        assert(rejected && device->queue().submitCount() == submitted);
        assert(proxy.descriptorWriteMask() == ((std::uint64_t{1u} << binding) - 1u));
        proxy.failDescriptorWrites();
        recordFrame(proxy, renderer);
    }
    using Point = tests::CommandRecordFailure::Point;
    for (const auto* pass : {"DepthPyramid.Copy", "DepthPyramid.Reduce"}) {
        for (auto point : {Point::Begin,
                 Point::Pipeline,
                 Point::Descriptor,
                 Point::PushConstants,
                 Point::Dispatch,
                 Point::End}) {
            proxy.failComputeRecording(pass, point);
            const auto submitted = device->queue().submitCount();
            bool rejected = false;
            try {
                recordFrame(proxy, renderer);
            } catch (const core::DiagnosticError& error) {
                rejected = std::string_view(error.what()) == "TEST-COMPUTE-RECORD-FIRST-FAILURE";
            }
            assert(rejected && device->queue().submitCount() == submitted);
            assert(proxy.computeRecordingFailureStats().targetMatched
                && proxy.computeRecordingFailureStats().failed);
            proxy.clearComputeRecordingFailure();
            recordFrame(proxy, renderer);
        }
    }
    renderer.release();
    assert(device->memoryStats().allocatedBytes == 0u);
}
} // namespace

int main()
{
    failureRecovery();
    assert(!validDepthPyramidExtent({0u, 720u}));
    assert(!validDepthPyramidExtent({1280u, 0u}));
    assert(depthPyramidMipLevelCount({0u, 0u}) == 0u);
    assert(depthPyramidMipLevelCount({1u, 1u}) == 1u);
    assert(depthPyramidMipLevelCount({1280u, 720u}) == 11u);
    assert(depthPyramidMipLevelCount({3u, 5u}) == 3u);

    assert((depthPyramidMipExtent({3u, 5u}, 0u) == DepthPyramidExtent{3u, 5u}));
    assert((depthPyramidMipExtent({3u, 5u}, 1u) == DepthPyramidExtent{1u, 2u}));
    assert((depthPyramidMipExtent({3u, 5u}, 2u) == DepthPyramidExtent{1u, 1u}));
    assert((depthPyramidMipExtent({3u, 5u}, 3u) == DepthPyramidExtent{}));

    assert(isConservativelyOccludedByMaxDepth(0.8f, 0.7f));
    assert(!isConservativelyOccludedByMaxDepth(0.7f, 0.7f));
    assert(!isConservativelyOccludedByMaxDepth(0.2f, 0.7f));

    auto device = arp::rhi::createNullDevice();
    assert(device);
    arp::renderer::visibility::DepthPyramidRenderer renderer;
    const auto shaderPath = std::filesystem::path(ARP_SHADER_DIR) / "depth_pyramid.slang";
    const auto created = renderer.create({
        *device,
        {33u, 17u},
        shaderPath.string().c_str(),
    });
    assert(created.success);
    assert(renderer.mipLevelCount() == 6u);

    arp::render_graph::FrameGraph graph(*device);
    arp::rhi::TextureDesc depthDesc;
    depthDesc.label = "DepthPyramidContract.SourceDepth";
    depthDesc.extent = {33u, 17u, 1u};
    depthDesc.format = arp::rhi::TextureFormat::D32Float;
    depthDesc.usage = arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled;
    depthDesc.memory = arp::rhi::MemoryUsage::Transient;
    const auto sourceDepth = graph.createTransientTexture(depthDesc);
    graph.addPass("DepthPyramidContract.DepthPrepass")
        .writeAttachment(sourceDepth,
            arp::rhi::ResourceState::DepthAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});
    arp::renderer::visibility::DepthPyramidGraphOutputs outputs;
    const auto contribution = renderer.contributeGraph({graph, sourceDepth, 0u}, outputs);
    assert(contribution.success);
    assert(outputs.mipLevelCount == 6u);
    graph.addPass("DepthPyramidContract.Consumer")
        .read(outputs.texture, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});
    const auto compiled = graph.compile();
    bool depthToCopy = false;
    bool copyToReduce = false;
    bool reduceToConsumer = false;
    std::uint32_t reductionCount = 0u;
    for (std::size_t passIndex = 0u; passIndex < compiled.passes().size(); ++passIndex) {
        if (compiled.passes()[passIndex].name != "DepthPyramid.Reduce")
            continue;
        const auto& uses = compiled.passResourceUses()[passIndex];
        assert(uses.size() == 2u);
        assert(uses[0].state == arp::rhi::ResourceState::ShaderWrite);
        assert(uses[1].state == arp::rhi::ResourceState::ShaderWrite);
        assert(uses[0].textureRange.baseMipLevel == reductionCount);
        assert(uses[1].textureRange.baseMipLevel == reductionCount + 1u);
        assert(uses[0].resourceAccess == arp::rhi::ResourceAccess::ShaderRead);
        assert(uses[1].resourceAccess == arp::rhi::ResourceAccess::ShaderWrite);
        ++reductionCount;
    }
    assert(reductionCount == renderer.mipLevelCount() - 1u);
    for (const auto& dependency : compiled.dependencies()) {
        const auto& from = compiled.passes()[dependency.fromPass].name;
        const auto& to = compiled.passes()[dependency.toPass].name;
        depthToCopy = depthToCopy
            || (from == "DepthPyramidContract.DepthPrepass" && to == "DepthPyramid.Copy");
        copyToReduce = copyToReduce || (from == "DepthPyramid.Copy" && to == "DepthPyramid.Reduce");
        reduceToConsumer = reduceToConsumer
            || (from == "DepthPyramid.Reduce" && to == "DepthPyramidContract.Consumer");
    }
    assert(depthToCopy);
    assert(copyToReduce);
    assert(reduceToConsumer);
    graph.execute();
    assert(renderer.resize({64u, 32u}).success);
    assert(renderer.mipLevelCount() == 7u);
    renderer.release();
    assert(!renderer.created());

    std::printf("depth_pyramid_contract_tests: all assertions passed\n");
    return 0;
}
