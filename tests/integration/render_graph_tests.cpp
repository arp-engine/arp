#include "core/memory/cpu_allocator.h"
#include "fixtures/capability_override_device.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "renderer/render_graph/frame_graph_compile_cache.h"
#include "renderer/render_graph/render_graph.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi_shader_package_test_helpers.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace {

void enableTransientAliasingForCompilerContract(arp::rhi::DeviceCapabilities& capabilities)
{
    capabilities.memory.transientAliasing = true;
    capabilities.features.transientAliasing = true;
}

arp::rhi::TextureDesc textureDesc(std::pmr::string label,
    arp::rhi::Extent3D extent,
    arp::rhi::TextureFormat format,
    arp::rhi::TextureUsage usage,
    arp::rhi::ResourceState initialState = arp::rhi::ResourceState::Undefined)
{
    return arp::rhi::TextureDesc{
        std::move(label),
        extent,
        format,
        usage,
        arp::rhi::MemoryUsage::GpuOnly,
        initialState,
        1,
    };
}

arp::rhi::BufferDesc bufferDesc(std::pmr::string label,
    std::uint64_t sizeBytes,
    arp::rhi::ResourceUsage usage,
    arp::rhi::ResourceState initialState = arp::rhi::ResourceState::Undefined)
{
    return arp::rhi::BufferDesc{
        std::move(label),
        sizeBytes,
        usage,
        arp::rhi::MemoryUsage::GpuOnly,
        initialState,
    };
}

