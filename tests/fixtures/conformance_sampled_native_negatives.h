#pragma once
#include "resource_identity_contract.h"
#include "rhi/frontend/model/command_indirect_commands.h"
#include "rhi/frontend/pipeline/pipeline_state_copy.h"
#include "tests/fixtures/conformance_clear_fixture.h"
#include "tests/fixtures/conformance_graph_recorder.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <utility>

#if defined(__EMSCRIPTEN__)
#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_device.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/frontend/model/command_indirect_commands.h"
#endif

namespace arp::tests {
// Real production gates only. Authored colors, exact draw counts and cloned
// same-device objects are workload expectations, never backend authority.
class ConformanceSampledNativeNegatives final {
public:
    static rhi::CommandEncoderDesc profile(const rhi::GpuDevice& device)
    {
        rhi::CommandEncoderDesc desc{"ConformanceSampled.Production"};
        desc.maxVertexBufferSlots = 4u; // Explicit authored slot 3.
        if (device.backend() == rhi::Backend::WebGPU)
            desc.prototypeBatch = rhi::PrototypeCommandBatchBudget{
                3u, true, 128u, 4u * 1024u * 1024u, 4u * 1024u * 1024u, 5000000000u};
        else {
            // Three input buffers, optional indirect buffer, two source textures/views,
            // sampler, color target, pipeline and descriptor encoding.
            desc.maxResourceOwners = 3u + 1u + 2u * 2u + 1u + 1u + 1u + 1u;
            desc.maxIndexContentObservations = 1u;
            desc.maxIndexContentMetadataBytes =
                rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(1u);
        }
        return desc;
    }

