#pragma once

#include "rhi/frontend/pipeline/pipeline_state_copy.h"
#include "tests/fixtures/conformance_clear_fixture.h"
#include "tests/fixtures/conformance_graph_recorder.h"

#include <cassert>
#include <cstdio>

#if defined(__EMSCRIPTEN__)
#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/frontend/model/command_indirect_commands.h"
#endif

namespace arp::tests {
class ConformanceStorageMrtNativeNegatives final {
public:
    static rhi::CommandEncoderDesc profile(const rhi::GpuDevice& device)
    {
        rhi::CommandEncoderDesc desc{"ConformanceStorageMrt.Production"};
        if (device.backend() == rhi::Backend::WebGPU)
            desc.prototypeBatch = rhi::PrototypeCommandBatchBudget{
                3u, true, 64u, 4u * 1024u * 1024u, 4u * 1024u * 1024u, 5000000000u};
        if (!desc.prototypeBatch) {
            // Input buffer, three textures, two views, two pipelines and two encodings.
            desc.maxResourceOwners = 1u + 3u + 2u + 2u + 2u;
        }
        return desc;
    }

    static void verify(rhi::GpuDevice& device,
        rhi::Swapchain& surface,
        const rhi::ConformanceStorageMrtWorkload& workload,
        const rhi::RenderPipelineDesc& graphicsState,
        const rhi::ComputePipelineDesc& computeState,
        void (*advance)() = nullptr,
        void (*beforeDeadline)() = nullptr,
        void (*acceptedTimeout)() = nullptr,
        bool timeoutOnly = false)
    {
        using namespace rhi;
        const auto& frame = workload.frames()[0];
        const ConformanceClearFrame clear{frame.extent, {0u, 0u, 0u, 255u}};
        if (!timeoutOnly) {
            auto missing = ComputePipelineStateCopy::copy(computeState);
            missing.shaderPackage = nullptr;
            assert(!device.createComputePipeline(missing));
            auto missingGraphics = RenderPipelineStateCopy::copy(graphicsState);
            missingGraphics.shaderPackage = nullptr;
            assert(!device.createRenderPipeline(missingGraphics));
            if (device.backend() == Backend::WebGPU) {
                auto denied = profile(device);
                denied.prototypeBatch->optIn = false;
                assert(!device.createCommandEncoder(denied));
                denied = profile(device);
                denied.prototypeBatch->maxRetainedGpuBytes = 0u;
                assert(!device.createCommandEncoder(denied));
            }
        }
        for (const int fault : {0, 1, 2, 3, 5, 6, 7, 8, 9, 4}) {
            if (timeoutOnly && fault != 4)
                continue;
            if (fault == 4 && !beforeDeadline)
                continue;
            auto pipeline = device.createRenderPipeline(graphicsState).takeValue();
            auto compute = device.createComputePipeline(computeState).takeValue();
            auto input = device
                             .createBuffer({"StorageMrt.Input",
                                 sizeof(frame.values),
                                 ResourceUsage::StorageBuffer | ResourceUsage::CopyDst,
                                 MemoryUsage::CpuToGpu,
                                 ResourceState::ShaderRead})
                             .takeValue();
            device.writeBuffer(*input, frame.values.data(), sizeof(frame.values)).requireSuccess();
            auto color1 = device
                              .createTexture({"StorageMrt.Color1",
                                  {frame.extent.width, frame.extent.height, 1u},
                                  TextureFormat::Rgba8Unorm,
                                  TextureUsage::RenderAttachment,
                                  MemoryUsage::GpuOnly,
                                  ResourceState::Undefined})
                              .takeValue();
            auto storage = device
                               .createTexture({"StorageMrt.Storage",
                                   {frame.extent.width, frame.extent.height, 1u},
                                   TextureFormat::Rgba16Float,
                                   TextureUsage::Storage | TextureUsage::Sampled,
                                   MemoryUsage::GpuOnly,
                                   ResourceState::Undefined})
                               .takeValue();
            TextureViewDesc view;
            view.format = TextureFormat::Rgba16Float;
            view.usage = TextureUsage::Storage;
            auto writeView = device.createTextureView(*storage, view).takeValue();
            view.usage = TextureUsage::Sampled;
            auto sampledView = device.createTextureView(*storage, view).takeValue();
            auto arena =
                device.createDescriptorArena({"StorageMrt.Descriptors", 2u, 4u}).takeValue();
            DescriptorSetDesc set;
            set.layout = computeState.layout->desc().descriptorLayouts[0];
            auto computeSet = arena->allocateDescriptorSet(set).takeValue();
            assert(computeSet
                    ->write({0u,
                        DescriptorType::ReadOnlyStorageBuffer,
                        input->id(),
                        DescriptorResourceKind::Buffer})
                    .success);
            const auto storageWrite = computeSet->write({1u,
                DescriptorType::StorageTexture,
                (fault == 5 ? sampledView : writeView)->id(),
                DescriptorResourceKind::TextureView});
            assert(storageWrite.success == (fault != 5));
            if (fault == 5)
                continue;
            set.layout = graphicsState.layout->desc().descriptorLayouts[0];
            auto graphicsSet = arena->allocateDescriptorSet(set).takeValue();
            assert(graphicsSet
                    ->write({0u,
                        DescriptorType::ReadOnlyStorageBuffer,
                        input->id(),
                        DescriptorResourceKind::Buffer})
                    .success);
            const auto sampledWrite = graphicsSet->write({1u,
                DescriptorType::SampledTexture,
                (fault == 6 ? writeView : sampledView)->id(),
                DescriptorResourceKind::TextureView});
            assert(sampledWrite.success == (fault != 6));
            if (fault == 6)
                continue;
            if (fault == 2) {
                assert(!graphicsSet
                        ->write({1u,
                            DescriptorType::SampledTexture,
                            {UINT64_MAX},
                            DescriptorResourceKind::TextureView})
                        .success);
                continue;
            }
            if (advance)
                advance();
            const auto acquired = surface.acquireNextFrame();
            auto target = surface.acquiredImage(acquired);
            assert(target.success && target.texture);
            auto desc = profile(device);
            if (fault == 4) {
                desc.prototypeBatch->timeoutNanoseconds = 1u;
                beforeDeadline();
            }
            auto encoder = device.createCommandEncoder(desc).takeValue();
            const auto before = device.queue().submitCount();
            if (fault == 8) {
                const auto count = encoder->recordedCommandCount();
                assert(!encoder->transition(
                    *storage, ResourceState::ShaderRead, ResourceState::ShaderWrite));
                assert(storage->state() == ResourceState::Undefined
                    && encoder->recordedCommandCount() == count
                    && device.queue().submitCount() == before);
                encoder.reset();
                ConformanceClearFixture::completeAcquiredFrame(
                    device, surface, acquired, *target.texture, clear, profile(device));
                continue;
            }
            encoder->transition(*storage, ResourceState::Undefined, ResourceState::ShaderWrite)
                .status()
                .requireSuccess();
            auto dispatch = encoder->beginComputePass({"StorageMrt.Fill"}).takeValue();
            dispatch->setPipeline(*compute).status().requireSuccess();
            dispatch->bindDescriptorSet(0u, *computeSet).status().requireSuccess();
            if (fault == 7) {
                const std::uint32_t extraPush = 1u;
                const auto count = encoder->recordedCommandCount();
                assert(!dispatch->pushConstants(
                    ShaderStage::Compute, 0u, sizeof(extraPush), &extraPush));
                assert(encoder->recordedCommandCount() == count
                    && device.queue().submitCount() == before);
                dispatch.reset();
                encoder.reset();
                ConformanceClearFixture::completeAcquiredFrame(
                    device, surface, acquired, *target.texture, clear, profile(device));
                continue;
            }
            if (fault == 1) {
                const auto count = encoder->recordedCommandCount();
                assert(!encoder->beginComputePass({"StorageMrt.Nested"}));
                assert(!encoder->transition(
                    *input, ResourceState::ShaderRead, ResourceState::CopyDst));
                assert(!encoder->transition(
                    *storage, ResourceState::ShaderWrite, ResourceState::ShaderRead));
                assert(!encoder->memoryBarrier(*input,
                    {input->id(),
                        PipelineStage::ComputeShader,
                        PipelineStage::ComputeShader,
                        ResourceAccess::ShaderRead,
                        ResourceAccess::ShaderRead}));
                assert(!encoder->memoryBarrier(*storage,
                    {storage->id(),
                        PipelineStage::ComputeShader,
                        PipelineStage::ComputeShader,
                        ResourceAccess::ShaderWrite,
                        ResourceAccess::ShaderRead}));
                assert(!encoder->finish());
                assert(encoder->recordedCommandCount() == count
                    && input->state() == ResourceState::ShaderRead
                    && storage->state() == ResourceState::ShaderWrite);
                dispatch.reset();
                encoder.reset();
                assert(device.queue().submitCount() == before);
                ConformanceClearFixture::completeAcquiredFrame(
                    device, surface, acquired, *target.texture, clear, profile(device));
                continue;
            }
            dispatch->dispatch(frame.extent.width, frame.extent.height, 1u)
                .status()
                .requireSuccess();
            dispatch->end().status().requireSuccess();
            if (fault == 3) {
                assert(!dispatch->end());
                dispatch.reset();
                encoder.reset();
                assert(device.queue().submitCount() == before);
                ConformanceClearFixture::completeAcquiredFrame(
                    device, surface, acquired, *target.texture, clear, profile(device));
                continue;
            }
            if (fault == 9) {
                // Two explicit transitions order repeated writes across passes.
                // Legal extra dispatches are not a certification-count error.
                encoder->transition(*storage, ResourceState::ShaderWrite, ResourceState::ShaderRead)
                    .status()
                    .requireSuccess();
                encoder->transition(*storage, ResourceState::ShaderRead, ResourceState::ShaderWrite)
                    .status()
                    .requireSuccess();
                auto repeat = encoder->beginComputePass({"StorageMrt.RepeatFill"}).takeValue();
                repeat->setPipeline(*compute).status().requireSuccess();
                repeat->bindDescriptorSet(0u, *computeSet).status().requireSuccess();
                repeat->dispatch(frame.extent.width, frame.extent.height, 1u)
                    .status()
                    .requireSuccess();
                repeat->end().status().requireSuccess();
            }
            encoder->transition(*storage, ResourceState::ShaderWrite, ResourceState::ShaderRead)
                .status()
                .requireSuccess();
            encoder
                ->transition(
                    *target.texture, target.texture->state(), ResourceState::ColorAttachment)
                .status()
                .requireSuccess();
            encoder->transition(*color1, ResourceState::Undefined, ResourceState::ColorAttachment)
                .status()
                .requireSuccess();
            auto passDesc = ConformanceClearFixture::passDescription(*target.texture, clear);
            auto second = passDesc.colorAttachments[0];
            second.target = color1->id();
            second.format = TextureFormat::Rgba8Unorm;
            passDesc.colorAttachments.push_back(second);
            auto render = encoder->beginRenderPass(passDesc).takeValue();
            render->setPipeline(*pipeline).status().requireSuccess();
            render->setViewport({0, 0, float(frame.extent.width), float(frame.extent.height), 0, 1})
                .status()
                .requireSuccess();
            render->setScissor({0, 0, frame.extent.width, frame.extent.height})
                .status()
                .requireSuccess();
            render->bindDescriptorSet(0u, *graphicsSet).status().requireSuccess();
            render->draw(3u, 1u, 0u, 0u).status().requireSuccess();
            render->end().status().requireSuccess();
            encoder
                ->transition(
                    *target.texture, ResourceState::ColorAttachment, ResourceState::Present)
                .status()
                .requireSuccess();
            auto command = encoder->finish().takeValue();
#if defined(__EMSCRIPTEN__)
            std::weak_ptr<rhi_webgpu::WebGpuNativeCommandPayload> native =
                rhi_webgpu::webGpuNativePayloadFor(*command);
            std::weak_ptr<rhi_webgpu::WebGpuNativeBufferPayload> nativeInput =
                rhi_webgpu::webGpuNativePayloadFor(*input);
#endif
            const auto submitted = device.queue().submit(*command);
            assert(submitted.accepted() && submitted.completion()
                && device.queue().submitCount() == before + 1u);
            if (fault == 4) {
                assert(!submitted.ok() && submitted.diagnostics == "RHI-PROTOTYPE-BATCH-DEADLINE");
                command.reset();
                render.reset();
                dispatch.reset();
                encoder.reset();
                graphicsSet.reset();
                computeSet.reset();
                arena.reset();
                writeView.reset();
                sampledView.reset();
                input.reset();
                color1.reset();
                storage.reset();
                pipeline.reset();
                compute.reset();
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
                    "storageAcceptedDeadline: accepted1 callbackDrain completionFailed retainedNativeInputs");
            } else {
                submitted.status().requireSuccess();
                submitted.completion()->wait().requireSuccess();
                assert(surface.present(acquired, {submitted.completion()}).success);
            }
        }
        std::puts(
            "storageProductionGates: shaderPayload descriptorIdentity viewUsage activeFinish repeatedEnd explicitProfile");
        if (!timeoutOnly)
            std::puts("storageAdditionalGates: unexpectedPush wrongBefore orderedRepeatedDispatch");
    }
};
} // namespace arp::tests
