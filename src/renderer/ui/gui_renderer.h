#pragma once

#include "core/memory/cpu_allocator.h"
#include "renderer/gui/gui_draw_plan.h"
#include "renderer/gui/gui_rhi_draw_commands.h"
#include "renderer/materials/texture_upload.h"
#include "renderer/render_graph/render_graph.h"
#include "renderer/renderer_common.h"
#include "renderer/ui/gui_atlas_update_commands.h"
#include "renderer/ui/ui_glyph_atlas.h"
#include "rhi/frontend/transfer/cold_texture_initialization.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>

namespace arp::renderer {

namespace detail {

inline constexpr std::uint32_t kGuiRendererMaxDrawCommands = 16384u;
inline constexpr std::uint32_t kGuiQuadIndices[6]{0u, 1u, 2u, 3u, 4u, 5u};

inline rhi::PipelineLayoutDesc guiPipelineLayoutDesc()
{
    auto atlasLayout = guiAtlasDescriptorLayout();
    rhi::PipelineLayoutDesc desc;
    desc.descriptorLayouts.push_back(atlasLayout);
    desc.descriptorSets.push_back({1, atlasLayout.name});
    desc.pushConstantRanges.push_back({
        kGuiOverlayPushStages,
        0,
        sizeof(GuiPushConstants),
    });
    return desc;
}

inline void enableGuiAlphaBlend(rhi::RenderPipelineDesc& desc)
{
    rhi::ColorTargetState target;
    target.format = desc.colorFormat;
    target.blendEnabled = true;
    target.colorBlend = {
        rhi::BlendFactor::SrcAlpha,
        rhi::BlendFactor::OneMinusSrcAlpha,
        rhi::BlendOp::Add,
    };
    target.alphaBlend = {
        rhi::BlendFactor::One,
        rhi::BlendFactor::OneMinusSrcAlpha,
        rhi::BlendOp::Add,
    };
    target.writeMask = rhi::ColorWriteMask::All;
    desc.colorTargets.push_back(target);
}

} // namespace detail

enum class GuiAtlasInitialization { Queued, ColdComplete };

class GuiRenderer final : public UiRenderer {
public:
    explicit GuiRenderer(rhi::GpuDevice& device) : device_(device) {}

    RendererResult create(const GuiRendererDesc& desc) override
    {
        return create(desc, GuiAtlasInitialization::Queued);
    }

