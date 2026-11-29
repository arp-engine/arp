#include "core/math/half_float.h"
#include "renderer/shader_package_reflection.h"
#include "rhi/backends/metal/metal_backend_objects.h"
#include "rhi/backends/metal/metal_device.h"
#include "rhi/backends/metal/metal_native_resources.h"
#include "rhi/frontend/command/render_pass_sections.h"
#include "tests/fixtures/resource_identity_contract.h"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

namespace {

struct InstanceData {
    float offset[2];
    float color[4];
};

template <typename Result> void check(const Result& result)
{
    if (!result.success) {
        std::fprintf(stderr, "%s\n", result.diagnostics.c_str());
    }
    assert(result.success);
}

} // namespace

int main()
{
    using namespace arp;
    using namespace arp::rhi;
    using namespace arp::rhi_metal;

    constexpr std::uint32_t width = 4u;
    constexpr std::uint32_t height = 4u;
    constexpr std::uint32_t pitch = 256u;
    constexpr std::array<float, 6> vertices{{
        -1.0f,
        -1.0f,
        3.0f,
        -1.0f,
        -1.0f,
        3.0f,
    }};
    constexpr std::array<std::uint32_t, 3> indices{{0u, 1u, 2u}};
    constexpr std::array<InstanceData, 2> instances{{
        {{0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}},
        {{0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f}},
    }};
    constexpr std::uint64_t targetBytes = width * height * 8u;
    constexpr std::uint32_t frameCount = 4u;
    constexpr std::uint64_t readbackBytes = frameCount * pitch * height;

    MetalRhiDeviceDesc deviceDesc;
    deviceDesc.capabilityContract = semantics::nativeBackendCapabilityContract(Backend::Metal);
    deviceDesc.capabilityContract.queriedFromNativeDevice = true;
    deviceDesc.capabilityContract.queriedExtendedFeatures = true;
    deviceDesc.uploadStagingPageSizeBytes = 4096u;
    deviceDesc.uploadStagingMaxPageCount = 1u;
    deviceDesc.memoryBudgetBytes =
        sizeof(vertices) + sizeof(indices) + sizeof(instances) + targetBytes + readbackBytes;
    auto device = createMetalRhiDevice(deviceDesc).takeValue();
    assert(device);

    auto layout = device->createPipelineLayout({}).takeValue();
    assert(layout);

    const core::pmr::String prefix = ARP_VERTEX_STREAM_SHADER_DIR "/vertex_stream_instancing";
    ShaderPackageDesc package;
    package.label = "VertexStreamInstancingFixture";
    package.slangModulePath = prefix + ".slang";
    package.entrypoints = {
        {package.slangModulePath, "vertexMain", ShaderStage::Vertex, ShaderSourceLanguage::Slang},
        {package.slangModulePath,
            "fragmentMain",
            ShaderStage::Fragment,
            ShaderSourceLanguage::Slang},
    };
    package.artifacts.spirvPath = prefix + ".spv";
    package.artifacts.mslPath = prefix + ".metal";
    package.artifacts.wgslPath = prefix + ".wgsl";
    package.artifacts.reflectionPath = prefix + ".reflection.yaml";
    assert(renderer::hydrateShaderPackageReflectionFromArtifact(package));
    check(validateShaderPackage(package));

    RenderPipelineDesc pipelineDesc;
    pipelineDesc.label = "TwoStreamInstancing";
    pipelineDesc.layout = layout.get();
    pipelineDesc.shaderPackage = &package;
    pipelineDesc.vertexShader = package.entrypoints[0];
    pipelineDesc.fragmentShader = package.entrypoints[1];
    pipelineDesc.colorFormat = TextureFormat::Rgba16Float;
    pipelineDesc.cullMode = CullMode::None;
    pipelineDesc.hasViewport = true;
    pipelineDesc.viewport = {
        0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    pipelineDesc.hasScissor = true;
    pipelineDesc.scissor = {0, 0, width, height};

    VertexBufferLayoutDesc perVertex;
    perVertex.slot = 0u;
    perVertex.strideBytes = sizeof(float) * 2u;
    perVertex.inputRate = VertexInputRate::Vertex;
    perVertex.attributes.push_back({0u, 0u, VertexFormat::Float32x2});
    pipelineDesc.vertexBuffers.push_back(perVertex);

    VertexBufferLayoutDesc perInstance;
    perInstance.slot = 1u;
    perInstance.strideBytes = sizeof(InstanceData);
    perInstance.inputRate = VertexInputRate::Instance;
    perInstance.attributes.push_back({1u, 0u, VertexFormat::Float32x2});
    perInstance.attributes.push_back({2u, sizeof(float) * 2u, VertexFormat::Float32x4});
    pipelineDesc.vertexBuffers.push_back(perInstance);

    const auto validation = device->validateRenderPipeline(pipelineDesc);
    if (!validation.success) {
        std::fprintf(stderr, "%s\n", validation.diagnostics.c_str());
    }
    assert(validation.success);
    auto pipeline = device->createRenderPipeline(pipelineDesc).takeValue();
    assert(pipeline);

    auto vertexBuffer = device
                            ->createBuffer({"InstancedVertices",
                                sizeof(vertices),
                                ResourceUsage::VertexBuffer,
                                MemoryUsage::CpuToGpu,
                                ResourceState::ShaderRead})
                            .takeValue();
    auto instanceBuffer = device
                              ->createBuffer({"InstancedData",
                                  sizeof(instances),
                                  ResourceUsage::VertexBuffer,
                                  MemoryUsage::CpuToGpu,
                                  ResourceState::ShaderRead})
                              .takeValue();
    auto indexBuffer = device
                           ->createBuffer({"InstancedIndices",
                               sizeof(indices),
                               ResourceUsage::IndexBuffer,
                               MemoryUsage::CpuToGpu,
                               ResourceState::ShaderRead})
                           .takeValue();
    auto target = device
                      ->createTexture({"InstancedOutput",
                          {width, height, 1u},
                          TextureFormat::Rgba16Float,
                          TextureUsage::RenderAttachment | TextureUsage::CopySrc,
                          MemoryUsage::GpuOnly,
                          ResourceState::Undefined})
                      .takeValue();
    auto readback = device
                        ->createBuffer({"InstancedReadback",
                            readbackBytes,
                            ResourceUsage::CopyDst,
                            MemoryUsage::GpuToCpu,
                            ResourceState::CopyDst})
                        .takeValue();
    assert(vertexBuffer && instanceBuffer && indexBuffer && target && readback);
    device->writeBuffer(*vertexBuffer, vertices.data(), sizeof(vertices)).requireSuccess();
    device->writeBuffer(*instanceBuffer, instances.data(), sizeof(instances)).requireSuccess();
    device
        ->writeIndexBuffer(
            *indexBuffer, indices.data(), sizeof(indices), IndexFormat::Uint32, indices.size())
        .requireSuccess();

    const TextureSubresourceRange range{0u, 1u, 0u, 1u, TextureAspect::Color};
    CommandEncoderDesc encoderDesc{"TwoStreamInstancing"};
    // Target, pipeline, vertex/instance/index buffers and readback.
    encoderDesc.maxResourceOwners = 6u;
    encoderDesc.maxVertexBufferSlots = 2u;
    encoderDesc.maxDescriptorStorageBytes = 0u;
    encoderDesc.maxIndexContentObservations = 1u;
    encoderDesc.maxIndexContentMetadataBytes =
        rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(
            encoderDesc.maxIndexContentObservations);
    auto encoder = device->createCommandEncoder(encoderDesc).takeValue();
    assert(encoder);
    for (std::uint32_t frame = 0u; frame < frameCount; ++frame) {
        const bool parallel = frame >= 2u;
        const auto firstInstance = frame % 2u;
        encoder
            ->transition(*target,
                range,
                frame == 0u ? ResourceState::Undefined : ResourceState::CopySrc,
                ResourceState::ColorAttachment)
            .status()
            .requireSuccess();
        RenderPassDesc passDesc;
        RenderPassColorAttachmentDesc color;
        color.target = target->id();
        color.format = TextureFormat::Rgba16Float;
        color.loadOp = LoadOp::Clear;
        color.storeOp = StoreOp::Store;
        color.clearColor = {0.0f, 0.0f, 0.0f, 0.0f};
        passDesc.colorAttachments.push_back(color);
        auto* sectionEncoding = static_cast<RenderPassSectionEncoding*>(
            encoder->queryInterface(RenderPassSectionEncoding::extension));
        assert(!parallel || sectionEncoding);
        auto pass = parallel ? sectionEncoding->beginRenderPassSections(passDesc, {2u, 4u, 1u, 5u})
                             : encoder->beginRenderPass(passDesc);
        assert(pass);
        if (parallel) {
            auto* sections = static_cast<RenderPassSections*>(
                pass.value()->queryInterface(RenderPassSections::extension));
            assert(sections);
            assert(!sections->executeSections());

            struct Draw {
                const RenderPipeline& pipeline;
                const GpuBuffer& vertex;
                const GpuBuffer& instance;
                const GpuBuffer& indices;
                std::uint32_t firstInstance;
            } front{*pipeline, *vertexBuffer, *instanceBuffer, *indexBuffer, firstInstance ^ 1u},
                back{*pipeline, *vertexBuffer, *instanceBuffer, *indexBuffer, firstInstance};

            const auto record = [](RenderPassEncoder& child, void* data) {
                const auto& draw = *static_cast<const Draw*>(data);
                child.setPipeline(draw.pipeline).status().requireSuccess();
                child.bindVertexBuffer(0u, draw.vertex).status().requireSuccess();
                child.bindVertexBuffer(1u, draw.instance).status().requireSuccess();
                child.bindIndexBuffer(draw.indices, IndexFormat::Uint32).status().requireSuccess();
                child.drawIndexed(3u, 1u, 0u, 0, draw.firstInstance).status().requireSuccess();
            };
            std::thread worker([&] {
                sections->recordSection(1u, record, &back).requireSuccess();
            });
            worker.join();
            sections->recordSection(0u, record, &front).requireSuccess();
            sections->executeSections().requireSuccess();
        } else {
            pass.value()->setPipeline(*pipeline).status().requireSuccess();
            const auto beforeVertexCapacity = encoder->recordedCommandCount();
            assert(pass.value()->bindVertexBuffer(2u, *vertexBuffer).status().diagnosticIdView()
                == "RHI-VERTEX-INPUT-SLOT-CAPACITY");
            assert(encoder->recordedCommandCount() == beforeVertexCapacity);
            const arp::tests::BufferIdentityImpostor vertexImpostor(*vertexBuffer);
            const arp::tests::BufferIdentityImpostor indexImpostor(*indexBuffer);
            assert(pass.value()->bindVertexBuffer(0u, vertexImpostor).status().diagnosticIdView()
                == "RHI-METAL-VERTEX-BUFFER-IDENTITY");
            assert(pass.value()
                       ->bindIndexBuffer(indexImpostor, IndexFormat::Uint32)
                       .status()
                       .diagnosticIdView()
                == "RHI-METAL-INDEX-BUFFER-IDENTITY");
            assert(encoder->recordedCommandCount() == beforeVertexCapacity);
            pass.value()->bindVertexBuffer(0u, *vertexBuffer).status().requireSuccess();
            pass.value()->bindVertexBuffer(1u, *instanceBuffer).status().requireSuccess();
            pass.value()
                ->bindIndexBuffer(*indexBuffer, IndexFormat::Uint32)
                .status()
                .requireSuccess();
            const auto beforeInvalidDraw = encoder->recordedCommandCount();
            assert(pass.value()->draw(4u, 1u, 0u, 0u).status().diagnosticIdView()
                == "RHI-VERTEX-INPUT-FETCH-RANGE");
            assert(pass.value()->draw(3u, 1u, 1u, 0u).status().diagnosticIdView()
                == "RHI-VERTEX-INPUT-FETCH-RANGE");
            assert(pass.value()->drawIndexed(3u, 2u, 0u, 0, 1u).status().diagnosticIdView()
                == "RHI-VERTEX-INPUT-FETCH-RANGE");
            assert(encoder->recordedCommandCount() == beforeInvalidDraw);
            pass.value()->drawIndexed(3u, 1u, 0u, 0, firstInstance).status().requireSuccess();
        }
        pass.value()->end().status().requireSuccess();
        encoder->transition(*target, range, ResourceState::ColorAttachment, ResourceState::CopySrc)
            .status()
            .requireSuccess();
        auto copy = encoder->beginTransferPass({"InstancedReadbackCopy"});
        assert(copy);
        copy.value()
            ->copyTextureToBuffer({target->id(),
                readback->id(),
                range,
                frame * pitch * height,
                pitch,
                height,
                target->desc().extent})
            .status()
            .requireSuccess();
        copy.value()->end().status().requireSuccess();
    }

    auto commands = encoder->finish();
    assert(commands);
    assert(inspectMetalRhiNativeCommandStats(*commands.value()).nativeParallelRenderSectionCount
        == 4u);
    device->queue().submit(*commands.value()).status().requireSuccess();
    device->waitIdle();

    std::array<std::uint8_t, readbackBytes> bytes{};
    core::pmr::String diagnostics;
    assert(readMetalRhiNativeBuffer(metalRhiNativePayloadFor(*readback),
        bytes.data(),
        bytes.size(),
        0u,
        bytes.size(),
        diagnostics));
    constexpr std::array<std::array<float, 4>, 2> expected{{
        {{1.0f, 0.0f, 0.0f, 1.0f}},
        {{0.0f, 1.0f, 0.0f, 1.0f}},
    }};
    for (std::uint32_t draw = 0u; draw < frameCount; ++draw) {
        for (std::uint32_t y = 0u; y < height; ++y) {
            for (std::uint32_t x = 0u; x < width; ++x) {
                const auto pixelOffset = draw * pitch * height + y * pitch + x * 8u;
                for (std::uint32_t channel = 0u; channel < 4u; ++channel) {
                    std::uint16_t bits = 0u;
                    std::memcpy(
                        &bits, bytes.data() + pixelOffset + channel * sizeof(bits), sizeof(bits));
                    const float actual = core::halfToFloat(bits);
                    assert(std::isfinite(actual));
                    assert(std::abs(actual - expected[draw % 2u][channel]) <= 0.001f);
                }
            }
        }
    }

    std::move(commands).takeValue().reset();
    encoder.reset();
    pipeline.reset();
    layout.reset();
    vertexBuffer.reset();
    instanceBuffer.reset();
    indexBuffer.reset();
    target.reset();
    readback.reset();
    assert(device->memoryStats().allocatedBytes == 0u);
    std::puts("VertexStreamBinding/1 native Metal two-stream indexed instancing, "
              "firstInstance 0/1 pixels and retirement: PASS");
}
