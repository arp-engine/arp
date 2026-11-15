#pragma once

#include "core/memory/cpu_allocator.h"
#include "renderer/postprocess/taa_rhi_pass.h"
#include "renderer/render_graph/render_graph.h"
#include "renderer/renderer_common.h"

#include <array>
#include <memory>

namespace arp::renderer {

struct TaaFrameTelemetry {
    bool recorded = false;
    bool historyUsed = false;
    std::uint32_t historyReadIndex = 0u;
};

class TaaRenderer final {
public:
    static constexpr std::uint32_t kTaaDescriptorSetSlots = 2u;
    static constexpr std::uint32_t kTaaInputTextureCount = 7u;

    explicit TaaRenderer(rhi::GpuDevice& device) : device_(device) {}

    RendererResult create(const TaaRendererDesc& desc) { return createImpl(desc, nullptr); }

    // Prepared failures leave the current renderer and GPU untouched. Source
    // acquisition belongs to the caller; this overload never uses cold IO.
    RendererResult create(
        const TaaRendererDesc& desc, const ShaderPackagePreparationDesc& preparation)
    {
        const auto validated =
            detail::validateRendererCreateDesc(desc.shaderPath, desc.colorFormat, desc.extent);
        if (!validated.success)
            return validated;
        rhi::ShaderPackageDesc candidate;
        const auto prepared = detail::prepareGraphicsShaderPackage(candidate,
            "TaaRhi",
            desc.shaderPath,
            sizeof(TaaPushConstants),
            preparation,
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
        if (!prepared.success)
            return prepared;
        return createImpl(desc, &candidate);
    }

private:
    RendererResult createImpl(
        const TaaRendererDesc& desc, const rhi::ShaderPackageDesc* preparedPackage)
    {
        reset();
        auto result = [&]() -> RendererResult {
            const auto validated =
                detail::validateRendererCreateDesc(desc.shaderPath, desc.colorFormat, desc.extent);
            if (!validated.success) {
                return validated;
            }

            auto layoutDesc = taaPipelineLayoutDesc("TaaInputSet");
            auto objectCreation0 = device_.createPipelineLayout(layoutDesc);
            if (!objectCreation0)
                return RendererResult{false, objectCreation0.status().diagnosticId()};
            pipelineLayout_ = std::move(objectCreation0).takeValue();

            shaderPackage_ = preparedPackage
                ? *preparedPackage
                : detail::makeGraphicsShaderPackage(
                      "TaaRhi", desc.shaderPath, sizeof(TaaPushConstants));
            const auto reflectionHydration =
                detail::validateGeneratedReflectionHydration(shaderPackage_);
            if (!reflectionHydration.success) {
                return reflectionHydration;
            }
            // TAA reads 7 sampled textures (scene/history/velocity/depth/reactive/
            // history-depth/history-moments) + 1
            // sampler, all in set 1. Register each binding so the shader package
            // reflection matches the layout contract.
            for (const auto& binding : layoutDesc.descriptorLayouts.front().bindings) {
                shaderPackage_.reflection.descriptorBindings.push_back(
                    rhi::makeShaderReflectionBinding(kTaaInputSetIndex, binding));
            }
            const auto shaderValidation = rhi::validateShaderPackage(shaderPackage_);
            if (!shaderValidation.success) {
                return RendererResult{false, shaderValidation.diagnostics};
            }

            auto pipelineDesc = detail::makeRenderPipelineDesc(
                "TaaRhiPipeline", *pipelineLayout_, shaderPackage_, desc.colorFormat, desc.extent);
            useDynamicRasterViewport(pipelineDesc);
            pipelineDesc.colorTargets = {
                {desc.colorFormat},
                {rhi::TextureFormat::Rg16Float},
            };
            auto objectCreation1 = device_.createRenderPipeline(pipelineDesc);
            if (!objectCreation1)
                return RendererResult{false, objectCreation1.status().diagnosticId()};
            pipeline_ = std::move(objectCreation1).takeValue();

            auto objectCreation2 = device_.createDescriptorArena({
                "TaaDescriptorArena",
                kTaaDescriptorSetSlots,
                // Two descriptor sets, each with seven textures and one sampler.
                kTaaDescriptorSetSlots * (kTaaInputTextureCount + 1u),
            });
            if (!objectCreation2)
                return RendererResult{false, objectCreation2.status().diagnosticId()};
            descriptorArena_ = std::move(objectCreation2).takeValue();
            for (std::uint32_t slot = 0; slot < kTaaDescriptorSetSlots; ++slot) {
                auto descriptorCreation0 = descriptorArena_->allocateDescriptorSet({
                    "TaaInputSet",
                    layoutDesc.descriptorLayouts[0],
                });
                if (!descriptorCreation0)
                    return RendererResult{false, descriptorCreation0.status().diagnosticId()};
                descriptorSets_[slot] = std::move(descriptorCreation0).takeValue();
            }
            auto samplerCreation = device_.createSampler({
                "TaaLinearClamp",
                rhi::SamplerFilter::Linear,
                rhi::SamplerFilter::Linear,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::SamplerAddressMode::ClampToEdge,
            });
            if (!samplerCreation)
                return {false, samplerCreation.status().diagnosticId()};
            sampler_ = std::move(samplerCreation).takeValue();

            // Persistent history color texture (ping-pong). Owned by the renderer
            // so it survives across frames; the game loop imports it into the
            // FrameGraph via importTextureRef each frame. Sampled (TAA reads it) +
            // RenderAttachment (the previous frame's resolve wrote into it).
            const auto historyCreate = createHistoryTextures(desc);
            if (!historyCreate.success) {
                return historyCreate;
            }

            extent_ = desc.extent;
            colorFormat_ = desc.colorFormat;
            historyValid_ = false;
            return RendererResult{true, ""};
        }();
        if (!result.success)
            reset();
        return result;
    }

public:
    RendererResult drawFrame(const RenderFrameContext& frame,
        rhi::GpuTexture& currentColor,
        rhi::GpuTexture& velocity,
        rhi::GpuTexture& depth,
        rhi::GpuTexture& reactive,
        rhi::GpuTexture& outputMoments,
        const TaaSettings& settings = {})
    {
        rhi::CommandEncoderDesc recording{"TaaRenderer"};
        recording.maxVertexBufferSlots = 0u;
        recording.maxRecordedCommandCount = 8u + kTaaInputTextureCount;
        recording.maxDescriptorStorageBytes = 0u;
        // Two outputs, pipeline, sampler and a view/parent pair per input.
        if (device_.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
            recording.maxResourceOwners = 4u + 2u * kTaaInputTextureCount;
        auto objectCreation3 = device_.createCommandEncoder(recording);
        if (!objectCreation3)
            return RendererResult{false, objectCreation3.status().diagnosticId()};
        auto encoder = std::move(objectCreation3).takeValue();
        std::uint32_t slot = 0;
        const auto prepared = prepareFrame(frame, currentColor, velocity, depth, reactive, slot);
        if (!prepared.success) {
            return prepared;
        }

        const bool historyUsed = historyValid_ && !settings.resetHistory;
        const auto recorded = recordTaaPass(*encoder,
            TaaRhiDrawDesc{
                currentColor,
                *historyColors_[historyReadIndex_],
                velocity,
                depth,
                reactive,
                *historyDepths_[historyReadIndex_],
                *historyMoments_[historyReadIndex_],
                *frame.colorTexture,
                outputMoments,
                *pipeline_,
                *descriptorSets_[slot],
                buildTaaPushConstants(
                    detail::extent2D(currentColor.desc().extent), effectiveSettings(settings)),
            });
        if (recorded.success) {
            lastFrameTelemetry_ = {true, historyUsed, historyReadIndex_};
        }
        if (!recorded.success) {
            return recorded;
        }
        return detail::submitEncodedFrame(device_, std::move(encoder));
    }

    RendererResult recordPass(render_graph::RenderContext& context,
        const RenderFrameContext& frame,
        rhi::GpuTexture& currentColor,
        rhi::GpuTexture& velocity,
        rhi::GpuTexture& depth,
        rhi::GpuTexture& reactive,
        rhi::GpuTexture& outputMoments,
        const TaaSettings& settings = {})
    {
        std::uint32_t slot = 0;
        const auto prepared = prepareFrame(frame, currentColor, velocity, depth, reactive, slot);
        if (!prepared.success) {
            return prepared;
        }

        const bool historyUsed = historyValid_ && !settings.resetHistory;
        const auto recorded = recordTaaPass(context.commands(),
            TaaRhiDrawDesc{
                currentColor,
                *historyColors_[historyReadIndex_],
                velocity,
                depth,
                reactive,
                *historyDepths_[historyReadIndex_],
                *historyMoments_[historyReadIndex_],
                *frame.colorTexture,
                outputMoments,
                *pipeline_,
                *descriptorSets_[slot],
                buildTaaPushConstants(
                    detail::extent2D(currentColor.desc().extent), effectiveSettings(settings)),
            },
            false); // FrameGraph owns input transitions.
        if (recorded.success) {
            lastFrameTelemetry_ = {true, historyUsed, historyReadIndex_};
        }
        return recorded;
    }

    // Access the persistent history color texture. The caller imports this into
    // the FrameGraph (importTextureRef) so the resolve pass can sample it, and
    // the previous frame's resolve output is written back into it each frame
    // (ping-pong: after resolve, the current output becomes next frame's
    // history). Returns nullptr if create() has not succeeded.
    rhi::GpuTexture* historyColor() { return historyColors_[historyReadIndex_].get(); }

    std::shared_ptr<rhi::GpuTexture> historyColorRef() const
    {
        return historyColors_[historyReadIndex_];
    }

    std::shared_ptr<rhi::GpuTexture> historyWriteColorRef() const
    {
        return historyColors_[1u - historyReadIndex_];
    }

    std::shared_ptr<rhi::GpuTexture> historyDepthRef() const
    {
        return historyDepths_[historyReadIndex_];
    }

    std::shared_ptr<rhi::GpuTexture> historyWriteDepthRef() const
    {
        return historyDepths_[1u - historyReadIndex_];
    }

    std::shared_ptr<rhi::GpuTexture> historyMomentsRef() const
    {
        return historyMoments_[historyReadIndex_];
    }

    std::shared_ptr<rhi::GpuTexture> historyWriteMomentsRef() const
    {
        return historyMoments_[1u - historyReadIndex_];
    }

    // Mark the history as invalid (first frame, camera cut, resize, device
    // loss). The next resolve will bypass history blending (historyMiss path)
    // and output the current color directly.
    // Caller must admit all outstanding input leases before replacing
    // history. Pipelines/descriptors persist; resize does not compile shaders.
    RendererResult resizeHistory(rhi::Extent2D extent)
    {
        if (!pipeline_ || !extent.width || !extent.height)
            return {false, "TAA-HISTORY-RESIZE-INVALID"};
        if (extent.width == extent_.width && extent.height == extent_.height)
            return {true, {}};
        const auto result = createHistoryTextures({{}, colorFormat_, extent});
        if (!result.success)
            return result;
        extent_ = extent;
        historyValid_ = false;
        return {true, {}};
    }

    void invalidateHistory() { historyValid_ = false; }

    // Mark the history as valid after a successful resolve. The game loop
    // calls this once the resolve pass has written a fresh history color so
    // subsequent frames can accumulate. Idempotent.
    void markHistoryValid() { historyValid_ = true; }

    void advanceHistory()
    {
        historyReadIndex_ = 1u - historyReadIndex_;
        historyValid_ = true;
    }

    const rhi::RenderPipeline* graphicsPipeline() const { return pipeline_.get(); }

    TaaFrameTelemetry lastFrameTelemetry() const { return lastFrameTelemetry_; }

    rhi::GpuResourceId historyColorId() const
    {
        return historyColors_[historyReadIndex_] ? historyColors_[historyReadIndex_]->id()
                                                 : rhi::GpuResourceId{};
    }

private:
    void reset()
    {
        shaderPackage_ = {};
        pipeline_.reset();
        pipelineLayout_.reset();
        descriptorArena_.reset();
        for (auto& descriptorSet : descriptorSets_) {
            descriptorSet.reset();
        }
        sampler_.reset();
        for (auto& slot : inputSlots_) {
            for (auto& view : slot.textureViews) {
                view.reset();
            }
            for (auto& id : slot.boundTextureIds) {
                id = {};
            }
        }
        for (auto& history : historyColors_)
            history.reset();
        for (auto& history : historyDepths_)
            history.reset();
        for (auto& history : historyMoments_)
            history.reset();
        historyValid_ = false;
        historyReadIndex_ = 0u;
        lastFrameTelemetry_ = {};
    }

    RendererResult createHistoryTextures(const TaaRendererDesc& desc)
    {
        decltype(historyColors_) colors;
        decltype(historyDepths_) depths;
        decltype(historyMoments_) moments;
        for (std::uint32_t i = 0; i < 2u; ++i) {
            auto textureCreation0 = device_.createTexture({
                i == 0u ? "TaaHistoryColorA" : "TaaHistoryColorB",
                {desc.extent.width, desc.extent.height, 1u},
                desc.colorFormat,
                rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled
                    | rhi::TextureUsage::CopyDst,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined,
                1u,
            });
            if (!textureCreation0)
                return RendererResult{false, textureCreation0.status().diagnosticId()};
            auto history = std::move(textureCreation0).takeValue();
            colors[i] = core::shareUnique(std::move(history));
            auto textureCreation1 = device_.createTexture({
                i == 0u ? "TaaHistoryDepthA" : "TaaHistoryDepthB",
                {desc.extent.width, desc.extent.height, 1u},
                rhi::TextureFormat::D32Float,
                rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled
                    | rhi::TextureUsage::CopyDst,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined,
                1u,
            });
            if (!textureCreation1)
                return RendererResult{false, textureCreation1.status().diagnosticId()};
            auto historyDepth = std::move(textureCreation1).takeValue();
            auto textureCreation2 = device_.createTexture({
                i == 0u ? "TaaHistoryMomentsA" : "TaaHistoryMomentsB",
                {desc.extent.width, desc.extent.height, 1u},
                rhi::TextureFormat::Rg16Float,
                rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled
                    | rhi::TextureUsage::CopyDst,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined,
                1u,
            });
            if (!textureCreation2)
                return RendererResult{false, textureCreation2.status().diagnosticId()};
            auto historyMoments = std::move(textureCreation2).takeValue();
            depths[i] = core::shareUnique(std::move(historyDepth));
            moments[i] = core::shareUnique(std::move(historyMoments));
        }
        // Descriptor publication always exposes all history inputs, including
        // the first/reset frame. Initialize their bytes before publishing them;
        // resetHistory controls blending, not resource initialization.
        rhi::CommandEncoderDesc initialization{"TaaHistoryInitialization"};
        initialization.maxVertexBufferSlots = 0u;
        initialization.maxResourceOwners = 6u;
        initialization.maxDescriptorStorageBytes = 0u;
        // Each ping-pong slot has three transitions, clear begin/end and three
        // transitions back to sampled state. No pipeline or shader is needed.
        initialization.maxRecordedCommandCount = 2u * (3u + 2u + 3u);
        auto recording = device_.createCommandEncoder(initialization);
        if (!recording)
            return {false, recording.status().diagnosticId()};
        auto encoder = std::move(recording).takeValue();
        for (std::uint32_t i = 0u; i < 2u; ++i) {
            const std::array<rhi::GpuTexture*, 3u> targets{
                colors[i].get(), moments[i].get(), depths[i].get()};
            for (auto* target : targets) {
                const auto transitioned = encoder->transition(*target,
                    rhi::ResourceState::Undefined,
                    rhi::isDepthTextureFormat(target->desc().format)
                        ? rhi::ResourceState::DepthAttachment
                        : rhi::ResourceState::ColorAttachment);
                if (!transitioned.ok())
                    return {false, transitioned.status().diagnosticId()};
            }
            rhi::RenderPassDesc clear;
            clear.label = "TaaHistoryClear";
            for (auto* target : {colors[i].get(), moments[i].get()}) {
                rhi::RenderPassColorAttachmentDesc attachment;
                attachment.label = target->desc().label;
                attachment.target = target->id();
                attachment.format = target->desc().format;
                attachment.loadOp = rhi::LoadOp::Clear;
                attachment.storeOp = rhi::StoreOp::Store;
                attachment.clearColor = {0.f, 0.f, 0.f, 0.f};
                clear.colorAttachments.push_back(std::move(attachment));
            }
            clear.hasDepthStencilAttachment = true;
            clear.depthStencilAttachment.target = depths[i]->id();
            clear.depthStencilAttachment.format = depths[i]->desc().format;
            clear.depthStencilAttachment.depthLoadOp = rhi::LoadOp::Clear;
            clear.depthStencilAttachment.depthStoreOp = rhi::StoreOp::Store;
            clear.depthStencilAttachment.stencilLoadOp = rhi::LoadOp::DontCare;
            clear.depthStencilAttachment.stencilStoreOp = rhi::StoreOp::DontCare;
            clear.depthStencilAttachment.depthClearValue = 1.f;
            auto pass = encoder->beginRenderPass(clear);
            if (!pass)
                return {false, pass.status().diagnosticId()};
            const auto ended = pass.value()->end();
            if (!ended.ok())
                return {false, ended.status().diagnosticId()};
            for (auto* target : targets) {
                const auto transitioned = encoder->transition(*target,
                    rhi::isDepthTextureFormat(target->desc().format)
                        ? rhi::ResourceState::DepthAttachment
                        : rhi::ResourceState::ColorAttachment,
                    rhi::ResourceState::ShaderRead);
                if (!transitioned.ok())
                    return {false, transitioned.status().diagnosticId()};
            }
        }
        auto commands = encoder->finish();
        if (!commands)
            return {false, commands.status().diagnosticId()};
        const auto submitted = device_.queue().submit(*commands.value());
        if (!submitted.ok())
            return {false, submitted.status().diagnosticId()};
        if (!submitted.completion())
            return {false, "TAA-HISTORY-INITIALIZATION-COMPLETION-MISSING"};
        const auto completed = submitted.completion()->wait();
        if (!completed.ok())
            return {false, completed.diagnosticId()};
        historyColors_ = std::move(colors);
        historyDepths_ = std::move(depths);
        historyMoments_ = std::move(moments);
        return RendererResult{true, ""};
    }

    RendererResult ensureInputDescriptor(rhi::GpuTexture& currentColor,
        rhi::GpuTexture& historyColor,
        rhi::GpuTexture& velocity,
        rhi::GpuTexture& depth,
        rhi::GpuTexture& reactive,
        rhi::GpuTexture& historyDepth,
        rhi::GpuTexture& historyMoments,
        std::uint32_t slot)
    {
        if (slot >= kTaaDescriptorSetSlots || !descriptorSets_[slot] || !sampler_) {
            return RendererResult{false, "TAA RHI descriptor set is not ready"};
        }

        rhi::GpuTexture* const textures[kTaaInputTextureCount] = {
            &currentColor,
            &historyColor,
            &velocity,
            &depth,
            &reactive,
            &historyDepth,
            &historyMoments,
        };
        auto& inputSlot = inputSlots_[slot];
        decltype(inputSlot.textureViews) candidates;
        decltype(inputSlot.boundTextureIds) textureIds{};
        bool anyChanged = false;
        for (std::uint32_t i = 0; i < kTaaInputTextureCount; ++i) {
            textureIds[i] = textures[i]->id();
            if (inputSlot.boundTextureIds[i] != textures[i]->id()) {
                anyChanged = true;
                rhi::TextureViewDesc viewDesc;
                viewDesc.label = "TaaInputView";
                viewDesc.format = textures[i]->desc().format;
                viewDesc.usage = rhi::TextureUsage::Sampled;
                // D32 textures require an explicit depth-only view on the
                // Vulkan backend; the default color aspect is invalid.
                if (rhi::isDepthStencilFormat(viewDesc.format)) {
                    viewDesc.aspect = rhi::TextureAspect::Depth;
                }
                auto textureCreation3 = device_.createTextureView(*textures[i], viewDesc);
                if (!textureCreation3)
                    return RendererResult{false, textureCreation3.status().diagnosticId()};
                candidates[i] = std::move(textureCreation3).takeValue();
            }
        }
        if (!anyChanged) {
            return RendererResult{true, ""};
        }

        inputSlot.boundTextureIds = {};
        for (std::uint32_t i = 0; i < kTaaInputTextureCount; ++i) {
            const auto& view = candidates[i] ? candidates[i] : inputSlot.textureViews[i];
            const auto textureWritten = descriptorSets_[slot]->write({
                i,
                rhi::DescriptorType::SampledTexture,
                view->id(),
                rhi::DescriptorResourceKind::TextureView,
            });
            if (!textureWritten.success) {
                return RendererResult{false, textureWritten.diagnostics};
            }
        }
        const auto samplerWritten = descriptorSets_[slot]->write({
            kTaaInputTextureCount,
            rhi::DescriptorType::Sampler,
            sampler_->id(),
            rhi::DescriptorResourceKind::Sampler,
        });
        if (!samplerWritten.success) {
            return RendererResult{false, samplerWritten.diagnostics};
        }
        for (std::uint32_t i = 0; i < kTaaInputTextureCount; ++i)
            if (candidates[i])
                inputSlot.textureViews[i] = std::move(candidates[i]);
        inputSlot.boundTextureIds = textureIds;
        return RendererResult{true, ""};
    }

    RendererResult prepareFrame(const RenderFrameContext& frame,
        rhi::GpuTexture& currentColor,
        rhi::GpuTexture& velocity,
        rhi::GpuTexture& depth,
        rhi::GpuTexture& reactive,
        std::uint32_t& slot)
    {
        if (!pipeline_ || !historyColors_[historyReadIndex_]) {
            return RendererResult{false, "TAA RHI renderer is not ready"};
        }

        const auto frameValid = detail::validateFrameTarget(frame);
        if (!frameValid.success) {
            return frameValid;
        }
        slot = frame.frame.frameIndex % kTaaDescriptorSetSlots;
        const auto descriptorReady = ensureInputDescriptor(currentColor,
            *historyColors_[historyReadIndex_],
            velocity,
            depth,
            reactive,
            *historyDepths_[historyReadIndex_],
            *historyMoments_[historyReadIndex_],
            slot);
        if (!descriptorReady.success) {
            return descriptorReady;
        }
        return RendererResult{true, ""};
    }

    // Fold the renderer's internal history-validity state into the settings:
    // if the history is invalid (first frame / cut / reset), force the
    // historyMiss flag so the resolve bypasses accumulation.
    TaaSettings effectiveSettings(const TaaSettings& settings) const
    {
        TaaSettings effective = settings;
        switch (effective.quality) {
        case TaaSettings::Quality::Low:
            // Low is intentionally cheap: no depth/moments rejection and no
            // sharpening. The shader keeps its descriptor layout invariant,
            // but takes the lightweight resolve branch.
            effective.sharpenStrength = 0.0f;
            break;
        case TaaSettings::Quality::Balanced:
            // Depth validation + YCoCg neighborhood clipping, but no
            // temporal moments clamp or sharpening.
            effective.sharpenStrength = 0.0f;
            break;
        case TaaSettings::Quality::High:
            break;
        }
        if (!historyValid_) {
            effective.resetHistory = true;
        }
        return effective;
    }

    struct InputSlot {
        std::array<arp::core::UniquePtr<rhi::GpuTextureView>, kTaaInputTextureCount> textureViews;
        std::array<rhi::GpuResourceId, kTaaInputTextureCount> boundTextureIds;
    };

    rhi::GpuDevice& device_;
    rhi::ShaderPackageDesc shaderPackage_;
    arp::core::UniquePtr<rhi::PipelineLayout> pipelineLayout_;
    arp::core::UniquePtr<rhi::RenderPipeline> pipeline_;
    arp::core::UniquePtr<rhi::DescriptorArena> descriptorArena_;
    std::array<arp::core::UniquePtr<rhi::DescriptorSet>, kTaaDescriptorSetSlots> descriptorSets_;
    arp::core::UniquePtr<rhi::GpuSampler> sampler_;
    std::array<InputSlot, kTaaDescriptorSetSlots> inputSlots_;
    // Persistent history color (ping-pong). Owned by the renderer so it
    // survives across frames; the resolve pass writes the new history here.
    std::array<std::shared_ptr<rhi::GpuTexture>, 2> historyColors_;
    std::array<std::shared_ptr<rhi::GpuTexture>, 2> historyDepths_;
    std::array<std::shared_ptr<rhi::GpuTexture>, 2> historyMoments_;
    std::uint32_t historyReadIndex_ = 0u;
    bool historyValid_ = false;
    TaaFrameTelemetry lastFrameTelemetry_;
    rhi::Extent2D extent_{};
    rhi::TextureFormat colorFormat_ = rhi::TextureFormat::Unknown;
};

} // namespace arp::renderer