    RendererResult create(const GuiRendererDesc& desc, GuiAtlasInitialization initialization)
    {
        reset();
        atlasInitialization_ = initialization;
        const auto initialize = [&]() -> RendererResult {
            const auto validated =
                detail::validateRendererCreateDesc(desc.shaderPath, desc.colorFormat, desc.extent);
            if (!validated.success) {
                return validated;
            }
            if (desc.atlasUpdateOwned) {
                rhi::CommandEncoderDesc validation;
                if (const auto* id = detail::configureGuiAtlasUpdateCommands(
                        validation, 1u, false, desc.atlasUpdatePrototype, desc.atlasUpdateOwned))
                    return {false, id};
                const auto decision =
                    rhi::OwnedTransferCommandBatchContract::lowering(device_.backend(),
                        *desc.atlasUpdateOwned,
                        device_.capabilities().ownedTransferCommandBatch);
                if (!decision.executable)
                    return {false, decision.diagnostic};
            }
            if ((desc.atlasUpdatePrototype || desc.atlasUpdateOwned)
                && !desc.maxPendingAtlasUpdates)
                return {false, "GUI-ATLAS-PENDING-BUDGET"};
            if (!desc.shaderPublication.empty() || desc.preparedShaderArtifacts) {
                ShaderPackagePreparationDesc preparation;
                preparation.publication = std::filesystem::u8path(
                    desc.shaderPublication.begin(), desc.shaderPublication.end());
                preparation.prepared = desc.preparedShaderArtifacts;
                const auto prepared = detail::prepareGraphicsShaderPackage(shaderPackage_,
                    "GuiRhi",
                    desc.shaderPath,
                    sizeof(GuiPushConstants),
                    preparation);
                if (!prepared.success)
                    return prepared;
            } else {
                shaderPackage_ = detail::makeGraphicsShaderPackage(
                    "GuiRhi", desc.shaderPath, sizeof(GuiPushConstants));
            }
            const auto reflectionHydration =
                detail::validateGeneratedReflectionHydration(shaderPackage_);
            if (!reflectionHydration.success) {
                return reflectionHydration;
            }
            pendingAtlasUpdates_.reserve(desc.maxPendingAtlasUpdates);
            desc_ = desc;
            const auto layoutDesc = detail::guiPipelineLayoutDesc();
            auto objectCreation1 = device_.createPipelineLayout(layoutDesc);
            if (!objectCreation1)
                return RendererResult{false, objectCreation1.status().diagnosticId()};
            pipelineLayout_ = std::move(objectCreation1).takeValue();
            // The overlay consumes its atlas at set 1 and per-draw push
            // constants; WebGPU lowers the latter to its reserved group 3.
            shaderPackage_.reflection.descriptorBindings.push_back({
                1,
                0,
                rhi::DescriptorType::SampledTexture,
                rhi::ShaderStage::Fragment,
            });
            shaderPackage_.reflection.descriptorBindings.push_back({
                1,
                1,
                rhi::DescriptorType::Sampler,
                rhi::ShaderStage::Fragment,
            });
            const auto shaderValidation = rhi::validateShaderPackage(shaderPackage_);
            if (!shaderValidation.success) {
                return RendererResult{false, shaderValidation.diagnostics};
            }

            auto pipelineDesc = detail::makeRenderPipelineDesc(
                "GuiRhiPipeline", *pipelineLayout_, shaderPackage_, desc.colorFormat, desc.extent);
            detail::enableGuiAlphaBlend(pipelineDesc);
            auto objectCreation2 = device_.createRenderPipeline(pipelineDesc);
            if (!objectCreation2)
                return RendererResult{false, objectCreation2.status().diagnosticId()};
            pipeline_ = std::move(objectCreation2).takeValue();

            drawPlan_.commands.reserve(detail::kGuiRendererMaxDrawCommands);
            auto bufferCreation1 = device_.createBuffer({
                "GuiQuadIndices",
                sizeof(detail::kGuiQuadIndices),
                rhi::ResourceUsage::IndexBuffer | rhi::ResourceUsage::CopyDst,
                rhi::MemoryUsage::CpuToGpu,
                rhi::ResourceState::ShaderRead,
            });
            if (!bufferCreation1)
                return RendererResult{false, bufferCreation1.status().diagnosticId()};
            indexBuffer_ = std::move(bufferCreation1).takeValue();
            const auto indexWritten = device_.writeIndexBuffer(*indexBuffer_,
                detail::kGuiQuadIndices,
                sizeof(detail::kGuiQuadIndices),
                rhi::IndexFormat::Uint32,
                std::size(detail::kGuiQuadIndices));
            if (!indexWritten.ok()) {
                return RendererResult{false, indexWritten.diagnosticId()};
            }
            indexBuffer_->sealHostWrites();

            auto objectCreation3 = device_.createDescriptorArena({
                "GuiDescriptorArena",
                1u,
                2u,
            });
            if (!objectCreation3)
                return RendererResult{false, objectCreation3.status().diagnosticId()};
            descriptorArena_ = std::move(objectCreation3).takeValue();
            if (desc.hasAtlasTexture && !desc.atlasTexture.valid()) {
                return RendererResult{false, "GUI RHI atlas texture desc is invalid"};
            }
            const auto atlasExtent =
                desc.hasAtlasTexture ? desc.atlasTexture.extent : rhi::Extent2D{1u, 1u};
            const auto atlasLabel = desc.hasAtlasTexture && !desc.atlasTexture.resourceId.empty()
                ? desc.atlasTexture.resourceId
                : std::pmr::string("GuiFallbackAtlas");
            const rhi::TextureDesc atlasDesc{atlasLabel,
                {atlasExtent.width, atlasExtent.height, 1u},
                rhi::TextureFormat::Rgba8Unorm,
                rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined};
            const std::array<std::uint8_t, 4u> atlasPixel{255u, 255u, 255u, 255u};
            auto packed = packRgba8TextureRows(
                desc.hasAtlasTexture ? desc.atlasTexture.rgba8.data() : atlasPixel.data(),
                desc.hasAtlasTexture ? desc.atlasTexture.rgba8.size() : atlasPixel.size(),
                atlasExtent.width,
                atlasExtent.height,
                std::numeric_limits<std::uint32_t>::max());
            if (!packed.success())
                return {false, std::move(packed.diagnostics)};
            const auto pitch = packed.bytesPerRow;
            const auto& pixels = packed.pixels;
            if (initialization == GuiAtlasInitialization::ColdComplete) {
                auto initialized = rhi::ColdTextureInitializationFactory::create(
                    device_, atlasDesc, {1, pitch, pixels.size(), pixels});
                if (!initialized)
                    return {false, initialized.status().diagnosticId()};
                fallbackAtlasTexture_ = std::move(initialized).takeValue();
            } else {
                auto textureCreation0 = device_.createTexture(atlasDesc);
                if (!textureCreation0)
                    return RendererResult{false, textureCreation0.status().diagnosticId()};
                fallbackAtlasTexture_ = std::move(textureCreation0).takeValue();
                const auto uploadedAtlas = uploadTextureRgba8(device_,
                    *fallbackAtlasTexture_,
                    pixels.data(),
                    atlasExtent.width,
                    atlasExtent.height,
                    pitch,
                    atlasExtent.height,
                    nullptr,
                    0u,
                    desc.atlasUploadRowsPerRequest);
                if (!uploadedAtlas.success) {
                    return uploadedAtlas;
                }
            }
            auto textureCreation1 = device_.createTextureView(*fallbackAtlasTexture_,
                {
                    "GuiFallbackAtlasView",
                    fallbackAtlasTexture_->desc().format,
                    rhi::TextureUsage::Sampled,
                    rhi::TextureViewDimension::Texture2D,
                });
            if (!textureCreation1)
                return RendererResult{false, textureCreation1.status().diagnosticId()};
            fallbackAtlasView_ = std::move(textureCreation1).takeValue();
            auto fallbackAtlasSamplerCreation = device_.createSampler({
                "GuiFallbackAtlasSampler",
                // Linear filtering is required for SDF glyphs: the fragment shader
                // samples the distance field and reconstructs edges via smoothstep,
                // which needs bilinear-interpolated distance values. SDF atlas
                // entries are allocated with entryPadding gutters (see
                // GlyphAtlasCacheDesc::entryPadding) so Linear sampling does not
                // bleed across glyph boundaries. Box commands sample a 1x1 white
                // texture, so Linear vs Nearest is visually identical for them.
                rhi::SamplerFilter::Linear,
                rhi::SamplerFilter::Linear,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::SamplerAddressMode::ClampToEdge,
            });
            if (!fallbackAtlasSamplerCreation)
                return {false, fallbackAtlasSamplerCreation.status().diagnosticId()};
            fallbackAtlasSampler_ = std::move(fallbackAtlasSamplerCreation).takeValue();
            auto descriptorCreation1 = descriptorArena_->allocateDescriptorSet({
                "GuiAtlasSet",
                detail::guiAtlasDescriptorLayout(),
            });
            if (!descriptorCreation1)
                return RendererResult{false, descriptorCreation1.status().diagnosticId()};
            atlasDescriptorSet_ = std::move(descriptorCreation1).takeValue();
            const auto atlasViewWritten = atlasDescriptorSet_->write({
                0,
                rhi::DescriptorType::SampledTexture,
                fallbackAtlasView_->id(),
                rhi::DescriptorResourceKind::TextureView,
            });
            if (!atlasViewWritten.success) {
                return RendererResult{false, atlasViewWritten.diagnostics};
            }
            const auto atlasSamplerWritten = atlasDescriptorSet_->write({
                1,
                rhi::DescriptorType::Sampler,
                fallbackAtlasSampler_->id(),
                rhi::DescriptorResourceKind::Sampler,
            });
            if (!atlasSamplerWritten.success) {
                return RendererResult{false, atlasSamplerWritten.diagnostics};
            }

            return RendererResult{true, ""};
        };
        auto result = initialize();
        if (!result.success)
            reset();
        return result;
    }