    static void verify(rhi::GpuDevice& device,
        rhi::Swapchain& surface,
        const rhi::ConformanceSampledWorkload& workload,
        const rhi::RenderPipelineDesc& state,
        void (*advance)() = nullptr,
        void (*beforeTimeout)() = nullptr,
        void (*acceptedTimeout)() = nullptr,
        bool timeoutOnly = false)
    {
        using namespace rhi;
        const auto& input = workload.frames()[0];
        // A shader declaration cannot be omitted at a public pipeline factory.
        if (!timeoutOnly) {
            auto incomplete = RenderPipelineStateCopy::copy(state);
            incomplete.shaderPackage = nullptr;
            assert(!device.createRenderPipeline(incomplete));
            // The factory owns its diagnostic, including quota exhaustion.
            SamplerDesc samplerDesc{"Sampled.QuotaFailure"};
            auto retained = Status::success();
            {
                auto quota = core::makeShared<core::CpuMemoryQuota>(1u);
                core::CpuMemoryQuotaScope scope(quota);
                auto rejected = device.createSampler(samplerDesc);
                assert(!rejected);
                retained = rejected.status();
            }
            assert(retained.diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-ALLOCATION");
            std::puts("sampledProductionFactoryNegatives: missingShader ownedAllocationDiagnostic");
        }
        // One accepted command also exercises legal fresh same-device resources
        // and redundant pipeline binds/draws. Neither needs an issuer identity.
        for (const int fault : {0, 1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 5}) {
            if (timeoutOnly && fault != 5)
                continue;
            if (fault == 5 && !beforeTimeout)
                continue; // Native Vulkan has no Prototype deadline profile.
            if (fault == 4 && device.backend() != Backend::WebGPU)
                continue;
            auto definition = RenderPipelineStateCopy::copy(state);
            if (fault == 8) {
                const auto incompatible =
                    effectiveColorTargetAt(definition, 0u).format == TextureFormat::Bgra8Unorm
                    ? TextureFormat::Rgba8Unorm
                    : TextureFormat::Bgra8Unorm;
                definition.colorFormat = incompatible;
                if (!definition.colorTargets.empty())
                    definition.colorTargets[0].format = incompatible;
            }
            auto pipelineCreation = device.createRenderPipeline(definition);
            pipelineCreation.status().requireSuccess();
            auto pipeline = std::move(pipelineCreation).takeValue();
            const std::array<std::uint16_t, 4> indexUpload{
                workload.indices()[0], workload.indices()[1], workload.indices()[2], 0u};
            auto vertices = device
                                .createBuffer({"Sampled.Vertices",
                                    sizeof(workload.vertices()),
                                    ResourceUsage::VertexBuffer | ResourceUsage::CopyDst,
                                    MemoryUsage::CpuToGpu,
                                    ResourceState::ShaderRead})
                                .takeValue();
            auto indices = device
                               .createBuffer({"Sampled.Indices",
                                   sizeof(indexUpload),
                                   ResourceUsage::IndexBuffer | ResourceUsage::CopyDst,
                                   MemoryUsage::CpuToGpu,
                                   ResourceState::ShaderRead})
                               .takeValue();
            auto uniform = device
                               .createBuffer({"Sampled.Uniforms",
                                   sizeof(input.uniforms),
                                   ResourceUsage::UniformBuffer | ResourceUsage::CopyDst,
                                   MemoryUsage::CpuToGpu,
                                   ResourceState::ShaderRead})
                               .takeValue();
            device.writeBuffer(*vertices, workload.vertices().data(), sizeof(workload.vertices()))
                .requireSuccess();
            device
                .writeIndexBuffer(*indices,
                    indexUpload.data(),
                    sizeof(indexUpload),
                    IndexFormat::Uint16,
                    indexUpload.size())
                .requireSuccess();
            device.writeBuffer(*uniform, input.uniforms.data(), sizeof(input.uniforms))
                .requireSuccess();
            core::UniquePtr<GpuBuffer> indirectArgs;
            if (fault == 0 && device.backend() == Backend::Vulkan) {
                const std::array<DrawIndexedIndirectCommand, 2u> records{
                    DrawIndexedIndirectCommand{3u, 1u, 0u, 0, 0u},
                    DrawIndexedIndirectCommand{3u, 1u, 0u, 0, 0u}};
                indirectArgs = device
                                   .createBuffer({"Sampled.IndirectAdmission",
                                       sizeof(records),
                                       ResourceUsage::IndirectBuffer,
                                       MemoryUsage::CpuToGpu,
                                       ResourceState::ShaderRead})
                                   .takeValue();
                device.writeBuffer(*indirectArgs, records.data(), sizeof(records)).requireSuccess();
            }
            auto sampler = device
                               .createSampler({"Sampled.NearestClamp",
                                   SamplerFilter::Nearest,
                                   SamplerFilter::Nearest,
                                   SamplerAddressMode::ClampToEdge,
                                   SamplerAddressMode::ClampToEdge,
                                   SamplerAddressMode::ClampToEdge,
                                   CompareOp::Never,
                                   SamplerMipFilter::None,
                                   0})
                               .takeValue();
            std::array<core::UniquePtr<GpuTexture>, 2> sources;
            std::array<core::UniquePtr<GpuTextureView>, 2> views;
            for (std::size_t i = 0; i < sources.size(); ++i) {
                sources[i] = device
                                 .createTexture({"Sampled.Source",
                                     {input.extent.width, input.extent.height, 1u},
                                     TextureFormat::Rgba8Unorm,
                                     TextureUsage::RenderAttachment | TextureUsage::Sampled,
                                     MemoryUsage::GpuOnly,
                                     ResourceState::Undefined})
                                 .takeValue();
                TextureViewDesc view;
                view.format = TextureFormat::Rgba8Unorm;
                view.usage = TextureUsage::Sampled;
                views[i] = device.createTextureView(*sources[i], view).takeValue();
            }
            auto arena = device.createDescriptorArena({"Sampled.Descriptors", 1u, 5u}).takeValue();
            DescriptorSetDesc set;
            set.layout = state.layout->desc().descriptorLayouts[0];
            auto descriptors = arena->allocateDescriptorSet(set).takeValue();
            assert(descriptors
                    ->write({0,
                        DescriptorType::UniformBuffer,
                        uniform->id(),
                        DescriptorResourceKind::Buffer})
                    .success);
            for (std::uint32_t i = 0; i < sources.size(); ++i) {
                assert(descriptors
                        ->write({1u + i * 2u,
                            DescriptorType::SampledTexture,
                            views[i]->id(),
                            DescriptorResourceKind::TextureView})
                        .success);
                assert(descriptors
                        ->write({2u + i * 2u,
                            DescriptorType::Sampler,
                            sampler->id(),
                            DescriptorResourceKind::Sampler})
                        .success);
            }
            // Finish cold asynchronous factories before acquiring a canvas lease.
            if (advance)
                advance();
            const auto acquired = surface.acquireNextFrame();
            assert(acquired.success);
            auto target = surface.acquiredImage(acquired);
            assert(target.success && target.texture);
            auto desc = profile(device);
            if (fault == 4)
                desc.prototypeBatch->contractVersion = 0u;
            if (fault == 5) {
                desc.prototypeBatch->timeoutNanoseconds = 1u;
                beforeTimeout();
            }
            const auto before = device.queue().submitCount();
            auto encoderCreation = device.createCommandEncoder(desc);
            if (fault == 4) {
                assert(!encoderCreation
                    && encoderCreation.status().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-VERSION"
                    && device.queue().submitCount() == before);
                ConformanceClearFixture::completeAcquiredFrame(device,
                    surface,
                    acquired,
                    *target.texture,
                    {input.extent, input.sourceA},
                    profile(device));
                continue;
            }
            encoderCreation.status().requireSuccess();
            auto encoder = std::move(encoderCreation).takeValue();
#if defined(__EMSCRIPTEN__)
            const auto encodingBefore = rhi_webgpu::inspectWebGpuRhiNativeCommandStats(device);
#endif
            bool rejected = false;
            try {
                for (std::size_t i = 0; i < sources.size(); ++i) {
                    encoder
                        ->transition(
                            *sources[i], ResourceState::Undefined, ResourceState::ColorAttachment)
                        .status()
                        .requireSuccess();
                    auto pass =
                        encoder
                            ->beginRenderPass(ConformanceClearFixture::passDescription(
                                *sources[i], {input.extent, i ? input.sourceB : input.sourceA}))
                            .takeValue();
                    pass->end().status().requireSuccess();
                    encoder
                        ->transition(
                            *sources[i], ResourceState::ColorAttachment, ResourceState::ShaderRead)
                        .status()
                        .requireSuccess();
                }
                encoder
                    ->transition(
                        *target.texture, target.texture->state(), ResourceState::ColorAttachment)
                    .status()
                    .requireSuccess();
                auto passDesc = ConformanceClearFixture::passDescription(
                    *target.texture, {input.extent, {0u, 0u, 0u, 255u}});
                if (fault == 2)
                    passDesc.colorAttachments[0].target = {UINT64_MAX};
                auto pass = encoder->beginRenderPass(passDesc).takeValue();
                if (fault == 8) {
                    const auto incompatible = pass->setPipeline(*pipeline);
                    assert(!incompatible);
                    assert(incompatible.status().diagnosticIdView()
                        == (device.backend() == Backend::Vulkan
                                ? "RHI-VULKAN-PIPELINE-RENDER-PASS-COLOR-FORMAT-MISMATCH"
                                : "RHI-WEBGPU-PIPELINE-RENDER-PASS-ATTACHMENT-MISMATCH"));
                    rejected = true;
                    // No submission and no attempt to draw with the rejected state.
                    pass.reset();
                    encoder.reset();
                    assert(device.queue().submitCount() == before);
                    ConformanceClearFixture::completeAcquiredFrame(device,
                        surface,
                        acquired,
                        *target.texture,
                        {input.extent, input.sourceA},
                        profile(device));
                    continue;
                }
                pass->setPipeline(*pipeline).status().requireSuccess();
                if (fault == 0) {
                    // Genuine native recording fixture: a same-ID wrapper must
                    // not borrow this pass's native resource authority.
                    const BufferIdentityImpostor vertexImpostor(*vertices);
                    const BufferIdentityImpostor indexImpostor(*indices);
                    pass->bindDescriptorSet(0u, *descriptors).status().requireSuccess();
                    const auto commands = encoder->recordedCommandCount();
                    const auto vertex = pass->bindVertexBuffer(3u, vertexImpostor);
                    const auto index = pass->bindIndexBuffer(indexImpostor, IndexFormat::Uint16);
                    const auto indirect = pass->drawIndexedIndirect(
                        indexImpostor, 0u, 1u, sizeof(DrawIndexedIndirectCommand));
                    assert(!vertex
                        && vertex.status().diagnosticIdView()
                            == (device.backend() == Backend::Vulkan
                                    ? "RHI-VULKAN-VERTEX-BUFFER-IDENTITY"
                                    : "RHI-WEBGPU-VERTEX-BUFFER-IDENTITY"));
                    assert(!index
                        && index.status().diagnosticIdView()
                            == (device.backend() == Backend::Vulkan
                                    ? "RHI-VULKAN-INDEX-BUFFER-IDENTITY"
                                    : "RHI-WEBGPU-INDEX-BUFFER-IDENTITY"));
                    assert(!indirect
                        && indirect.status().diagnosticIdView()
                            == (device.backend() == Backend::Vulkan
                                    ? "RHI-VULKAN-INDIRECT-BUFFER-IDENTITY"
                                    : "RHI-WEBGPU-INDIRECT-BUFFER-IDENTITY"));
                    assert(encoder->recordedCommandCount() == commands);
                }
                pass->setViewport(
                        {0, 0, float(input.extent.width), float(input.extent.height), 0, 1})
                    .status()
                    .requireSuccess();
                pass->setScissor({0, 0, input.extent.width, input.extent.height})
                    .status()
                    .requireSuccess();
                if (fault == 3) {
                    assert(!encoder->beginRenderPass(passDesc));
                    rejected = true;
                } else {
                    if (fault != 11)
                        pass->bindVertexBuffer(3u,
                                *vertices,
                                fault == 12 ? vertices->desc().sizeBytes - sizeof(float) : 0u)
                            .status()
                            .requireSuccess();
                    if (fault != 6)
                        pass->bindIndexBuffer(*indices, IndexFormat::Uint16)
                            .status()
                            .requireSuccess();
                    pass->bindDescriptorSet(0u, *descriptors).status().requireSuccess();
                    const auto& push = input.draws[0].push;
                    const auto pushed = pass->pushConstants(
                        ShaderStage::Vertex | ShaderStage::Fragment, 0u, sizeof(push), push.data());
                    pushed.status().requireSuccess();
                    if (indirectArgs) {
                        // The production Vulkan bootstrap leaves native multi-draw
                        // disabled. Real resources/recording must reject it before
                        // execution; maxDrawIndirectCount may itself be only one.
                        const auto recorded = encoder->recordedCommandCount();
                        const auto multiple = pass->drawIndexedIndirect(
                            *indirectArgs, 0u, 2u, sizeof(DrawIndexedIndirectCommand));
                        assert(!multiple);
                        const auto id = multiple.status().diagnosticIdView();
                        assert(id == "RHI-VULKAN-INDIRECT-MULTIDRAW-NOT-ENABLED"
                            || id == "RHI-VULKAN-INDIRECT-DRAW-COUNT-RANGE");
                        const auto counted = pass->drawIndexedIndirectCount(*indirectArgs,
                            0u,
                            *indirectArgs,
                            0u,
                            2u,
                            sizeof(DrawIndexedIndirectCommand));
                        assert(!counted);
                        if (device.capabilities().features.multiDrawIndirectCount)
                            assert(counted.status().diagnosticIdView() == id);
                        else
                            assert(counted.status().diagnosticIdView()
                                == "RHI-VULKAN-INDIRECT-COUNT-LOWERING-UNAVAILABLE");
                        assert(encoder->recordedCommandCount() == recorded);
                        // Rejection leaves push/bindings usable by the ordinary
                        // draw path below; this is no indirect execution claim.
                    }
                    if (fault >= 9 && fault <= 12) {
                        const auto invalid = fault == 11 || fault == 12
                            ? pass->drawIndexed(3u, 1u, 0u, 0, 0u)
                            : pass->draw(fault == 9 ? 4u : 3u, 1u, fault == 10 ? 1u : 0u, 0u);
                        assert(!invalid);
                        assert(invalid.recordedCommandCount() == pushed.recordedCommandCount());
                        assert(invalid.status().diagnosticIdView()
                            == (fault == 11       ? "RHI-VERTEX-INPUT-BINDING-MISSING"
                                    : fault == 12 ? "RHI-VERTEX-INPUT-BUFFER-RANGE"
                                                  : "RHI-VERTEX-INPUT-FETCH-RANGE"));
                        pass.reset();
                        encoder.reset();
                        assert(device.queue().submitCount() == before);
                        ConformanceClearFixture::completeAcquiredFrame(device,
                            surface,
                            acquired,
                            *target.texture,
                            {input.extent, input.sourceA},
                            profile(device));
                        continue;
                    } else if (fault == 6 || fault == 7) {
                        const auto invalid = pass->drawIndexed(fault == 7 ? 5u : 3u, 1u, 0u, 0, 0u);
                        assert(!invalid);
                        rejected = true;
                    } else if (fault == 1) {
                        assert(!pass->drawIndexed(0u, 1u, 0u, 0, 0u));
                        rejected = true;
                    } else {
                        pass->bindVertexBuffer(3u, *vertices).status().requireSuccess();
                        pass->draw(3u, 1u, 0u, 0u).status().requireSuccess();
                        pass->drawIndexed(3u, 1u, 0u, 0, 0u).status().requireSuccess();
                        pass->drawIndexed(3u, 1u, 0u, 0, 0u).status().requireSuccess();
                    }
                }
                pass->end().status().requireSuccess();
                encoder
                    ->transition(
                        *target.texture, ResourceState::ColorAttachment, ResourceState::Present)
                    .status()
                    .requireSuccess();
            } catch (const core::DiagnosticError& error) {
                assert(fault == 1 || fault == 2 || fault == 3 || fault == 4 || fault == 6
                    || fault == 7);
                rejected = true;
                std::fprintf(stderr, "[sampled-production-%d] %s\n", fault, error.what());
            }
            auto command = encoder->finish();
            if ((fault >= 1 && fault <= 4) || fault == 6 || fault == 7) {
                assert(rejected || !command);
                assert(device.queue().submitCount() == before);
                command = Result<core::UniquePtr<CommandBuffer>>::failure("TEST-DISCARDED");
                encoder.reset();
                ConformanceClearFixture::completeAcquiredFrame(device,
                    surface,
                    acquired,
                    *target.texture,
                    {input.extent, input.sourceA},
                    profile(device));
                continue;
            }
            assert(command && !rejected);
#if defined(__EMSCRIPTEN__)
            std::weak_ptr<rhi_webgpu::WebGpuNativeCommandPayload> native =
                rhi_webgpu::webGpuNativePayloadFor(*command.value());
            std::weak_ptr<rhi_webgpu::WebGpuNativeBufferPayload> nativeInput =
                rhi_webgpu::webGpuNativePayloadFor(*vertices);
#endif
            auto submitted = device.queue().submit(*command.value());
            assert(submitted.accepted() && submitted.completion()
                && device.queue().submitCount() == before + 1u);
            if (fault == 5) {
                assert(!submitted.ok() && submitted.diagnostics == "RHI-PROTOTYPE-BATCH-DEADLINE");
                std::move(command).takeValue().reset();
                encoder.reset();
                descriptors.reset();
                arena.reset();
                views = {};
                sources = {};
                vertices.reset();
                indices.reset();
                uniform.reset();
                sampler.reset();
                pipeline.reset();
                target.texture.reset();
#if defined(__EMSCRIPTEN__)
                assert(!native.expired() && !nativeInput.expired());
#endif
                assert(acceptedTimeout && advance);
                acceptedTimeout();
#if defined(__EMSCRIPTEN__)
                for (unsigned i = 0; (!native.expired() || !nativeInput.expired()) && i < 120u; ++i)
                    advance();
                assert(native.expired() && nativeInput.expired());
#endif
                assert(submitted.completion()->poll().state == GpuCompletionState::Failed);
                assert(!submitted.completion()->wait().ok());
                assert(surface.discardFrame(acquired).success);
                std::puts(
                    "sampledAcceptedDeadline: accepted1 callbackDrain completionFailed retainedNativeCommand");
            } else {
                submitted.status().requireSuccess();
#if defined(__EMSCRIPTEN__)
                if (fault == 0 && device.backend() == Backend::WebGPU) {
                    const auto encodingAfter =
                        rhi_webgpu::inspectWebGpuRhiNativeCommandStats(device);
                    assert(encodingAfter.nativeCompactBindGroupCreateCount
                        == encodingBefore.nativeCompactBindGroupCreateCount + 1u);
                    assert(encodingAfter.nativeCompactBindGroupReuseCount
                        >= encodingBefore.nativeCompactBindGroupReuseCount + 1u);
                }
#endif

                submitted.completion()->wait().requireSuccess();
                assert(surface.present(acquired, {submitted.completion()}).success);
            }
        }
        std::puts(
            "sampledProductionNegatives: emptyIndexedDraw forgedAttachment nestedPass profileVersion missingIndex indexOverrun attachmentFormat vertexOverrun firstVertex missingVertex vertexFootprint legalFreshResources repeatedPipelineAndDraw");
    }
};
} // namespace arp::tests
