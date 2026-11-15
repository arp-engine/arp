#include "renderer/ui/gui_renderer.h"
#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "tests/fixtures/webgpu_original_device_fixture.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <emscripten.h>

using namespace arp;

// A native observation only; recording and submission below use public GPU
// objects with independently selected legacy and owning graphics profiles.
EM_ASYNC_JS(int, readGuiPixels, (uintptr_t texturePtr), {
    // clang-format off
    const device=Module.preinitializedWebGPUDevice, texture=WebGPU.getJsObject(texturePtr);
    const output=device.createBuffer({size:256,usage:GPUBufferUsage.COPY_DST|GPUBufferUsage.MAP_READ});
    try {
        const encoder=device.createCommandEncoder();
        encoder.copyTextureToBuffer({texture},{buffer:output,bytesPerRow:256,rowsPerImage:1},[3,1,1]);
        device.queue.submit([encoder.finish()]);
        await output.mapAsync(GPUMapMode.READ);
        const actual=Array.from(new Uint8Array(output.getMappedRange()).slice(0,12));
        const expected=[255,128,64,255,64,16,4,128,128,64,32,128];
        out('GUI public command solid/texture/SDF pixels: '+JSON.stringify(actual));
        return actual.every((v,i)=>Math.abs(v-expected[i])<=1)?1:0;
    } finally {output.unmap();output.destroy();}
    // clang-format on
});

