#include "rhi/frontend/transfer/transfer_index_range_copy.h"
#include "tests/fixtures/generated_shader_package_fixture.h"
#include "tests/fixtures/renderdoc_capture.h"
#include "tests/fixtures/resident_mesh_source.h"
#include "tests/fixtures/vulkan_heap_owner_fixture.h"
#include "tests/fixtures/vulkan_transfer_fixture.h"

#include <array>
#include <cstdio>

using namespace arp;
using namespace arp::rhi;
using namespace arp::renderer;

namespace {
auto createEncoded(GpuDevice& device,
    const assets::MeshAsset& source,
    const core::pmr::Vector<tests::ResidentEncodedVertex>& vertices)
{
    const auto budget = tests::residentMeshBudget();
    return ResidentMeshResource::createEncoded(device,
        source,
        tests::residentEncodedStream(vertices),
        19u,
        budget,
        core::makeShared<core::CpuMemoryQuota>(budget.maxMetadataBytes),
        core::makeShared<core::CpuMemoryQuota>(budget.maxIndexContentBytes));
}

void verifyUpload(GpuDevice& device, bool gated, bool encoded)
{
    auto source = tests::residentMeshSource();
    auto vertices = tests::residentEncodedVertices(source);
    const auto vertexBytes = source.vertices.size()
        * (encoded ? sizeof(tests::ResidentEncodedVertex) : sizeof(assets::MeshVertex));
    core::pmr::Vector<std::uint8_t> expectedVertices(
        vertexBytes, &core::defaultCpuMemoryResource());
    std::memcpy(expectedVertices.data(),
        encoded ? static_cast<const void*>(vertices.data())
                : static_cast<const void*>(source.vertices.data()),
        vertexBytes);
    auto gate = gated ? core::makeUnique<tests::VulkanTransferGate>(device) : nullptr;
    auto creation = encoded
        ? createEncoded(device, source, vertices)
        : tests::residentMeshCreate(device, source, tests::residentMeshBudget());
    const bool accepted = bool(creation);
    bool pending = false, noAllocations = false;
    if (accepted && gated) {
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        pending = true;
        for (unsigned frame = 0; frame < 30u; ++frame)
            pending &=
                creation.value()->readiness().diagnosticIdView() == "RESIDENT-MESH-UPLOAD-PENDING";
        noAllocations = core::defaultCpuAllocator().stats().allocationCount == allocations;
    }
    source.vertices.clear();
    source.indices.clear();
    source.submeshes.clear();
    source.sourceRanges.clear();
    for (auto& vertex : vertices) {
        vertex.position[0] = 100.f;
        vertex.prefix[0] = 0u;
    }
    vertices.clear();
    if (gate)
        gate->release();
    tests::drainTransferFixture(device);
    if (!creation)
        std::fprintf(stderr, "resident mesh upload: %s\n", creation.status().diagnosticId());
    assert(accepted && (!gated || (pending && noAllocations)));
    auto owner = std::move(creation).takeValue();
    assert(owner->readiness());
    tests::verifyTransferFixtureBytes(device,
        owner->mesh().vertexBuffer(),
        expectedVertices,
        ResourceAccess::VertexAttributeRead);
    constexpr std::array<std::uint8_t, 12u> expectedIndices{0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0};
    tests::verifyTransferFixtureBytes(device, owner->mesh().indexBuffer(), expectedIndices);
    std::puts(
        "resident mesh native: source destroyed; exact device-local vertex/index readback PASS");
}

void dropPending(GpuDevice& device)
{
    tests::VulkanTransferGate gate(device);
    std::weak_ptr<rhi_vulkan::VulkanRhiNativeResourcePayload> vertices, indices;
    bool accepted = false, pending = false;
    {
        auto creation = tests::residentMeshCreate(
            device, tests::residentMeshSource(), tests::residentMeshBudget());
        accepted = bool(creation);
        if (creation) {
            const auto& mesh = creation.value()->mesh();
            pending = !creation.value()->readiness();
            vertices = rhi_vulkan::vulkanRhiNativePayload(mesh.vertexBuffer());
            indices = rhi_vulkan::vulkanRhiNativePayload(mesh.indexBuffer());
        }
    }
    const bool retained = !vertices.expired() && !indices.expired();
    gate.release();
    tests::drainTransferFixture(device);
    assert(accepted && pending && retained && vertices.expired() && indices.expired());
    std::puts(
        "resident mesh native: dropped all resource owners while pending; real completion retirement PASS");
}

void failedCandidate(GpuDevice& device)
{
    tests::VulkanTransferGate gate(device);
    const auto before = device.memoryStats().allocatedBytes;
    auto budget = tests::residentMeshBudget();
    budget.maxIndexContentBytes = 1u;
    // Vertex submission is accepted before the later index capture fails.
    // No candidate escapes, but accepted native work must still be retained.
    auto result = tests::residentMeshCreate(device, tests::residentMeshSource(), budget);
    const bool failed = !result;
    const bool retained = device.memoryStats().allocatedBytes > before;
    gate.release();
    tests::drainTransferFixture(device);
    assert(failed && retained && device.memoryStats().allocatedBytes == before);
    assert(result.status().diagnosticIdView() == "RHI-INDEX-UPLOAD-CPU-ALLOCATION");
    std::puts(
        "resident mesh native: later index failure retains earlier accepted vertex work until real completion PASS");
}

void draw(GpuDevice& device, bool encoded, bool copyIndices = false)
{
    auto owner = [&] {
        const auto source = tests::residentMeshSource();
        const auto vertices = tests::residentEncodedVertices(source);
        return (encoded ? createEncoded(device, source, vertices)
                        : tests::residentMeshCreate(device, source, tests::residentMeshBudget()))
            .takeValue();
    }();
    tests::drainTransferFixture(device);
    assert(owner->readiness());
    core::UniquePtr<GpuBuffer> copiedIndices;
    if (copyIndices) {
        const auto source = core::SharedPtr<GpuBuffer>(owner, &owner->mesh().indexBuffer());
        const std::array<IndexRangeCopyRange, 2u> ranges{{{source, 1u, 2u}, {source, 0u, 1u}}};
        const IndexRangeCopyBudget budget{1u, 1u, 2u, 3u, 12u, 4u, 65536u, 65536u, 65536u};
        auto copied = device.copyIndexRanges({ranges, 3u, false},
            budget,
            core::makeShared<core::CpuMemoryQuota>(budget.maxContentCpuBytes),
            core::makeShared<core::CpuMemoryQuota>(budget.maxPreparationCpuBytes));
        if (!copied)
            std::fprintf(stderr, "range copy draw: %s\n", copied.status().diagnosticId());
        assert(copied && copied.value().submission && copied.value().submission->success);
        tests::drainTransferFixture(device);
        copiedIndices = std::move(copied).takeValue().buffer;
        IndexDrawRange selected;
        assert(!copiedIndices->initializedIndexContent()->analyze(
            IndexFormat::Uint32, 0u, 0u, 3u, 0, selected));
    }
    auto layout = device.createPipelineLayout({}).takeValue();
    ShaderPackageDesc shader;
    shader.slangModulePath = "vertex_stream_instancing.slang";
    shader.artifacts = {"vertex_stream_instancing.spv",
        "vertex_stream_instancing.metal",
        "vertex_stream_instancing.wgsl",
        "vertex_stream_instancing.reflection.yaml"};
    shader.entrypoints = {{shader.slangModulePath, "vertexMain", ShaderStage::Vertex},
        {shader.slangModulePath, "fragmentMain", ShaderStage::Fragment}};
    rhi::test::GeneratedShaderPackageFixture::prepareInDirectory(shader,
        ARP_RESIDENT_MESH_SHADER_DIR "/",
        ARP_RESIDENT_MESH_SHADER_DIR "/vertex_stream_instancing.artifact-set.yaml");
    constexpr unsigned width = 64u, height = 64u, pitch = width * 4u;
    RenderPipelineDesc pipelineDesc;
    pipelineDesc.label = "ResidentMesh.Indexed";
    pipelineDesc.layout = layout.get();
    pipelineDesc.shaderPackage = &shader;
    pipelineDesc.vertexShader = shader.entrypoints[0];
    pipelineDesc.fragmentShader = shader.entrypoints[1];
    pipelineDesc.colorFormat = TextureFormat::Rgba8Unorm;
    pipelineDesc.cullMode = CullMode::None;
    pipelineDesc.hasViewport = pipelineDesc.hasScissor = true;
    pipelineDesc.viewport = {0.f, 0.f, float(width), float(height), 0.f, 1.f};
    pipelineDesc.scissor = {0, 0, width, height};
    pipelineDesc.vertexBuffers = {
        {0u,
            owner->vertexStrideBytes(),
            VertexInputRate::Vertex,
            {{0u, owner->positionOffsetBytes(), VertexFormat::Float32x2}}},
        {1u,
            24u,
            VertexInputRate::Instance,
            {{1u, 0u, VertexFormat::Float32x2}, {2u, 8u, VertexFormat::Float32x4}}}};
    auto pipelineCreation = device.createRenderPipeline(pipelineDesc);
    if (!pipelineCreation)
        std::fprintf(
            stderr, "resident draw pipeline: %s\n", pipelineCreation.status().diagnosticId());
    assert(pipelineCreation);
    auto pipeline = std::move(pipelineCreation).takeValue();
    auto instance = device
                        .createBuffer({"ResidentMesh.Instance",
                            24u,
                            ResourceUsage::VertexBuffer,
                            MemoryUsage::CpuToGpu,
                            ResourceState::ShaderRead})
                        .takeValue();
    constexpr std::array<float, 6u> instanceData{0, 0, 1, .25f, .5f, 1};
    assert(device.writeBuffer(*instance, instanceData.data(), sizeof(instanceData)));
    instance->sealWrites();
    auto target = device
                      .createTexture({"ResidentMesh.Image",
                          {width, height, 1u},
                          TextureFormat::Rgba8Unorm,
                          TextureUsage::RenderAttachment | TextureUsage::CopySrc,
                          MemoryUsage::GpuOnly,
                          ResourceState::Undefined})
                      .takeValue();
    auto readback = device
                        .createBuffer({"ResidentMesh.ImageReadback",
                            pitch * height,
                            ResourceUsage::CopyDst,
                            MemoryUsage::GpuToCpu,
                            ResourceState::CopyDst})
                        .takeValue();
    CommandEncoderDesc commandsDesc;
    commandsDesc.label = "ResidentMesh.DrawAfterSourceDestruction";
    commandsDesc.maxVertexBufferSlots = 2u;
    commandsDesc.maxIndexContentObservations = 1u;
    commandsDesc.maxIndexContentMetadataBytes =
        CommandEncoderDesc::indexContentMetadataBytesRequired(1u);
    commandsDesc.maxResourceOwners = 16u;
    commandsDesc.maxRecordedCommandCount = 32u;
    auto encoder = device.createCommandEncoder(commandsDesc).takeValue();
    const TextureSubresourceRange range{0u, 1u, 0u, 1u, TextureAspect::Color};
    assert(encoder->transition(
        *target, range, ResourceState::Undefined, ResourceState::ColorAttachment));
    RenderPassDesc passDesc;
    RenderPassColorAttachmentDesc color;
    color.target = target->id();
    color.format = target->desc().format;
    color.loadOp = LoadOp::Clear;
    color.storeOp = StoreOp::Store;
    color.clearColor = {0, 0, 0, 1};
    passDesc.colorAttachments.push_back(color);
    auto pass = encoder->beginRenderPass(passDesc).takeValue();
    assert(pass->setPipeline(*pipeline));
    assert(pass->bindVertexBuffer(0u, owner->mesh().vertexBuffer()));
    assert(pass->bindVertexBuffer(1u, *instance));
    assert(pass->bindIndexBuffer(
        copyIndices ? *copiedIndices : owner->mesh().indexBuffer(), IndexFormat::Uint32));
    const auto drawn = pass->drawIndexed(3u, 1u, 0u, 0, 0u);
    if (!drawn)
        std::fprintf(stderr, "resident draw: %s\n", drawn.status().diagnosticId());
    assert(drawn && pass->end());
    pass.reset();
    assert(encoder->transition(
        *target, range, ResourceState::ColorAttachment, ResourceState::CopySrc));
    auto copy = encoder->beginTransferPass({"ResidentMesh.ImageReadback"}).takeValue();
    assert(copy->copyTextureToBuffer(
        {target->id(), readback->id(), range, 0u, pitch, height, target->desc().extent}));
    assert(copy->end());
    copy.reset();
    auto commands = encoder->finish().takeValue();
    const std::weak_ptr<const ResidentMeshResource> observedOwner = owner;
    const std::weak_ptr<rhi_vulkan::VulkanRhiNativeResourcePayload> observedVertices =
        rhi_vulkan::vulkanRhiNativePayload(owner->mesh().vertexBuffer());
    owner.reset();
    copiedIndices.reset();
    assert(observedOwner.expired() && !observedVertices.expired());
    auto submitted = device.queue().submit(*commands);
    assert(submitted.success);
    commands.reset();
    encoder.reset();
    tests::drainTransferFixture(device);
    assert(submitted.completion()->completed() && observedVertices.expired());
    core::pmr::String diagnostic;
    const auto native = rhi_vulkan::vulkanRhiNativePayload(*readback);
    assert(native->backendInvalidateMappedRead(0u, pitch * height, diagnostic));
    const auto* pixels = static_cast<const std::uint8_t*>(native->backendMappedData());
    const auto center = pixels + (height / 2u) * pitch + (width / 2u) * 4u;
    std::fprintf(stderr,
        "resident pixels: center=%u,%u,%u,%u corner=%u,%u,%u,%u\n",
        center[0],
        center[1],
        center[2],
        center[3],
        pixels[0],
        pixels[1],
        pixels[2],
        pixels[3]);
    // Interpolation may produce a value immediately below 0.5 before UNORM
    // conversion. Accept one quantization step, not a different surface color.
    assert(center[0] == 255u && center[1] >= 63u && center[1] <= 64u && center[2] >= 127u
        && center[2] <= 128u && center[3] == 255u);
    assert(pixels[0] == 0u && pixels[1] == 0u && pixels[2] == 0u);
    std::puts(
        "resident mesh native: indexed vertex-stream draw after CPU owner destruction; center/background pixels PASS");
}
} // namespace

int main(int argc, char** argv)
{
    const bool encodedCapture = argc == 2 && std::strcmp(argv[1], "--capture-encoded") == 0;
    const bool rangeCapture = argc == 2 && std::strcmp(argv[1], "--capture-range-copy") == 0;
    const bool captureMode = rangeCapture || encodedCapture
        || (argc == 2 && std::strcmp(argv[1], "--capture-transfer") == 0);
    assert(argc == 1 || captureMode);
    tests::VulkanHeadlessRuntime runtime;
    if (!runtime.runtime() || !runtime.runtime()->valid())
        return 77;
    auto device = tests::VulkanHeapOwnerFixture::makeDevice(runtime.runtime());
    tests::RenderDocCaptureScope capture;
    if (!rangeCapture)
        verifyUpload(*device, !captureMode, encodedCapture);
    if (!captureMode) {
        dropPending(*device);
        failedCandidate(*device);
        verifyUpload(*device, true, true);
        draw(*device, true);
        draw(*device, false, true);
    }
    draw(*device, encodedCapture, rangeCapture);
    capture.end();
}