void test_texture_pass_order_and_transitions()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto color = graph.createTexture(textureDesc("HdrColor",
        {1920, 1080, 1},
        arp::rhi::TextureFormat::Rgba16Float,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    bool clearExecuted = false;
    bool presentExecuted = false;

    graph.addPass("Clear")
        .writeAttachment(color,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([&](arp::render_graph::RenderContext&) {
            clearExecuted = true;
        });

    graph.addPass("Present")
        .read(color, arp::rhi::ResourceState::Present)
        .execute([&](arp::render_graph::RenderContext&) {
            presentExecuted = true;
        });

    const auto compiled = graph.compile();
    assert(compiled.passCount() == 2);
    assert(compiled.executablePassCount() == 2);
    assert(compiled.executionOrder()[0] == 0);
    assert(compiled.executionOrder()[1] == 1);
    assert(compiled.loadStorePlan().size() == 1);
    assert(compiled.loadStorePlan()[0].passName == std::pmr::string("Clear"));
    assert(compiled.loadStorePlan()[0].loadOp == arp::rhi::LoadOp::Clear);
    assert(compiled.loadStorePlan()[0].storeOp == arp::rhi::StoreOp::Store);

    graph.execute();

    assert(clearExecuted);
    assert(presentExecuted);
    assert(graph.executionTrace().size() == 2);
    assert(graph.executionTrace()[0] == std::pmr::string("Clear"));
    assert(graph.executionTrace()[1] == std::pmr::string("Present"));
    assert(graph.texture(color).state() == arp::rhi::ResourceState::Present);
}

void test_compile_orders_passes_by_resource_dependencies()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    const auto color = graph.createTexture(textureDesc("DependencyColor",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("ToneMap")
        .read(color, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("SceneColor")
        .writeAttachment(color,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});

    const auto compiled = graph.compile();
    assert(compiled.executablePassCount() == 2);
    assert(compiled.passes()[compiled.executionOrder()[0]].name == std::pmr::string("SceneColor"));
    assert(compiled.passes()[compiled.executionOrder()[1]].name == std::pmr::string("ToneMap"));
    assert(compiled.resourceLifetimes().size() == 1);
    assert(compiled.resourceLifetimes()[0].resourceName == std::pmr::string("DependencyColor"));
    assert(compiled.resourceLifetimes()[0].producerPassName == std::pmr::string("SceneColor"));
    assert(compiled.resourceLifetimes()[0].consumerPassNames.size() == 1);
    assert(compiled.resourceLifetimes()[0].consumerPassNames[0] == std::pmr::string("ToneMap"));

    graph.execute();
    assert(graph.executionTrace()[0] == std::pmr::string("SceneColor"));
    assert(graph.executionTrace()[1] == std::pmr::string("ToneMap"));
}

void test_imported_read_before_write_preserves_external_contents()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    auto importedTexture =
        device
            ->createTexture(textureDesc("ImportedHistory",
                {64, 64, 1},
                arp::rhi::TextureFormat::Rgba8Unorm,
                arp::rhi::TextureUsage::Sampled | arp::rhi::TextureUsage::RenderAttachment,
                arp::rhi::ResourceState::ShaderRead))
            .takeValue();
    assert(importedTexture);
    const auto history = graph.importTexture(std::move(importedTexture));

    graph.addPass("ReadExternalHistory")
        .read(history, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("OverwriteExternalHistory")
        .write(history, arp::rhi::ResourceState::ColorAttachment)
        .execute([](arp::render_graph::RenderContext&) {});

    const auto compiled = graph.compile();
    assert(compiled.executablePassCount() == 2);
    assert(compiled.passes()[compiled.executionOrder()[0]].name
        == std::pmr::string("ReadExternalHistory"));
    assert(compiled.passes()[compiled.executionOrder()[1]].name
        == std::pmr::string("OverwriteExternalHistory"));
    assert(compiled.dependencies().size() == 1);
    assert(compiled.dependencies()[0].dependency == arp::render_graph::TopologyDependencyKind::War);
}

void test_compile_rejects_cyclic_resource_dependencies()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    const auto a = graph.createTexture(textureDesc("A",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));
    const auto b = graph.createTexture(textureDesc("B",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("PassA")
        .read(b, arp::rhi::ResourceState::ShaderRead)
        .write(a, arp::rhi::ResourceState::ColorAttachment)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("PassB")
        .read(a, arp::rhi::ResourceState::ShaderRead)
        .write(b, arp::rhi::ResourceState::ColorAttachment)
        .execute([](arp::render_graph::RenderContext&) {});

    bool rejected = false;
    try {
        (void)graph.compile();
    } catch (const std::runtime_error& error) {
        rejected = std::pmr::string(error.what()).find("cycle") != std::pmr::string::npos;
    }
    assert(rejected);
}

void test_buffer_pass_order_and_transitions()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto lightList = graph.createBuffer(
        bufferDesc("ClusterLightList", 4096, arp::rhi::ResourceUsage::StorageBuffer));

    bool buildExecuted = false;
    bool sceneExecuted = false;

    graph.addPass("BuildClusters")
        .write(lightList, arp::rhi::ResourceState::ShaderWrite)
        .execute([&](arp::render_graph::RenderContext&) {
            buildExecuted = true;
        });

    graph.addPass("SceneOpaque")
        .read(lightList, arp::rhi::ResourceState::ShaderRead)
        .execute([&](arp::render_graph::RenderContext&) {
            sceneExecuted = true;
        });

    graph.execute();

    assert(buildExecuted);
    assert(sceneExecuted);
    assert(graph.executionTrace().size() == 2);
    assert(graph.executionTrace()[0] == std::pmr::string("BuildClusters"));
    assert(graph.executionTrace()[1] == std::pmr::string("SceneOpaque"));
    assert(graph.buffer(lightList).state() == arp::rhi::ResourceState::ShaderRead);
}

void test_depth_only_shadow_render_pass_records_explicit_attachment_contract()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    arp::rhi::CommandEncoderDesc recording{"DepthOnlyShadowContract"};
    recording.maxResourceOwners = 2u; // Attachment and pipeline; no replay dependency grant.
    graph.setCommandEncoderDesc(std::move(recording));
    auto shader = arp::rhi::test::makePushContractShaderPackage(true);
    arp::rhi::PipelineLayoutDesc layoutDesc;
    layoutDesc.pushConstantRanges.push_back(
        {arp::rhi::ShaderStage::Vertex | arp::rhi::ShaderStage::Fragment, 0u, 128u});
    auto layout = device->createPipelineLayout(layoutDesc).takeValue();
    assert(layout);
    arp::rhi::RenderPipelineDesc pipelineDesc;
    pipelineDesc.layout = layout.get();
    pipelineDesc.shaderPackage = &shader;
    pipelineDesc.vertexShader = shader.entrypoints[0];
    pipelineDesc.fragmentShader = shader.entrypoints[1];
    pipelineDesc.colorFormat = arp::rhi::TextureFormat::Unknown;
    pipelineDesc.depthStencil.format = arp::rhi::TextureFormat::D32Float;
    pipelineDesc.depthStencil.depthTestEnabled = true;
    pipelineDesc.depthStencil.depthWriteEnabled = true;
    pipelineDesc.depthStencil.depthCompare = arp::rhi::CompareOp::LessEqual;
    auto pipeline = device->createRenderPipeline(pipelineDesc).takeValue();
    assert(pipeline);

    const auto shadowAtlas = graph.createTransientTexture(arp::rhi::TextureDesc{
        "DepthOnlyShadowAtlas",
        {2048, 2048, 1},
        arp::rhi::TextureFormat::D32Float,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
        arp::rhi::MemoryUsage::Transient,
        arp::rhi::ResourceState::Undefined,
        1,
    });

    bool renderPassExecuted = false;
    std::uint32_t recordedCasterCommandCount = 0;

    auto shadowPass = graph.addPass("DepthOnlyShadowContract")
                          .kind(arp::render_graph::PassKind::Graphics)
                          .queue(arp::render_graph::QueueRole::Graphics);
    shadowPass
        .writeAttachment(shadowAtlas,
            arp::rhi::ResourceState::DepthAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store,
            arp::render_graph::MobileTileHints{
                false,
                false,
                false,
                true,
            })
        .executeRenderPass([&](arp::render_graph::RenderPassContext& context) {
            assert(!context.renderPass().queryInterface(arp::rhi::RenderPassSections::extension));
            renderPassExecuted = true;
            auto secondary =
                context.device()
                    .createSecondaryCommandEncoder(arp::rhi::SecondaryCommandEncoderDesc{
                        "DepthOnlyShadowSyntheticCaster",
                        true,
                    })
                    .takeValue();
            assert(secondary);
            const std::uint32_t cascadeIndex = 0;
            auto push = secondary->pushConstants(
                arp::rhi::ShaderStage::Vertex, 0, sizeof(cascadeIndex), &cascadeIndex);
            // Soft secondary command buffers cannot establish the complete
            // pipeline push-constant contract, so this path must reject the
            // write deterministically rather than recording guessed bytes.
            assert(!push.ok());
            assert(push.status().diagnosticIdView().find("[PC-E014]") != std::pmr::string::npos);
            auto draw = secondary->drawIndexed(3, 1, 0, 0, 0);
            assert(draw.ok());
            auto commands = secondary->finish();
            assert(commands);
            recordedCasterCommandCount = commands.value()->commandCount();
            assert(recordedCasterCommandCount > 0u);
            const auto unbound = context.renderPass().executeSecondary(*commands.value());
            assert(!unbound.ok());
            assert(unbound.status().diagnosticIdView()
                == "RHI-NULL-RESOURCE-OWNER-SECONDARY-UNMODELED");
            assert(context.renderPass().setPipeline(*pipeline).ok());
            const auto executed = context.renderPass().executeSecondary(*commands.value());
            // Bounded FrameGraph recording cannot infer the replay dependency
            // closure. Binding a pipeline must not bypass that ownership gate.
            assert(!executed.ok()
                && executed.status().diagnosticIdView()
                    == "RHI-NULL-RESOURCE-OWNER-SECONDARY-UNMODELED");
            auto& pass = context.renderPass();
            const std::array<float, 32> constants{};
            assert(pass.setViewport({0, 0, 2048, 2048, 0, 1}).ok());
            assert(pass.setScissor({0, 0, 2048, 2048}).ok());
            assert(
                pass.pushConstants(arp::rhi::ShaderStage::Vertex | arp::rhi::ShaderStage::Fragment,
                        0,
                        sizeof(constants),
                        constants.data())
                    .ok());
            assert(pass.draw(3, 1, 0, 0).ok());
        });

    const auto compiled = graph.compile();
    assert(compiled.executablePassCount() == 1);
    assert(compiled.queuePlan()[0].passName == std::pmr::string("DepthOnlyShadowContract"));
    assert(compiled.loadStorePlan().size() == 1);
    assert(compiled.loadStorePlan()[0].resourceName == std::pmr::string("DepthOnlyShadowAtlas"));
    assert(compiled.loadStorePlan()[0].state == arp::rhi::ResourceState::DepthAttachment);
    assert(compiled.loadStorePlan()[0].loadOp == arp::rhi::LoadOp::Clear);
    assert(compiled.loadStorePlan()[0].storeOp == arp::rhi::StoreOp::Store);
    assert(compiled.loadStorePlan()[0].tileHints.preserveOnlyWhenSampledLater);

    graph.execute();

    assert(renderPassExecuted);
    assert(graph.lastExecutionSubmitted());
    assert(recordedCasterCommandCount == 1u);
    assert(graph.executionTrace().size() == 1);
    assert(graph.executionTrace()[0] == std::pmr::string("DepthOnlyShadowContract"));
    assert(graph.texture(shadowAtlas).state() == arp::rhi::ResourceState::DepthAttachment);
    assert(graph.attachmentTrace().size() == 1);
    assert(graph.attachmentTrace()[0].passName == std::pmr::string("DepthOnlyShadowContract"));
    assert(graph.attachmentTrace()[0].resourceName == std::pmr::string("DepthOnlyShadowAtlas"));
    assert(graph.attachmentTrace()[0].loadOp == arp::rhi::LoadOp::Clear);
    assert(graph.attachmentTrace()[0].storeOp == arp::rhi::StoreOp::Store);
    assert(graph.barrierTrace().size() == 1);
    assert(graph.barrierTrace()[0].after == arp::rhi::ResourceState::DepthAttachment);
    assert(graph.barrierTrace()[0].aspect == arp::rhi::TextureAspect::Depth);

#if !defined(__MINGW32__) || defined(_GLIBCXX_ATOMIC_WORD_BUILTINS)
    namespace rhi = arp::rhi;
    namespace rg = arp::render_graph;
    const auto targetDesc = graph.texture(shadowAtlas).desc();
    rg::FrameGraph sectionGraph(*device);
    rhi::BufferDesc indexDesc;
    const std::array<std::uint16_t, 6> indexData{0u, 1u, 2u, 0u, 2u, 3u};
    indexDesc.sizeBytes = sizeof(indexData);
    indexDesc.usage = rhi::ResourceUsage::IndexBuffer | rhi::ResourceUsage::CopyDst;
    indexDesc.memory = rhi::MemoryUsage::CpuToGpu;
    indexDesc.initialState = rhi::ResourceState::ShaderRead;
    auto indices = device->createBuffer(indexDesc).takeValue();

    struct DrawInput {
        const rhi::RenderPipeline& pipeline;
        const rhi::GpuBuffer& indices;
        std::uint32_t firstIndex;
    };

    const auto recordDraw = [](rhi::RenderPassEncoder& pass, void* data) {
        const auto& draw = *static_cast<const DrawInput*>(data);
        const std::array<float, 32> constants{};
        assert(!pass.queryInterface(rhi::RenderPassSections::extension));
        assert(pass.setPipeline(draw.pipeline).ok());
        assert(pass.setViewport({0, 0, 2048, 2048, 0, 1}).ok());
        assert(pass.setScissor({0, 0, 2048, 2048}).ok());
        assert(
            pass.pushConstants(rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
                    0,
                    sizeof(constants),
                    constants.data())
                .ok());
        assert(pass.bindIndexBuffer(draw.indices, rhi::IndexFormat::Uint16, 0u).ok());
        const auto encoded = pass.drawIndexed(3u, 1u, draw.firstIndex, 0, 0u);
        assert(encoded.ok() && encoded.recordedCommandCount() == 6u);
    };
    enum class SectionFault { Unsealed, StaleIndex, None };
    const auto declare = [&](SectionFault fault) {
        device
            ->writeIndexBuffer(*indices,
                indexData.data(),
                sizeof(indexData),
                rhi::IndexFormat::Uint16,
                static_cast<std::uint32_t>(indexData.size()))
            .requireSuccess();
        rhi::CommandEncoderDesc desc{"NullSectionedDepthTest"};
        desc.maxResourceOwners = 3u;
        desc.maxIndexContentObservations = 1u;
        desc.maxIndexContentMetadataBytes =
            rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(1u);
        sectionGraph.setCommandEncoderDesc(std::move(desc));
        sectionGraph.addPass("NullSectionedDepthTest")
            .externalSideEffects()
            .writeAttachment(sectionGraph.createTexture(targetDesc),
                rhi::ResourceState::DepthAttachment,
                rhi::LoadOp::Clear,
                rhi::StoreOp::Store)
            .renderPassSections({2u, 2u, 1u, 6u})
            .executeRenderPass([&, fault](rg::RenderPassContext& ctx) {
                auto& pass = ctx.renderPass();
                auto* sections = static_cast<rhi::RenderPassSections*>(
                    pass.queryInterface(rhi::RenderPassSections::extension));
                assert(sections);
                assert(pass.draw(3u, 1u, 0u, 0u).status().diagnosticIdView()
                    == "RHI-GRAPHICS-SECTION-REQUIRED");
                DrawInput later{*pipeline, *indices, 3u};
            // Publish in reverse order, with an independent recorder on the worker.
#if !defined(__EMSCRIPTEN__)
                std::thread worker([&] {
                    sections->recordSection(1u, recordDraw, &later).requireSuccess();
                });
                worker.join();
#else
                sections->recordSection(1u, recordDraw, &later).requireSuccess();
#endif
                assert(sections->executeSections().diagnosticIdView()
                    == "RHI-GRAPHICS-SECTION-NOT-SEALED");
                assert(!sections->recordSection(1u, recordDraw, &later));
                if (fault == SectionFault::Unsealed) {
                    const auto invalidDraw = [](rhi::RenderPassEncoder& child, void*) {
                        assert(!child.draw(3u, 1u, 0u, 0u));
                    };
                    const auto rejected = sections->recordSection(0u, invalidDraw, nullptr);
                    assert(!rejected);
                    sections->executeSections().requireSuccess();
                }
                DrawInput earlier{*pipeline, *indices, 0u};
                sections->recordSection(0u, recordDraw, &earlier).requireSuccess();
                sections->executeSections().requireSuccess();
                assert(!sections->executeSections());
                if (fault == SectionFault::StaleIndex)
                    device->writeBuffer(*indices, indexData.data(), sizeof(indexData[0]))
                        .requireSuccess();
            });
    };
    for (const auto fault : {SectionFault::Unsealed, SectionFault::StaleIndex}) {
        declare(fault);
        try {
            sectionGraph.execute();
            assert(false);
        } catch (const arp::core::DiagnosticError& error) {
            const auto id = fault == SectionFault::Unsealed ? "RHI-GRAPHICS-SECTION-NOT-SEALED"
                                                            : "RHI-INDEX-CONTENT-STALE";
            assert(std::string_view(error.what()).find(id) != std::string_view::npos);
            assert(!sectionGraph.lastExecutionSubmitted());
        }
        sectionGraph.resetForNextFrame();
    }
    declare(SectionFault::None);
    sectionGraph.execute();
    assert(sectionGraph.lastExecutionSubmitted());
#endif
}

void test_mobile_pass_metadata_culling_aliasing_and_imported_backbuffer_protection()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    graph.setPassCullingEnabled(true);

    auto shadowAtlas = graph.createTransientTexture(arp::rhi::TextureDesc{
        "TransientShadowAtlas",
        {1024, 1024, 1},
        arp::rhi::TextureFormat::D32Float,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
        arp::rhi::MemoryUsage::Transient,
        arp::rhi::ResourceState::Undefined,
        1,
    });
    auto unusedBloom = graph.createTransientTexture(arp::rhi::TextureDesc{
        "UnusedBloom",
        {512, 512, 1},
        arp::rhi::TextureFormat::Rgba16Float,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
        arp::rhi::MemoryUsage::Transient,
        arp::rhi::ResourceState::Undefined,
        1,
    });
    auto halfResA = graph.createTransientTexture(arp::rhi::TextureDesc{
        "HalfResA",
        {512, 512, 1},
        arp::rhi::TextureFormat::Rgba16Float,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
        arp::rhi::MemoryUsage::Transient,
        arp::rhi::ResourceState::Undefined,
        1,
    });
    auto halfResB = graph.createTransientTexture(arp::rhi::TextureDesc{
        "HalfResB",
        {512, 512, 1},
        arp::rhi::TextureFormat::Rgba16Float,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
        arp::rhi::MemoryUsage::Transient,
        arp::rhi::ResourceState::Undefined,
        1,
    });
    auto backbuffer = graph.importTexture(device
            ->createTexture(textureDesc("ImportedBackbuffer",
                {1024, 768, 1},
                arp::rhi::TextureFormat::Bgra8Unorm,
                arp::rhi::TextureUsage::RenderAttachment,
                arp::rhi::ResourceState::Present))
            .takeValue());

    bool shadowExecuted = false;
    bool unusedExecuted = false;
    bool postAExecuted = false;
    bool postBExecuted = false;
    bool presentExecuted = false;

    graph.addPass("ShadowAtlas")
        .kind(arp::render_graph::PassKind::Graphics)
        .queue(arp::render_graph::QueueRole::Graphics)
        .writeAttachment(shadowAtlas,
            arp::rhi::ResourceState::DepthAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::DontCare,
            arp::render_graph::MobileTileHints{
                true,
                true,
                true,
                true,
            })
        .execute([&](arp::render_graph::RenderContext&) {
            shadowExecuted = true;
        });

    graph.addPass("UnusedBloom")
        .kind(arp::render_graph::PassKind::Graphics)
        .writeAttachment(unusedBloom,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::DontCare,
            arp::render_graph::MobileTileHints{true, true, true, false})
        .execute([&](arp::render_graph::RenderContext&) {
            unusedExecuted = true;
        });

    graph.addPass("PostA")
        .kind(arp::render_graph::PassKind::Compute)
        .queue(arp::render_graph::QueueRole::Compute)
        .asyncComputeEligible(true)
        .read(shadowAtlas, arp::rhi::ResourceState::ShaderRead)
        .write(halfResA, arp::rhi::ResourceState::ShaderWrite)
        .execute([&](arp::render_graph::RenderContext&) {
            postAExecuted = true;
        });

    graph.addPass("PostB")
        .kind(arp::render_graph::PassKind::Copy)
        .queue(arp::render_graph::QueueRole::Transfer)
        .read(halfResA, arp::rhi::ResourceState::ShaderRead)
        .write(halfResB, arp::rhi::ResourceState::ShaderWrite)
        .execute([&](arp::render_graph::RenderContext&) {
            postBExecuted = true;
        });

    graph.addPass("Present")
        .kind(arp::render_graph::PassKind::Present)
        .queue(arp::render_graph::QueueRole::Present)
        .read(halfResB, arp::rhi::ResourceState::ShaderRead)
        .writeAttachment(backbuffer,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::DontCare,
            arp::rhi::StoreOp::Store,
            arp::render_graph::MobileTileHints{})
        .execute([&](arp::render_graph::RenderContext&) {
            presentExecuted = true;
        });

    const auto compiled = graph.compile();
    const auto& queuePlan = compiled.queuePlan();
    assert(queuePlan.size() == 4);
    assert(queuePlan[0].passName == std::pmr::string("ShadowAtlas"));
    assert(queuePlan[0].queue == arp::render_graph::QueueRole::Graphics);
    assert(queuePlan[1].passName == std::pmr::string("PostA"));
    assert(queuePlan[1].queue == arp::render_graph::QueueRole::Compute);
    assert(queuePlan[1].asyncComputeEligible);
    assert(queuePlan[2].queue == arp::render_graph::QueueRole::Transfer);
    assert(queuePlan[3].queue == arp::render_graph::QueueRole::Present);

    const auto& externalResources = compiled.externalResources();
    assert(externalResources.size() == 1);
    assert(externalResources[0].resourceName == std::pmr::string("ImportedBackbuffer"));
    assert(externalResources[0].externalProtected);

    const auto& loadStorePlan = compiled.loadStorePlan();
    assert(loadStorePlan.size() == 2);
    assert(loadStorePlan[0].passName == std::pmr::string("ShadowAtlas"));
    assert(loadStorePlan[0].loadOp == arp::rhi::LoadOp::Clear);
    assert(loadStorePlan[0].storeOp == arp::rhi::StoreOp::DontCare);
    assert(loadStorePlan[0].tileHints.memorylessAttachment);
    assert(loadStorePlan[0].tileHints.avoidStore);
    assert(loadStorePlan[1].passName == std::pmr::string("Present"));
    assert(loadStorePlan[1].resourceName == std::pmr::string("ImportedBackbuffer"));
    assert(loadStorePlan[1].externalProtected);

    graph.execute();

    assert(shadowExecuted);
    assert(!unusedExecuted);
    assert(postAExecuted);
    assert(postBExecuted);
    assert(presentExecuted);
    assert(graph.passTrace().size() == 5);
    assert(graph.passTrace()[1].name == std::pmr::string("UnusedBloom"));
    assert(graph.passTrace()[1].culled);
    assert(graph.attachmentTrace().size() == 2);
    assert(graph.attachmentTrace()[0].passName == std::pmr::string("ShadowAtlas"));
    assert(graph.attachmentTrace()[0].transient);
    assert(graph.attachmentTrace()[0].tileHints.preserveOnlyWhenSampledLater);
    assert(graph.attachmentTrace()[1].resourceName == std::pmr::string("ImportedBackbuffer"));
    assert(graph.attachmentTrace()[1].imported);
    assert(graph.attachmentTrace()[1].externalProtected);

    std::uint32_t halfResAGroup = 0;
    std::uint32_t halfResBGroup = 0;
    for (const auto& alias : graph.aliasTrace()) {
        if (alias.resourceName == std::pmr::string("HalfResA")) {
            halfResAGroup = alias.aliasGroup;
        }
        if (alias.resourceName == std::pmr::string("HalfResB")) {
            halfResBGroup = alias.aliasGroup;
        }
        assert(alias.resourceName != std::pmr::string("ImportedBackbuffer"));
    }
    // Null advertises no native transient aliasing payload, and these two
    // resources also cross compute/transfer queue roles. Neither condition
    // may be represented by synthetic alias groups.
    assert(!device->capabilities().features.transientAliasing);
    assert(halfResAGroup == 0);
    assert(halfResBGroup == 0);
}

// ---------------------------------------------------------------------------
// Phase 1 - Single source of truth: executor replays compiled barrier plan
// ---------------------------------------------------------------------------

void test_executor_replays_compiled_barrier_plan()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto color = graph.createTexture(textureDesc("ReplayColor",
        {128, 128, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("Produce")
        .writeAttachment(color,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("Consume")
        .read(color, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});

    const auto compiled = graph.compile();
    graph.execute();

    const auto& barriers = graph.barrierTrace();
    const auto& plan = compiled.barrierPlan();
    assert(barriers.size() == plan.size());
    for (size_t i = 0; i < barriers.size(); ++i) {
        assert(barriers[i].resourceName == plan[i].resourceName);
        assert(barriers[i].before == plan[i].before);
        assert(barriers[i].after == plan[i].after);
        assert(barriers[i].kind == plan[i].kind);
    }
}

void test_executor_does_not_recompute_from_live_state()
{
    auto device = arp::rhi::createNullDevice();

    auto buildAndExecute = [&]() {
        arp::render_graph::FrameGraph graph(*device);
        auto color = graph.createTexture(textureDesc("StableColor",
            {64, 64, 1},
            arp::rhi::TextureFormat::Rgba8Unorm,
            arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

        graph.addPass("Write")
            .write(color, arp::rhi::ResourceState::ColorAttachment)
            .execute([](arp::render_graph::RenderContext&) {});
        graph.addPass("Read")
            .read(color, arp::rhi::ResourceState::ShaderRead)
            .execute([](arp::render_graph::RenderContext&) {});

        graph.execute();
        return graph.barrierTrace();
    };

    const auto firstBarriers = buildAndExecute();
    const auto secondBarriers = buildAndExecute();

    assert(firstBarriers.size() == secondBarriers.size());
    for (size_t i = 0; i < firstBarriers.size(); ++i) {
        assert(firstBarriers[i].before == secondBarriers[i].before);
        assert(firstBarriers[i].after == secondBarriers[i].after);
        assert(firstBarriers[i].resourceName == secondBarriers[i].resourceName);
    }
}

void test_transient_resources_reused_with_device_owned_pool()
{
    auto device = arp::rhi::createNullDevice();
    auto pool = arp::core::makeShared<arp::render_graph::FrameGraphResourcePool>(*device);
    const auto desc = textureDesc("PooledTransient",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled);

    const auto executeFrame = [&] {
        arp::render_graph::FrameGraph graph(*device, pool);
        const auto color = graph.createTransientTexture(desc);
        graph.addPass("Write")
            .write(color, arp::rhi::ResourceState::ColorAttachment)
            .execute([](arp::render_graph::RenderContext&) {});
        graph.execute();
    };

    executeFrame();
    assert(pool->missCount() == 1u);
    assert(pool->poolSize() == 0u);
    assert(pool->report().pendingResourceCount == 1u);
    pool->recycleCompleted();
    assert(pool->poolSize() == 1u);
    assert(pool->report().pendingResourceCount == 0u);
    executeFrame();
    assert(pool->missCount() == 1u);
    assert(pool->hitCount() == 1u);
    assert(pool->poolSize() == 0u);
    assert(pool->report().pendingResourceCount == 1u);
    pool->recycleCompleted();
    assert(pool->poolSize() == 1u);
    assert(pool->report().pendingResourceCount == 0u);
}

void test_imported_resource_final_state_restored()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto backbuffer = graph.importTexture(device
            ->createTexture(textureDesc("SwapchainBackbuffer",
                {256, 256, 1},
                arp::rhi::TextureFormat::Bgra8Unorm,
                arp::rhi::TextureUsage::RenderAttachment,
                arp::rhi::ResourceState::Present))
            .takeValue());

    graph.addPass("Render")
        .writeAttachment(backbuffer,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("Present")
        .read(backbuffer, arp::rhi::ResourceState::Present)
        .execute([](arp::render_graph::RenderContext&) {});

    graph.execute();
    assert(graph.texture(backbuffer).state() == arp::rhi::ResourceState::Present);
}

void test_alias_group_single_source_of_truth()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto texA = graph.createTransientTexture(textureDesc("TexA",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));
    auto texB = graph.createTransientTexture(textureDesc("TexB",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("WriteA")
        .writeAttachment(texA,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("ReadA")
        .read(texA, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("WriteB")
        .writeAttachment(texB,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("ReadB")
        .read(texB, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});

    const auto compiled = graph.compile();
    graph.execute();

    const auto& trace = graph.aliasTrace();
    const auto& plan = compiled.aliasPlan();
    assert(trace.size() == plan.size());
    for (size_t i = 0; i < trace.size(); ++i) {
        assert(trace[i].resourceName == plan[i].resourceName);
        assert(trace[i].aliasGroup == plan[i].aliasGroup);
        assert(trace[i].handle.id == plan[i].handle.id);
    }
}

void test_alias_key_includes_sample_count()
{
    auto nullDevice = arp::rhi::createNullDevice();
    arp::tests::CapabilityOverrideDevice device(
        *nullDevice, enableTransientAliasingForCompilerContract);
    arp::render_graph::FrameGraph graph(device);

    auto desc1x = textureDesc("Msaa1x",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled);
    desc1x.sampleCount = 1;
    auto tex1x = graph.createTransientTexture(desc1x);

    auto desc4x = textureDesc("Msaa4x",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled);
    desc4x.sampleCount = 4;
    auto tex4x = graph.createTransientTexture(desc4x);

    graph.addPass("Write1x")
        .writeAttachment(tex1x,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("Read1x")
        .read(tex1x, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("Write4x")
        .writeAttachment(tex4x,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("Read4x")
        .read(tex4x, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});

    const auto compiled = graph.compile();

    std::uint32_t group1x = 0;
    std::uint32_t group4x = 0;
    for (const auto& alias : compiled.aliasPlan()) {
        if (alias.resourceName == std::pmr::string("Msaa1x")) {
            group1x = alias.aliasGroup;
        }
        if (alias.resourceName == std::pmr::string("Msaa4x")) {
            group4x = alias.aliasGroup;
        }
    }
    assert(group1x != 0);
    assert(group4x != 0);
    assert(group1x != group4x);
}

void test_pass_barrier_batch_ordered_before_pass()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto color = graph.createTexture(textureDesc("OrderColor",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("Produce")
        .write(color, arp::rhi::ResourceState::ColorAttachment)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("Consume")
        .read(color, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});

    const auto compiled = graph.compile();
    graph.execute();

    const auto& batches = compiled.passBarrierBatches();
    assert(batches.size() >= 2);
    assert(batches[0].passOriginalIndex == 0);
    assert(batches[1].passOriginalIndex == 1);

    const auto& trace = graph.executionTrace();
    assert(trace.size() == 2);
    assert(trace[0] == std::pmr::string("Produce"));
    assert(trace[1] == std::pmr::string("Consume"));
}

void test_frame_end_final_transition_batch()
{
    auto device = arp::rhi::createNullDevice();
    auto swapchain = device
                         ->createSwapchain({
                             "FrameEndSwapchain",
                             {256, 256},
                             arp::rhi::TextureFormat::Bgra8Unorm,
                             2,
                         })
                         .takeValue();
    assert(swapchain);
    const auto frame = swapchain->acquireNextFrame();
    assert(frame.success);
    auto image = swapchain->acquiredImage(frame);
    assert(image.success && image.texture);
    arp::render_graph::FrameGraph graph(*device);

    auto backbuffer = graph.importSwapchainTexture(std::move(image.texture), image.ref);

    graph.addPass("Render")
        .writeAttachment(backbuffer,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});

    const auto compiled = graph.compile();
    graph.execute();

    bool hasFrameEndBatch = false;
    bool frameEndHasPresent = false;
    for (const auto& batch : compiled.passBarrierBatches()) {
        if (batch.passOriginalIndex == UINT32_MAX) {
            hasFrameEndBatch = true;
            for (const auto& barrier : batch.prePassBarriers) {
                if (barrier.after == arp::rhi::ResourceState::Present) {
                    frameEndHasPresent = true;
                }
            }
        }
    }
    assert(hasFrameEndBatch);
    assert(frameEndHasPresent);
    assert(graph.texture(backbuffer).state() == arp::rhi::ResourceState::Present);
    assert(swapchain->present(frame).success);
}

// ---------------------------------------------------------------------------
// Phase 2 - Compile-time validation + culling fixed-point
// ---------------------------------------------------------------------------

void test_cull_fixed_point_cascades()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    graph.setPassCullingEnabled(true);

    auto color = graph.createTexture(textureDesc("CullColor",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));
    auto temp = graph.createTransientTexture(textureDesc("CullTemp",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("ProduceTemp")
        .write(temp, arp::rhi::ResourceState::ColorAttachment)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("ConsumeTemp")
        .read(temp, arp::rhi::ResourceState::ShaderRead)
        .write(color, arp::rhi::ResourceState::ShaderWrite)
        .execute([](arp::render_graph::RenderContext&) {});

    const auto compiled = graph.compile();
    bool produceCulled = false;
    bool consumeCulled = false;
    for (const auto& pass : compiled.passes()) {
        if (pass.name == std::pmr::string("ProduceTemp")) {
            produceCulled = pass.culled;
        }
        if (pass.name == std::pmr::string("ConsumeTemp")) {
            consumeCulled = pass.culled;
        }
    }
    assert(consumeCulled);
    assert(produceCulled);
}

void test_cull_iterative_converges()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    graph.setPassCullingEnabled(true);

    auto t1 = graph.createTransientTexture(textureDesc("Chain1",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));
    auto t2 = graph.createTransientTexture(textureDesc("Chain2",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));
    auto t3 = graph.createTransientTexture(textureDesc("Chain3",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("Write1")
        .write(t1, arp::rhi::ResourceState::ColorAttachment)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("Read1Write2")
        .read(t1, arp::rhi::ResourceState::ShaderRead)
        .write(t2, arp::rhi::ResourceState::ShaderWrite)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("Read2Write3")
        .read(t2, arp::rhi::ResourceState::ShaderRead)
        .write(t3, arp::rhi::ResourceState::ShaderWrite)
        .execute([](arp::render_graph::RenderContext&) {});

    const auto compiled = graph.compile();
    for (const auto& pass : compiled.passes()) {
        assert(pass.culled);
    }
    assert(compiled.executablePassCount() == 0);
}

void test_read_before_write_throws()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto color = graph.createTexture(textureDesc("UnwrittenColor",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("ReadOnly")
        .read(color, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});

    bool threw = false;
    try {
        graph.compile();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
}

void test_load_on_undefined_throws()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto color = graph.createTransientTexture(textureDesc("LoadUndef",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("LoadOnUndefined")
        .writeAttachment(color,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Load,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});

    bool threw = false;
    try {
        graph.compile();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
}

void test_transient_color_load_without_producer_throws()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    // Transient color target with initial state ColorAttachment (the way
    // render_pipeline.cpp::createTransientColor declares it). This is NOT
    // Undefined, so the old Load-on-Undefined check skipped it — but the
    // texture has no real producer, so LoadOp::Load reads uninitialized GPU
    // memory. Content validity must reject it regardless of declared state.
    auto color = graph.createTransientTexture(textureDesc("TransientColorLoad",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
        arp::rhi::ResourceState::ColorAttachment));

    graph.addPass("LoadNoProducer")
        .writeAttachment(color,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Load,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});

    bool threw = false;
    try {
        graph.compile();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
}

void test_transient_mip_texture_estimates_mip_chain()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    // Mipmapped transient texture. The old w*h*d*bpp formula would
    // under-allocate the alias heap (it ignored the mip chain); the improved
    // estimate sums mip levels so the heap covers the full mip pyramid.
    auto tex = graph.createTransientTexture(arp::rhi::TextureDesc{
        "MipTex",
        {128, 128, 1},
        arp::rhi::TextureFormat::Rgba16Float,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
        arp::rhi::MemoryUsage::Transient,
        arp::rhi::ResourceState::Undefined,
        4u,    // mipLevelCount
        1u,    // arrayLayerCount
        1u,    // sampleCount
        false, // cubeCompatible
    });

    graph.addPass("WriteMip")
        .write(tex, arp::rhi::ResourceState::ColorAttachment)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("ReadMip")
        .read(tex, arp::rhi::ResourceState::ShaderRead)
        .execute([](arp::render_graph::RenderContext&) {});

    // compile + execute drive allocateTransientTextures (render_graph.cpp:1097)
    // which now uses the mip-aware size estimate. Must not throw.
    graph.compile();
    graph.execute();
    assert(!graph.barrierTrace().empty());
}

void test_attachment_state_format_mismatch_throws()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto depthTex = graph.createTransientTexture(textureDesc("DepthFmt",
        {64, 64, 1},
        arp::rhi::TextureFormat::D32Float,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("ColorOnDepth")
        .writeAttachment(depthTex,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});

    bool threw = false;
    try {
        graph.compile();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
}

void test_pass_kind_state_mismatch_throws()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto color = graph.createTexture(textureDesc("StorageColor",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("Produce")
        .write(color, arp::rhi::ResourceState::ColorAttachment)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("GraphicsStorageRead")
        .kind(arp::render_graph::PassKind::Graphics)
        .read(color, arp::rhi::ResourceState::ShaderWrite)
        .execute([](arp::render_graph::RenderContext&) {});

    bool threw = false;
    try {
        graph.compile();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
}

void test_cycle_diagnosis_lists_passes()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);

    auto a = graph.createTexture(textureDesc("CycleA",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));
    auto b = graph.createTexture(textureDesc("CycleB",
        {64, 64, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled));

    graph.addPass("PassA")
        .read(b, arp::rhi::ResourceState::ShaderRead)
        .write(a, arp::rhi::ResourceState::ColorAttachment)
        .execute([](arp::render_graph::RenderContext&) {});
    graph.addPass("PassB")
        .read(a, arp::rhi::ResourceState::ShaderRead)
        .write(b, arp::rhi::ResourceState::ColorAttachment)
        .execute([](arp::render_graph::RenderContext&) {});

    std::string message;
    bool threw = false;
    try {
        graph.compile();
    } catch (const std::runtime_error& e) {
        threw = true;
        message = e.what();
    }
    assert(threw);
    assert(message.find("cycle") != std::string::npos);
    assert(
        message.find("PassA") != std::string::npos || message.find("PassB") != std::string::npos);
}

} // namespace

void test_sparse_handles_after_reset_and_compiler_scratch_lifetime()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto desc = textureDesc("SparseImported",
        {32, 32, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
        arp::rhi::ResourceState::ShaderRead);
    const auto removed = graph.createTexture(desc);
    auto imported = arp::core::shareUnique(device->createTexture(desc).takeValue());
    const auto retained = graph.importTextureRef(imported);
    const auto bd = bufferDesc("SparseBuffer",
        64,
        arp::rhi::ResourceUsage::UniformBuffer,
        arp::rhi::ResourceState::ShaderRead);
    const auto removedBuffer = graph.createBuffer(bd);
    auto importedBuffer = arp::core::shareUnique(device->createBuffer(bd).takeValue());
    const auto retainedBuffer = graph.importBufferRef(importedBuffer);
    assert(graph.importTextureRef(imported).id == retained.id);
    assert(graph.importBufferRef(importedBuffer).id == retainedBuffer.id);
    graph.reset();
    assert(graph.importTextureRef(imported).id == retained.id);
    assert(graph.importBufferRef(importedBuffer).id == retainedBuffer.id);
    assert(&graph.texture(retained) == imported.get());
    assert(&graph.buffer(retainedBuffer) == importedBuffer.get());
    const auto next = graph.createTexture(desc);
    assert(next.id > retained.id && &graph.texture(next) != imported.get());
    bool rejected = false;
    try {
        (void)graph.texture(removed);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    assert(rejected);
    rejected = false;
    try {
        (void)graph.buffer(removedBuffer);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    assert(rejected);
    graph.addPass("PersistentCompilerOutput")
        .read(retained, arp::rhi::ResourceState::ShaderRead)
        .read(retainedBuffer, arp::rhi::ResourceState::ShaderRead)
        .writeAttachment(next,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store)
        .execute([](arp::render_graph::RenderContext&) {});
    const auto compiled = graph.compile();
    // Force multiple subsequent scratch arenas to be released before using the
    // original output. Published strings, vectors and barriers must own data.
    for (unsigned i = 0; i < 16; ++i) {
        const auto other = graph.compile();
        assert(other.passCount() == 1);
    }
    assert(compiled.passes()[0].name == "PersistentCompilerOutput");
    assert(!compiled.resourceLifetimes().empty() && !compiled.barrierPlan().empty());
    graph.execute(compiled);
    const auto retainedTrace = graph.barrierTrace();
    assert(retainedTrace.size() == compiled.barrierPlan().size());
    for (std::size_t i = 0; i < retainedTrace.size(); ++i) {
        const auto& actual = retainedTrace[i];
        const auto& expected = compiled.barrierPlan()[i];
        assert(actual.passName == expected.passName && actual.resourceName == expected.resourceName
            && actual.kind == expected.kind && actual.handleId == expected.handleId
            && actual.oldLayout == expected.oldLayout && actual.newLayout == expected.newLayout
            && actual.srcStage == expected.srcStage && actual.dstStage == expected.dstStage
            && actual.srcAccess == expected.srcAccess && actual.dstAccess == expected.dstAccess
            && actual.aspect == expected.aspect && actual.before == expected.before
            && actual.after == expected.after && actual.memoryOnly == expected.memoryOnly
            && actual.replaySourceStages == expected.replaySourceStages
            && actual.replaySourceAccess == expected.replaySourceAccess);
    }
    graph.execute(compiled);
    assert(graph.barrierTrace().size() == retainedTrace.size());
    graph.reset();
    // Public value copies and compiler output must outlive execution's text
    // storage, including long labels that do not fit small-string storage.
    assert(retainedTrace.front().passName == "PersistentCompilerOutput");
    assert(retainedTrace.front().resourceName == compiled.barrierPlan().front().resourceName);
    arp::render_graph::CompiledFrameGraph assigned;
    assigned = compiled;
    auto moved = compiled;
    assigned = std::move(moved);
    assert(assigned.resourceLifetimes().front().firstUsePassName == "PersistentCompilerOutput");
    assert(assigned.barrierPlan().front().passName == retainedTrace.front().passName);
}

void test_compiler_metadata_storage_and_value_lifetime()
{
    auto device = arp::rhi::createNullDevice();
    const std::pmr::string label = "CompilerMetadataResourceWithLongOwnedName";
    const std::pmr::string reader = "CompilerMetadataReaderWithLongOwnedName";
    const std::pmr::string writer = "CompilerMetadataWriterWithLongOwnedName";
    const auto compileResources = [&](unsigned count) {
        arp::render_graph::FrameGraph graph(*device);
        std::vector<arp::render_graph::BufferHandle> buffers;
        for (unsigned i = 0; i < count; ++i) {
            auto bufferName = label;
            bufferName.append(std::to_string(i));
            buffers.push_back(graph.importBufferRef(arp::core::shareUnique(device
                    ->createBuffer(bufferDesc(bufferName,
                        64,
                        arp::rhi::ResourceUsage::UniformBuffer | arp::rhi::ResourceUsage::CopyDst,
                        arp::rhi::ResourceState::ShaderRead))
                    .takeValue())));
        }
        const auto texture = graph.importTexture(device
                ->createTexture(textureDesc(label,
                    {8, 8, 1},
                    arp::rhi::TextureFormat::Rgba8Unorm,
                    arp::rhi::TextureUsage::Sampled | arp::rhi::TextureUsage::RenderAttachment,
                    arp::rhi::ResourceState::ShaderRead))
                .takeValue());
        auto readPass = graph.addPass(reader);
        readPass.read(texture, arp::rhi::ResourceState::ShaderRead);
        for (const auto buffer : buffers)
            readPass.read(buffer, arp::rhi::ResourceState::ShaderRead);
        readPass.execute([](arp::render_graph::RenderContext&) {});
        auto writePass = graph.addPass(writer);
        writePass.writeAttachment(texture,
            arp::rhi::ResourceState::ColorAttachment,
            arp::rhi::LoadOp::Clear,
            arp::rhi::StoreOp::Store);
        writePass.execute([](arp::render_graph::RenderContext&) {});
        auto copyPass = graph.addPass("CompilerMetadataCopyWithLongOwnedName")
                            .kind(arp::render_graph::PassKind::Copy);
        for (const auto buffer : buffers)
            copyPass.write(buffer, arp::rhi::ResourceState::CopyDst);
        copyPass.execute([](arp::render_graph::RenderContext&) {});
        const auto before = arp::core::defaultCpuAllocator().stats().allocationCount;
        auto compiled = graph.compile();
        const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount - before;
        auto* arena = compiled.passResourceUses()[0][0].resourceName.get_allocator().resource();
        assert(arena != &arp::core::defaultCpuMemoryResource());
        for (const auto& uses : compiled.passResourceUses())
            for (const auto& use : uses) {
                assert(use.resourceName.compare(0, label.size(), label) == 0);
                assert(use.resourceName.get_allocator().resource() == arena);
            }
        assert(compiled.dependencies().size() == count + 1);
        for (const auto& dependency : compiled.dependencies()) {
            assert(dependency.resourceName.compare(0, label.size(), label) == 0);
            assert(dependency.dependency == arp::render_graph::TopologyDependencyKind::War);
            assert(dependency.resourceName.get_allocator().resource() == arena);
        }
        graph.execute(compiled);
        graph.resetForNextFrame();
        // The source records and compiler scratch are gone before any value copy
        // is read; moved records may still refer to the retained text arena.
        auto copied = compiled;
        auto moved = std::move(compiled);
        arp::render_graph::CompiledFrameGraph assigned;
        assigned = copied;
        copied = {};
        assert(assigned.passes()[0].name == reader);
        assigned = std::move(moved);
        assert(assigned.passes()[1].name == writer);
        assert(assigned.passResourceUses()[0].back().resourceName.compare(0, label.size(), label)
            == 0);
        assert(assigned.dependencies().back().resourceName.compare(0, label.size(), label) == 0);
        assert(assigned.externalResources().front().resourceName == label);
        return allocations;
    };
    const auto small = compileResources(16);
    const auto large = compileResources(128);
    // Eight times the declarations must not cause eight times the independent
    // allocations. Arena growth and output-vector growth remain permitted.
    assert(large < small * 3);
    std::printf("compiler metadata allocations: 16=%llu, 128=%llu\n",
        static_cast<unsigned long long>(small),
        static_cast<unsigned long long>(large));
}

void test_frame_storage_reuse_releases_imports()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto td = textureDesc("ReusableImportedTexture",
        {8, 8, 1},
        arp::rhi::TextureFormat::Rgba8Unorm,
        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
        arp::rhi::ResourceState::ShaderRead);
    const auto bd = bufferDesc("ReusableImportedBuffer",
        64,
        arp::rhi::ResourceUsage::UniformBuffer,
        arp::rhi::ResourceState::ShaderRead);
    graph.reserveBuildStorage(64, 64, 4);
    for (unsigned frame = 0; frame < 3; ++frame) {
        std::vector<std::shared_ptr<arp::rhi::GpuTexture>> textures;
        std::vector<std::shared_ptr<arp::rhi::GpuBuffer>> buffers;
        std::vector<arp::render_graph::TextureHandle> textureHandles;
        std::vector<arp::render_graph::BufferHandle> bufferHandles;
        for (unsigned i = 0; i < 64; ++i) {
            textures.push_back(arp::core::shareUnique(device->createTexture(td).takeValue()));
            buffers.push_back(arp::core::shareUnique(device->createBuffer(bd).takeValue()));
            textureHandles.push_back(graph.importTextureRef(textures.back()));
            bufferHandles.push_back(graph.importBufferRef(buffers.back()));
        }
        // Reverse lookup exercises ordered insertion and vector growth;
        // stable handles must survive both without duplicate records.
        for (std::size_t i = textures.size(); i-- > 0;) {
            assert(graph.importTextureRef(textures[i]).id == textureHandles[i].id);
            assert(graph.importBufferRef(buffers[i]).id == bufferHandles[i].id);
        }
        auto callbackOwner = arp::core::makeShared<unsigned>(frame);
        std::weak_ptr<unsigned> callbackLifetime = callbackOwner;
        const auto beforeAuthoring = arp::core::defaultCpuAllocator().stats().allocationCount;
        graph.addPass("ReusableFrame")
            .read(bufferHandles.front(), arp::rhi::ResourceState::ShaderRead)
            .writeAttachment(textureHandles.front(),
                arp::rhi::ResourceState::ColorAttachment,
                arp::rhi::LoadOp::Clear,
                arp::rhi::StoreOp::Store)
            .execute([callbackOwner](arp::render_graph::RenderContext&) {});
        const auto authoringAllocations =
            arp::core::defaultCpuAllocator().stats().allocationCount - beforeAuthoring;
        if (frame > 0)
            assert(authoringAllocations == 0u);
        graph.execute(graph.compile());
        callbackOwner.reset();
        assert(!callbackLifetime.expired());
        std::weak_ptr<arp::rhi::GpuTexture> texture = textures.front();
        std::weak_ptr<arp::rhi::GpuBuffer> buffer = buffers.front();
        textures.clear();
        buffers.clear();
        assert(!texture.expired() && !buffer.expired());
        graph.resetForNextFrame();
        assert(texture.expired() && buffer.expired());
        assert(callbackLifetime.expired());
        assert(graph.executionTrace().empty() && graph.markerTrace().empty());
    }
}

void test_compilation_cache_exact_recipe_and_current_callbacks()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraphCompileCache cache(*device, 2);
    arp::core::SharedPtr<const arp::render_graph::CompiledFrameGraph> retained;
    unsigned observed = 0;
    const auto frame = [&](unsigned stamp,
                           unsigned width,
                           arp::rhi::ResourceState state,
                           bool culling,
                           float red = 0) {
        arp::render_graph::FrameGraph graph(*device);
        graph.setPassCullingEnabled(culling);
        auto target = arp::core::shareUnique(device
                ->createTexture(textureDesc("CacheTarget",
                    {width, 32, 1},
                    arp::rhi::TextureFormat::Rgba8Unorm,
                    arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
                    state))
                .takeValue());
        const auto handle = graph.importTextureRef(target);
        graph.addPass("CurrentCallback")
            .writeAttachment(handle,
                arp::rhi::ResourceState::ColorAttachment,
                arp::rhi::LoadOp::Clear,
                arp::rhi::StoreOp::Store,
                {},
                {red, 0, 0, 1})
            .execute([&, stamp](arp::render_graph::RenderContext&) {
                observed = stamp;
            });
        auto compiled = cache.compile(graph);
        graph.execute(*compiled);
        assert(observed == stamp);
        return compiled;
    };
    retained = frame(1, 32, arp::rhi::ResourceState::ShaderRead, false);
    auto matched = frame(2, 32, arp::rhi::ResourceState::ShaderRead, false);
    assert(matched == retained && cache.hits() == 1 && cache.misses() == 1);
    assert(frame(3, 64, arp::rhi::ResourceState::ShaderRead, false) != retained);
    assert(frame(4, 32, arp::rhi::ResourceState::ColorAttachment, false) != retained);
    assert(cache.entryCount() == 2);
    assert(retained->passes()[0].name == "CurrentCallback");
    const auto misses = cache.misses();
    (void)frame(5, 32, arp::rhi::ResourceState::ColorAttachment, true);
    assert(cache.misses() == misses + 1);
    const auto beforeClear = cache.misses();
    const auto changedClear = frame(6, 32, arp::rhi::ResourceState::ColorAttachment, true, .5f);
    assert(
        cache.misses() == beforeClear + 1 && changedClear->loadStorePlan()[0].clearColor.r == .5f);
    {
        arp::render_graph::FrameGraph invalid(*device);
        const auto unwritten = invalid.createTransientTexture(textureDesc("Unwritten",
            {32, 32, 1},
            arp::rhi::TextureFormat::Rgba8Unorm,
            arp::rhi::TextureUsage::Sampled | arp::rhi::TextureUsage::RenderAttachment));
        invalid.addPass("ReadBeforeProducer")
            .read(unwritten, arp::rhi::ResourceState::ShaderRead)
            .execute([](arp::render_graph::RenderContext&) {});
        bool diagnostic = false;
        try {
            (void)cache.compile(invalid);
        } catch (const std::runtime_error&) {
            diagnostic = true;
        }
        assert(diagnostic);
    }
    auto otherDevice = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph wrongDevice(*otherDevice);
    bool rejected = false;
    try {
        (void)cache.compile(wrongDevice);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    assert(rejected);
}

void test_parallel_dependency_compile_preserves_order(
    arp::render_graph::FrameGraphCompileCache::DependencyWorkerYield yield = nullptr)
{
    namespace rg = arp::render_graph;
    namespace rhi = arp::rhi;
    auto device = rhi::createNullDevice();
    rg::FrameGraph graph(*device);
    graph.setPassCullingEnabled(false);
    const auto color = graph.createTexture(textureDesc("ParallelColor",
        {32, 32, 1},
        rhi::TextureFormat::Rgba8Unorm,
        rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled));
    const auto buffer =
        graph.createBuffer(bufferDesc("ParallelData", 128, rhi::ResourceUsage::StorageBuffer));
    const auto read = [&](const char* label) {
        graph.addPass(label)
            .read(color, rhi::ResourceState::ShaderRead)
            .read(buffer, rhi::ResourceState::ShaderRead)
            .execute([](rg::RenderContext&) {});
    };
    const auto write = [&](const char* label) {
        graph.addPass(label)
            .writeAttachment(
                color, rhi::ResourceState::ColorAttachment, rhi::LoadOp::Clear, rhi::StoreOp::Store)
            .write(buffer, rhi::ResourceState::ShaderWrite)
            .executeRenderPass([](rg::RenderPassContext&) {});
    };
    read("EarlyReader");
    write("Producer");
    read("MiddleReader");
    write("Overwrite");
    read("FinalReader");

    const auto serial = graph.compile();
    rg::FrameGraphCompileCache cache(*device, 1u, true, yield);
    const auto dependencyKey = [](const auto& edge) {
        return std::tie(edge.fromPass,
            edge.toPass,
            edge.resourceName,
            edge.resourceKind,
            edge.dependency,
            edge.renderTargetDependency);
    };
    const auto barrierKey = [](const auto& barrier) {
        return std::tie(barrier.passName,
            barrier.resourceName,
            barrier.kind,
            barrier.before,
            barrier.after,
            barrier.srcStage,
            barrier.dstStage,
            barrier.srcAccess,
            barrier.dstAccess,
            barrier.oldLayout,
            barrier.newLayout,
            barrier.aspect,
            barrier.handleId,
            barrier.memoryOnly,
            barrier.replaySourceStages,
            barrier.replaySourceAccess);
    };
    for (unsigned i = 0; i < 8u; ++i) {
        cache.clear();
        const auto parallel = cache.compile(graph);
        const auto& edges = serial.dependencies();
        assert(!edges.empty() && edges.size() == parallel->dependencies().size());
        for (std::size_t edge = 0; edge < edges.size(); ++edge)
            assert(dependencyKey(edges[edge]) == dependencyKey(parallel->dependencies()[edge]));
        assert(serial.executionOrder() == parallel->executionOrder());
        assert(serial.barrierPlan().size() == parallel->barrierPlan().size());
        for (std::size_t barrier = 0; barrier < serial.barrierPlan().size(); ++barrier)
            assert(barrierKey(serial.barrierPlan()[barrier])
                == barrierKey(parallel->barrierPlan()[barrier]));
        assert(cache.compile(graph) == parallel);
    }
#if defined(__EMSCRIPTEN_PTHREADS__)
    assert(cache.parallelDependencyCompiles() == (yield ? 8u : 0u));
#elif defined(__EMSCRIPTEN__)
    assert(cache.parallelDependencyCompiles() == 0u);
#else
    assert(cache.parallelDependencyCompiles() == 8u);
#endif
    graph.execute(*cache.compile(graph));
    assert(graph.lastExecutionSubmitted());

    if (yield) {
        auto swapchain =
            device
                ->createSwapchain(
                    {"ParallelCompileCanvas", {32, 32}, rhi::TextureFormat::Bgra8Unorm, 2u})
                .takeValue();
        assert(swapchain);
        const auto frame = swapchain->acquireNextFrame();
        auto image = swapchain->acquiredImage(frame);
        assert(image.success && image.texture);
        const auto canvas = graph.importSwapchainTexture(std::move(image.texture), image.ref);
        graph.addPass("Present")
            .read(color, rhi::ResourceState::ShaderRead)
            .writeAttachment(canvas,
                rhi::ResourceState::ColorAttachment,
                rhi::LoadOp::Clear,
                rhi::StoreOp::Store)
            .executeRenderPass([](rg::RenderPassContext&) {});
        const auto workerCompiles = cache.parallelDependencyCompiles();
        cache.clear();
        const auto compiledCanvas = cache.compile(graph);
        assert(compiledCanvas->executablePassCount() == 6u);
        assert(cache.parallelDependencyCompiles() == workerCompiles);
    }
}

void test_compilation_cache_preserves_command_reservations()
{
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraphCompileCache cache(*device, 8);
    const auto compile = [&](const arp::rhi::CommandEncoderDesc& desc) {
        arp::render_graph::FrameGraph graph(*device);
        graph.setCommandEncoderDesc(desc);
        graph.addPass("ReservationIdentity")
            .externalSideEffects()
            .execute([](arp::render_graph::RenderContext&) {});
        return cache.compile(graph);
    };
    arp::rhi::CommandEncoderDesc desc{"ReservationIdentity"};
    const auto absent = compile(desc);
    desc.maxVertexBufferSlots = 0u;
    const auto zero = compile(desc);
    assert(zero != absent && zero->commandEncoderDesc().maxVertexBufferSlots == 0u);
    desc.maxVertexBufferSlots = 1u;
    const auto vertex = compile(desc);
    assert(vertex != zero && vertex->commandEncoderDesc().maxVertexBufferSlots == 1u);
    desc.maxIndexContentObservations = 1u;
    desc.maxIndexContentMetadataBytes = 65536u;
    const auto index = compile(desc);
    assert(index != vertex && index->commandEncoderDesc().maxIndexContentObservations == 1u);
    desc.maxIndexContentObservations = 2u;
    const auto two = compile(desc);
    assert(two != index && two->commandEncoderDesc().maxIndexContentObservations == 2u);
    desc.maxIndexContentMetadataBytes *= 2u;
    const auto bytes = compile(desc);
    assert(bytes != two && bytes->commandEncoderDesc().maxIndexContentMetadataBytes == 131072u);
    assert(compile(desc) == bytes && cache.hits() == 1u && cache.misses() == 6u);
    desc.maxRecordedCommandCount = 0u;
    const auto noCommands = compile(desc);
    assert(noCommands != bytes && noCommands->commandEncoderDesc().maxRecordedCommandCount == 0u);
    desc.maxRecordedCommandCount = 1u;
    const auto oneCommand = compile(desc);
    assert(
        oneCommand != noCommands && oneCommand->commandEncoderDesc().maxRecordedCommandCount == 1u);
    assert(compile(desc) == oneCommand && cache.hits() == 2u && cache.misses() == 8u);
    desc.maxResourceOwners = 0u;
    const auto noOwners = compile(desc);
    assert(noOwners != oneCommand && noOwners->commandEncoderDesc().maxResourceOwners == 0u);
    desc.maxResourceOwners = 1u;
    const auto oneOwner = compile(desc);
    assert(oneOwner != noOwners && oneOwner->commandEncoderDesc().maxResourceOwners == 1u);
    assert(compile(desc) == oneOwner && cache.hits() == 3u && cache.misses() == 10u);
    desc.maxDescriptorStorageBytes = 0u;
    const auto noStorage = compile(desc);
    assert(
        noStorage != oneOwner && noStorage->commandEncoderDesc().maxDescriptorStorageBytes == 0u);
    desc.maxDescriptorStorageBytes = 1u;
    const auto oneByte = compile(desc);
    assert(oneByte != noStorage && oneByte->commandEncoderDesc().maxDescriptorStorageBytes == 1u);
    assert(compile(desc) == oneByte && cache.hits() == 4u && cache.misses() == 12u);
    desc.maxDescriptorStorageBytes.reset();
    assert(compile(desc) == oneOwner && cache.hits() == 5u && cache.misses() == 12u);
    desc.maxStagingUploads = 1u;
    desc.maxStagingUploadMetadataBytes =
        arp::rhi::CommandEncoderDesc::stagingUploadMetadataBytesRequired(1u);
    const auto oneUpload = compile(desc);
    assert(oneUpload != oneOwner && oneUpload->commandEncoderDesc().maxStagingUploads == 1u);
    assert(compile(desc) == oneUpload);
    desc.maxStagingUploads = 2u;
    const auto twoUploads = compile(desc);
    assert(twoUploads != oneUpload && twoUploads->commandEncoderDesc().maxStagingUploads == 2u);
    desc.maxStagingUploadMetadataBytes =
        arp::rhi::CommandEncoderDesc::stagingUploadMetadataBytesRequired(2u);
    const auto uploadBytes = compile(desc);
    assert(uploadBytes != twoUploads
        && uploadBytes->commandEncoderDesc().maxStagingUploadMetadataBytes
            == desc.maxStagingUploadMetadataBytes);
    assert(compile(desc) == uploadBytes);
    {
        arp::rhi::CommandEncoderDesc transfer{"TransferRecipeIdentity"};
        auto previous = compile(transfer);
        transfer.ownedTransferBatch = arp::rhi::OwnedTransferCommandBatchBudget{
            1u, arp::rhi::OwnedTransferBatchDomain::BufferCopy, 16u, 1048576u, 32u, 65536u};
        auto changed = compile(transfer);
        assert(changed != previous && changed->commandEncoderDesc().ownedTransferBatch);
        previous = changed;
        for (unsigned field = 0; field < 6u; ++field) {
            assert(compile(transfer) == previous);
            auto& b = *transfer.ownedTransferBatch;
            if (field == 0)
                ++b.contractVersion;
            if (field == 1)
                b.domain = arp::rhi::OwnedTransferBatchDomain::TextureRegionUpload;
            if (field == 2)
                ++b.maxCommands;
            if (field == 3)
                ++b.maxCpuBytes;
            if (field == 4)
                ++b.maxResourceReferences;
            if (field == 5)
                ++b.maxRetainedResourceBytes;
            changed = compile(transfer);
            assert(changed != previous);
            const auto& actual = *changed->commandEncoderDesc().ownedTransferBatch;
            assert(actual.contractVersion == b.contractVersion && actual.domain == b.domain
                && actual.maxCommands == b.maxCommands && actual.maxCpuBytes == b.maxCpuBytes
                && actual.maxResourceReferences == b.maxResourceReferences
                && actual.maxRetainedResourceBytes == b.maxRetainedResourceBytes);
            previous = changed;
        }
    }
    // Every owning-language budget participates in the compiled recipe.
    {
        arp::rhi::CommandEncoderDesc owning{"OwningRecipeIdentity"};
        const auto ordinary = compile(owning);
        owning.ownedBatch =
            arp::rhi::OwnedGraphicsCommandBatchBudget{1u, 16u, 1048576u, 32u, 65536u};
        auto previous = compile(owning);
        assert(previous != ordinary && previous->commandEncoderDesc().ownedBatch);
        for (unsigned field = 0; field < 5u; ++field) {
            assert(compile(owning) == previous);
            auto& b = *owning.ownedBatch;
            if (field == 0)
                ++b.contractVersion;
            if (field == 1)
                ++b.maxCommands;
            if (field == 2)
                ++b.maxCpuBytes;
            if (field == 3)
                ++b.maxResourceReferences;
            if (field == 4)
                ++b.maxRetainedResourceBytes;
            const auto changed = compile(owning);
            assert(changed != previous);
            const auto& actual = *changed->commandEncoderDesc().ownedBatch;
            assert(actual.contractVersion == b.contractVersion
                && actual.maxCommands == b.maxCommands && actual.maxCpuBytes == b.maxCpuBytes
                && actual.maxResourceReferences == b.maxResourceReferences
                && actual.maxRetainedResourceBytes == b.maxRetainedResourceBytes);
            previous = changed;
        }
    }
}

void test_sparse_resource_scope_union_and_pass_reset()
{
    namespace rg = arp::render_graph;
    namespace rhi = arp::rhi;
    for (const auto mode :
        {rhi::CommandValidationMode::Runtime, rhi::CommandValidationMode::Full}) {
        auto device = rhi::createNullDevice();
        rg::FrameGraph graph(*device);
        rhi::CommandEncoderDesc encoder{"SparseScopeUnion"};
        encoder.validationMode = mode;
        graph.setCommandEncoderDesc(encoder);
        const auto td = textureDesc("ScopeTexture",
            {8, 8, 1},
            rhi::TextureFormat::Rgba8Unorm,
            rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst | rhi::TextureUsage::CopySrc,
            rhi::ResourceState::ShaderRead);
        const auto bd = bufferDesc("ScopeBuffer",
            64,
            rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::IndexBuffer
                | rhi::ResourceUsage::CopyDst,
            rhi::ResourceState::ShaderRead);
        // Deliberately leave holes in both handle spaces. Dense-index metadata
        // must resolve by full handle, not accidentally use a surviving slot.
        graph.createTexture(td);
        auto texture = arp::core::shareUnique(device->createTexture(td).takeValue());
        const auto t = graph.importTextureRef(texture);
        graph.createBuffer(bd);
        auto buffer = arp::core::shareUnique(device->createBuffer(bd).takeValue());
        const auto b = graph.importBufferRef(buffer);
        graph.reset();
        auto read = graph.addPass("ScopeReaders");
        read.access(t,
            {rhi::ResourceState::ShaderRead,
                rhi::PipelineStage::VertexShader,
                rhi::ResourceAccess::ShaderRead},
            {0, 1, 0, 1, rhi::TextureAspect::Color});
        read.access(t,
            {rhi::ResourceState::ShaderRead,
                rhi::PipelineStage::FragmentShader,
                rhi::ResourceAccess::ShaderRead},
            {0, 1, 0, 1, rhi::TextureAspect::Color});
        read.access(b,
            {rhi::ResourceState::ShaderRead,
                rhi::PipelineStage::VertexInput,
                rhi::ResourceAccess::VertexAttributeRead},
            0,
            64);
        read.access(b,
            {rhi::ResourceState::ShaderRead,
                rhi::PipelineStage::VertexInput,
                rhi::ResourceAccess::IndexRead},
            0,
            64);
        read.execute([](rg::RenderContext&) {});
        graph.addPass("ScopeWriter")
            .kind(rg::PassKind::Copy)
            .write(t, rhi::ResourceState::CopyDst)
            .write(b, rhi::ResourceState::CopyDst)
            .execute([](rg::RenderContext&) {});
        graph.addPass("ScopeNextReader")
            .access(t,
                {rhi::ResourceState::ShaderRead,
                    rhi::PipelineStage::FragmentShader,
                    rhi::ResourceAccess::ShaderRead},
                {0, 1, 0, 1, rhi::TextureAspect::Color})
            .access(b,
                {rhi::ResourceState::ShaderRead,
                    rhi::PipelineStage::VertexInput,
                    rhi::ResourceAccess::IndexRead},
                0,
                64)
            .execute([](rg::RenderContext&) {});
        const auto compiled = graph.compile();
        const auto& batches = compiled.passBarrierBatches();
        assert(batches.size() == 3);
        for (const auto& batch : batches) {
            assert(batch.prePassBarriers.size() == 2);
            assert(batch.prePassBarriers[0].kind == rg::ResourceKind::Texture);
            assert(batch.prePassBarriers[0].handleId == t.id);
            assert(batch.prePassBarriers[1].kind == rg::ResourceKind::Buffer);
            assert(batch.prePassBarriers[1].handleId == b.id);
        }
        const auto textureReaders =
            rhi::PipelineStage::VertexShader | rhi::PipelineStage::FragmentShader;
        const auto bufferReaders =
            rhi::ResourceAccess::VertexAttributeRead | rhi::ResourceAccess::IndexRead;
        assert(batches[0].prePassBarriers[0].dstStage == textureReaders);
        assert(batches[0].prePassBarriers[1].dstAccess == bufferReaders);
        // Initial ShaderRead may conservatively cover additional stages.
        assert((batches[1].prePassBarriers[0].srcStage & textureReaders) == textureReaders);
        // A later pass starts its own scope; the first pass's vertex read
        // must not leak into the post-write reader's destination.
        assert(batches[2].prePassBarriers[0].dstStage == rhi::PipelineStage::FragmentShader);
        assert(batches[2].prePassBarriers[1].dstAccess == rhi::ResourceAccess::IndexRead);
        graph.execute(compiled);
        graph.reset();
        graph.addPass("ScopeConflict")
            .read(t, rhi::ResourceState::ShaderRead)
            .read(t, rhi::ResourceState::CopySrc)
            .execute([](rg::RenderContext&) {});
        bool rejected = false;
        try {
            (void)graph.compile();
        } catch (const std::runtime_error& error) {
            rejected = std::string(error.what()).find("RG-ACCESS-SAME-PASS-STATE-CONFLICT")
                != std::string::npos;
        }
        assert(rejected);
        for (const auto invalid : {rg::TextureHandle{0}, rg::TextureHandle{t.id + 100}}) {
            graph.reset();
            graph.addPass("MissingTexture")
                .write(invalid, rhi::ResourceState::CopyDst)
                .execute([](rg::RenderContext&) {});
            rejected = false;
            try {
                (void)graph.compile();
            } catch (const std::runtime_error& error) {
                rejected = std::string(error.what())
                    == "invalid frame graph texture handle " + std::to_string(invalid.id);
            }
            assert(rejected);
        }
    }
}

int main()
{
    test_parallel_dependency_compile_preserves_order();
#if !defined(__EMSCRIPTEN__)
    test_parallel_dependency_compile_preserves_order([]() noexcept {
        std::this_thread::yield();
    });
#endif
    test_sparse_resource_scope_union_and_pass_reset();
    test_compilation_cache_preserves_command_reservations();
    test_compiler_metadata_storage_and_value_lifetime();
    test_compilation_cache_exact_recipe_and_current_callbacks();
    test_sparse_handles_after_reset_and_compiler_scratch_lifetime();
    test_frame_storage_reuse_releases_imports();
    test_texture_pass_order_and_transitions();
    test_compile_orders_passes_by_resource_dependencies();
    test_imported_read_before_write_preserves_external_contents();
    test_compile_rejects_cyclic_resource_dependencies();
    test_buffer_pass_order_and_transitions();
    test_depth_only_shadow_render_pass_records_explicit_attachment_contract();
    test_mobile_pass_metadata_culling_aliasing_and_imported_backbuffer_protection();
    test_executor_replays_compiled_barrier_plan();
    test_executor_does_not_recompute_from_live_state();
    test_transient_resources_reused_with_device_owned_pool();
    test_imported_resource_final_state_restored();
    test_alias_group_single_source_of_truth();
    test_alias_key_includes_sample_count();
    test_pass_barrier_batch_ordered_before_pass();
    test_frame_end_final_transition_batch();
    test_cull_fixed_point_cascades();
    test_cull_iterative_converges();
    test_read_before_write_throws();
    test_load_on_undefined_throws();
    test_transient_color_load_without_producer_throws();
    test_transient_mip_texture_estimates_mip_chain();
    test_attachment_state_format_mismatch_throws();
    test_pass_kind_state_mismatch_throws();
    test_cycle_diagnosis_lists_passes();

    return 0;
}