int main()
{
    const bool owned = EM_ASM_INT({
        // clang-format off
        return new URLSearchParams(location.search).has('owned') ? 1 : 0;
        // clang-format on
    });
    const auto deviceDesc = test::WebGpuOriginalDeviceFixture::describe(
        "GuiPublicCommandBrowser", 16 * 1024 * 1024, 4096, 1024 * 1024);
    auto device = rhi_webgpu::createWebGpuRhiDevice(deviceDesc).takeValue();
    rhi::ShaderPackageDesc package;
    renderer::ShaderPackagePreparationDesc preparation;
    preparation.publication = "/gui-webgpu-shaders/gui_overlay.artifact-set.yaml";
    const shader::GeneratedShaderArtifactSetBudget shaderBudget{
        4 * 1024 * 1024, 16 * 1024 * 1024, 16 * 1024 * 1024, 64, 8};
    core::pmr::String artifactDiagnostic;
    preparation.prepared = shader::GeneratedShaderArtifactSet::load(preparation.publication,
        shaderBudget,
        core::makeShared<core::CpuMemoryQuota>(shaderBudget.maxCpuMetadataBytes),
        artifactDiagnostic);
    assert(preparation.prepared);
    const auto prepared = renderer::detail::prepareGraphicsShaderPackage(package,
        "GuiPublicCommandBrowser",
        "/gui-webgpu-shaders/gui_overlay.slang",
        64,
        preparation);
    if (!prepared.success)
        std::fprintf(stderr, "%s\n", prepared.diagnostics.c_str());
    assert(prepared.success);
    package.reflection.descriptorBindings.push_back(
        {1, 0, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment});
    package.reflection.descriptorBindings.push_back(
        {1, 1, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment});
    auto layout =
        device->createPipelineLayout(renderer::detail::guiPipelineLayoutDesc()).takeValue();
    auto pipelineDesc = renderer::detail::makeRenderPipelineDesc(
        "GuiPublicCommandBrowser", *layout, package, rhi::TextureFormat::Rgba8Unorm, {3, 1});
    renderer::detail::enableGuiAlphaBlend(pipelineDesc);
    auto pipeline = device->createRenderPipeline(pipelineDesc).takeValue();
    std::array<std::uint8_t, 256> pixels{};
    pixels[0] = 128;
    pixels[1] = 64;
    pixels[2] = 32;
    pixels[3] = 128;
    auto atlas = rhi::ColdTextureInitializationFactory::create(*device,
        {"GuiBrowserAtlas",
            {1, 1, 1},
            rhi::TextureFormat::Rgba8Unorm,
            rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
            rhi::MemoryUsage::GpuOnly,
            rhi::ResourceState::Undefined},
        {1, 256, pixels.size(), pixels})
                     .takeValue();
    auto view = device
                    ->createTextureView(*atlas,
                        {"GuiBrowserView",
                            rhi::TextureFormat::Rgba8Unorm,
                            rhi::TextureUsage::Sampled,
                            rhi::TextureViewDimension::Texture2D})
                    .takeValue();
    auto sampler = device
                       ->createSampler({"GuiBrowserSampler",
                           rhi::SamplerFilter::Linear,
                           rhi::SamplerFilter::Linear,
                           rhi::SamplerAddressMode::ClampToEdge,
                           rhi::SamplerAddressMode::ClampToEdge,
                           rhi::SamplerAddressMode::ClampToEdge})
                       .takeValue();
    auto arena = device->createDescriptorArena({"GuiBrowserDescriptors", 1u, 2u}).takeValue();
    auto descriptors = arena
                           ->allocateDescriptorSet(
                               {"GuiBrowserAtlasSet", renderer::detail::guiAtlasDescriptorLayout()})
                           .takeValue();
    assert(descriptors
            ->write({0,
                rhi::DescriptorType::SampledTexture,
                view->id(),
                rhi::DescriptorResourceKind::TextureView})
            .success);
    assert(descriptors
            ->write({1,
                rhi::DescriptorType::Sampler,
                sampler->id(),
                rhi::DescriptorResourceKind::Sampler})
            .success);
    const auto createTarget = [&] {
        return device
            ->createTexture({"GuiBrowserTarget",
                {3, 1, 1},
                rhi::TextureFormat::Rgba8Unorm,
                rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::CopySrc,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined})
            .takeValue();
    };
    auto target = createTarget();
    const auto* original = target.get();
    rhi::CommandEncoderDesc recording{"GuiBrowser.PrototypeCommandBatch/3"};
    // Transition + begin/end + pipeline/descriptor/viewport/scissor + 3 push/draw pairs.
    recording.prototypeBatch =
        rhi::PrototypeCommandBatchBudget{3u, true, 13u, 1024u * 1024u, 64u * 1024u, 5000000000u};
    if (owned) {
        recording.label = "GuiBrowser.OwnedGraphicsCommandBatch/1";
        recording.prototypeBatch.reset();
        recording.ownedBatch =
            rhi::OwnedGraphicsCommandBatchBudget{1u, 13u, 1024u * 1024u, 32u, 64u * 1024u};
    }
    auto alternatePixels = pixels;
    alternatePixels.fill(0u);
    auto alternateAtlas = rhi::ColdTextureInitializationFactory::create(*device,
        {"GuiBrowserAlternateAtlas",
            {1, 1, 1},
            rhi::TextureFormat::Rgba8Unorm,
            rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
            rhi::MemoryUsage::GpuOnly,
            rhi::ResourceState::Undefined},
        {1, 256, alternatePixels.size(), alternatePixels})
                              .takeValue();
    auto alternateView = device
                             ->createTextureView(*alternateAtlas,
                                 {"GuiBrowserAlternateView",
                                     rhi::TextureFormat::Rgba8Unorm,
                                     rhi::TextureUsage::Sampled,
                                     rhi::TextureViewDimension::Texture2D})
                             .takeValue();
    {
        auto foreign = rhi_webgpu::createWebGpuRhiDevice(deviceDesc).takeValue();
        auto encoder = foreign->createCommandEncoder(recording).takeValue();
        const auto rejected = encoder->transition(
            *target, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
        assert(rejected.status().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-ORIGINAL-RESOURCE");
        assert(!encoder->finish());
        encoder.reset(); // Abandonment rolls the unpublished state journal back.
        assert(target->state() == rhi::ResourceState::Undefined);
    }
    const auto record = [&] {
        auto encoder = device->createCommandEncoder(recording).takeValue();
        if (target->state() != rhi::ResourceState::ColorAttachment)
            encoder->transition(*target, target->state(), rhi::ResourceState::ColorAttachment)
                .status()
                .requireSuccess();
        rhi::RenderPassDesc passDesc;
        passDesc.label = "GuiBrowser";
        passDesc.colorAttachments.push_back({"GuiBrowserColor",
            target->id(),
            rhi::TextureFormat::Rgba8Unorm,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store});
        passDesc.colorAttachments.back().clearColor = {0, 0, 0, 0};
        auto pass = encoder->beginRenderPass(passDesc).takeValue();
        pass->setPipeline(*pipeline).status().requireSuccess();
        pass->bindDescriptorSet(1u, *descriptors).status().requireSuccess();
        pass->setViewport({0, 0, 3, 1, 0, 1}).status().requireSuccess();
        pass->setScissor({0, 0, 3, 1}).status().requireSuccess();
        for (unsigned i = 0u; i < 3u; ++i) {
            std::array<float, 16> constants{3,
                1,
                float(i),
                0,
                1,
                1,
                0,
                0,
                1,
                1,
                i ? 1.f : 0.f,
                i == 2 ? 1.f : 0.f,
                1,
                .5f,
                .25f,
                1};
            pass->pushConstants(rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
                    0u,
                    sizeof(constants),
                    constants.data())
                .status()
                .requireSuccess();
            constants.fill(-1234.f); // Caller bytes can change immediately after capture.
            pass->draw(6u, 1u, 0u, 0u).status().requireSuccess();
        }
        pass->end().status().requireSuccess();
        return encoder->finish().takeValue();
    };
    for (unsigned frame = 0u; frame < 16u; ++frame) {
        auto commands = record();
        // Change the same frontend descriptor wrapper after capture. The frozen
        // stream must still sample its original immutable native group version.
        if (frame == 0u)
            assert(descriptors
                    ->write({0,
                        rhi::DescriptorType::SampledTexture,
                        alternateView->id(),
                        rhi::DescriptorResourceKind::TextureView})
                    .success);
        const auto submitted = device->queue().submit(*commands);
        submitted.status().requireSuccess();
        assert(submitted.accepted() && submitted.completion()
            && submitted.completion()->kind() == rhi::GpuCompletionKind::Native);
        if (owned)
            assert(submitted.completion()->poll().state == rhi::GpuCompletionState::Pending);
        submitted.completion()->wait().requireSuccess();
        if (frame == 0u) {
            auto payload = rhi_webgpu::webGpuNativePayloadFor(*target);
            assert(readGuiPixels(reinterpret_cast<std::uintptr_t>(payload->texture)));
            assert(descriptors
                    ->write({0,
                        rhi::DescriptorType::SampledTexture,
                        view->id(),
                        rhi::DescriptorResourceKind::TextureView})
                    .success);
        }
        assert(target.get() == original && target->state() == rhi::ResourceState::ColorAttachment);
    }
    auto payload = rhi_webgpu::webGpuNativePayloadFor(*target);
    assert(readGuiPixels(reinterpret_cast<std::uintptr_t>(payload->texture)));
    payload.reset();
    EM_ASM({
        // clang-format off
        const queue=Module.preinitializedWebGPUDevice.queue;
        Module.guiOriginalWrite=queue.writeBuffer;
        queue.writeBuffer=function(buffer,...args){buffer.destroy();return Module.guiOriginalWrite.call(this,buffer,...args);};
        // clang-format on
    });
    {
        auto commands = record();
        const auto submitted = device->queue().submit(*commands);
        assert(submitted.accepted() && submitted.completion());
        if (owned) {
            assert(submitted.ok()
                && submitted.completion()->poll().state == rhi::GpuCompletionState::Pending);
            assert(submitted.completion()->wait().diagnosticIdView()
                == "RHI-PROTOTYPE-BATCH-NATIVE-VALIDATION");
        } else {
            assert(!submitted.ok());
            assert(
                submitted.status().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-NATIVE-VALIDATION");
        }
        assert(submitted.completion()->poll().state == rhi::GpuCompletionState::Failed);
    }
    EM_ASM({
        // clang-format off
 Module.preinitializedWebGPUDevice.queue.writeBuffer = Module.guiOriginalWrite;
        // clang-format on
    });
    target = createTarget();
    // Throw after a real native submit. Dropping the public command cannot
    // retire its native owner until physical loss proves the uncertain work ended.
    auto commands = record();
    std::weak_ptr<rhi_webgpu::WebGpuNativeCommandPayload> retained =
        rhi_webgpu::webGpuNativePayloadFor(*commands);
    std::weak_ptr<rhi_webgpu::WebGpuNativeTexturePayload> retainedTarget =
        rhi_webgpu::webGpuNativePayloadFor(*target);
    std::weak_ptr<rhi_webgpu::WebGpuNativeTexturePayload> retainedAtlas =
        rhi_webgpu::webGpuNativePayloadFor(*atlas);
    std::weak_ptr<rhi_webgpu::WebGpuNativeRenderPipelinePayload> retainedPipeline =
        rhi_webgpu::webGpuNativePayloadFor(*pipeline);
    std::weak_ptr<rhi_webgpu::WebGpuNativeDescriptorGroupPayload> retainedDescriptors =
        rhi_webgpu::webGpuNativePayloadFor(*descriptors);
    EM_ASM({
        // clang-format off
        const device=Module.preinitializedWebGPUDevice;
        const submit=device.queue.submit;
        device.queue.submit=function(commands){
            submit.call(this,commands);
            setTimeout(()=>device.destroy(),100);
            throw Error('GUI public command fixture: unknown effects after actual submission');
        };
        // clang-format on
    });
    const auto submitted = device->queue().submit(*commands);
    assert(submitted.accepted() && !submitted.ok() && submitted.completion());
    assert(submitted.status().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-QUEUE-INVOKE-UNCERTAIN");
    commands.reset();
    target.reset();
    descriptors.reset();
    arena.reset();
    view.reset();
    sampler.reset();
    atlas.reset();
    pipeline.reset();
    layout.reset();
    assert(!retained.expired() && !retainedTarget.expired() && !retainedAtlas.expired()
        && !retainedPipeline.expired() && !retainedDescriptors.expired());
    for (unsigned attempt = 0u; !rhi_webgpu::webGpuNativeDeviceLost() && attempt < 120u; ++attempt)
        emscripten_sleep(16);
    assert(rhi_webgpu::webGpuNativeDeviceLost() && retained.expired() && retainedTarget.expired()
        && retainedAtlas.expired() && retainedPipeline.expired() && retainedDescriptors.expired());
    assert(submitted.completion()->poll().state == rhi::GpuCompletionState::Failed);
    const auto lost = device->createCommandEncoder(recording);
    assert(!lost && lost.status().diagnosticIdView() == "RHI-DEVICE-LOST");
    std::puts(owned
            ? "GUI public command Owned/1: pending, immutable descriptors, owned push bytes, pixels, validation and physical-loss custody passed"
            : "GUI public command Prototype/3: foreign refusal, 16 frames, solid/texture/SDF pixels, validation and physical-loss custody passed");
}