    RendererResult onResize(rhi::Extent2D extent) override
    {
        recoveryTelemetry_.reason = "onResize";
        recoveryTelemetry_.reconstructedResources = 0u;
        recoveryTelemetry_.latencyMicroseconds = 0u;
        const auto reject = [&](core::StringView diagnostic) -> RendererResult {
            recoveryTelemetry_.diagnostics = diagnostic;
            return RendererResult{false, recoveryTelemetry_.diagnostics};
        };
        if (extent.width == 0u || extent.height == 0u)
            return reject("GUI renderer onResize extent is invalid");
        if (!pipeline_ || !pipelineLayout_)
            return reject("GUI RHI renderer is not ready");
        auto pipelineDesc = detail::makeRenderPipelineDesc(
            "GuiRhiPipeline", *pipelineLayout_, shaderPackage_, desc_.colorFormat, extent);
        detail::enableGuiAlphaBlend(pipelineDesc);
        auto created = device_.createRenderPipeline(pipelineDesc);
        if (!created)
            return reject(created.status().diagnosticIdView());
        pipeline_ = std::move(created).takeValue();
        desc_.extent = extent;
        recoveryTelemetry_.retainedBytes =
            desc_.hasAtlasTexture ? desc_.atlasTexture.rgba8.size() : 0u;
        recoveryTelemetry_.reconstructedResources = 1u;
        recoveryTelemetry_.diagnostics.clear();
        return RendererResult{true, ""};
    }

