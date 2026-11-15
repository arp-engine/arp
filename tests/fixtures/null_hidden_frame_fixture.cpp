#include "null_hidden_frame_fixture.h"
#include "generated_shader_package_fixture.h"

#include "core/diagnostics/diagnostic_builder.h"
#include "core/memory/cpu_allocator.h"

#include <limits>
#include <utility>

namespace arp::test {
using namespace rhi;

namespace {

constexpr std::uint32_t kSmokeFrameCount = 2;
constexpr std::uint64_t kSurfaceFrameResourceBaseId = 100000;
constexpr std::uint64_t kSurfaceFrameResourceBytes = 64;

NullHiddenFrameSmokeReport fail(NullHiddenFrameSmokeReport report,
    std::string_view diagnostics,
    const FrameResourceRecycler& recycler)
{
    report.success = false;
    arp::core::appendDiagnostic(report.diagnostics, diagnostics);
    report.resourceStats = recycler.stats();
    report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
        && report.resourceStats.backendFallbacksHiddenFromUpperLayer;
    report.nativeHandleExposedToUpperLayer = report.nativeHandleExposedToUpperLayer
        || report.resourceStats.nativeHandleExposedToUpperLayer;
    return report;
}

DescriptorLayoutDesc makeFrameDescriptorLayout()
{
    DescriptorLayoutDesc layout;
    layout.name = "HiddenFrameDescriptors";
    layout.bindings.push_back(
        {0, DescriptorType::UniformBuffer, ShaderStage::Vertex | ShaderStage::Fragment});
    return layout;
}

PipelineLayoutDesc makePipelineLayoutDesc(const DescriptorLayoutDesc& frameLayout)
{
    PipelineLayoutDesc desc;
    desc.descriptorLayouts.push_back(frameLayout);
    desc.descriptorSets.push_back({0, frameLayout.name});
    desc.pushConstantRanges.push_back({ShaderStage::Vertex | ShaderStage::Fragment, 0, 64});
    return desc;
}

RenderPipelineDesc makeRenderPipelineDesc(
    const PipelineLayout& layout, const ShaderPackageDesc& shaderPackage, TextureFormat format)
{
    RenderPipelineDesc desc;
    desc.label = "NullHiddenFrameSmokePipeline";
    desc.layout = &layout;
    desc.shaderPackage = &shaderPackage;
    desc.vertexShader = {shaderPackage.slangModulePath, "vsMain", ShaderStage::Vertex};
    desc.fragmentShader = {shaderPackage.slangModulePath, "fsMain", ShaderStage::Fragment};
    desc.colorFormat = format;
    return desc;
}

bool commandSucceeded(const CommandValidationResult& result, std::pmr::string& diagnostics)
{
    if (result.ok()) {
        return true;
    }
    arp::core::appendDiagnostic(diagnostics, result.status().diagnosticIdView());
    return false;
}

bool frameResourceIdWouldOverflow(std::uint64_t frameSerial)
{
    return frameSerial > std::numeric_limits<std::uint64_t>::max() - kSurfaceFrameResourceBaseId;
}

} // namespace

NullHiddenFrameFixture::NullHiddenFrameFixture(GpuDevice& device) : device_(device)
{}

NullHiddenFrameSmokeReport NullHiddenFrameFixture::run(GpuDevice& device)
{
    const auto package = rhi::test::GeneratedShaderPackageFixture::nullHiddenFrame();
    NullHiddenFrameSmokeConfig config;
    config.shaderPackage = &package;
    return NullHiddenFrameFixture(device).run(config);
}

NullHiddenFrameSmokeReport NullHiddenFrameFixture::run(const NullHiddenFrameSmokeConfig& config)
{
    FrameResourceRecycler recycler({2, kSmokeFrameCount, kSmokeFrameCount});

    NullHiddenFrameSmokeReport report;
    report.backend = device_.backend();
    report.frames.reserve(kSmokeFrameCount);

    if (device_.backend() != Backend::Null) {
        return fail(report, "hidden-frame smoke requires the Null backend", recycler);
    }
    if (config.frameCount != kSmokeFrameCount) {
        return fail(report, "hidden-frame smoke requires exactly two frames", recycler);
    }
    if (config.extent.width == 0 || config.extent.height == 0) {
        return fail(report, "hidden-frame smoke requires non-zero extent", recycler);
    }
    if (config.format == TextureFormat::Unknown) {
        return fail(report, "hidden-frame smoke requires a color format", recycler);
    }

    const auto& capabilities = device_.capabilities();
    report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
        && capabilities.memory.backendFallbacksHiddenFromUpperLayer;
    if (!capabilities.core.graphics) {
        return fail(report, "hidden-frame smoke requires graphics capability", recycler);
    }

    const auto frameLayout = makeFrameDescriptorLayout();
    auto objectCreation0 = device_.createPipelineLayout(makePipelineLayoutDesc(frameLayout));
    if (!objectCreation0)
        return fail(report, objectCreation0.status().diagnosticIdView(), recycler);
    auto pipelineLayout = std::move(objectCreation0).takeValue();
    report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
        && pipelineLayout->backendFallbacksHiddenFromUpperLayer();
    report.nativeHandleExposedToUpperLayer =
        report.nativeHandleExposedToUpperLayer || pipelineLayout->nativeHandleExposedToUpperLayer();

    if (!config.shaderPackage)
        return fail(report, "RHI-GENERATED-PACKAGE-INPUT-MISSING", recycler);
    const auto& shaderPackage = *config.shaderPackage;
    const auto renderPipelineDesc =
        makeRenderPipelineDesc(*pipelineLayout, shaderPackage, config.format);
    auto objectCreation1 = device_.createRenderPipeline(renderPipelineDesc);
    if (!objectCreation1)
        return fail(report, objectCreation1.status().diagnosticIdView(), recycler);
    auto renderPipeline = std::move(objectCreation1).takeValue();
    report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
        && renderPipeline->backendFallbacksHiddenFromUpperLayer();
    report.nativeHandleExposedToUpperLayer =
        report.nativeHandleExposedToUpperLayer || renderPipeline->nativeHandleExposedToUpperLayer();

    auto objectCreation2 = device_.createDescriptorArena({
        "NullHiddenFrameSmokeDescriptorArena",
        1,
        1,
    });
    if (!objectCreation2)
        return fail(report, objectCreation2.status().diagnosticIdView(), recycler);
    auto descriptorArena = std::move(objectCreation2).takeValue();
    auto descriptorCreation0 = descriptorArena->allocateDescriptorSet({
        "NullHiddenFrameSmokeFrameSet",
        frameLayout,
    });
    if (!descriptorCreation0)
        return fail(report, descriptorCreation0.status().diagnosticIdView(), recycler);
    auto frameDescriptorSet = std::move(descriptorCreation0).takeValue();

    auto bufferCreation0 = device_.createBuffer({
        "NullHiddenFrameSmokeFrameConstants",
        256,
        ResourceUsage::UniformBuffer | ResourceUsage::CopyDst,
        MemoryUsage::CpuToGpu,
        ResourceState::Undefined,
    });
    if (!bufferCreation0)
        return fail(report, bufferCreation0.status().diagnosticIdView(), recycler);
    auto frameConstants = std::move(bufferCreation0).takeValue();
    report.nativeHandleExposedToUpperLayer =
        report.nativeHandleExposedToUpperLayer || frameConstants->allocation().nativeHandleExposed;

    auto indexCreation = device_.createBuffer({"NullHiddenFrameSmokeIndices",
        3u * sizeof(std::uint16_t), ResourceUsage::IndexBuffer,
        MemoryUsage::GpuOnly, ResourceState::ShaderRead});
    if (!indexCreation)
        return fail(report, indexCreation.status().diagnosticIdView(), recycler);
    auto indices = std::move(indexCreation).takeValue();

    const auto descriptorWrite = frameDescriptorSet->write({
        0,
        DescriptorType::UniformBuffer,
        frameConstants->id(),
        DescriptorResourceKind::Buffer,
    });
    if (!descriptorWrite.success) {
        return fail(report, descriptorWrite.diagnostics, recycler);
    }
    const auto descriptorStats = frameDescriptorSet->stats();
    report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
        && descriptorStats.backendFallbacksHiddenFromUpperLayer;
    report.nativeHandleExposedToUpperLayer =
        report.nativeHandleExposedToUpperLayer || descriptorStats.nativeHandleExposedToUpperLayer;

    auto objectCreation3 = device_.createSwapchain({
        config.surfaceName,
        config.extent,
        config.format,
        2u,
    });
    if (!objectCreation3)
        return fail(report, objectCreation3.status().diagnosticIdView(), recycler);
    auto swapchain = std::move(objectCreation3).takeValue();
    report.swapchainImageCount = swapchain->imageCount();
    report.maxFramesInFlight = swapchain->maxFramesInFlight();
    if (report.swapchainImageCount != 2u || report.maxFramesInFlight != 2u) {
        return fail(report, "hidden-frame smoke requires a double-buffer swapchain", recycler);
    }

    for (std::uint32_t frameIndex = 0; frameIndex < kSmokeFrameCount; ++frameIndex) {
        NullHiddenFrameSmokeFrameReport frameReport;
        std::pmr::string frameDiagnostics;

        const auto acquired = swapchain->acquireNextFrame();
        if (!acquired.success) {
            arp::core::appendDiagnostic(frameDiagnostics, acquired.diagnostics);
            frameReport.diagnostics = frameDiagnostics;
            report.frames.push_back(std::move(frameReport));
            return fail(report, frameDiagnostics, recycler);
        }
        frameReport.frameSerial = acquired.frameSerial;

        if (frameResourceIdWouldOverflow(acquired.frameSerial)) {
            arp::core::appendDiagnostic(
                frameDiagnostics, "hidden-frame smoke resource id overflow");
            frameReport.diagnostics = frameDiagnostics;
            report.frames.push_back(std::move(frameReport));
            return fail(report, frameDiagnostics, recycler);
        }

        const auto tracked = recycler.trackTransient(
            {
                GpuResourceId{kSurfaceFrameResourceBaseId + acquired.frameSerial},
                kSurfaceFrameResourceBytes,
                FrameResourceKind::SwapchainImage,
                FrameResourceScope::Surface,
                false,
            },
            acquired.frameSerial);
        if (!tracked.success) {
            frameReport.diagnostics = tracked.diagnostics;
            report.frames.push_back(std::move(frameReport));
            return fail(report, tracked.diagnostics, recycler);
        }
        frameReport.frameSlot = tracked.frameSlot;

        auto objectCreation4 = device_.createCommandEncoder({"NullHiddenFrameSmokeFrame"});
        if (!objectCreation4) {
            arp::core::appendDiagnostic(
                frameDiagnostics, objectCreation4.status().diagnosticIdView());
            frameReport.diagnostics = frameDiagnostics;
            report.frames.push_back(std::move(frameReport));
            return fail(report, frameDiagnostics, recycler);
        }
        auto encoder = std::move(objectCreation4).takeValue();

        auto pass = encoder->beginRenderPass({"HiddenBackbuffer", "HiddenBackbuffer"});
        if (!pass) {
            arp::core::appendDiagnostic(frameDiagnostics,
                arp::core::pmr::String(
                    pass.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource()));
            frameReport.diagnostics = frameDiagnostics;
            report.frames.push_back(std::move(frameReport));
            return fail(report, frameDiagnostics, recycler);
        }

        static const std::uint8_t kPushData[256] = {};
        if (!commandSucceeded(pass.value()->setPipeline(*renderPipeline), frameDiagnostics)
            || !commandSucceeded(
                pass.value()->bindIndexBuffer(*indices, IndexFormat::Uint16), frameDiagnostics)
            || !commandSucceeded(
                pass.value()->bindDescriptorSet(0, *frameDescriptorSet), frameDiagnostics)
            || !commandSucceeded(pass.value()->pushConstants(
                                     ShaderStage::Vertex | ShaderStage::Fragment, 0, 64, kPushData),
                frameDiagnostics)
            || !commandSucceeded(pass.value()->drawIndexed(3, 1, 0, 0, 0), frameDiagnostics)
            || !commandSucceeded(pass.value()->end(), frameDiagnostics)) {
            frameReport.diagnostics = frameDiagnostics;
            report.frames.push_back(std::move(frameReport));
            return fail(report, frameDiagnostics, recycler);
        }
        report.descriptorCompletenessValidated = true;

        auto commandBuffer = encoder->finish();
        if (!commandBuffer) {
            arp::core::appendDiagnostic(frameDiagnostics,
                arp::core::pmr::String(commandBuffer.status().diagnosticIdView(),
                    &arp::core::defaultCpuMemoryResource()));
            frameReport.diagnostics = frameDiagnostics;
            report.frames.push_back(std::move(frameReport));
            return fail(report, frameDiagnostics, recycler);
        }

        const auto submitted = device_.queue().submit(*commandBuffer.value());
        if (!submitted.success) {
            arp::core::appendDiagnostic(frameDiagnostics, submitted.diagnostics);
            frameReport.diagnostics = frameDiagnostics;
            report.frames.push_back(std::move(frameReport));
            return fail(report, frameDiagnostics, recycler);
        }
        frameReport.submittedCommandCount = submitted.submittedCommandCount;

        const auto presented = swapchain->present(acquired);
        frameReport.presentSucceeded = presented.success;
        if (!presented.success) {
            arp::core::appendDiagnostic(frameDiagnostics, presented.diagnostics);
            frameReport.diagnostics = frameDiagnostics;
            report.frames.push_back(std::move(frameReport));
            return fail(report, frameDiagnostics, recycler);
        }

        frameReport.releaseStats = recycler.releaseTransientForFrameSlot(tracked.frameSlot);
        if (!frameReport.releaseStats.success) {
            frameReport.diagnostics = frameReport.releaseStats.diagnostics;
            report.frames.push_back(std::move(frameReport));
            return fail(report, frameReport.releaseStats.diagnostics, recycler);
        }

        report.totalSubmittedCommandCount += submitted.submittedCommandCount;
        ++report.submittedFrameCount;
        report.frames.push_back(std::move(frameReport));
    }

    report.resourceStats = recycler.stats();
    const auto memoryStats = device_.memoryStats();
    report.backendFallbacksHiddenFromUpperLayer = report.backendFallbacksHiddenFromUpperLayer
        && memoryStats.backendFallbacksHiddenFromUpperLayer
        && report.resourceStats.backendFallbacksHiddenFromUpperLayer;
    report.nativeHandleExposedToUpperLayer = report.nativeHandleExposedToUpperLayer
        || report.resourceStats.nativeHandleExposedToUpperLayer;
    report.success = report.submittedFrameCount == kSmokeFrameCount
        && report.frames.size() == kSmokeFrameCount && report.backendFallbacksHiddenFromUpperLayer
        && !report.nativeHandleExposedToUpperLayer && report.resourceStats.pendingDestroyCount == 0u
        && report.resourceStats.transientResourceCount == 0u;
    if (!report.success) {
        arp::core::appendDiagnostic(
            report.diagnostics, "hidden-frame smoke report validation failed");
    }
    return report;
}

} // namespace arp::test
