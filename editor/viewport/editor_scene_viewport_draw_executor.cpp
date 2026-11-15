#include "editor/viewport/editor_scene_viewport_draw_executor.h"

#include "editor/viewport/editor_scene_viewport_surface_profile.h"

#include <limits>

namespace arp::editor {
namespace {

EditorSceneViewportDrawExecutionResult fail(const char* message)
{
    EditorSceneViewportDrawExecutionResult result;
    result.diagnostics = message;
    return result;
}

bool validViewport(const EditorSceneViewportRect& viewport, const rhi::GpuTexture& color)
{
    const auto extent = color.desc().extent;
    return viewport.width > 0u && viewport.height > 0u && viewport.x <= extent.width
        && viewport.y <= extent.height && viewport.width <= extent.width - viewport.x
        && viewport.height <= extent.height - viewport.y
        && viewport.width <= static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max())
        && viewport.height <= static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max());
}

} // namespace

EditorSceneViewportDrawExecutionResult recordEditorSceneViewportPass(rhi::GpuDevice& device,
    rhi::RenderPipeline& pipeline,
    rhi::GpuTexture& colorTarget,
    rhi::GpuTexture& depthTarget,
    const EditorSceneViewportRect& viewport,
    const core::pmr::Vector<EditorSceneViewportDrawItemSubmission>& items,
    const EditorSceneViewportDrawBudget budget,
    const bool preserveAttachments)
{
    if (device.backend() == rhi::Backend::Null)
        return fail("ARP-EDITOR-VIEWPORT-NULL-RECORDING-ONLY");
    if (items.empty())
        return fail("ARP-EDITOR-VIEWPORT-DRAW-LIST-EMPTY");
    if (budget.maxDrawCalls == 0u)
        return fail("ARP-EDITOR-VIEWPORT-DRAW-BUDGET-INVALID");
    if (!validViewport(viewport, colorTarget))
        return fail("ARP-EDITOR-VIEWPORT-RECT-OUT-OF-BOUNDS");
    const auto colorExtent = colorTarget.desc().extent;
    const auto depthExtent = depthTarget.desc().extent;
    if (depthExtent.width != colorExtent.width || depthExtent.height != colorExtent.height
        || depthExtent.depth != colorExtent.depth
        || !EditorSceneViewportSurfaceProfile{colorTarget.desc().format, depthTarget.desc().format}
            .valid()
        || colorTarget.desc().sampleCount != 1u || depthTarget.desc().sampleCount != 1u) {
        return fail("ARP-EDITOR-VIEWPORT-ATTACHMENT-CONTRACT-MISMATCH");
    }
    const auto colorRequiredUsage =
        rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled;
    const auto depthRequiredUsage = rhi::TextureUsage::RenderAttachment;
    if ((colorTarget.desc().usage & colorRequiredUsage) != colorRequiredUsage
        || (depthTarget.desc().usage & depthRequiredUsage) != depthRequiredUsage) {
        return fail("ARP-EDITOR-VIEWPORT-ATTACHMENT-USAGE-MISMATCH");
    }
    std::uint64_t plannedDrawCount = 0u;
    // Two initial transitions, begin/end, pipeline/viewport/scissor and the
    // final sampled transition. Each item binds vertex/index/material once.
    std::uint64_t plannedCommands = 8u;
    std::uint64_t plannedOwners = 3u; // Color, depth and pipeline.
    for (const auto& item : items) {
        if (item.mesh == nullptr || !item.mesh->validForIndexedDraw()
            || item.materialSet == nullptr) {
            return fail("ARP-EDITOR-VIEWPORT-DRAW-ITEM-INCOMPLETE");
        }
        if (item.mesh->submeshCount() > budget.maxDrawCalls - plannedDrawCount)
            return fail("ARP-EDITOR-VIEWPORT-DRAW-BUDGET-EXCEEDED");
        plannedDrawCount += item.mesh->submeshCount();
        plannedCommands += 3u + 2u * item.mesh->submeshCount();
        std::uint64_t descriptorOwners = 0u;
        for (const auto& binding : item.materialSet->layout().bindings) {
            const bool texture = binding.type == rhi::DescriptorType::SampledTexture
                || binding.type == rhi::DescriptorType::StorageTexture
                || binding.type == rhi::DescriptorType::InputAttachment;
            descriptorOwners += std::uint64_t{binding.arrayCount} * (texture ? 2u : 1u);
            if (descriptorOwners > UINT32_MAX)
                return fail("ARP-EDITOR-VIEWPORT-RECORDING-BUDGET-RANGE");
        }
        // Native descriptor storage may retain one aggregate owner; Null
        // models individual elements, including a texture view's parent.
        plannedOwners += 2u + (descriptorOwners ? descriptorOwners : 1u);
        if (plannedCommands > UINT32_MAX || plannedOwners > UINT32_MAX)
            return fail("ARP-EDITOR-VIEWPORT-RECORDING-BUDGET-RANGE");
        for (std::size_t section = 0u; section < item.mesh->submeshCount(); ++section) {
            const auto& submesh = item.mesh->submesh(section);
            if (submesh.indexCount == 0u || submesh.firstIndex > item.mesh->indexCount()
                || submesh.indexCount > item.mesh->indexCount() - submesh.firstIndex)
                return fail("ARP-EDITOR-VIEWPORT-SUBMESH-RANGE-INVALID");
        }
    }

    rhi::CommandEncoderDesc commands{"EditorSceneViewport"};
    commands.maxVertexBufferSlots = 1u;
    commands.maxRecordedCommandCount = static_cast<std::uint32_t>(plannedCommands);
    commands.maxDescriptorStorageBytes = 0u;
    if (device.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
        commands.maxResourceOwners = static_cast<std::uint32_t>(plannedOwners);
    // Each planned section can consume at most one buffer/revision pair.
    // The existing draw budget has already bounded plannedDrawCount to uint32.
    commands.maxIndexContentObservations = static_cast<std::uint32_t>(plannedDrawCount);
    commands.maxIndexContentMetadataBytes =
        rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(
            commands.maxIndexContentObservations);
    auto objectCreation0 = device.createCommandEncoder(commands);
    if (!objectCreation0)
        return fail(objectCreation0.status().diagnosticId());
    auto encoder = std::move(objectCreation0).takeValue();
    if (colorTarget.state() != rhi::ResourceState::ColorAttachment) {
        const auto transitioned = encoder->transition(
            colorTarget, colorTarget.state(), rhi::ResourceState::ColorAttachment);
        if (!transitioned.ok())
            return fail(transitioned.status().diagnosticId());
    }
    if (depthTarget.state() != rhi::ResourceState::DepthAttachment) {
        const auto transitioned = encoder->transition(
            depthTarget, depthTarget.state(), rhi::ResourceState::DepthAttachment);
        if (!transitioned.ok())
            return fail(transitioned.status().diagnosticId());
    }

    rhi::RenderPassDesc passDesc;
    passDesc.label = "EditorSceneViewport";
    passDesc.colorTargetName = colorTarget.desc().label;
    passDesc.colorAttachments.push_back({"EditorSceneViewportColor",
        colorTarget.id(),
        colorTarget.desc().format,
        preserveAttachments ? rhi::LoadOp::Load : rhi::LoadOp::Clear,
        rhi::StoreOp::Store});
    passDesc.colorAttachments.back().clearColor = {0.075f, 0.09f, 0.12f, 1.0f};
    passDesc.hasDepthStencilAttachment = true;
    passDesc.depthStencilAttachment = {"EditorSceneViewportDepth",
        depthTarget.id(),
        depthTarget.desc().format,
        preserveAttachments ? rhi::LoadOp::Load : rhi::LoadOp::Clear,
        rhi::StoreOp::Store,
        rhi::LoadOp::DontCare,
        rhi::StoreOp::DontCare,
        1.0f,
        0u,
        false,
        false};
    auto pass = encoder->beginRenderPass(passDesc);
    if (!pass)
        return fail(pass.status().diagnosticId());

    const auto pipelineResult = pass.value()->setPipeline(pipeline);
    if (!pipelineResult.ok()) {
        pass.value()->end();
        return fail(pipelineResult.status().diagnosticId());
    }
    const rhi::ViewportState rasterViewport{static_cast<float>(viewport.x),
        static_cast<float>(viewport.y),
        static_cast<float>(viewport.width),
        static_cast<float>(viewport.height),
        0.0f,
        1.0f};
    const auto viewportResult = pass.value()->setViewport(rasterViewport);
    if (!viewportResult.ok()) {
        pass.value()->end();
        return fail(viewportResult.status().diagnosticId());
    }
    const rhi::ScissorState scissor{static_cast<std::int32_t>(viewport.x),
        static_cast<std::int32_t>(viewport.y),
        viewport.width,
        viewport.height};
    const auto scissorResult = pass.value()->setScissor(scissor);
    if (!scissorResult.ok()) {
        pass.value()->end();
        return fail(scissorResult.status().diagnosticId());
    }

    EditorSceneViewportDrawExecutionResult result;
    for (const auto& item : items) {
        const auto vertexResult = pass.value()->bindVertexBuffer(0u, item.mesh->vertexBuffer(), 0u);
        if (!vertexResult.ok()) {
            pass.value()->end();
            return fail(vertexResult.status().diagnosticId());
        }
        const auto indexResult =
            pass.value()->bindIndexBuffer(item.mesh->indexBuffer(), rhi::IndexFormat::Uint32, 0u);
        if (!indexResult.ok()) {
            pass.value()->end();
            return fail(indexResult.status().diagnosticId());
        }
        const auto descriptorResult =
            pass.value()->bindDescriptorSet(item.materialSetIndex, *item.materialSet);
        if (!descriptorResult.ok()) {
            pass.value()->end();
            return fail(descriptorResult.status().diagnosticId());
        }

        const auto push = buildEditorSceneViewportPbrPush(item);
        for (std::size_t submeshIndex = 0u; submeshIndex < item.mesh->submeshCount();
            ++submeshIndex) {
            const auto& submesh = item.mesh->submesh(submeshIndex);
            const auto pushResult = pass.value()->pushConstants(
                rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0u, sizeof(push), &push);
            if (!pushResult.ok()) {
                pass.value()->end();
                return fail(pushResult.status().diagnosticId());
            }
            const auto drawResult =
                pass.value()->drawIndexed(submesh.indexCount, 1u, submesh.firstIndex, 0, 0u);
            if (!drawResult.ok()) {
                pass.value()->end();
                return fail(drawResult.status().diagnosticId());
            }
            ++result.drawCount;
        }
    }
    const auto endResult = pass.value()->end();
    if (!endResult.ok())
        return fail(endResult.status().diagnosticId());
    if (colorTarget.state() != rhi::ResourceState::ShaderRead) {
        const auto transitioned =
            encoder->transition(colorTarget, colorTarget.state(), rhi::ResourceState::ShaderRead);
        if (!transitioned.ok())
            return fail(transitioned.status().diagnosticId());
    }
    auto finished = encoder->finish();
    if (!finished)
        return fail(finished.status().diagnosticId());
    result.commandBuffer = std::move(finished).takeValue();
    return result;
}

} // namespace arp::editor