    RendererResult onDeviceLost() override
    {
        reset();
        recoveryTelemetry_.reason = "onDeviceLost";
        recoveryTelemetry_.generation = 0u;
        recoveryTelemetry_.retainedBytes = 0u;
        recoveryTelemetry_.reconstructedResources = 0u;
        recoveryTelemetry_.droppedWork = 1u;
        recoveryTelemetry_.latencyMicroseconds = 0u;
        recoveryTelemetry_.diagnostics.clear();
        return RendererResult{true, ""};
    }

    RendererResult recoverFromDeviceLost(const GuiRendererDesc& desc) override
    {
        recoveryTelemetry_.reason = "recoverFromDeviceLost";
        recoveryTelemetry_.retainedBytes =
            desc.hasAtlasTexture ? desc.atlasTexture.rgba8.size() : 0u;
        recoveryTelemetry_.reconstructedResources = 1u;
        recoveryTelemetry_.droppedWork = 0u;
        recoveryTelemetry_.diagnostics.clear();
        auto result = create(desc, atlasInitialization_);
        recoveryTelemetry_.latencyMicroseconds = 0u; // Synchronous path
        return result;
    }

    void beginFrameTelemetry() override
    {
        // Keep the telemetry string on its owning PMR resource across frames;
        // aggregate assignment would make the allocator choice implicit.
        passTelemetry_.requested = false;
        passTelemetry_.recorded = false;
        passTelemetry_.atlasReady = false;
        passTelemetry_.commandCount = 0u;
        passTelemetry_.diagnostics.clear();
        passTelemetry_.atlasReady = fallbackAtlasTexture_ != nullptr
            && fallbackAtlasView_ != nullptr && fallbackAtlasSampler_ != nullptr;
    }

    UiPassTelemetry passTelemetry() const override { return passTelemetry_; }

