#pragma once

#include "renderer/raster_viewport.h"
#include "renderer/renderer_common.h"
#include "rhi/semantics/render_target_coordinates.h"

#include <array>
#include <stdexcept>

namespace arp::renderer {

// SdrDisplayTransfer/1. The caller owns frame-slot completion and must retire
// all uses before resize/destruction. No implicit tone mapping or exposure.
struct alignas(16) DisplayTransferPushConstants {
    std::array<float, 2> inputUvScaleBias{1, 0};
    std::uint32_t encodeSrgb = 0;
    std::uint32_t reserved = 0;
};

static_assert(sizeof(DisplayTransferPushConstants) == 16);
static_assert(offsetof(DisplayTransferPushConstants, encodeSrgb) == 8);

class DisplayTransferRenderer final {
public:
    static rhi::PipelineLayoutDesc vertexStreamPipelineLayoutDescription()
    {
        return pipelineLayoutDescription(rhi::ShaderStage::Fragment);
    }

private:
    static rhi::PipelineLayoutDesc pipelineLayoutDescription(rhi::ShaderStage pushStages)
    {
        rhi::PipelineLayoutDesc layout;
        layout.descriptorLayouts.push_back({"DisplayTransferInput",
            {{0, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment},
                {1, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment}}});
        layout.descriptorSets.push_back({0, "DisplayTransferInput"});
        layout.pushConstantRanges.push_back({pushStages, 0, sizeof(DisplayTransferPushConstants)});
        return layout;
    }

public:
    void create(rhi::GpuDevice& device,
        core::StringView shaderPath,
        rhi::TextureFormat outputFormat,
        rhi::Extent2D extent,
        std::uint32_t slots,
        rhi::semantics::TextureUvYTransform uvTransform)
    {
        const auto package = detail::makeGraphicsShaderPackage("DisplayTransfer",
            core::pmr::String(shaderPath, &core::defaultCpuMemoryResource()),
            sizeof(DisplayTransferPushConstants));
        createImpl(device, outputFormat, extent, slots, uvTransform, package);
    }

