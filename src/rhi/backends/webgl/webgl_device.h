#pragma once

#include "rhi/backends/webgl/webgl_execution.h"
#include "rhi/frontend/command/ordered_graphics_execution.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "rhi/gpu_device.h"
#include "rhi/semantics/webgl_cpu_retirement.h"
#include "rhi/semantics/webgl_device_composition.h"

namespace arp::rhi::webgl {
class WebGlDevice final : public GpuDevice {
    class ConstructionKey {
        friend class WebGlDevice;
        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };

public:
    WebGlDevice(ConstructionKey,
        core::UniquePtr<WebGlResources>,
        std::shared_ptr<core::CpuMemoryQuota>,
        std::shared_ptr<const DiagnosticSink>);
    ~WebGlDevice() override;
    static core::UniquePtr<WebGlDevice> create(core::UniquePtr<WebGlResources>,
        const semantics::WebGlDeviceCompositionRequest&,
        const std::shared_ptr<core::CpuMemoryQuota>&,
        const char*& diagnostic,
        std::shared_ptr<const DiagnosticSink> sink = {});

    Result<core::UniquePtr<OriginalOrderedGraphicsExecution>> createOrderedGraphicsExecution(
        const OrderedGraphicsExecutionRequest&, const std::shared_ptr<core::CpuMemoryQuota>&);

    const char* selectPipelineInputs(const std::shared_ptr<PipelineLayout>&,
        const std::shared_ptr<const shader::WebGlShaderProgramArtifact>&,
        const semantics::WebGlPipelineCreationRequest&);
    Status prepareCommand(const std::shared_ptr<RenderPipeline>&,
        const std::shared_ptr<WebGlFramebuffer>&,
        const semantics::PreparedGraphicsCommandsRequest&,
        const std::shared_ptr<core::CpuMemoryQuota>&);
    Status prepareCommand(core::ArrayView<std::shared_ptr<RenderPipeline>>,
        const std::shared_ptr<WebGlFramebuffer>&,
        const semantics::PreparedGraphicsCommandsRequest&,
        const std::shared_ptr<core::CpuMemoryQuota>&);
    Status prepareCommand(core::ArrayView<std::shared_ptr<RenderPipeline>>,
        core::ArrayView<std::shared_ptr<WebGlFramebuffer>>,
        const semantics::PreparedGraphicsCommandsRequest&,
        const std::shared_ptr<core::CpuMemoryQuota>&);
    core::UniquePtr<WebGlFramebuffer> createFramebuffer(GpuTexture&, GpuTexture*);
    std::shared_ptr<WebGlFramebuffer> canvasFramebuffer(Swapchain&, const AcquiredFrame&);
    const char* enableCanvasReuse(Swapchain&, const semantics::WebGlCanvasReuseRequest&);
    const char* recycleCanvas(Swapchain&, const AcquiredFrame&, core::UniquePtr<GpuTexture>&);
    CommandValidationResult uploadTexture(GpuTexture&, const semantics::WebGlColdTextureUpload&);
    const char* diagnostic() const noexcept;
    semantics::WebGlExecutionTelemetryReport executionTelemetry() const noexcept;
    const semantics::WebGlRuntimeProfile& profile() const noexcept;
    const char* enableRecovery(const semantics::WebGlContextRecoveryRequest&);
    const char* enableSurfaceLifecycle(const semantics::WebGlSurfaceLifecycleRequest&);
    semantics::WebGlCpuRetirementReport retireCpu(const semantics::WebGlCpuRetirementRequest&);
    semantics::WebGlContextPhase contextPhase() const noexcept;
    core::UniquePtr<WebGlResources> restoreResources(
        const semantics::WebGlResourceOwnershipRequest&,
        std::shared_ptr<core::CpuMemoryQuota>,
        std::shared_ptr<core::CpuMemoryQuota>,
        const char*&);