    RendererResult drawFrame(
        const RenderFrameContext& frame, const gui::DebugDrawData& DebugDrawData) override
    {
        const auto prepared = prepareDebugDrawPlan(DebugDrawData, frame.colorTarget.extent);
        if (!prepared.success)
            return prepared;
        const auto& drawPlan = drawPlan_;
        // Pass begin/end, pipeline, atlas set and index buffer; each planned
        // quad adds one push and one draw. This path has no external set changes.
        constexpr std::uint32_t fixedCommands = 5u;
        constexpr std::uint32_t commandsPerQuad = 2u;
        static_assert(
            detail::kGuiRendererMaxDrawCommands <= (UINT32_MAX - fixedCommands) / commandsPerQuad);
        rhi::CommandEncoderDesc commands{"GuiRenderer"};
        commands.maxVertexBufferSlots = 0u; // Shader derives corners from vertex ID.
        if (device_.capabilities().explicitFeatures.ordinaryResourceOwnerReservation) {
            constexpr std::uint32_t frameOwners = 3u; // Target, pipeline, index.
            constexpr std::uint32_t atlasOwners = 3u; // View, parent texture, sampler.
            commands.maxResourceOwners = frameOwners + atlasOwners;
        }
        // The atlas uses one direct texture/sampler binding, not descriptor arrays.
        commands.maxDescriptorStorageBytes = 0u;
        commands.maxRecordedCommandCount =
            fixedCommands + commandsPerQuad * static_cast<std::uint32_t>(drawPlan.commands.size());
        commands.maxIndexContentObservations = 1u;
        commands.maxIndexContentMetadataBytes =
            rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(
                commands.maxIndexContentObservations);
        auto objectCreation4 = device_.createCommandEncoder(commands);
        if (!objectCreation4)
            return RendererResult{false, objectCreation4.status().diagnosticId()};
        auto encoder = std::move(objectCreation4).takeValue();
        const auto recorded = recordFrame(*encoder, frame, drawPlan);
        if (!recorded.success) {
            return recorded;
        }
        return detail::submitEncodedFrame(device_, std::move(encoder));
    }

    RendererResult recordPass(render_graph::RenderContext& context,
        const RenderFrameContext& frame,
        const gui::DebugDrawData& DebugDrawData) override
    {
        const auto prepared = prepareDebugDrawPlan(DebugDrawData, frame.colorTarget.extent);
        return prepared.success ? recordFrame(context.commands(), frame, drawPlan_) : prepared;
    }

    RendererResult recordPass(render_graph::RenderContext& context,
        const RenderFrameContext& frame,
        const arp::core::pmr::Vector<ui::UiDrawCommand>& commands) override
    {
        return recordFrame(context.commands(), frame, commands);
    }

    RendererResult recordUiCommands(rhi::CommandEncoder& encoder,
        const RenderFrameContext& frame,
        const arp::core::pmr::Vector<ui::UiDrawCommand>& commands)
    {
        return recordFrame(encoder, frame, commands);
    }

    RendererResult recordPassWithExternalTextures(render_graph::RenderContext& context,
        const RenderFrameContext& frame,
        const arp::core::pmr::Vector<ui::UiDrawCommand>& commands,
        const arp::core::pmr::Vector<GuiExternalTextureSetBinding>& bindings)
    {
        return recordFrame(context.commands(), frame, commands, bindings);
    }

