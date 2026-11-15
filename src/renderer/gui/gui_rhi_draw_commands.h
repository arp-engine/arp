#pragma once

#include "core/container/array_view.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/gui/gui_draw_plan.h"
#include "renderer/renderer_result.h"
#include "rhi/gpu_commands.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/gpu_resources.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace arp::renderer {

namespace detail {

// Generated gui_overlay AtomicFullBlockPush/1 declares this complete union.
inline const auto kGuiOverlayPushStages = rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment;

inline rhi::DescriptorLayoutDesc guiAtlasDescriptorLayout()
{
    return {
        "GuiAtlasSet",
        {
            {
                0,
                rhi::DescriptorType::SampledTexture,
                rhi::ShaderStage::Fragment,
                1,
                false,
                false,
                true,
                rhi::TextureViewDimension::Texture2D,
            },
            {
                1,
                rhi::DescriptorType::Sampler,
                rhi::ShaderStage::Fragment,
            },
        },
    };
}

} // namespace detail

struct GuiExternalTextureSetBinding {
    arp::core::pmr::String resourceId{&arp::core::defaultCpuMemoryResource()};
    const rhi::DescriptorSet* descriptorSet = nullptr;
};

inline constexpr std::uint32_t kGuiQuadIndexCount = 6u;

struct GuiRhiDrawDesc {
    rhi::GpuTexture& colorTarget;
    const rhi::RenderPipeline& pipeline;
    const GuiDrawPlan& drawPlan;
    const rhi::GpuBuffer* indexBuffer = nullptr;
    const rhi::DescriptorSet* atlasDescriptorSet = nullptr;
    // Borrowed for synchronous recording only. Descriptor/native custody is
    // captured by the RHI binding operations, independently of this view.
    core::ArrayView<GuiExternalTextureSetBinding> externalTextureSets;
};

