#pragma once

#include "core/math/half_float.h"
#include "renderer/raster_viewport.h"
#include "tests/fixtures/cloud/cloud_compute_probe.h"

#include <cmath>

namespace arp::tests::cloud {

class GraphicsProbe final {
public:
    static inline const char* missingEntry = nullptr;
    static inline bool failQueueInvocation = false;

    static VKAPI_ATTR VkResult VKAPI_CALL queueSubmit(
        VkQueue queue, std::uint32_t count, const VkSubmitInfo* info, VkFence fence)
    {
        if (failQueueInvocation) {
            failQueueInvocation = false;
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        return vkQueueSubmit(queue, count, info, fence);
    }

    static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL resolve(VkDevice device, const char* name)
    {
        if (missingEntry && std::strcmp(name, missingEntry) == 0)
            return nullptr;
        if (std::strcmp(name, "vkQueueSubmit") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(queueSubmit);
        return vkGetDeviceProcAddr(device, name);
    }

    static void verify(ComputeProbe& raw,
        const core::pmr::Vector<renderer::cloud::CloudGpuSample>& expected,
        const std::shared_ptr<rhi_vulkan::VulkanRhiRuntime>& runtime,
        bool dropWrapper,
        bool retireSource = true,
        bool unproven = false)
    {
        GraphicsProbe probe(raw);
        probe.run(expected, runtime, dropWrapper, retireSource, unproven);
    }

private:
    explicit GraphicsProbe(ComputeProbe& raw) : raw_(raw), device_(raw.device_)
    {
        using namespace rhi;
        assert(raw.directRecording_ && raw.sampledDepth_);
        bindings_.name = "Cloud.PublicComposite";
        bindings_.bindings = {{0u, DescriptorType::UniformBuffer, ShaderStage::Fragment},
            {1u, DescriptorType::ReadOnlyStorageBuffer, ShaderStage::Fragment},
            {2u, DescriptorType::SampledTexture, ShaderStage::Fragment},
            {3u, DescriptorType::SampledTexture, ShaderStage::Fragment}};
        for (unsigned i : {2u, 3u}) {
            auto& b = bindings_.bindings[i];
            b.textureViewDimensionConstrained = true;
            b.textureViewDimension = TextureViewDimension::Texture2D;
            b.sampledTextureFilterable = false;
            b.depthTexture = i == 3u;
        }
        PipelineLayoutDesc ld;
        ld.descriptorLayouts.push_back(bindings_);
        ld.descriptorSets.push_back({0u, bindings_.name});
        layout_ = device_.createPipelineLayout(ld).takeValue();
        assert(layout_);
        const auto path = core::pmr::String(ARP_CLOUD_SHADER_DIR) + "/cloud_composite.slang";
        package_ = renderer::detail::makeGraphicsShaderPackage("Cloud.PublicComposite", path, 0u);
        assert(renderer::hydrateShaderPackageReflectionFromArtifact(package_));
        for (const auto& b : bindings_.bindings)
            package_.reflection.descriptorBindings.push_back(makeShaderReflectionBinding(0u, b));
        auto pd = renderer::detail::makeRenderPipelineDesc(
            "Cloud.PublicComposite", *layout_, package_, TextureFormat::Rgba16Float, raw.extent_);
        renderer::useDynamicRasterViewport(pd);
        pd.colorTargets = {{TextureFormat::Rgba16Float}};
        pd.depthStencil.depthTestEnabled = pd.depthStencil.depthWriteEnabled = false;
        pd.cullMode = CullMode::None;
        pipeline_ = device_.createRenderPipeline(pd).takeValue();
        assert(pipeline_);
        arena_ = device_.createDescriptorArena({"Cloud.PublicComposite", 1u, 4u}).takeValue();
        assert(arena_);
        set_ = arena_->allocateDescriptorSet({bindings_.name, bindings_}).takeValue();
        assert(set_);
        scene_ =
            texture("Cloud.PublicScene", TextureUsage::Sampled | TextureUsage::RenderAttachment);
        target_ = texture("Cloud.PublicCompositeTarget",
            TextureUsage::Sampled | TextureUsage::RenderAttachment | TextureUsage::CopySrc);
        TextureViewDesc vd;
        vd.label = "Cloud.PublicSceneView";
        vd.format = TextureFormat::Rgba16Float;
        vd.usage = TextureUsage::Sampled;
        vd.aspect = TextureAspect::Color;
        sceneView_ = device_.createTextureView(*scene_, vd).takeValue();
        assert(sceneView_);
        assert(
            set_->write({0u,
                            DescriptorType::UniformBuffer,
                            raw.constants_->id(),
                            DescriptorResourceKind::Buffer})
                .success);
        assert(
            set_->write({1u,
                            DescriptorType::ReadOnlyStorageBuffer,
                            raw.output_->id(),
                            DescriptorResourceKind::Buffer})
                .success);
        assert(
            set_->write({2u,
                            DescriptorType::SampledTexture,
                            sceneView_->id(),
                            DescriptorResourceKind::TextureView})
                .success);
        assert(
            set_->write({3u,
                            DescriptorType::SampledTexture,
                            raw.depthView_->id(),
                            DescriptorResourceKind::TextureView})
                .success);
        const auto bytes = (raw.extent_.height + 4u) * rowPitch;
        staging_ = raw.buffer("Cloud.PublicCompositeReadback",
            bytes,
            ResourceUsage::CopyDst,
            MemoryUsage::GpuToCpu,
            ResourceState::CopyDst);
        auto payload = rhi_vulkan::vulkanRhiNativePayload(*staging_);
        core::pmr::String diagnostic;
        assert(payload->backendMappedData());
        std::memset(payload->backendMappedData(), 0xa5, bytes);
        assert(payload->backendFlushMappedWrite(0u, bytes, diagnostic));
        render_graph::FrameGraph graph(device_);
        CommandEncoderDesc seedBudget{"Cloud.PublicSceneSeed"};
        seedBudget.maxRecordedCommandCount = 2u + 2u; // Two uses and clear begin/end.
        seedBudget.maxResourceOwners = 1u;
        seedBudget.maxVertexBufferSlots = 0u;
        seedBudget.maxDescriptorStorageBytes = 0u;
        graph.setCommandEncoderDesc(seedBudget);
        const auto image = graph.importTextureRef(scene_);
        graph.addPass("Cloud.PublicSceneSeed")
            .write(image, ResourceState::ColorAttachment)
            .execute([&](render_graph::RenderContext& context) {
                RenderPassDesc pass;
                pass.colorAttachments.push_back({"HDR scene",
                    scene_->id(),
                    TextureFormat::Rgba16Float,
                    LoadOp::Clear,
                    StoreOp::Store,
                    false,
                    {},
                    {.25f, .5f, 1.5f, .625f}});
                auto encoder = context.commands().beginRenderPass(pass);
                assert(encoder && encoder.value()->end().ok());
            });
        graph.addPass("Cloud.PublicSceneRead")
            .read(image, ResourceState::ShaderRead)
            .externalSideEffects()
            .execute([](render_graph::RenderContext&) {});
        graph.execute();
        device_.waitIdle();
    }

    std::shared_ptr<rhi::GpuTexture> texture(const char* label, rhi::TextureUsage usage)
    {
        auto result = core::shareUnique(device_
                .createTexture({label,
                    {raw_.extent_.width, raw_.extent_.height, 1u},
                    rhi::TextureFormat::Rgba16Float,
                    usage})
                .takeValue());
        assert(result);
        return result;
    }

    static rhi::ResourceBarrierResult change(
        rhi::CommandEncoder& command, rhi::GpuBuffer& buffer, bool read)
    {
        rhi::ResourceBarrierDesc d;
        d.resource = buffer.id();
        d.before = rhi::ResourceState::ShaderWrite;
        d.after = rhi::ResourceState::ShaderRead;
        d.sourceStages = rhi::PipelineStage::ComputeShader;
        d.destinationStages = rhi::PipelineStage::FragmentShader;
        d.sourceAccess = rhi::ResourceAccess::ShaderWrite;
        d.destinationAccess = rhi::ResourceAccess::ShaderRead;
        if (!read) {
            std::swap(d.before, d.after);
            std::swap(d.sourceStages, d.destinationStages);
            std::swap(d.sourceAccess, d.destinationAccess);
        }
        return command.transition(buffer, d);
    }

    rhi::ResourceBarrierResult attachment(rhi::CommandEncoder& command, rhi::ResourceState after)
    {
        rhi::ResourceBarrierDesc d;
        d.resource = target_->id();
        d.textureSubresources = rhi::defaultTextureSubresourceRange(target_->desc());
        d.before = target_->state();
        d.after = after;
        d.sourceStages = d.before == rhi::ResourceState::Undefined ? rhi::PipelineStage::TopOfPipe
            : d.before == rhi::ResourceState::CopySrc              ? rhi::PipelineStage::Transfer
                                                      : rhi::PipelineStage::ColorAttachmentOutput;
        d.sourceAccess = d.before == rhi::ResourceState::Undefined ? rhi::ResourceAccess::None
            : d.before == rhi::ResourceState::CopySrc ? rhi::ResourceAccess::TransferRead
                                                      : rhi::ResourceAccess::ColorAttachmentWrite;
        d.destinationStages = after == rhi::ResourceState::CopySrc
            ? rhi::PipelineStage::Transfer
            : rhi::PipelineStage::ColorAttachmentOutput;
        d.destinationAccess = after == rhi::ResourceState::CopySrc
            ? rhi::ResourceAccess::TransferRead
            : rhi::ResourceAccess::ColorAttachmentWrite;
        return command.transition(*target_, d);
    }

    void run(const core::pmr::Vector<renderer::cloud::CloudGpuSample>& expected,
        const std::shared_ptr<rhi_vulkan::VulkanRhiRuntime>& runtime,
        bool dropWrapper,
        bool retireSource,
        bool unproven)
    {
        using namespace rhi;
        using namespace rhi_vulkan;
        assert(expected.size() == std::size_t(raw_.extent_.width) * raw_.extent_.height);
        // Ordinary roots: raw depth/pipeline/set/output, target, graphics
        // pipeline/set, staging. Descriptor aggregates retain their full closure.
        CommandEncoderDesc budget{"Cloud.PublicComposite"};
        budget.maxResourceOwners = 4u + 1u + 2u + 1u;
        budget.maxVertexBufferSlots = 0u;
        budget.maxDescriptorStorageBytes = 0u;
        // Depth+compute (7), read/attachment (2), graphics pass (7),
        // output/target/staging barriers (3), transfer pass (3), target restore (1).
        budget.maxRecordedCommandCount = 7u + 2u + 7u + 3u + 3u + 1u;
        TextureToBufferCopyDesc copy;
        copy.sourceTexture = target_->id();
        copy.destinationBuffer = staging_->id();
        copy.extent = target_->desc().extent;
        copy.textureSubresources = defaultTextureSubresourceRange(target_->desc());
        copy.bufferOffsetBytes = rowPitch;
        copy.bytesPerRow = rowPitch;
        copy.rowsPerImage = raw_.extent_.height + 2u;
        const auto record = [&](CommandEncoder& command) -> Status {
            if (const auto result = raw_.recordOrdinaryDispatch(command); !result)
                return result;
            if (const auto result = change(command, *raw_.output_, true); !result.ok())
                return result.status();
            if (const auto result = attachment(command, ResourceState::ColorAttachment);
                !result.ok())
                return result.status();
            RenderPassDesc desc;
            desc.label = "Cloud.PublicComposite";
            desc.colorAttachments.push_back({"Cloud composite",
                target_->id(),
                TextureFormat::Rgba16Float,
                LoadOp::Clear,
                StoreOp::Store,
                false,
                {},
                {0, 0, 0, 0}});
            auto created = command.beginRenderPass(desc);
            if (!created)
                return created.status();
            auto pass = std::move(created).takeValue();
            if (const auto result = pass->setPipeline(*pipeline_); !result.ok())
                return result.status();
            if (const auto result = pass->setViewport(
                    {0, 0, float(raw_.extent_.width), float(raw_.extent_.height), 0, 1});
                !result.ok())
                return result.status();
            if (const auto result =
                    pass->setScissor({0, 0, raw_.extent_.width, raw_.extent_.height});
                !result.ok())
                return result.status();
            if (const auto result = pass->bindDescriptorSet(0u, *set_); !result.ok())
                return result.status();
            if (const auto result = pass->draw(3u, 1u, 0u, 0u); !result.ok())
                return result.status();
            if (const auto result = pass->end(); !result.ok())
                return result.status();
            pass.reset();
            if (const auto result = change(command, *raw_.output_, false); !result.ok())
                return result.status();
            if (const auto result = attachment(command, ResourceState::CopySrc); !result.ok())
                return result.status();
            ResourceBarrierDesc destination;
            destination.resource = staging_->id();
            destination.before = destination.after = ResourceState::CopyDst;
            destination.sourceStages = destination.destinationStages = PipelineStage::Transfer;
            destination.sourceAccess = destination.destinationAccess =
                ResourceAccess::TransferWrite;
            if (const auto result = command.transition(*staging_, destination); !result.ok())
                return result.status();
            auto transferResult = command.beginTransferPass({"Cloud.PublicCompositeReadback"});
            if (!transferResult)
                return transferResult.status();
            auto transfer = std::move(transferResult).takeValue();
            if (const auto result = transfer->copyTextureToBuffer(copy); !result.ok())
                return result.status();
            if (const auto result = transfer->end(); !result.ok())
                return result.status();
            transfer.reset();
            return attachment(command, ResourceState::ColorAttachment).status();
        };
        const auto rejectedDraw = [&] {
            const auto before = inspectVulkanRhiNativeResourceStats(device_);
            auto cancelled = device_.createCommandEncoder(budget).takeValue();
            assert(cancelled);
            const auto result = record(*cancelled);
            assert(!result && result.diagnosticIdView() == "RHI-VULKAN-DESCRIPTOR-TEXTURE-STATE");
            const auto after = inspectVulkanRhiNativeResourceStats(device_);
            assert(after.nativeDrawRecordCount == before.nativeDrawRecordCount
                && after.nativeImageToBufferCopyRecordCount
                    == before.nativeImageToBufferCopyRecordCount);
            cancelled.reset();
            assert(vulkanRhiBufferStateCommitted(*raw_.output_)
                && raw_.output_->state() == ResourceState::ShaderWrite
                && vulkanRhiTextureStateCommitted(*target_)
                && target_->state() == ResourceState::Undefined);
        };
        // A valid sampled view does not authorize sampling the current output
        // attachment. Descriptor metadata remains valid; actual use is refused.
        {
            TextureViewDesc view;
            view.label = "Cloud.PublicAttachmentAlias";
            view.format = TextureFormat::Rgba16Float;
            view.usage = TextureUsage::Sampled;
            view.aspect = TextureAspect::Color;
            auto alias = device_.createTextureView(*target_, view).takeValue();
            assert(alias
                && set_
                    ->write({2u,
                        DescriptorType::SampledTexture,
                        alias->id(),
                        DescriptorResourceKind::TextureView})
                    .success);
            rejectedDraw();
            assert(
                set_->write({2u,
                                DescriptorType::SampledTexture,
                                sceneView_->id(),
                                DescriptorResourceKind::TextureView})
                    .success);
        }
        // A same-state barrier in another encoder still owns the scene's
        // pending journal. Matching ShaderRead values are not an access proof.
        {
            CommandEncoderDesc ownerBudget{"Cloud.PublicSceneJournal"};
            ownerBudget.maxRecordedCommandCount = 1u;
            ownerBudget.maxResourceOwners = 1u;
            ownerBudget.maxVertexBufferSlots = 0u;
            ownerBudget.maxDescriptorStorageBytes = 0u;
            auto owner = device_.createCommandEncoder(ownerBudget).takeValue();
            assert(owner);
            ResourceBarrierDesc same;
            same.resource = scene_->id();
            same.textureSubresources = defaultTextureSubresourceRange(scene_->desc());
            same.before = same.after = ResourceState::ShaderRead;
            same.sourceStages = same.destinationStages = PipelineStage::FragmentShader;
            same.sourceAccess = same.destinationAccess = ResourceAccess::ShaderRead;
            assert(owner->transition(*scene_, same).ok());
            rejectedDraw();
            owner.reset();
            assert(vulkanRhiTextureStateCommitted(*scene_)
                && scene_->state() == ResourceState::ShaderRead);
        }
        // Capacity and cancellation go through the production encoder. A failed
        // recording is never submitted; dropping it restores the original journal.
        for (unsigned variant = 0u; variant < 3u; ++variant) {
            auto requested = budget;
            if (variant == 0u)
                --*requested.maxResourceOwners;
            if (variant == 1u)
                --*requested.maxRecordedCommandCount;
            const auto copies =
                inspectVulkanRhiNativeResourceStats(device_).nativeImageToBufferCopyRecordCount;
            auto cancelled = device_.createCommandEncoder(requested).takeValue();
            const auto result = record(*cancelled);
            if (variant < 2u) {
                assert(!result
                    && result.diagnosticIdView()
                        == (variant == 0u ? "RHI-RECORDING-RESOURCE-OWNER-CAPACITY"
                                          : "RHI-RECORDING-COMMAND-CAPACITY"));
                if (variant == 0u)
                    assert(inspectVulkanRhiNativeResourceStats(device_)
                               .nativeImageToBufferCopyRecordCount
                        == copies);
            } else {
                assert(
                    result && cancelled->recordedCommandCount() == *budget.maxRecordedCommandCount);
                auto finished = cancelled->finish().takeValue();
                cancelled.reset();
                finished.reset();
            }
            cancelled.reset();
            assert(vulkanRhiBufferStateCommitted(*raw_.output_)
                && raw_.output_->state() == ResourceState::ShaderWrite
                && vulkanRhiTextureStateCommitted(*target_)
                && target_->state() == ResourceState::Undefined);
        }
        // The copy hook is resolved at use; draw/bind hooks are frozen by the
        // runtime and cannot be made missing by changing its resolver later.
        {
            auto cancelled = device_.createCommandEncoder(budget).takeValue();
            const auto before = inspectVulkanRhiNativeResourceStats(device_);
            missingEntry = "vkCmdCopyImageToBuffer";
            const auto result = record(*cancelled);
            missingEntry = nullptr;
            assert(!result
                && inspectVulkanRhiNativeResourceStats(device_).nativeImageToBufferCopyRecordCount
                    == before.nativeImageToBufferCopyRecordCount);
            cancelled.reset();
            assert(vulkanRhiBufferStateCommitted(*raw_.output_)
                && raw_.output_->state() == ResourceState::ShaderWrite
                && vulkanRhiTextureStateCommitted(*target_)
                && target_->state() == ResourceState::Undefined);
        }
        auto encoder = device_.createCommandEncoder(budget).takeValue();
        const auto before = inspectVulkanRhiNativeResourceStats(device_);
        assert(
            record(*encoder) && encoder->recordedCommandCount() == *budget.maxRecordedCommandCount);
        auto command = encoder->finish().takeValue();
        encoder.reset();
        const auto after = inspectVulkanRhiNativeResourceStats(device_);
        assert(after.nativeRenderPipelineCreateCount == before.nativeRenderPipelineCreateCount
            && after.nativeComputePipelineCreateCount == before.nativeComputePipelineCreateCount
            && after.nativePipelineLayoutCreateCount == before.nativePipelineLayoutCreateCount
            && after.nativeDrawRecordCount == before.nativeDrawRecordCount + 1u);
        // Expanded dependency observations are not ordinary root-slot counts.
        std::array<std::weak_ptr<void>, 13u> owners{vulkanRhiNativePayload(*target_),
            vulkanRhiNativePayload(*raw_.pipeline_),
            vulkanRhiNativePayload(*raw_.set_),
            vulkanRhiNativePayload(*raw_.constants_),
            vulkanRhiNativePayload(*raw_.input_),
            vulkanRhiNativePayload(*raw_.output_),
            vulkanRhiNativePayload(*raw_.depth_),
            vulkanRhiNativePayload(*raw_.depthView_),
            vulkanRhiNativePayload(*pipeline_),
            vulkanRhiNativePayload(*set_),
            vulkanRhiNativePayload(*scene_),
            vulkanRhiNativePayload(*sceneView_),
            vulkanRhiNativePayload(*staging_)};
        auto gate = device_.createTimelineSemaphore(0u).takeValue();
        assert(gate);
        std::shared_ptr<const GpuCompletion> completion;
        if (unproven) {
            assert(retireSource);
            failQueueInvocation = true;
            const auto result =
                device_.queue().submit(*command, gate.get(), 1u, nullptr, 0u, nullptr);
            assert(!result.accepted() && !result.completion() && !failQueueInvocation
                && result.status().diagnosticIdView() == "RHI-VULKAN-TIMELINE-SUBMIT-UNPROVEN"
                && !vulkanRhiBufferStateCommitted(*raw_.output_)
                && !vulkanRhiBufferStateCommitted(*staging_)
                && !vulkanRhiTextureStateCommitted(*target_));
            // A new ordinary encoder cannot revive terminally unknown state.
            auto retry = device_.createCommandEncoder(budget).takeValue();
            assert(!change(*retry, *raw_.output_, true).ok()
                && !attachment(*retry, ResourceState::ColorAttachment).ok());
        } else {
            SubmissionOutcomeQueue queue(device_.queue());
            // Invoke fixture injection directly; accepted work still traverses
            // the original device-issued queue's public submit/admission path.
            const auto submissions = queue.submitCount();
            queue.reject = true;
            const auto rejected =
                queue.executeSubmit(*command, gate.get(), 1u, nullptr, 0u, nullptr);
            assert(!rejected.accepted() && !rejected.completion()
                && rejected.status().diagnosticIdView() == "test-submit-rejected"
                && queue.submitCount() == submissions);
            queue.reject = false;
            queue.failAfterAcceptance = true;
            const auto accepted =
                queue.executeSubmit(*command, gate.get(), 1u, nullptr, 0u, nullptr);
            assert(accepted.accepted() && !accepted.ok() && accepted.completion()
                && accepted.status().diagnosticIdView() == "test-post-submit-report-failed"
                && accepted.completion()->kind() == GpuCompletionKind::Native);
            completion = accepted.completion();
        }
        if (retireSource) {
            raw_.pipeline_.reset();
            raw_.set_.reset();
            raw_.arena_.reset();
            raw_.layout_.reset();
            raw_.constants_.reset();
            raw_.input_.reset();
            raw_.output_.reset();
            raw_.depthView_.reset();
            raw_.depth_.reset();
            raw_.staging_.reset();
        }
        pipeline_.reset();
        set_.reset();
        arena_.reset();
        layout_.reset();
        sceneView_.reset();
        scene_.reset();
        target_.reset();
        if (dropWrapper)
            command.reset();
        retireCompletedVulkanRhiSubmittedCommands(*runtime);
        const bool retained = std::all_of(owners.begin(), owners.end(), [](const auto& owner) {
            return !owner.expired();
        });
        if (unproven) {
            command.reset();
            retireCompletedVulkanRhiSubmittedCommands(*runtime);
            const bool quarantined =
                std::all_of(owners.begin(), owners.end(), [](const auto& owner) {
                    return !owner.expired();
                });
            // The intercepted call did not enqueue work. Real idle permits
            // retirement, but cannot turn uncertain invocation into success.
            const auto idle = waitIdleAndRetireVulkanRhiSubmittedCommands(runtime);
            assert(!idle && retained && quarantined);
        } else {
            const bool pending = completion->poll().state == GpuCompletionState::Pending;
            gate->signal(1u);
            assert(completion->wait().ok() && retained && pending && completion->completed());
        }
        retireCompletedVulkanRhiSubmittedCommands(*runtime);
        command.reset();
        for (std::size_t i = 0; i + 1u < owners.size(); ++i)
            assert(owners[i].expired() == (retireSource || i == 0u || i >= 8u));
        core::pmr::String diagnostic;
        const auto bytes = staging_->desc().sizeBytes;
        auto payload = vulkanRhiNativePayload(*staging_);
        assert(payload->backendInvalidateMappedRead(0u, bytes, diagnostic));
        const auto* data = static_cast<const std::uint8_t*>(payload->backendMappedData());
        if (unproven) {
            for (std::uint64_t i = 0; i < bytes; ++i)
                assert(data[i] == 0xa5);
            payload.reset();
            staging_.reset();
            assert(owners.back().expired());
            std::printf(
                "public mixed graphics uncertain invocation: terminal state, dependency custody through wrapper drop until actual idle, unchanged staging commandDropped=%d PASS\n",
                dropWrapper);
            return;
        }
        float worst = 0;
        for (std::uint64_t i = 0; i < bytes; ++i) {
            const auto row = i >= rowPitch ? (i - rowPitch) / rowPitch : UINT64_MAX;
            const auto column = i >= rowPitch ? (i - rowPitch) % rowPitch : UINT64_MAX;
            if (row >= raw_.extent_.height || column >= raw_.extent_.width * 8u)
                assert(data[i] == 0xa5);
        }
        for (unsigned y = 0; y < raw_.extent_.height; ++y)
            for (unsigned x = 0; x < raw_.extent_.width; ++x) {
                const auto& integral = expected[y * raw_.extent_.width + x].radianceTransmittance;
                const float reference[]{integral.x + integral.w * .25f,
                    integral.y + integral.w * .5f,
                    integral.z + integral.w * 1.5f,
                    .625f};
                std::uint16_t pixel[4];
                std::memcpy(pixel, data + rowPitch + y * rowPitch + x * 8u, sizeof(pixel));
                for (unsigned k = 0; k < 4; ++k) {
                    const auto value = core::halfToFloat(pixel[k]);
                    assert(std::isfinite(value));
                    worst = std::max(worst, std::fabs(value - reference[k]));
                    assert(std::fabs(value - reference[k]) < .002f);
                }
                assert(pixel[3] == core::floatToHalf(.625f, core::HalfFloatRounding::NearestEven));
            }
        payload.reset();
        staging_.reset();
        assert(owners.back().expired());
        std::printf(
            "public raymarch -> graphics cloud_composite -> padded readback: %u pixels maxError=%g bounded root owners, rejected retry, accepted report error, delayed retirement commandDropped=%d PASS\n",
            raw_.extent_.width * raw_.extent_.height,
            double(worst),
            dropWrapper);
    }

    static constexpr std::uint64_t rowPitch = 256u;
    ComputeProbe& raw_;
    rhi::GpuDevice& device_;
    rhi::DescriptorLayoutDesc bindings_;
    rhi::ShaderPackageDesc package_;
    core::UniquePtr<rhi::PipelineLayout> layout_;
    core::UniquePtr<rhi::RenderPipeline> pipeline_;
    core::UniquePtr<rhi::DescriptorArena> arena_;
    core::UniquePtr<rhi::DescriptorSet> set_;
    std::shared_ptr<rhi::GpuTexture> scene_, target_;
    core::UniquePtr<rhi::GpuTextureView> sceneView_;
    std::shared_ptr<rhi::GpuBuffer> staging_;
};

} // namespace arp::tests::cloud