    Backend backend() const override;
    MemoryStats memoryStats() const override;
    GpuQueue& queue() override;
    void waitIdle() override;
    semantics::ShutdownDrainReport drainForShutdown(
        const semantics::ShutdownDrainRequest&) override;

private:
    Result<core::UniquePtr<GpuTexture>> executeTextureCreation(const TextureDesc&) override;
    Result<core::UniquePtr<GpuTextureView>> executeTextureViewCreation(
        const GpuTexture&, const TextureViewDesc&) override;
    Result<core::UniquePtr<GpuTexture>> executePlacedTextureCreation(
        const TextureDesc&, const GpuMemoryHeap&, std::uint64_t) override;
    Result<core::UniquePtr<GpuBuffer>> executeBufferCreation(const BufferDesc&) override;
    Result<core::UniquePtr<GpuBufferView>> executeBufferViewCreation(
        const GpuBuffer&, const BufferViewDesc&) override;
    Result<core::UniquePtr<GpuSampler>> executeSamplerCreation(const SamplerDesc&) override;
    Status executeBufferWrite(GpuBuffer&, const void*, std::uint64_t, std::uint64_t) override;

public:
    PipelineValidationReport validateRenderPipeline(const RenderPipelineDesc&) override;
    PipelineValidationReport validateComputePipeline(const ComputePipelineDesc&) override;
    PipelineCache& pipelineCache() override;
    DescriptorCache& descriptorCache() override;

private:
    Result<TexturePlacementRequirements> executeTexturePlacementQuery(const TextureDesc&) override;
    Result<core::UniquePtr<PipelineLayout>> executePipelineLayoutCreation(
        const PipelineLayoutDesc&) override;
    Result<core::UniquePtr<DescriptorArena>> executeDescriptorArenaCreation(
        const DescriptorArenaDesc&) override;
    Result<core::UniquePtr<RenderPipeline>> executeRenderPipelineCreation(
        const RenderPipelineDesc&) override;
    Result<core::UniquePtr<CommandEncoder>> executeCommandEncoderCreation(
        const CommandEncoderDesc&) override;

    Result<core::UniquePtr<ComputePipeline>> executeComputePipelineCreation(
        const ComputePipelineDesc&) override;
    Result<core::UniquePtr<SecondaryCommandEncoder>> executeSecondaryCommandEncoderCreation(
        const SecondaryCommandEncoderDesc&) override;
    Result<core::UniquePtr<RenderBundleEncoder>> executeRenderBundleEncoderCreation(
        const RenderBundleDesc&) override;
    Result<core::UniquePtr<Swapchain>> executeSwapchainCreation(const SwapchainDesc&) override;
    Result<core::UniquePtr<GpuFence>> executeFenceCreation() override;
    Result<core::UniquePtr<GpuSemaphore>> executeSemaphoreCreation() override;
    Result<core::UniquePtr<GpuTimelineSemaphore>> executeTimelineSemaphoreCreation(
        std::uint64_t) override;

private:
    Result<core::UniquePtr<QueryPool>> executeQueryPoolCreation(const QueryPoolDesc&) override;
    Result<core::UniquePtr<GpuMemoryHeap>> executeMemoryHeapCreation(
        std::uint64_t, std::uint64_t, MemoryUsage) override;
    DeviceCapabilities discoverCapabilities() const;
    bool backendDeviceLost() const noexcept override;

    template <class T> core::UniquePtr<T> reject(const char* id)
    {
        diagnostic_ = id;
        return {};
    }

    std::shared_ptr<WebGlResources> resources_;
    core::LifetimeEpoch frameExecutionLifetime_;
    std::shared_ptr<core::CpuMemoryQuota> quota_;
    core::pmr::String pipelinePolicy_{&core::defaultCpuMemoryResource()};
    core::pmr::String descriptorPolicy_{&core::defaultCpuMemoryResource()};
    PipelineCache pipelines_;
    DescriptorCache descriptors_;
    std::shared_ptr<PipelineLayout> layout_;
    std::shared_ptr<const shader::WebGlShaderProgramArtifact> artifact_;
    semantics::WebGlPipelineCreationRequest pipelineRequest_;
    core::UniquePtr<CommandEncoder> prepared_;
    const char* diagnostic_ = nullptr;
};
} // namespace arp::rhi::webgl
