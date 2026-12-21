#pragma once

#include "renderer/postprocess/fxaa_draw_plan.h"
#include "renderer/raster_viewport.h"
#include "renderer/renderer_result.h"
#include "rhi/gpu_commands.h"
#include "rhi/gpu_descriptors.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/gpu_resources.h"

namespace arp::renderer {

inline constexpr uint32_t kFxaaPushConstantSetIndex = 0u;
inline constexpr uint32_t kFxaaInputSetIndex = 1u;

inline rhi::PipelineLayoutDesc fxaaPipelineLayoutDesc(
    const std::pmr::string& inputLayoutName = "FxaaInputSet")
{
    rhi::PipelineLayoutDesc desc;
    desc.descriptorLayouts.push_back({
        inputLayoutName,
        {
            {0, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment},
            {1, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment},
        },
    });
    desc.descriptorSets.push_back({kFxaaInputSetIndex, inputLayoutName});
    desc.pushConstantRanges.push_back({
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
        0,
        sizeof(FxaaPushConstants),
    });
    return desc;
}

struct FxaaRhiDrawDesc {
    rhi::GpuTexture& inputColor;
    rhi::GpuTexture& outputColor;
    rhi::RenderPipeline& pipeline;
    rhi::DescriptorSet& descriptorSet;
    FxaaPushConstants pushConstants;
    bool dynamicViewportScissor = false;
};

inline RendererResult validateFxaaDrawDesc(const FxaaRhiDrawDesc& desc)
{
    const auto inputExtent = desc.inputColor.desc().extent;
    const auto outputExtent = desc.outputColor.desc().extent;
    if (inputExtent.width == 0 || inputExtent.height == 0) {
        return RendererResult{false, "FXAA input extent is invalid"};
    }
    // The fullscreen triangle samples normalized UVs, so an output target may
    // be a different resolution (for example, half-resolution DDGI resolve
    // upscaled into the swapchain). The push constants retain the input
    // texel size used by the FXAA neighborhood taps.
    if (outputExtent.width == 0 || outputExtent.height == 0) {
        return RendererResult{false, "FXAA output extent is invalid"};
    }
    if ((desc.inputColor.desc().usage & rhi::TextureUsage::Sampled) == rhi::TextureUsage::None) {
        return RendererResult{false, "FXAA input texture must be sampled"};
    }

    return RendererResult{true, ""};
}

inline RendererResult recordFxaaDraw(rhi::RenderPassEncoder& pass, const FxaaRhiDrawDesc& desc)
{
    const auto pipeline = desc.dynamicViewportScissor
        ? bindRasterPipeline(pass,
              desc.pipeline,
              {desc.outputColor.desc().extent.width, desc.outputColor.desc().extent.height})
        : pass.setPipeline(desc.pipeline);
    if (!pipeline.ok()) {
        return RendererResult{false,
            arp::core::pmr::String(
                pipeline.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    }
    const auto descriptor = pass.bindDescriptorSet(kFxaaInputSetIndex, desc.descriptorSet);
    if (!descriptor.ok()) {
        return RendererResult{false,
            arp::core::pmr::String(
                descriptor.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    }
    const auto push = pass.pushConstants(rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
        0,
        sizeof(FxaaPushConstants),
        &desc.pushConstants);
    if (!push.ok()) {
        return RendererResult{false,
            arp::core::pmr::String(
                push.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    }
    const auto draw = pass.draw(3, 1, 0, 0);
    if (!draw.ok()) {
        return RendererResult{false,
            arp::core::pmr::String(
                draw.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    }
    return {true, {}};
}

// FrameGraph owns its input transitions; standalone recording owns them here.
inline RendererResult recordFxaaPass(
    rhi::CommandEncoder& encoder, const FxaaRhiDrawDesc& desc, bool transitionInputs = true)
{
    const auto validated = validateFxaaDrawDesc(desc);
    if (!validated.success) {
        return validated;
    }

    if (transitionInputs && desc.inputColor.state() != rhi::ResourceState::ShaderRead) {
        const auto transition = encoder.transition(
            desc.inputColor, desc.inputColor.state(), rhi::ResourceState::ShaderRead);
        if (!transition.ok())
            return RendererResult{false, transition.status().diagnosticId()};
    }

    rhi::RenderPassDesc passDesc;
    passDesc.label = "Fxaa";
    passDesc.colorTargetName = desc.outputColor.desc().label;
    passDesc.colorAttachments.push_back({
        "FxaaColor",
        desc.outputColor.id(),
        desc.outputColor.desc().format,
        rhi::LoadOp::DontCare,
        rhi::StoreOp::Store,
    });
    auto pass = encoder.beginRenderPass(passDesc);
    if (!pass) {
        return RendererResult{false,
            arp::core::pmr::String(
                pass.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    }
    const auto recorded = recordFxaaDraw(*pass.value(), desc);
    const auto end = pass.value()->end();
    if (!recorded.success)
        return recorded;
    return RendererResult{end.ok(),
        core::pmr::String(end.status().diagnosticIdView(), &core::defaultCpuMemoryResource())};
}

} // namespace arp::renderer