    void create(rhi::GpuDevice& device,
        core::StringView shaderPath,
        rhi::TextureFormat outputFormat,
        rhi::Extent2D extent,
        std::uint32_t slots,
        rhi::semantics::TextureUvYTransform uvTransform,
        const ShaderPackagePreparationDesc& preparation)
    {
        rhi::ShaderPackageDesc candidate;
        const auto prepared = detail::prepareGraphicsShaderPackage(candidate,
            "DisplayTransfer",
            core::pmr::String(shaderPath, &core::defaultCpuMemoryResource()),
            sizeof(DisplayTransferPushConstants),
            preparation,
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
        require(prepared.success, prepared.diagnostics);
        createImpl(device, outputFormat, extent, slots, uvTransform, candidate);
    }

    // The ordered graphics issuer selects its shader artifact against the
    // supplied layout before creating the pipeline. The linear target uses the
    // RGBA8 format provided by that profile.
    void createWithVertexStream(rhi::GpuDevice& device,
        const rhi::ShaderPackageDesc& package,
        core::SharedPtr<rhi::PipelineLayout> layout,
        rhi::TextureFormat outputFormat,
        rhi::Extent2D extent,
        std::uint32_t slots,
        rhi::semantics::TextureUvYTransform uvTransform)
    {
        require(bool(layout), "DISPLAY-TRANSFER-VERTEX-STREAM-LAYOUT");
        createImpl(device, outputFormat, extent, slots, uvTransform, package, std::move(layout));
    }

private:
    void createImpl(rhi::GpuDevice& device,
        rhi::TextureFormat outputFormat,
        rhi::Extent2D extent,
        std::uint32_t slots,
        rhi::semantics::TextureUvYTransform uvTransform,
        const rhi::ShaderPackageDesc& package,
        core::SharedPtr<rhi::PipelineLayout> vertexStreamLayout = {})
    {
        require(!device_ && slots > 0 && slots <= 8, "DISPLAY-TRANSFER-CREATE-STATE");
        try {
            switch (outputFormat) {
            case rhi::TextureFormat::Bgra8Unorm:
            case rhi::TextureFormat::Rgba8Unorm:
                push_.encodeSrgb = 1;
                break;
            case rhi::TextureFormat::Rgba8UnormSrgb:
                push_.encodeSrgb = 0; // Attachment performs the only encoding.
                break;
            default:
                throw std::runtime_error("DISPLAY-TRANSFER-SDR-TARGET-REQUIRED");
            }
            device_ = &device;
            rhi::semantics::writeTextureUvYScaleBias(
                uvTransform, &push_.inputUvScaleBias[0], &push_.inputUvScaleBias[1]);
            const bool explicitVertices = bool(vertexStreamLayout);
            auto layout = explicitVertices
                ? vertexStreamPipelineLayoutDescription()
                : pipelineLayoutDescription(rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
            inputLayout_ = layout.descriptorLayouts.front();
            if (explicitVertices) {
                layout_ = std::move(vertexStreamLayout);
            } else {
                auto created = device.createPipelineLayout(layout);
                created.status().requireSuccess();
                layout_ = core::shareUnique(std::move(created).takeValue());
            }
            linearFormat_ =
                explicitVertices ? rhi::TextureFormat::Rgba8Unorm : rhi::TextureFormat::Rgba16Float;
            shader_ = package;
            require(shader_.generatedReflectionHydrated, "DISPLAY-TRANSFER-REFLECTION");
            if (!explicitVertices)
                for (const auto& binding : inputLayout_.bindings)
                    shader_.reflection.descriptorBindings.push_back(
                        rhi::makeShaderReflectionBinding(0, binding));
            auto desc = detail::makeRenderPipelineDesc(
                "DisplayTransfer", *layout_, shader_, outputFormat, extent);
            if (explicitVertices) {
                require(shader_.entrypoints.size() == 2u, "DISPLAY-TRANSFER-VERTEX-STREAM-ENTRIES");
                // The ordered issuer has already selected the sealed stage artifacts.
                desc.shaderPackage = nullptr;
                desc.vertexShader = shader_.entrypoints[0];
                desc.fragmentShader = shader_.entrypoints[1];
            }
            useDynamicRasterViewport(desc);
            desc.cullMode = rhi::CullMode::None;
            desc.frontFace = rhi::FrontFace::CounterClockwise;
            desc.topology = rhi::PrimitiveTopology::TriangleList;
            rhi::ColorTargetState color;
            color.format = outputFormat;
            color.blendEnabled = false;
            color.colorBlend = {rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendOp::Add};
            color.alphaBlend = color.colorBlend;
            color.writeMask = rhi::ColorWriteMask::All;
            color.resolveTargetRequired = false;
            desc.colorTargets.push_back(color);
            desc.depthStencil.depthTestEnabled = false;
            desc.depthStencil.depthWriteEnabled = false;
            desc.depthStencil.stencilEnabled = false;
            desc.depthStencil.depthBiasEnabled = false;
            desc.multisample.sampleCount = 1;
            desc.multisample.sampleMask = UINT64_MAX;
            desc.multisample.alphaToCoverageEnabled = false;
            if (explicitVertices) {
                rhi::VertexBufferLayoutDesc stream;
                stream.strideBytes = 2 * sizeof(float);
                stream.attributes = {{0, 0, rhi::VertexFormat::Float32x2}};
                desc.vertexBuffers.push_back(std::move(stream));
                constexpr std::array<float, 6> clipTriangle{-1, -1, 3, -1, -1, 3};
                auto vertices = device.createBuffer({"DisplayTransfer.Triangle",
                    sizeof(clipTriangle),
                    rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
                    rhi::MemoryUsage::CpuToGpu,
                    rhi::ResourceState::ShaderRead});
                vertices.status().requireSuccess();
                vertices_ = core::shareUnique(std::move(vertices).takeValue());
                device.writeBuffer(*vertices_, clipTriangle.data(), sizeof(clipTriangle))
                    .requireSuccess();
            }
            auto objectCreation1 = device.createRenderPipeline(desc);
            objectCreation1.status().requireSuccess();
            pipeline_ = core::shareUnique(std::move(objectCreation1).takeValue());
            rhi::SamplerDesc sampler;
            sampler.label = "DisplayTransfer.NearestClamp";
            sampler.minFilter = sampler.magFilter = rhi::SamplerFilter::Nearest;
            sampler.mipFilter = rhi::SamplerMipFilter::None;
            sampler.addressU = sampler.addressV = sampler.addressW =
                rhi::SamplerAddressMode::ClampToEdge;
            sampler.compareOp = rhi::CompareOp::Never;
            sampler.maxAnisotropy = 0;
            auto samplerResult = device.createSampler(sampler);
            samplerResult.status().requireSuccess();
            sampler_ = std::move(samplerResult).takeValue();
            slots_.resize(slots);
            resize(extent);
        } catch (...) {
            slots_.clear();
            arena_.reset();
            sampler_.reset();
            pipeline_.reset();
            vertices_.reset();
            layout_.reset();
            shader_ = {};
            inputLayout_ = {};
            device_ = nullptr;
            extent_ = {};
            throw;
        }
    }

public:
    void resize(rhi::Extent2D extent)
    {
        require(device_ && extent.width && extent.height, "DISPLAY-TRANSFER-EXTENT");
        constexpr std::uint64_t kTargetBudgetBytes = 256u * 1024u * 1024u;
        require(std::uint64_t(extent.width) * extent.height <= kTargetBudgetBytes
                    / (slots_.size() * (linearFormat_ == rhi::TextureFormat::Rgba8Unorm ? 4u : 8u)),
            "DISPLAY-TRANSFER-TARGET-BUDGET");
        // Build every replacement first. Failure leaves the current resources
        // intact, including the immutable descriptors of the previous extent.
        const auto count = static_cast<std::uint32_t>(slots_.size());
        auto objectCreation2 =
            device_->createDescriptorArena({"DisplayTransfer", count, count * 2});
        objectCreation2.status().requireSuccess();
        auto arena = std::move(objectCreation2).takeValue();
        core::pmr::Vector<Slot> replacements{&core::defaultCpuMemoryResource()};
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            Slot replacement;
            auto& target = replacement.target;
            auto textureCreation0 = device_->createTexture({"DisplayTransfer.LinearScene",
                {extent.width, extent.height, 1},
                linearFormat_,
                rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined,
                1});
            textureCreation0.status().requireSuccess();
            target.image = core::shareUnique(std::move(textureCreation0).takeValue());
            auto textureCreation1 = device_->createTextureView(*target.image,
                {"DisplayTransfer.LinearScene", linearFormat_, rhi::TextureUsage::Sampled});
            textureCreation1.status().requireSuccess();
            target.view = std::move(textureCreation1).takeValue();
            auto descriptorCreation0 =
                arena->allocateDescriptorSet({inputLayout_.name, inputLayout_});
            descriptorCreation0.status().requireSuccess();
            replacement.descriptors = std::move(descriptorCreation0).takeValue();
            auto& set = *replacement.descriptors;
            checked(set.write({0,
                rhi::DescriptorType::SampledTexture,
                target.view->id(),
                rhi::DescriptorResourceKind::TextureView}));
            checked(set.write({1,
                rhi::DescriptorType::Sampler,
                sampler_->id(),
                rhi::DescriptorResourceKind::Sampler}));
            replacements.push_back(std::move(replacement));
        }
        slots_.swap(replacements);
        replacements.clear(); // Old descriptors retire before their arena.
        arena_ = std::move(arena);
        extent_ = extent;
    }

    const core::SharedPtr<rhi::GpuTexture>& linearTarget(std::uint32_t slot) const
    {
        return slots_.at(slot).target.image;
    }

    void record(rhi::RenderPassEncoder& pass, std::uint32_t slot) const
    {
        bindRasterPipeline(pass, *pipeline_, extent_).status().requireSuccess();
        pass.bindDescriptorSet(0, *slots_.at(slot).descriptors).status().requireSuccess();
        const auto stages = rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment;
        if (vertices_) {
            pass.bindVertexBuffer(0, *vertices_).status().requireSuccess();
            const std::array<float, 4> parameters{
                push_.inputUvScaleBias[0], push_.inputUvScaleBias[1], float(push_.encodeSrgb), 0};
            pass.pushConstants(rhi::ShaderStage::Fragment, 0, sizeof(parameters), parameters.data())
                .status()
                .requireSuccess();
        } else {
            pass.pushConstants(stages, 0, sizeof(push_), &push_).status().requireSuccess();
        }
        pass.draw(3, 1, 0, 0).status().requireSuccess();
    }

    const DisplayTransferPushConstants& pushConstants() const { return push_; }

    const core::SharedPtr<rhi::RenderPipeline>& pipeline() const { return pipeline_; }

    const core::SharedPtr<rhi::GpuBuffer>& vertexStream() const { return vertices_; }

private:
    static void require(bool value, core::StringView diagnostic)
    {
        if (!value)
            throw std::runtime_error(
                core::pmr::String(diagnostic, &core::defaultCpuMemoryResource()).c_str());
    }

    static void checked(const rhi::ValidationResult& result)
    {
        require(result.success, result.diagnostics);
    }

    struct Target {
        core::SharedPtr<rhi::GpuTexture> image;
        core::UniquePtr<rhi::GpuTextureView> view;
    };

    struct Slot {
        Target target;
        core::UniquePtr<rhi::DescriptorSet> descriptors;
    };

    rhi::GpuDevice* device_ = nullptr;
    rhi::Extent2D extent_{};
    rhi::TextureFormat linearFormat_ = rhi::TextureFormat::Rgba16Float;
    DisplayTransferPushConstants push_;
    rhi::DescriptorLayoutDesc inputLayout_;
    rhi::ShaderPackageDesc shader_;
    core::SharedPtr<rhi::PipelineLayout> layout_;
    core::SharedPtr<rhi::RenderPipeline> pipeline_;
    core::SharedPtr<rhi::GpuBuffer> vertices_;
    core::UniquePtr<rhi::DescriptorArena> arena_;
    core::UniquePtr<rhi::GpuSampler> sampler_;
    core::pmr::Vector<Slot> slots_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::renderer
