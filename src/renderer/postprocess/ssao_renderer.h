#pragma once

#include "core/memory/cpu_allocator.h"
#include "renderer/postprocess/ssao_rhi_pass.h"
#include "renderer/render_graph/render_graph.h"
#include "renderer/renderer_common.h"

#include <array>
#include <memory>

namespace arp::renderer {

class SsaoRenderer final {
public:
    static constexpr std::uint32_t kSsaoDescriptorSetSlots = 2u;

    explicit SsaoRenderer(rhi::GpuDevice& device) : device_(device) {}

    RendererResult create(const SsaoRendererDesc& desc) { return createImpl(desc, nullptr); }

    // Prepared failures leave the current renderer and GPU untouched. Source
    // acquisition belongs to the caller; this overload never uses cold IO.
    RendererResult create(
        const SsaoRendererDesc& desc, const ShaderPackagePreparationDesc& preparation)
    {
        const auto validated =
            detail::validateRendererCreateDesc(desc.shaderPath, desc.colorFormat, desc.extent);
        if (!validated.success)
            return validated;
        rhi::ShaderPackageDesc candidate;
        const auto prepared = detail::prepareGraphicsShaderPackage(candidate,
            "SsaoRhi",
            desc.shaderPath,
            sizeof(SsaoPushConstants),
            preparation,
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
        if (!prepared.success)
            return prepared;
        return createImpl(desc, &candidate);
    }

private:
    RendererResult createImpl(
        const SsaoRendererDesc& desc, const rhi::ShaderPackageDesc* preparedPackage)
    {
        reset();
        auto result = [&]() -> RendererResult {
            const auto validated =
                detail::validateRendererCreateDesc(desc.shaderPath, desc.colorFormat, desc.extent);
            if (!validated.success) {
                return validated;
            }

            auto layoutDesc = ssaoPipelineLayoutDesc("SsaoInputSet");
            auto objectCreation0 = device_.createPipelineLayout(layoutDesc);
            if (!objectCreation0)
                return RendererResult{false, objectCreation0.status().diagnosticId()};
            pipelineLayout_ = std::move(objectCreation0).takeValue();

            shaderPackage_ = preparedPackage
                ? *preparedPackage
                : detail::makeGraphicsShaderPackage(
                      "SsaoRhi", desc.shaderPath, sizeof(SsaoPushConstants));
            const auto reflectionHydration =
                detail::validateGeneratedReflectionHydration(shaderPackage_);
            if (!reflectionHydration.success) {
                return reflectionHydration;
            }
            for (const auto& binding : layoutDesc.descriptorLayouts.front().bindings) {
                shaderPackage_.reflection.descriptorBindings.push_back(
                    rhi::makeShaderReflectionBinding(kSsaoInputSetIndex, binding));
            }
            const auto shaderValidation = rhi::validateShaderPackage(shaderPackage_);
            if (!shaderValidation.success) {
                return RendererResult{false, shaderValidation.diagnostics};
            }

            auto pipelineDesc = detail::makeRenderPipelineDesc(
                "SsaoRhiPipeline", *pipelineLayout_, shaderPackage_, desc.colorFormat, desc.extent);
            useDynamicRasterViewport(pipelineDesc);
            auto objectCreation1 = device_.createRenderPipeline(pipelineDesc);
            if (!objectCreation1)
                return RendererResult{false, objectCreation1.status().diagnosticId()};
            pipeline_ = std::move(objectCreation1).takeValue();

            auto objectCreation2 = device_.createDescriptorArena({
                "SsaoDescriptorArena",
                kSsaoDescriptorSetSlots,
                kSsaoDescriptorSetSlots,
            });
            if (!objectCreation2)
                return RendererResult{false, objectCreation2.status().diagnosticId()};
            descriptorArena_ = std::move(objectCreation2).takeValue();
            for (std::uint32_t slot = 0; slot < kSsaoDescriptorSetSlots; ++slot) {
                auto descriptorCreation0 = descriptorArena_->allocateDescriptorSet({
                    "SsaoInputSet",
                    layoutDesc.descriptorLayouts[0],
                });
                if (!descriptorCreation0)
                    return RendererResult{false, descriptorCreation0.status().diagnosticId()};
                descriptorSets_[slot] = std::move(descriptorCreation0).takeValue();
            }
            return RendererResult{true, ""};
        }();
        if (!result.success)
            reset();
        return result;
    }

public:
    RendererResult drawFrame(const RenderFrameContext& frame,
        rhi::GpuTexture& sourceDepth,
        const SsaoSettings& settings = {})
    {
        rhi::CommandEncoderDesc recording{"SsaoRenderer"};
        recording.maxVertexBufferSlots = 0u;
        // One input transition and eight pass/bind/raster/push/draw commands.
        recording.maxRecordedCommandCount = 9u;
        recording.maxDescriptorStorageBytes = 0u;
        if (device_.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
            recording.maxResourceOwners = 4u; // Output, pipeline and depth view/parent.
        auto objectCreation3 = device_.createCommandEncoder(recording);
        if (!objectCreation3)
            return RendererResult{false, objectCreation3.status().diagnosticId()};
        auto encoder = std::move(objectCreation3).takeValue();
        std::uint32_t slot = 0;
        const auto prepared = prepareFrame(frame, sourceDepth, slot);
        if (!prepared.success) {
            return prepared;
        }

        const auto recorded = recordSsaoPass(*encoder,
            SsaoRhiDrawDesc{
                sourceDepth,
                *frame.colorTexture,
                *pipeline_,
                *descriptorSets_[slot],
                buildSsaoPushConstants(detail::extent2D(sourceDepth.desc().extent), settings),
                true,
            });
        if (!recorded.success) {
            return recorded;
        }
        return detail::submitEncodedFrame(device_, std::move(encoder));
    }

    RendererResult recordPass(render_graph::RenderContext& context,
        const RenderFrameContext& frame,
        rhi::GpuTexture& sourceDepth,
        const SsaoSettings& settings = {})
    {
        std::uint32_t slot = 0;
        const auto prepared = prepareFrame(frame, sourceDepth, slot);
        if (!prepared.success) {
            return prepared;
        }

        return recordSsaoPass(context.commands(),
            SsaoRhiDrawDesc{
                sourceDepth,
                *frame.colorTexture,
                *pipeline_,
                *descriptorSets_[slot],
                buildSsaoPushConstants(detail::extent2D(sourceDepth.desc().extent), settings),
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
        for (auto& inputView : depthInputViews_) {
            inputView.reset();
        }
        for (auto& boundInputDepth : boundInputDepths_) {
            boundInputDepth = {};
        }
    }

    RendererResult ensureInputDescriptor(rhi::GpuTexture& sourceDepth, std::uint32_t slot)
    {
        if (slot >= kSsaoDescriptorSetSlots || !descriptorSets_[slot]) {
            return RendererResult{false, "SSAO RHI descriptor set is not ready"};
        }
        if (boundInputDepths_[slot] == sourceDepth.id()) {
            return RendererResult{true, ""};
        }

        auto textureCreation0 = device_.createTextureView(sourceDepth,
            {
                "SsaoSceneDepthInput",
                sourceDepth.desc().format,
                rhi::TextureUsage::Sampled,
                rhi::TextureViewDimension::Texture2D,
                0u,
                1u,
                0u,
                1u,
                rhi::TextureAspect::Depth,
            });
        if (!textureCreation0)
            return RendererResult{false, textureCreation0.status().diagnosticId()};
        auto nextDepthInputView = std::move(textureCreation0).takeValue();
        boundInputDepths_[slot] = {};
        const auto depthWritten = descriptorSets_[slot]->write({
            0,
            rhi::DescriptorType::SampledTexture,
            nextDepthInputView->id(),
            rhi::DescriptorResourceKind::TextureView,
        });
        if (!depthWritten.success) {
            return RendererResult{false, depthWritten.diagnostics};
        }
        depthInputViews_[slot] = std::move(nextDepthInputView);
        boundInputDepths_[slot] = sourceDepth.id();
        return RendererResult{true, ""};
    }

    RendererResult prepareFrame(
        const RenderFrameContext& frame, rhi::GpuTexture& sourceDepth, std::uint32_t& slot)
    {
        if (!pipeline_) {
            return RendererResult{false, "SSAO RHI renderer is not ready"};
        }

        const auto frameValid = detail::validateFrameTarget(frame);
        if (!frameValid.success) {
            return frameValid;
        }
        slot = frame.frame.frameIndex % kSsaoDescriptorSetSlots;
        const auto descriptorReady = ensureInputDescriptor(sourceDepth, slot);
        if (!descriptorReady.success) {
            return descriptorReady;
        }
        return RendererResult{true, ""};
    }

    rhi::GpuDevice& device_;
    rhi::ShaderPackageDesc shaderPackage_;
    arp::core::UniquePtr<rhi::PipelineLayout> pipelineLayout_;
    arp::core::UniquePtr<rhi::RenderPipeline> pipeline_;
    arp::core::UniquePtr<rhi::DescriptorArena> descriptorArena_;
    std::array<arp::core::UniquePtr<rhi::DescriptorSet>, kSsaoDescriptorSetSlots> descriptorSets_;
    std::array<arp::core::UniquePtr<rhi::GpuTextureView>, kSsaoDescriptorSetSlots> depthInputViews_;
    std::array<rhi::GpuResourceId, kSsaoDescriptorSetSlots> boundInputDepths_;
};

} // namespace arp::renderer
