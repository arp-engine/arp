#pragma once

#include "core/memory/cpu_allocator.h"
#include "renderer/postprocess/fxaa_rhi_pass.h"
#include "renderer/render_graph/render_graph.h"
#include "renderer/renderer_common.h"

#include <array>
#include <cmath>
#include <memory>

namespace arp::renderer {

class FxaaRenderer final {
public:
    static constexpr std::uint32_t kFxaaDescriptorSetSlots = 2u;

    explicit FxaaRenderer(rhi::GpuDevice& device) : device_(device) {}

    RendererResult create(const FxaaRendererDesc& desc) { return createImpl(desc, nullptr); }

    // Prepared failures leave the current renderer and GPU untouched. Source
    // acquisition belongs to the caller; this overload never uses cold IO.
    RendererResult create(
        const FxaaRendererDesc& desc, const ShaderPackagePreparationDesc& preparation)
    {
        const auto validated =
            detail::validateRendererCreateDesc(desc.shaderPath, desc.colorFormat, desc.extent);
        if (!validated.success)
            return validated;
        rhi::ShaderPackageDesc candidate;
        const auto prepared = detail::prepareGraphicsShaderPackage(candidate,
            "FxaaRhi",
            desc.shaderPath,
            sizeof(FxaaPushConstants),
            preparation,
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
        if (!prepared.success)
            return prepared;
        return createImpl(desc, &candidate);
    }

private:
    RendererResult createImpl(
        const FxaaRendererDesc& desc, const rhi::ShaderPackageDesc* preparedPackage)
    {
        reset();
        auto result = [&]() -> RendererResult {
            const auto validated =
                detail::validateRendererCreateDesc(desc.shaderPath, desc.colorFormat, desc.extent);
            if (!validated.success) {
                return validated;
            }

            auto layoutDesc = fxaaPipelineLayoutDesc("FxaaInputSet");
            auto objectCreation0 = device_.createPipelineLayout(layoutDesc);
            if (!objectCreation0)
                return RendererResult{false, objectCreation0.status().diagnosticId()};
            pipelineLayout_ = std::move(objectCreation0).takeValue();

            shaderPackage_ = preparedPackage
                ? *preparedPackage
                : detail::makeGraphicsShaderPackage(
                      "FxaaRhi", desc.shaderPath, sizeof(FxaaPushConstants));
            const auto reflectionHydration =
                detail::validateGeneratedReflectionHydration(shaderPackage_);
            if (!reflectionHydration.success) {
                return reflectionHydration;
            }
            for (const auto& binding : layoutDesc.descriptorLayouts.front().bindings) {
                shaderPackage_.reflection.descriptorBindings.push_back(
                    rhi::makeShaderReflectionBinding(kFxaaInputSetIndex, binding));
            }
            const auto shaderValidation = rhi::validateShaderPackage(shaderPackage_);
            if (!shaderValidation.success) {
                return RendererResult{false, shaderValidation.diagnostics};
            }

            auto pipelineDesc = detail::makeRenderPipelineDesc(
                "FxaaRhiPipeline", *pipelineLayout_, shaderPackage_, desc.colorFormat, desc.extent);
            useDynamicRasterViewport(pipelineDesc);
            auto objectCreation1 = device_.createRenderPipeline(pipelineDesc);
            if (!objectCreation1)
                return RendererResult{false, objectCreation1.status().diagnosticId()};
            pipeline_ = std::move(objectCreation1).takeValue();

            auto objectCreation2 = device_.createDescriptorArena({
                "FxaaDescriptorArena",
                kFxaaDescriptorSetSlots,
                kFxaaDescriptorSetSlots * 2u,
            });
            if (!objectCreation2)
                return RendererResult{false, objectCreation2.status().diagnosticId()};
            descriptorArena_ = std::move(objectCreation2).takeValue();
            for (std::uint32_t slot = 0; slot < kFxaaDescriptorSetSlots; ++slot) {
                auto descriptorCreation0 = descriptorArena_->allocateDescriptorSet({
                    "FxaaInputSet",
                    layoutDesc.descriptorLayouts[0],
                });
                if (!descriptorCreation0)
                    return RendererResult{false, descriptorCreation0.status().diagnosticId()};
                descriptorSets_[slot] = std::move(descriptorCreation0).takeValue();
            }
            auto samplerCreation = device_.createSampler({
                "FxaaLinearClamp",
                rhi::SamplerFilter::Linear,
                rhi::SamplerFilter::Linear,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::SamplerAddressMode::ClampToEdge,
            });
            if (!samplerCreation)
                return {false, samplerCreation.status().diagnosticId()};
            sampler_ = std::move(samplerCreation).takeValue();
            colorFormat_ = desc.colorFormat;

            return RendererResult{true, ""};
        }();
        if (!result.success)
            reset();
        return result;
    }

public:
    // Bind persistent inputs at setup. A slot must not be rebound until the
    // graph submission using it completes; keep this renderer alive through execution.
    RendererResult prepareInput(std::uint32_t slot, rhi::GpuTexture& source)
    {
        if ((source.desc().usage & rhi::TextureUsage::Sampled) == rhi::TextureUsage::None)
            return {false, "FXAA-INPUT-USAGE"};
        return ensureInputDescriptor(source, slot);
    }

    RendererResult addPass(render_graph::FrameGraph& graph,
        render_graph::TextureHandle input,
        render_graph::TextureHandle output,
        std::uint32_t slot,
        FxaaSettings settings = {})
    {
        if (!settings.enabled || !std::isfinite(settings.contrastThreshold)
            || settings.contrastThreshold < 0 || settings.contrastThreshold > 1)
            return {false, "FXAA-SETTINGS"};
        auto& source = graph.texture(input);
        auto& target = graph.texture(output);
        if (source.id() == target.id())
            return {false, "FXAA-TARGET-ALIAS"};
        if (!pipeline_ || slot >= kFxaaDescriptorSetSlots || !inputViews_[slot]
            || boundInputColors_[slot] != source.id())
            return {false, "FXAA-INPUT-NOT-PREPARED"};
        if (target.desc().format != colorFormat_
            || (target.desc().usage & rhi::TextureUsage::RenderAttachment)
                == rhi::TextureUsage::None)
            return {false, "FXAA-OUTPUT-TARGET"};
        settings.inputUvYTransform =
            rhi::semantics::textureUvYTransformForBackend(device_.backend());
        const FxaaRhiDrawDesc draw{source,
            target,
            *pipeline_,
            *descriptorSets_[slot],
            buildFxaaPushConstants(detail::extent2D(source.desc().extent), settings),
            true};
        if (auto valid = validateFxaaDrawDesc(draw); !valid.success)
            return valid;
        graph.addPass("Fxaa")
            .access(input,
                {rhi::ResourceState::ShaderRead,
                    rhi::PipelineStage::FragmentShader,
                    rhi::ResourceAccess::ShaderRead},
                rhi::defaultTextureSubresourceRange(source.desc()))
            .writeAttachment(output,
                rhi::ResourceState::ColorAttachment,
                rhi::LoadOp::DontCare,
                rhi::StoreOp::Store)
            .executeRenderPass([this, slot, draw](render_graph::RenderPassContext& context) {
                if (!pipeline_ || !inputViews_[slot]
                    || boundInputColors_[slot] != draw.inputColor.id()
                    || pipeline_.get() != &draw.pipeline
                    || descriptorSets_[slot].get() != &draw.descriptorSet)
                    throw core::DiagnosticError("FXAA-INPUT-NOT-PREPARED");
                const auto result = recordFxaaDraw(context.renderPass(), draw);
                if (!result.success)
                    throw core::DiagnosticError(result.diagnostics.c_str());
            });
        return {true, {}};
    }

    RendererResult drawFrame(const RenderFrameContext& frame,
        rhi::GpuTexture& sourceColor,
        const FxaaSettings& settings = {})
    {
        rhi::CommandEncoderDesc recording{"FxaaRenderer"};
        recording.maxVertexBufferSlots = 0u;
        // One input transition; begin/end, pipeline/viewport/scissor,
        // descriptor, push and fullscreen draw.
        recording.maxRecordedCommandCount = 9u;
        recording.maxDescriptorStorageBytes = 0u;
        if (device_.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
            recording.maxResourceOwners = 5u; // Output, pipeline, input view/parent, sampler.
        auto objectCreation3 = device_.createCommandEncoder(recording);
        if (!objectCreation3)
            return RendererResult{false, objectCreation3.status().diagnosticId()};
        auto encoder = std::move(objectCreation3).takeValue();
        std::uint32_t slot = 0;
        const auto prepared = prepareFrame(frame, sourceColor, slot);
        if (!prepared.success) {
            return prepared;
        }

        const auto recorded = recordFxaaPass(*encoder,
            FxaaRhiDrawDesc{
                sourceColor,
                *frame.colorTexture,
                *pipeline_,
                *descriptorSets_[slot],
                buildFxaaPushConstants(detail::extent2D(sourceColor.desc().extent), settings),
                true,
            });
        if (!recorded.success) {
            return recorded;
        }
        return detail::submitEncodedFrame(device_, std::move(encoder));
    }

    RendererResult recordPass(render_graph::RenderContext& context,
        const RenderFrameContext& frame,
        rhi::GpuTexture& sourceColor,
        const FxaaSettings& settings = {})
    {
        std::uint32_t slot = 0;
        const auto prepared = prepareFrame(frame, sourceColor, slot);
        if (!prepared.success) {
            return prepared;
        }

        return recordFxaaPass(context.commands(),
            FxaaRhiDrawDesc{
                sourceColor,
                *frame.colorTexture,
                *pipeline_,
                *descriptorSets_[slot],
                buildFxaaPushConstants(detail::extent2D(sourceColor.desc().extent), settings),
                true,
            },
            false); // FrameGraph owns input transitions.
    }

    const rhi::RenderPipeline* graphicsPipeline() const { return pipeline_.get(); }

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
        for (auto& inputView : inputViews_) {
            inputView.reset();
        }
        for (auto& boundInputColor : boundInputColors_) {
            boundInputColor = {};
        }
    }

    RendererResult ensureInputDescriptor(rhi::GpuTexture& sourceColor, std::uint32_t slot)
    {
        if (slot >= kFxaaDescriptorSetSlots || !descriptorSets_[slot] || !sampler_) {
            return RendererResult{false, "FXAA RHI descriptor set is not ready"};
        }
        if (boundInputColors_[slot] == sourceColor.id()) {
            return RendererResult{true, ""};
        }

        auto textureCreation0 = device_.createTextureView(sourceColor,
            {
                "FxaaSceneColorInput",
                sourceColor.desc().format,
                rhi::TextureUsage::Sampled,
            });
        if (!textureCreation0)
            return RendererResult{false, textureCreation0.status().diagnosticId()};
        auto nextInputView = std::move(textureCreation0).takeValue();
        boundInputColors_[slot] = {};
        const auto textureWritten = descriptorSets_[slot]->write({
            0,
            rhi::DescriptorType::SampledTexture,
            nextInputView->id(),
            rhi::DescriptorResourceKind::TextureView,
        });
        if (!textureWritten.success) {
            return RendererResult{false, textureWritten.diagnostics};
        }
        const auto samplerWritten = descriptorSets_[slot]->write({
            1,
            rhi::DescriptorType::Sampler,
            sampler_->id(),
            rhi::DescriptorResourceKind::Sampler,
        });
        if (!samplerWritten.success) {
            return RendererResult{false, samplerWritten.diagnostics};
        }
        inputViews_[slot] = std::move(nextInputView);
        boundInputColors_[slot] = sourceColor.id();
        return RendererResult{true, ""};
    }

    RendererResult prepareFrame(
        const RenderFrameContext& frame, rhi::GpuTexture& sourceColor, std::uint32_t& slot)
    {
        if (!pipeline_) {
            return RendererResult{false, "FXAA RHI renderer is not ready"};
        }

        const auto frameValid = detail::validateFrameTarget(frame);
        if (!frameValid.success) {
            return frameValid;
        }
        slot = frame.frame.frameIndex % kFxaaDescriptorSetSlots;
        const auto descriptorReady = ensureInputDescriptor(sourceColor, slot);
        if (!descriptorReady.success) {
            return descriptorReady;
        }
        return RendererResult{true, ""};
    }

    rhi::GpuDevice& device_;
    rhi::TextureFormat colorFormat_ = rhi::TextureFormat::Unknown;
    rhi::ShaderPackageDesc shaderPackage_;
    arp::core::UniquePtr<rhi::PipelineLayout> pipelineLayout_;
    arp::core::UniquePtr<rhi::RenderPipeline> pipeline_;
    arp::core::UniquePtr<rhi::DescriptorArena> descriptorArena_;
    std::array<arp::core::UniquePtr<rhi::DescriptorSet>, kFxaaDescriptorSetSlots> descriptorSets_;
    arp::core::UniquePtr<rhi::GpuSampler> sampler_;
    std::array<arp::core::UniquePtr<rhi::GpuTextureView>, kFxaaDescriptorSetSlots> inputViews_;
    std::array<rhi::GpuResourceId, kFxaaDescriptorSetSlots> boundInputColors_;
};

} // namespace arp::renderer