inline RendererResult recordGuiRhiDrawPlan(rhi::CommandEncoder& encoder, const GuiRhiDrawDesc& desc)
{
    const auto fail = [](std::string_view diagnostic) {
        return RendererResult{
            false, core::pmr::String(diagnostic, &core::defaultCpuMemoryResource())};
    };
    if (desc.colorTarget.allocation().nativeHandleExposed
        || desc.pipeline.nativeHandleExposedToUpperLayer()) {
        return fail("GUI RHI draw path rejected native handle exposure");
    }
    if (!desc.drawPlan.success) {
        return fail(desc.drawPlan.diagnostics.empty()
                ? std::string_view("GUI draw plan is empty")
                : std::string_view(desc.drawPlan.diagnostics));
    }
    if (desc.drawPlan.commands.empty()) {
        return fail("GUI draw plan is empty");
    }
    if (desc.drawPlan.commands.size() > std::numeric_limits<std::uint32_t>::max()) {
        return fail("GUI RHI draw command count exceeds renderer capacity");
    }
    if (!desc.atlasDescriptorSet
        && std::any_of(
            desc.drawPlan.commands.begin(), desc.drawPlan.commands.end(), [](const auto& command) {
                return command.textured && !command.externalTexture;
            })) {
        return fail("GUI RHI draw path requires a descriptor-backed atlas set");
    }
    if (!desc.indexBuffer) {
        return fail("GUI RHI draw path requires an explicit quad index buffer");
    }
    for (std::size_t index = 0u; index < desc.externalTextureSets.size(); ++index) {
        const auto& binding = desc.externalTextureSets[index];
        if (binding.resourceId.empty() || binding.descriptorSet == nullptr) {
            return fail(
                "GUI external texture binding requires an identity and compatible atlas descriptor set");
        }
        for (std::size_t previous = 0u; previous < index; ++previous) {
            if (desc.externalTextureSets[previous].resourceId == binding.resourceId) {
                return fail("GUI external texture resource identity is duplicated");
            }
        }
    }
    for (const auto& command : desc.drawPlan.commands) {
        if (!command.externalTexture)
            continue;
        const auto binding = std::find_if(desc.externalTextureSets.begin(),
            desc.externalTextureSets.end(),
            [&](const auto& binding) {
                return binding.resourceId == command.textureResourceId;
            });
        if (binding == desc.externalTextureSets.end()) {
            return fail("GUI external texture command has no unique descriptor binding");
        }
    }

    // Consume the selected pipeline's frozen reflection. Publications may
    // declare VS or the full VS/FS block; the layout covers both, while a
    // push request must match the actual reflected consumers.
    const auto pushStages = rhi::parseShaderReflectionPushConstantStages(
        desc.pipeline.shaderReflection().pushConstantStages);
    if (!pushStages || *pushStages == rhi::ShaderStage::None)
        return fail("GUI push constants require generated stage visibility");

    rhi::RenderPassDesc passDesc;
    passDesc.label = "Gui";
    passDesc.colorTargetName = desc.colorTarget.desc().label;
    passDesc.colorAttachments.reserve(1);
    passDesc.colorAttachments.push_back({
        "GuiColor",
        desc.colorTarget.id(),
        desc.colorTarget.desc().format,
        rhi::LoadOp::Load,
        rhi::StoreOp::Store,
    });

    auto pass = encoder.beginRenderPass(passDesc);
    if (!pass) {
        return fail(pass.status().diagnosticIdView());
    }

    const auto pipelineResult = pass.value()->setPipeline(desc.pipeline);
    if (!pipelineResult.ok()) {
        return fail(pipelineResult.status().diagnosticIdView());
    }
    // Per-command constants use push constants. The atlas is the only
    // descriptor set consumed by the overlay shader, at its explicit set 1.
    const rhi::DescriptorSet* activeTextureSet = nullptr;
    if (desc.atlasDescriptorSet) {
        const auto descriptorResult = pass.value()->bindDescriptorSet(1, *desc.atlasDescriptorSet);
        if (!descriptorResult.ok()) {
            return fail(descriptorResult.status().diagnosticIdView());
        }
        activeTextureSet = desc.atlasDescriptorSet;
    }
    const auto indexBound =
        pass.value()->bindIndexBuffer(*desc.indexBuffer, rhi::IndexFormat::Uint32, 0u);
    if (!indexBound.ok()) {
        return fail(indexBound.status().diagnosticIdView());
    }

    const auto pushConstantBytes =
        static_cast<std::uint32_t>(desc.drawPlan.pushConstantSizeBytes());
    for (const auto& command : desc.drawPlan.commands) {
        const rhi::DescriptorSet* textureSet = desc.atlasDescriptorSet;
        if (command.externalTexture) {
            const auto binding = std::find_if(desc.externalTextureSets.begin(),
                desc.externalTextureSets.end(),
                [&](const auto& entry) {
                    return entry.resourceId == command.textureResourceId;
                });
            textureSet = binding->descriptorSet;
        }
        if (textureSet != nullptr && command.textured && textureSet != activeTextureSet) {
            const auto descriptorResult = pass.value()->bindDescriptorSet(1, *textureSet);
            if (!descriptorResult.ok()) {
                return fail(descriptorResult.status().diagnosticIdView());
            }
            activeTextureSet = textureSet;
        }
        const auto pushResult =
            pass.value()->pushConstants(*pushStages, 0, pushConstantBytes, &command.pushConstants);
        if (!pushResult.ok()) {
            return fail(pushResult.status().diagnosticIdView());
        }

        const auto drawResult = pass.value()->drawIndexed(
            kGuiQuadIndexCount, command.instanceCount, 0, 0, command.firstInstance);
        if (!drawResult.ok()) {
            return fail(drawResult.status().diagnosticIdView());
        }
    }

    const auto endResult = pass.value()->end();
    if (!endResult.ok()) {
        return fail(endResult.status().diagnosticIdView());
    }

    return RendererResult{true, ""};
}

} // namespace arp::renderer