    RendererResult updateAtlasTexture(const GuiAtlasTextureDesc& atlas,
        const arp::core::pmr::Vector<arp::renderer::ui::GlyphAtlasUploadSchedule>& uploads) override
    {
        for (auto it = pendingAtlasUpdates_.begin(); it != pendingAtlasUpdates_.end();) {
            const auto observation = (*it)->poll();
            if (observation.state == rhi::GpuCompletionState::Failed)
                return {false, core::pmr::String(observation.status.diagnosticIdView())};
            if (observation.state == rhi::GpuCompletionState::Completed)
                it = pendingAtlasUpdates_.erase(it);
            else
                ++it;
        }
        if (!fallbackAtlasTexture_) {
            return RendererResult{false, "GUI RHI renderer atlas texture is not available"};
        }
        if (!atlas.valid()) {
            return RendererResult{false, "GUI RHI atlas update requires a valid atlas descriptor"};
        }
        const auto textureExtent = fallbackAtlasTexture_->desc().extent;
        if (atlas.extent.width != textureExtent.width
            || atlas.extent.height != textureExtent.height) {
            return RendererResult{
                false,
                "GUI RHI atlas update extent does not match the live atlas texture",
            };
        }
        if (uploads.empty()) {
            return RendererResult{true, ""};
        }

        for (const auto& upload : uploads) {
            const auto& r = upload.atlasRect;
            for (float value : {r.x, r.y, r.width, r.height})
                if (!std::isfinite(value) || value < 0 || std::floor(value) != value
                    || double(value) > UINT32_MAX)
                    return {false, "RHI-SAMPLED-UPDATE-REGION"};
        }

        if (atlas.extent.width > UINT32_MAX / 4u)
            return {false, "RHI-SAMPLED-UPDATE-SOURCE"};
        // Validate every source rectangle before changing the tracked RHI
        // state. A rejected upload must leave the atlas in ShaderRead so the
        // next frame can still sample it or submit a valid update.
        std::size_t regionCount = 0u;
        for (const auto& upload : uploads) {
            const auto x = static_cast<std::uint32_t>(upload.atlasRect.x);
            const auto y = static_cast<std::uint32_t>(upload.atlasRect.y);
            const auto width = static_cast<std::uint32_t>(upload.atlasRect.width);
            const auto height = static_cast<std::uint32_t>(upload.atlasRect.height);
            if (width == 0u || height == 0u) {
                continue;
            }
            if (x >= atlas.extent.width || y >= atlas.extent.height
                || width > atlas.extent.width - x || height > atlas.extent.height - y) {
                return RendererResult{
                    false,
                    "GUI atlas dynamic upload rectangle is outside the atlas extent",
                };
            }
            ++regionCount;
        }
        if (!regionCount)
            return {true, ""};

        if ((desc_.atlasUpdatePrototype || desc_.atlasUpdateOwned)
            && pendingAtlasUpdates_.size() >= desc_.maxPendingAtlasUpdates)
            return {false, "GUI-ATLAS-PENDING-CAPACITY"};
        // Two transitions plus transfer begin/end; each nonempty update adds
        // one upload. Empty rectangles do not allocate a command or slice.
        constexpr std::uint32_t scopeCommands = 4u;
        if (regionCount > UINT32_MAX - scopeCommands)
            return RendererResult{false, "GUI-ATLAS-COMMAND-BUDGET-RANGE"};
        rhi::CommandEncoderDesc commandDesc{"GuiAtlasDynamicUpload"};
        if (const auto* id = detail::configureGuiAtlasUpdateCommands(commandDesc,
                static_cast<std::uint32_t>(regionCount),
                device_.capabilities().explicitFeatures.ordinaryResourceOwnerReservation,
                desc_.atlasUpdatePrototype,
                desc_.atlasUpdateOwned))
            return {false, id};
        auto objectCreation5 = device_.createCommandEncoder(commandDesc);
        if (!objectCreation5)
            return RendererResult{false, objectCreation5.status().diagnosticId()};
        auto encoder = std::move(objectCreation5).takeValue();
        rhi::TextureSubresourceRange range;
        // The atlas texture is in ShaderRead after create()'s initial upload
        // (uploadTextureRgba8 transitions Undefined -> CopyDst ->
        // ShaderRead and submits). Dynamic updates must transition out of
        // ShaderRead (not Undefined) to CopyDst, upload, then transition back
        // to ShaderRead so the next draw can sample it. Transitioning from
        // Undefined here would fail validation ("texture transition state
        // mismatch") because the tracked state is ShaderRead.
        const auto transitionedToCopy = encoder->transition(*fallbackAtlasTexture_,
            range,
            rhi::ResourceState::ShaderRead,
            rhi::ResourceState::CopyDst);
        if (!transitionedToCopy.ok()) {
            return RendererResult{false,
                arp::core::pmr::String(transitionedToCopy.status().diagnosticIdView(),
                    &arp::core::defaultCpuMemoryResource())};
        }
        auto transfer = encoder->beginTransferPass({"GuiAtlasDynamicUpload"});
        if (!transfer) {
            return RendererResult{false,
                arp::core::pmr::String(
                    transfer.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
        }

        for (const auto& upload : uploads) {
            const auto x = static_cast<std::uint32_t>(upload.atlasRect.x);
            const auto y = static_cast<std::uint32_t>(upload.atlasRect.y);
            const auto width = static_cast<std::uint32_t>(upload.atlasRect.width);
            const auto height = static_cast<std::uint32_t>(upload.atlasRect.height);
            if (width == 0u || height == 0u) {
                continue;
            }
            const auto sourceOffset = (static_cast<std::size_t>(y) * atlas.extent.width + x) * 4u;
            const auto packed = packRgba8TextureRows(atlas.rgba8.data() + sourceOffset,
                atlas.rgba8.size() - sourceOffset,
                width,
                height,
                UINT32_MAX,
                atlas.extent.width * 4u);
            if (!packed.success())
                return {false, packed.diagnostics};

            rhi::UploadTextureDesc uploadDesc;
            uploadDesc.label = fallbackAtlasTexture_->desc().label + "DynamicUpload";
            uploadDesc.destinationTexture = fallbackAtlasTexture_->id();
            uploadDesc.extent = rhi::Extent3D{width, height, 1u};
            // Destination origin must match the glyph's atlas slot (the same
            // (x,y) we read pixels from). Without this, the native
            // buffer-to-image copy defaults to (0,0,0) and every dynamic glyph
            // overwrites the texture's top-left corner.
            uploadDesc.destinationOffset = rhi::Extent3D{x, y, 0u};
            uploadDesc.format = fallbackAtlasTexture_->desc().format;
            uploadDesc.bytesPerRow = packed.bytesPerRow;
            uploadDesc.rowsPerImage = height;
            uploadDesc.subresources = range;
            uploadDesc.pixelData = packed.pixels.data();
            uploadDesc.pixelDataSize = static_cast<std::uint32_t>(packed.pixels.size());
            uploadDesc.backendOwnedStaging = true;
            const auto uploaded = transfer.value()->uploadTexture(uploadDesc);
            if (!uploaded.ok()) {
                return RendererResult{false,
                    arp::core::pmr::String(uploaded.status().diagnosticIdView(),
                        &arp::core::defaultCpuMemoryResource())};
            }
        }

        const auto ended = transfer.value()->end();
        if (!ended.ok()) {
            return RendererResult{false,
                arp::core::pmr::String(
                    ended.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
        }
        const auto transitionedToShader = encoder->transition(*fallbackAtlasTexture_,
            range,
            rhi::ResourceState::CopyDst,
            rhi::ResourceState::ShaderRead);
        if (!transitionedToShader.ok()) {
            return RendererResult{false,
                arp::core::pmr::String(transitionedToShader.status().diagnosticIdView(),
                    &arp::core::defaultCpuMemoryResource())};
        }
        core::SharedPtr<const rhi::GpuCompletion> completion;
        auto submitted = detail::submitEncodedFrame(device_, std::move(encoder), &completion);
        if (completion && (desc_.atlasUpdatePrototype || desc_.atlasUpdateOwned))
            pendingAtlasUpdates_.push_back(std::move(completion));
        return submitted;
    }

    const rhi::RenderPipeline* graphicsPipeline() const override { return pipeline_.get(); }

    UiResourceRecoveryTelemetry recoveryTelemetry() const override { return recoveryTelemetry_; }

private:
    void reset()
    {
        pendingAtlasUpdates_.clear();
        drawPlan_ = {};
        atlasDescriptorSet_.reset();
        descriptorArena_.reset();
        pipeline_.reset();
        pipelineLayout_.reset();
        shaderPackage_ = {};
        indexBuffer_.reset();
        fallbackAtlasView_.reset();
        fallbackAtlasSampler_.reset();
        fallbackAtlasTexture_.reset();
    }

    RendererResult prepareDebugDrawPlan(const gui::DebugDrawData& data, rhi::Extent2D extent)
    {
        if (data.quads.size() > detail::kGuiRendererMaxDrawCommands
            || data.textQuads.size() > detail::kGuiRendererMaxDrawCommands - data.quads.size()) {
            passTelemetry_.requested = true;
            passTelemetry_.diagnostics = "GUI RHI draw command count exceeds renderer budget";
            return {false, passTelemetry_.diagnostics};
        }
        updateGuiDrawPlan(data, extent, device_.backend(), drawPlan_);
        if (!drawPlan_.success) {
            passTelemetry_.requested = true;
            passTelemetry_.diagnostics = drawPlan_.diagnostics;
            return {false, passTelemetry_.diagnostics};
        }
        return {true, ""};
    }

    RendererResult recordFrame(rhi::CommandEncoder& encoder,
        const RenderFrameContext& frame,
        const GuiDrawPlan& drawPlan,
        core::ArrayView<GuiExternalTextureSetBinding> externalTextureSets = {})
    {
        passTelemetry_.requested = true;
        passTelemetry_.atlasReady = fallbackAtlasTexture_ != nullptr
            && fallbackAtlasView_ != nullptr && fallbackAtlasSampler_ != nullptr;
        if (!pipeline_ || !atlasDescriptorSet_ || !indexBuffer_) {
            passTelemetry_.diagnostics = "GUI RHI renderer is not ready";
            return RendererResult{false, passTelemetry_.diagnostics};
        }
        const auto frameValid = detail::validateFrameTarget(frame);
        if (!frameValid.success) {
            passTelemetry_.diagnostics = frameValid.diagnostics;
            return RendererResult{false, frameValid.diagnostics};
        }
        if (drawPlan.commands.size() > detail::kGuiRendererMaxDrawCommands) {
            passTelemetry_.diagnostics = "GUI RHI draw command count exceeds renderer budget";
            return RendererResult{false, passTelemetry_.diagnostics};
        }
        passTelemetry_.commandCount += static_cast<std::uint32_t>(drawPlan.commands.size());
        // The overlay derives its corners from SV_VertexID. Only immutable
        // indices and actual descriptor bindings enter the recording path.
        const auto recorded = recordGuiRhiDrawPlan(encoder,
            {*frame.colorTexture,
                *pipeline_,
                drawPlan,
                indexBuffer_.get(),
                atlasDescriptorSet_.get(),
                externalTextureSets});
        if (!recorded.success) {
            passTelemetry_.diagnostics = recorded.diagnostics;
            return RendererResult{false, recorded.diagnostics};
        }
        passTelemetry_.recorded = true;
        return RendererResult{true, ""};
    }

    RendererResult recordFrame(rhi::CommandEncoder& encoder,
        const RenderFrameContext& frame,
        const core::pmr::Vector<ui::UiDrawCommand>& commands,
        core::ArrayView<GuiExternalTextureSetBinding> externalTextureSets = {})
    {
        // Bound source expansion before building the reusable draw plan.
        // The shared recording entry bounds the resulting quad count.
        if (commands.size() > detail::kGuiRendererMaxDrawCommands) {
            passTelemetry_.requested = true;
            passTelemetry_.diagnostics = "GUI RHI draw command count exceeds renderer budget";
            return RendererResult{false, passTelemetry_.diagnostics};
        }
        updateGuiDrawPlan(commands, frame.colorTarget.extent, device_.backend(), drawPlan_);
        return recordFrame(encoder, frame, drawPlan_, externalTextureSets);
    }

    rhi::GpuDevice& device_;
    GuiRendererDesc desc_;
    core::pmr::Vector<core::SharedPtr<const rhi::GpuCompletion>> pendingAtlasUpdates_{
        &core::defaultCpuMemoryResource()};
    GuiAtlasInitialization atlasInitialization_ = GuiAtlasInitialization::Queued;
    GuiDrawPlan drawPlan_;
    rhi::ShaderPackageDesc shaderPackage_;
    arp::core::UniquePtr<rhi::PipelineLayout> pipelineLayout_;
    arp::core::UniquePtr<rhi::RenderPipeline> pipeline_;
    arp::core::UniquePtr<rhi::DescriptorArena> descriptorArena_;
    arp::core::UniquePtr<rhi::DescriptorSet> atlasDescriptorSet_;
    arp::core::UniquePtr<rhi::GpuBuffer> indexBuffer_;
    arp::core::UniquePtr<rhi::GpuTexture> fallbackAtlasTexture_;
    arp::core::UniquePtr<rhi::GpuTextureView> fallbackAtlasView_;
    arp::core::UniquePtr<rhi::GpuSampler> fallbackAtlasSampler_;
    mutable UiResourceRecoveryTelemetry recoveryTelemetry_;
    mutable UiPassTelemetry passTelemetry_;
};

} // namespace arp::renderer
