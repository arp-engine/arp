#pragma once
#include "core/io/file_io.h"
#include "cpu_quota_factory_fixture.h"
#include "generated_shader_package_fixture.h"
#include "graphics_shader_module_artifact_fixture.h"
#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/backends/webgpu/webgpu_pipeline_preparation.h"
#include "rhi/gpu_device.h"
#include "single_storage_contract_fixture.h"
#include "webgpu_ordinary_physical_groups_fixture.h"
#include "webgpu_original_device_fixture.h"

#include <cassert>
#include <cstdio>
#include <string_view>
#include <type_traits>

namespace arp::test {
class WebGpuOrdinaryPipelineFixture final {
public:
    static void verifyContract()
    {
        using namespace rhi_webgpu;
        WebGpuOrdinaryPipelineBudget budget;
        assert(std::string_view(WebGpuOrdinaryPipelineObservation::validateBudget(budget))
            == "RHI-WEBGPU-ORDINARY-PIPELINE-VERSION");
        budget.contractVersion = 2u;
        assert(std::string_view(WebGpuOrdinaryPipelineObservation::validateBudget(budget))
            == "RHI-WEBGPU-ORDINARY-PIPELINE-OPT-IN");
        budget.prototypeOptIn = true;
        assert(std::string_view(WebGpuOrdinaryPipelineObservation::validateBudget(budget))
            == "RHI-WEBGPU-ORDINARY-PIPELINE-BUDGET");
        budget.maxGroups = 1u;
        budget.maxOriginalMetadataBytes = metadataBytes;
        budget.maxCpuMetadataBytes = metadataBytes;
        budget.maxShaderStages = 1u;
        budget.maxShaderModules = 1u;
        budget.maxShaderSourceBytes = 1u;
        assert(!WebGpuOrdinaryPipelineObservation::validateBudget(budget));
        budget.contractVersion = 1u;
        assert(std::string_view(WebGpuOrdinaryPipelineObservation::validateBudget(budget))
            == "RHI-WEBGPU-ORDINARY-PIPELINE-VERSION");
        budget.contractVersion = 2u;
        verifySourceInventory();
        WebGpuOrdinaryShaderValidationFixture::verifyContract();
        const char* diagnostic = nullptr;
        const std::shared_ptr<WebGpuNativeComputePipelinePayload> empty;
        assert(!WebGpuOrdinaryPipelineObservation::prepare(empty, budget, {}, diagnostic));
        assert(std::string_view(diagnostic) == "RHI-WEBGPU-ORDINARY-PIPELINE-QUOTA");
#if !defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        auto quota = core::makeShared<core::CpuMemoryQuota>(metadataBytes);
        auto unissued = core::makeShared<WebGpuNativeComputePipelinePayload>();
        assert(!WebGpuOrdinaryPipelineObservation::prepare(unissued, budget, quota, diagnostic));
        assert(std::string_view(diagnostic) == "RHI-WEBGPU-ORDINARY-PIPELINE-NATIVE-UNAVAILABLE"
            && !quota->liveBytes());
#endif
    }

    static void verifySourceInventory()
    {
        using namespace rhi_webgpu;
        using rhi::ShaderStage;
        static_assert(!std::is_default_constructible_v<WebGpuNativeShaderModulePayload>);
        core::pmr::Vector<WebGpuNativePipelineStageFact> stages;
        WebGpuNativePipelineShaderSourceContract::Inventory result;
        auto rejected = [&](bool graphics) {
            result = {9u, 99u};
            assert(std::string_view(
                       WebGpuNativePipelineShaderSourceContract::inspect(stages, graphics, result))
                == "RHI-WEBGPU-ORDINARY-PIPELINE-SOURCE-FACTS");
            assert(!result.modules && !result.bytes);
        };
        rejected(false);
        rejected(true);
        // Host stamps are metadata fixtures only, never native proof/handles.
        std::uint32_t first = 0u, second = 0u;
        stages.push_back({ShaderStage::Compute, "computeMain", {}, 24u, &first});
        assert(!WebGpuNativePipelineShaderSourceContract::inspect(stages, false, result));
        assert(result.modules == 1u && result.bytes == 24u);
        rejected(true);
        stages[0].stage = ShaderStage::None;
        rejected(false);
        stages[0].stage = ShaderStage::Compute | ShaderStage::Vertex;
        rejected(false);
        stages[0].stage = ShaderStage::Compute;
        stages[0].entry.clear();
        rejected(false);
        stages[0].entry = "computeMain";
        stages[0].sourceBytes = 0u;
        rejected(false);
        stages[0].sourceBytes = 24u;
        stages[0].moduleIdentity = nullptr;
        rejected(false);
        stages[0].moduleIdentity = &first;
        stages.push_back(stages[0]);
        rejected(false);
        stages[0].stage = ShaderStage::Vertex;
        stages[0].entry = "vertexMain";
        stages[1].stage = ShaderStage::Fragment;
        stages[1].entry = "fragmentMain";
        assert(!WebGpuNativePipelineShaderSourceContract::inspect(stages, true, result));
        assert(result.modules == 1u && result.bytes == 24u);
        ++stages[1].sourceBytes;
        rejected(true);
        --stages[1].sourceBytes;
        ++stages[1].sourceSha256[0];
        rejected(true);
        --stages[1].sourceSha256[0];
        stages[1].moduleIdentity = &second;
        assert(!WebGpuNativePipelineShaderSourceContract::inspect(stages, true, result));
        assert(result.modules == 2u && result.bytes == 48u);
        stages[0].sourceBytes = UINT64_MAX;
        rejected(true);
        stages[0].sourceBytes = UINT64_MAX - 24u;
        assert(!WebGpuNativePipelineShaderSourceContract::inspect(stages, true, result));
        assert(result.bytes == UINT64_MAX);
        rejected(false);
    }

#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    // Cold factories return before entering each independent async profile;
    // suspended continuations never retain unrelated profile construction locals.
    static core::UniquePtr<rhi_webgpu::WebGpuOrdinaryPipelineObservation> verifyActual()
    {
        verifyCompute();
        verifyGraphics();
        verifyStaticGraphics();
        verifyEmptyGraphics();
        std::puts("BINDLESS_RHI_ORDINARY_PIPELINE_OWNERSHIP_OK 7");
        return {};
    }

private:
    // Missing-native candidate is rejection-only; it cannot simulate a successful
    // backend pipeline. A failed bind must not publish its different layout.
    class MissingNativeComputePipeline final : public arp::rhi::ComputePipeline {
    public:
        explicit MissingNativeComputePipeline(const arp::rhi::PipelineLayout* layout)
            : layout_(layout)
        {}

        const arp::rhi::PipelineLayout* layout() const override { return layout_; }

        const arp::rhi::PipelineValidationReport& validationReport() const override
        {
            return report_;
        }

        const arp::rhi::ShaderReflectionDesc& shaderReflection() const override
        {
            return reflection_;
        }

        arp::rhi::ShaderSourceLanguage shaderSourceLanguage() const override
        {
            return arp::rhi::ShaderSourceLanguage::Slang;
        }

        bool backendFallbacksHiddenFromUpperLayer() const override { return true; }

        bool nativeHandleExposedToUpperLayer() const override { return false; }

    private:
        const arp::rhi::PipelineLayout* layout_;
        arp::rhi::PipelineValidationReport report_;
        arp::rhi::ShaderReflectionDesc reflection_;
    };

    // Foreign implementations are rejection-only. They match authored static
    // metadata but can never issue a WebGPU native descriptor payload.
    class MissingNativeSet final : public rhi::DescriptorSet {
    public:
        explicit MissingNativeSet(rhi::DescriptorLayoutDesc layout) : layout_(std::move(layout)) {}

        const rhi::DescriptorSetAllocation& allocation() const override { return allocation_; }

        const rhi::DescriptorLayoutDesc& layout() const override { return layout_; }

        bool isCurrentAllocation() const override { return true; }

        bool hasWrittenBinding(std::uint32_t) const override { return true; }

        rhi::ValidationResult validateBinding(std::uint32_t) const override { return {true, {}}; }

        rhi::ValidationResult validateBindingElement(std::uint32_t, std::uint32_t) const override
        {
            return {true, {}};
        }

        rhi::DescriptorSetStats stats() const override { return {}; }

    private:
        rhi::ValidationResult writeImpl(const rhi::DescriptorBindingWrite&) override
        {
            return {false, "FIXTURE-REJECTION-ONLY"};
        }

        rhi::DescriptorSetAllocation allocation_{true};
        rhi::DescriptorLayoutDesc layout_;
    };

    class MissingNativeTable final : public rhi::DescriptorTable {
    public:
        MissingNativeTable()
        {
            desc_.label = "Missing";
            desc_.stages = rhi::ShaderStage::Compute | rhi::ShaderStage::Fragment;
            desc_.capacity = 1u;
        }

        const rhi::DescriptorTableAllocation& allocation() const override { return allocation_; }

        const rhi::DescriptorTableDesc& desc() const override { return desc_; }

        bool isCurrentAllocation() const override { return true; }

        bool hasWrittenDescriptor(std::uint32_t) const override { return true; }

        rhi::ValidationResult validateDescriptor(std::uint32_t) const override
        {
            return {true, {}};
        }

        rhi::DescriptorTableStats stats() const override { return {}; }

    private:
        rhi::ValidationResult writeImpl(const rhi::DescriptorTableWrite&) override
        {
            return {false, "FIXTURE-REJECTION-ONLY"};
        }

        rhi::DescriptorTableAllocation allocation_{true};
        rhi::DescriptorTableDesc desc_;
    };

    static void verifyCompute()
    {
        using namespace rhi_webgpu;
        using namespace rhi;
        SingleStorageContractFixture computeFacts(ShaderStage::Compute);
        computeFacts.layout.descriptorLayouts[0].bindings[0].dynamicOffset = true;
        auto computePackage =
            generatedOrdinaryPackage("ordinary_indirect_producer", computeFacts.reflection);
        auto computeLayout = createWebGpuRhiPipelineLayout(computeFacts.layout);
        assert(computeLayout);
        ComputePipelineDesc compute;
        compute.label = "ordinary issued compute";
        compute.layout = computeLayout.get();
        compute.shaderPackage = &computePackage;
        compute.computeShader.entryPoint = "computeMain";
        compute.computeShader.stage = ShaderStage::Compute;
        const auto take = [](auto result, const char* operation) {
            if (!result) {
                const auto id = result.status().diagnosticIdView();
                std::fprintf(stderr,
                    "primary binding %s: %.*s\n",
                    operation,
                    static_cast<int>(id.size()),
                    id.data());
            }
            assert(result);
            return std::move(result).takeValue();
        };
        // Real public owning batch: no raw-recording authorization bypass.
        auto device = take(createWebGpuRhiDevice(WebGpuOriginalDeviceFixture::describe(
                               "primary binding commit", 1024u * 1024u, 4096u, 4096u)),
            "device");
        assert(device);
        auto ownedLayout = take(device->createPipelineLayout(computeFacts.layout), "ownedLayout");
        auto ownedState = compute;
        ownedState.layout = ownedLayout.get();
        auto ownedPipeline = take(device->createComputePipeline(ownedState), "ownedPipeline");
        auto buffer = take(device->createBuffer({"primary binding",
                               64u,
                               ResourceUsage::StorageBuffer,
                               MemoryUsage::CpuToGpu,
                               ResourceState::ShaderWrite}),
            "buffer");
        auto arena = take(device->createDescriptorArena({"primary binding", 2u, 2u}), "arena");
        auto set = take(arena->allocateDescriptorSet(
                            {"primary binding", computeFacts.layout.descriptorLayouts[0]}),
            "set");
        assert(ownedPipeline && buffer && set);
        assert(
            set->write({3u,
                           DescriptorType::StorageBuffer,
                           buffer->id(),
                           DescriptorResourceKind::Buffer})
                .success);
        auto wrongLayout = computeFacts.layout.descriptorLayouts[0];
        wrongLayout.name = "Wrong";
        auto wrong = take(arena->allocateDescriptorSet({"wrong binding", wrongLayout}), "wrong");
        assert(wrong
            && wrong
                ->write({3u,
                    DescriptorType::StorageBuffer,
                    buffer->id(),
                    DescriptorResourceKind::Buffer})
                .success);
        CommandEncoderDesc commandDesc{"primary binding commit"};
        commandDesc.ownedBatch = OwnedGraphicsCommandBatchBudget{
            1u, 80u, 1024u * 1024u, 160u, 160u * buffer->desc().sizeBytes};
        auto encoder = take(device->createCommandEncoder(commandDesc), "encoder");
        auto pass = encoder->beginComputePass({"primary binding commit"});
        assert(pass);
        const std::uint32_t zero = 0u;
        assert(!pass.value()->bindDescriptorSet(0u, *set, &zero, 1u));
        assert(pass.value()->setPipeline(*ownedPipeline));
        const auto count = encoder->recordedCommandCount();
        assert(!pass.value()->bindDescriptorSet(1u, *set, &zero, 1u));
        assert(!pass.value()->bindDescriptorSet(0u, *wrong, &zero, 1u));
        auto emptyLayout = take(device->createPipelineLayout({}), "emptyLayout");
        MissingNativeComputePipeline missing(emptyLayout.get());
        const auto rejectedPipeline = pass.value()->setPipeline(missing);
        assert(!rejectedPipeline
            && rejectedPipeline.status().diagnosticIdView()
                == "RHI-WEBGPU-COMPUTE-PIPELINE-NATIVE-PAYLOAD");
        assert(encoder->recordedCommandCount() == count);
        MissingNativeSet missingSet(computeFacts.layout.descriptorLayouts[0]);
        MissingNativeTable missingTable;
        const auto rejectedSet = pass.value()->bindDescriptorSet(0u, missingSet, &zero, 1u);
        const auto rejectedTable = pass.value()->bindDescriptorTable(1u, missingTable);
        assert(!rejectedSet
            && rejectedSet.status().diagnosticIdView()
                == "RHI-WEBGPU-DESCRIPTOR-SET-NATIVE-PAYLOAD-MISSING");
        assert(!rejectedTable
            && rejectedTable.status().diagnosticIdView()
                == "RHI-WEBGPU-DESCRIPTOR-TABLE-NATIVE-PAYLOAD-MISSING");
        assert(encoder->recordedCommandCount() == count);
        for (unsigned repeat = 0u; repeat < 64u; ++repeat)
            assert(pass.value()->bindDescriptorSet(0u, *set, &zero, 1u));
        assert(pass.value()->setPipeline(*ownedPipeline));
        assert(pass.value()->bindDescriptorSet(0u, *set, &zero, 1u));
        assert(pass.value()->end());
        const auto nativeBefore = inspectWebGpuRhiNativeCommandStats(*device);
        auto commands = encoder->finish(); // replays the authentic captured records
        if (!commands)
            std::fprintf(stderr,
                "primary binding commit finish: %.*s\n",
                static_cast<int>(commands.status().diagnosticIdView().size()),
                commands.status().diagnosticIdView().data());
        assert(commands);
        const auto nativeAfter = inspectWebGpuRhiNativeCommandStats(*device);
        assert(nativeAfter.nativeCompactBindGroupCreateCount
            == nativeBefore.nativeCompactBindGroupCreateCount + 2u);
        assert(nativeAfter.nativeCompactBindGroupReuseCount
            == nativeBefore.nativeCompactBindGroupReuseCount + 63u);
        assert(nativeAfter.nativeDescriptorBindRecordCount
            == nativeBefore.nativeDescriptorBindRecordCount + 65u);
        std::puts(
            "WEBGPU_PRIMARY_BINDING_COMMIT_OK failed-pipeline retained-layout 63-reuses pipeline-invalidation");
        // Finish holds the native scope transaction until submit or discard.
        // This fixture records no dispatch; discard before preparing another batch.
        std::move(commands).takeValue().reset();
        // OwnedBatch captures bindings first; native dynamic-range rejection
        // occurs during finish replay, both before and after group reuse.
        for (const unsigned validBinds : {0u, 64u}) {
            auto invalidEncoder = take(device->createCommandEncoder(commandDesc), "offset encoder");
            auto invalidPass = invalidEncoder->beginComputePass({"invalid dynamic range"});
            assert(invalidPass && invalidPass.value()->setPipeline(*ownedPipeline));
            for (unsigned repeat = 0u; repeat < validBinds; ++repeat)
                assert(invalidPass.value()->bindDescriptorSet(0u, *set, &zero, 1u));
            const std::uint32_t nonzeroOffset = 1u;
            assert(invalidPass.value()->bindDescriptorSet(0u, *set, &nonzeroOffset, 1u));
            assert(invalidPass.value()->end());
            const auto invalidCommands = invalidEncoder->finish();
            assert(!invalidCommands
                && invalidCommands.status().diagnosticIdView().find(
                       "RHI-DESCRIPTOR-WHOLE-BUFFER-DYNAMIC-RANGE-UNPROVEN")
                    != std::string_view::npos);
        }
        // Real render pipeline/pass. No table layout capability is requested:
        // foreign payload rejection happens before unsupported layout execution.
        SingleStorageContractFixture graphicsFacts(
            ShaderStage::Fragment, DescriptorType::ReadOnlyStorageBuffer);
        auto graphicsPackage =
            generatedOrdinaryPackage("ordinary_graphics_storage_read", graphicsFacts.reflection);
        auto graphicsLayout =
            take(device->createPipelineLayout(graphicsFacts.layout), "rejection layout");
        auto graphicsDesc = graphicsState();
        graphicsDesc.layout = graphicsLayout.get();
        graphicsDesc.shaderPackage = &graphicsPackage;
        graphicsDesc.vertexShader = graphicsPackage.entrypoints[0];
        graphicsDesc.fragmentShader = graphicsPackage.entrypoints[1];
        auto graphics = take(device->createRenderPipeline(graphicsDesc), "rejection pipeline");
        auto color = take(device->createTexture({"rejection",
                              {2u, 2u, 1u},
                              TextureFormat::Rgba8Unorm,
                              TextureUsage::RenderAttachment,
                              MemoryUsage::GpuOnly,
                              ResourceState::ColorAttachment}),
            "rejection color");
        auto renderEncoder = take(device->createCommandEncoder(commandDesc), "rejection encoder");
        RenderPassDesc renderDesc;
        renderDesc.colorAttachments.push_back(
            {"rejection", color->id(), TextureFormat::Rgba8Unorm, LoadOp::Clear, StoreOp::Store});
        auto render = renderEncoder->beginRenderPass(renderDesc);
        assert(render && render.value()->setPipeline(*graphics));
        const auto renderCount = renderEncoder->recordedCommandCount();
        const auto rejectedRenderTable = render.value()->bindDescriptorTable(1u, missingTable);
        assert(!rejectedRenderTable
            && rejectedRenderTable.status().diagnosticIdView()
                == "RHI-WEBGPU-DESCRIPTOR-TABLE-NATIVE-PAYLOAD-MISSING"
            && renderEncoder->recordedCommandCount() == renderCount);
        assert(render.value()->end());
        auto renderCommands = take(renderEncoder->finish(), "rejection render finish");
        assert(renderCommands);
        renderCommands.reset();
        std::puts(
            "WEBGPU_MISSING_DESCRIPTOR_PAYLOAD_OK compute-set compute-table render-table stable-rejection");
        auto genericCompute = [&] {
            return createWebGpuNativeComputePipelinePayload(compute);
        };
        WebGpuOrdinaryPhysicalGroupsFixture::verifyActual(
            verifyFactory(genericCompute, "ordinary-compute", false, &computePackage),
            "ordinary-compute");
        WebGpuOrdinaryPhysicalGroupsFixture::verifyActual(
            verifyFactory(genericCompute, "ordinary-compute-small-range", false, &computePackage),
            "ordinary-compute-small-range",
            4u,
            false,
            true);
    }

    static void verifyGraphics()
    {
        using namespace rhi_webgpu;
        using namespace rhi;
        auto state = graphicsState();
        GraphicsShaderModuleArtifactFixture::verify(
            "/ordinary-pipeline-fixture/ordinary_graphics_storage_read/ordinary_graphics_storage_read.graphics.module.yaml");
        SingleStorageContractFixture graphicsFacts(
            ShaderStage::Fragment, DescriptorType::ReadOnlyStorageBuffer);
        auto graphicsPackage =
            generatedOrdinaryPackage("ordinary_graphics_storage_read", graphicsFacts.reflection);
        auto graphicsLayout = createWebGpuRhiPipelineLayout(graphicsFacts.layout);
        assert(graphicsLayout);
        state.layout = graphicsLayout.get();
        state.shaderPackage = &graphicsPackage;
        state.vertexShader.entryPoint = "vertexMain";
        state.vertexShader.stage = ShaderStage::Vertex;
        state.fragmentShader.entryPoint = "fragmentMain";
        state.fragmentShader.stage = ShaderStage::Fragment;
        auto genericGraphics = [&] {
            return createWebGpuNativeRenderPipelinePayload(state);
        };
        WebGpuOrdinaryPhysicalGroupsFixture::verifyActual(
            verifyFactory(genericGraphics, "ordinary-graphics", false, &graphicsPackage),
            "ordinary-graphics");
    }

    static void verifyStaticGraphics()
    {
        using namespace rhi_webgpu;
        using namespace rhi;
        auto state = graphicsState();
        state.vertexShader.entryPoint = "vertexMain";
        state.vertexShader.stage = ShaderStage::Vertex;
        state.fragmentShader.entryPoint = "fragmentMain";
        state.fragmentShader.stage = ShaderStage::Fragment;
        SingleStorageContractFixture staticFacts(
            ShaderStage::Vertex | ShaderStage::Fragment, DescriptorType::ReadOnlyStorageBuffer);
        staticFacts.addBinding(8u, DescriptorType::ReadOnlyStorageBuffer, ShaderStage::Fragment);
        auto staticPackage =
            generatedOrdinaryPackage("ordinary_graphics_storage", staticFacts.reflection);
        auto staticLayout = createWebGpuRhiPipelineLayout(staticFacts.layout);
        assert(staticLayout);
        state.layout = staticLayout.get();
        state.shaderPackage = &staticPackage;
        auto staticGraphics = [&] {
            return createWebGpuNativeRenderPipelinePayload(state);
        };
        WebGpuOrdinaryPhysicalGroupsFixture::verifyActual(
            verifyFactory(staticGraphics, "ordinary-static-size", false, &staticPackage),
            "ordinary-static-size",
            4u,
            true);
    }

    static void verifyEmptyGraphics()
    {
        using namespace rhi_webgpu;
        using namespace rhi;
        auto state = graphicsState();
        state.vertexShader.entryPoint = "vertexMain";
        state.vertexShader.stage = ShaderStage::Vertex;
        state.fragmentShader.entryPoint = "fragmentMain";
        state.fragmentShader.stage = ShaderStage::Fragment;
        auto emptyPackage = generatedOrdinaryPackage("vertex_stream_instancing", {});
        auto emptyLayout = createWebGpuRhiPipelineLayout({});
        assert(emptyLayout);
        state.layout = emptyLayout.get();
        state.shaderPackage = &emptyPackage;
        // Existing Slang source declares POSITION0, POSITION1, COLOR0 in this order.
        state.vertexBuffers = {
            {0u, 8u, VertexInputRate::Vertex, {{0u, 0u, VertexFormat::Float32x2}}},
            {1u,
                24u,
                VertexInputRate::Instance,
                {{1u, 0u, VertexFormat::Float32x2}, {2u, 8u, VertexFormat::Float32x4}}}};
        auto zeroGroups = [&] {
            return createWebGpuNativeRenderPipelinePayload(state);
        };
        WebGpuOrdinaryPhysicalGroupsFixture::verifyActual(
            verifyFactory(zeroGroups, "ordinary-zero-groups", true, &emptyPackage),
            "ordinary-zero-groups");
        verifyRenderBundleRecording(state);
    }

    static void verifyRenderBundleRecording(rhi::RenderPipelineDesc state)
    {
        using namespace rhi;
        using namespace rhi_webgpu;
        constexpr auto vertexBytes = 3u * 8u;
        constexpr auto instanceBytes = 2u * 24u;
        constexpr auto indexBytes = 4u * sizeof(std::uint32_t);
        // This facade requires the baseline atomic push budget and one WebGPU
        // aligned staging request even when this recording-only case uses neither.
        constexpr std::uint64_t stagingRequestAlignment = 256u;
        auto deviceDesc = WebGpuOriginalDeviceFixture::describe("bundle recording owner",
            vertexBytes + instanceBytes + indexBytes,
            kL2AtomicPushConstantLimitBytes,
            stagingRequestAlignment);
        auto owner = createWebGpuRhiDevice(deviceDesc).takeValue();
        auto peer = createWebGpuRhiDevice(deviceDesc).takeValue();
        assert(owner && peer);
        auto& device = *owner;
        // Reuse the generated Slang artifact above. The instance stream uses a
        // noncontiguous logical slot; authored stream count is not a slot limit.
        auto layout = device.createPipelineLayout({}).takeValue();
        assert(layout);
        state.layout = layout.get();
        state.vertexShader = state.shaderPackage->entrypoints[0];
        state.fragmentShader = state.shaderPackage->entrypoints[1];
        state.vertexBuffers[1].slot = 3u;
        auto pipeline = device.createRenderPipeline(state).takeValue();
        state.label = "bundle replacement pipeline";
        auto replacement = device.createRenderPipeline(state).takeValue();
        assert(pipeline && replacement);
        const auto buffer = [&](const char* name, std::uint64_t bytes, ResourceUsage usage) {
            auto result = device.createBuffer(
                {name, bytes, usage, MemoryUsage::CpuToGpu, ResourceState::ShaderRead});
            assert(result);
            return std::move(result).takeValue();
        };
        auto vertices = buffer("bundle vertices", vertexBytes, ResourceUsage::VertexBuffer);
        auto instances = buffer("bundle instances", instanceBytes, ResourceUsage::VertexBuffer);
        auto indices = buffer("bundle indices", indexBytes, ResourceUsage::IndexBuffer);
        RenderBundleDesc desc;
        desc.label = "ordinary native bundle ranges";
        desc.colorFormats = {state.colorFormat};
        desc.maxCommandCount = 8u;
        const auto begin = [&] {
            auto result = device.createRenderBundleEncoder(desc);
            assert(result);
            auto encoder = std::move(result).takeValue();
            assert(encoder->setPipeline(*pipeline).ok());
            return encoder;
        };
        const auto rejected =
            [](const CommandValidationResult& result, std::string_view id, std::uint32_t commands) {
                assert(!result && result.status().diagnosticIdView() == id
                    && result.recordedCommandCount() == commands);
            };
        {
            auto peerLayout = peer->createPipelineLayout({}).takeValue();
            auto peerState = state;
            peerState.layout = peerLayout.get();
            auto foreignPipeline = peer->createRenderPipeline(peerState).takeValue();
            auto foreignVertices = peer->createBuffer(vertices->desc()).takeValue();
            auto foreignIndices = peer->createBuffer(indices->desc()).takeValue();
            auto foreignArena =
                peer->createDescriptorArena({"foreign bundle descriptors", 1u, 1u}).takeValue();
            assert(foreignPipeline && foreignVertices && foreignIndices && foreignArena);
            auto foreignDescriptor =
                foreignArena
                    ->allocateDescriptorSet({"foreign bundle descriptor",
                        {"one uniform binding",
                            {{0u, DescriptorType::UniformBuffer, ShaderStage::Vertex, 1u}}}})
                    .takeValue();
            assert(foreignDescriptor);
            auto encoder = begin();
            const auto id = "RHI-WEBGPU-RENDER-BUNDLE-DEVICE-MISMATCH";
            const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
            rejected(encoder->setPipeline(*foreignPipeline), id, 1u);
            rejected(encoder->bindVertexBuffer(0u, *foreignVertices, 0u), id, 1u);
            rejected(encoder->bindIndexBuffer(*foreignIndices, IndexFormat::Uint32, 0u), id, 1u);
            rejected(encoder->bindDescriptorSet(0u, *foreignDescriptor), id, 1u);
            assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
            // Rejected foreign state leaves the original pipeline usable.
            assert(encoder->bindVertexBuffer(0u, *vertices, 0u).ok());
            assert(encoder->bindVertexBuffer(3u, *instances, 0u).ok());
            assert(encoder->draw(3u, 2u, 0u, 0u).ok());
            assert(encoder->finish());
        }
        {
            auto encoder = begin();
            rejected(encoder->draw(3u, 2u, 0u, 0u), "RHI-VERTEX-INPUT-BINDING-MISSING", 1u);
            assert(encoder->bindVertexBuffer(0u, *vertices, 0u).ok());
            assert(encoder->bindVertexBuffer(3u, *instances, 0u).ok());
            rejected(encoder->draw(4u, 2u, 0u, 0u), "RHI-VERTEX-INPUT-FETCH-RANGE", 3u);
            rejected(encoder->draw(3u, 2u, 1u, 0u), "RHI-VERTEX-INPUT-FETCH-RANGE", 3u);
            rejected(encoder->draw(3u, 3u, 0u, 0u), "RHI-VERTEX-INPUT-FETCH-RANGE", 3u);
            rejected(encoder->draw(3u, 2u, 0u, 1u), "RHI-VERTEX-INPUT-FETCH-RANGE", 3u);
            assert(encoder->bindVertexBuffer(0u, *vertices, 20u).ok());
            rejected(encoder->draw(1u, 1u, 0u, 0u), "RHI-VERTEX-INPUT-BUFFER-RANGE", 4u);
            rejected(encoder->bindIndexBuffer(*indices, static_cast<IndexFormat>(255u), 0u),
                "RHI-INDEX-INPUT-FORMAT-UNKNOWN",
                4u);
            rejected(encoder->bindIndexBuffer(*indices, IndexFormat::Uint32, 2u),
                "RHI-WEBGPU-RENDER-BUNDLE-INDEX-BIND-ARGUMENTS-INVALID",
                4u);
            assert(encoder->bindIndexBuffer(*indices, IndexFormat::Uint32, 0u).ok());
            rejected(encoder->drawIndexed(5u, 1u, 0u, 0, 0u), "RHI-INDEX-INPUT-DRAW-RANGE", 5u);
            rejected(encoder->drawIndexed(2u, 1u, 3u, 0, 0u), "RHI-INDEX-INPUT-DRAW-RANGE", 5u);
        }
        {
            auto differentState = state;
            differentState.viewport.width = 1u;
            auto different = device.createRenderPipeline(differentState).takeValue();
            assert(different);
            auto encoder = begin();
            // An unused bind imposes no static raster requirement.
            assert(encoder->setPipeline(*different).ok());
            assert(encoder->setPipeline(*pipeline).ok());
            assert(encoder->bindVertexBuffer(0u, *vertices, 0u).ok());
            assert(encoder->bindVertexBuffer(3u, *instances, 0u).ok());
            assert(encoder->draw(3u, 2u, 0u, 0u).ok());
            assert(encoder->setPipeline(*different).ok());
            rejected(encoder->draw(3u, 2u, 0u, 0u),
                "RHI-WEBGPU-RENDER-BUNDLE-INHERITED-RASTER-STATE-MISMATCH",
                7u);
            // The failed draw did not replace earlier raster requirements.
            assert(encoder->finish());
        }
        {
            desc.maxCommandCount = 1u;
            auto encoder = begin();
            const auto id = "RHI-WEBGPU-RENDER-BUNDLE-COMMAND-BUDGET";
            const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
            rejected(encoder->setPipeline(*pipeline), id, 1u);
            rejected(encoder->bindVertexBuffer(0u, *vertices, 0u), id, 1u);
            rejected(encoder->bindIndexBuffer(*indices, IndexFormat::Uint32, 0u), id, 1u);
            rejected(encoder->draw(3u, 1u, 0u, 0u), id, 1u);
            rejected(encoder->drawIndexed(3u, 1u, 0u, 0, 0u), id, 1u);
            assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        }
        {
            desc.maxCommandCount = 7u;
            auto encoder = begin();
            assert(encoder->bindVertexBuffer(0u, *vertices, 0u).ok());
            assert(encoder->bindVertexBuffer(3u, *instances, 0u).ok());
            assert(encoder->draw(3u, 2u, 0u, 0u).ok());
            assert(encoder->bindVertexBuffer(0u, *vertices, 0u).ok());
            std::weak_ptr<WebGpuNativeRenderPipelinePayload> earlier =
                webGpuNativePayloadFor(*pipeline);
            assert(encoder->setPipeline(*replacement).ok());
            pipeline.reset();
            assert(!earlier.expired());
            assert(encoder->draw(3u, 2u, 0u, 0u).ok());
            auto result = encoder->finish();
            assert(result && result.value()->commandCount() == desc.maxCommandCount);
            assert(!encoder->finish());
        }
        // This fixture creates real native encodings but does not submit them.
        // Submission, output and authentic indexed extrema require other evidence.
        std::puts("BINDLESS_RHI_NATIVE_BUNDLE_RECORDING_RANGES_OK");
    }

public:
    static rhi::RenderPipelineDesc graphicsState()
    {
        rhi::RenderPipelineDesc result;
        result.label = "ordinary issued graphics";
        result.colorFormat = rhi::TextureFormat::Rgba8Unorm;
        result.hasViewport = true;
        result.viewport = {0, 0, 2, 2, 0, 1};
        result.hasScissor = true;
        result.scissor = {0, 0, 2, 2};
        return result;
    }

public:
    static rhi::ShaderPackageDesc ordinaryPackage(
        const char* fixture, const rhi::ShaderReflectionDesc& reflection)
    {
        rhi::ShaderPackageDesc result;
        result.label = "DescriptorFixture";
        core::pmr::String prefix("/ordinary-pipeline-fixture/");
        prefix += fixture;
        prefix += '/';
        prefix += fixture;
        result.slangModulePath = prefix + ".slang";
        result.artifacts = {
            prefix + ".spv", prefix + ".metal", prefix + ".wgsl", prefix + ".reflection.yaml"};
        result.reflection = reflection;
        // Test-authored logical facts are independently checked against the
        // generated source/target YAML by loadWebGpuBindingSpaceLowering.
        return result;
    }

public:
    static rhi::ShaderPackageDesc generatedOrdinaryPackage(
        const char* fixture, const rhi::ShaderReflectionDesc& reflection)
    {
        auto result = ordinaryPackage(fixture, reflection);
        if (std::string_view(fixture) == "ordinary_indirect_producer") {
            result.entrypoints = {
                {result.slangModulePath, "computeMain", rhi::ShaderStage::Compute}};
        } else {
            result.entrypoints = {{result.slangModulePath, "vertexMain", rhi::ShaderStage::Vertex},
                {result.slangModulePath, "fragmentMain", rhi::ShaderStage::Fragment}};
        }
        auto publication = result.slangModulePath;
        publication.resize(publication.size() - std::string_view(".slang").size());
        publication += ".artifact-set.yaml";
        rhi::test::GeneratedShaderPackageFixture::prepare(result, publication.c_str());
        return result;
    }

private:
    template <class Factory>
    static core::UniquePtr<rhi_webgpu::WebGpuOrdinaryPipelineObservation> verifyFactory(
        Factory& factory,
        const char* name,
        bool zeroGroups = false,
        rhi::ShaderPackageDesc* ordinary = nullptr)
    {
        using namespace rhi_webgpu;
        using Pipeline = typename decltype(factory())::element_type;
        auto originalQuota = core::makeShared<core::CpuMemoryQuota>(metadataBytes);
        auto originalFactory = [&] {
            core::CpuMemoryQuotaScope scope(originalQuota);
            try {
                return factory();
            } catch (const std::bad_alloc&) {
                return std::shared_ptr<Pipeline>();
            }
        };
        CpuQuotaFactoryFixture originalAdmission(originalQuota);
        const auto originalPeak = originalAdmission.measure(originalFactory);
        originalAdmission.verify(originalPeak, originalFactory);
        assert(!originalQuota->liveBytes());
        {
            core::CpuMemoryQuotaLease pressure(originalQuota, originalQuota->limitBytes());
            assert(pressure.charged() && !originalFactory());
        }
        auto pipeline = originalFactory();
        assert(pipeline && pipeline->issuedContract());
        const auto& issued = *pipeline->issuedContract();
        assert(!issued.artifactInput());
        if constexpr (std::is_same_v<Pipeline, WebGpuNativeComputePipelinePayload>) {
            assert(std::string_view(
                       WebGpuOriginalArtifactComputeFactory::validateConsumedOriginal(pipeline))
                == "RHI-ORIGINAL-ARTIFACT-CONSUMPTION-RECEIPT-MISSING");
        }
        assert(issued.quota() == originalQuota && pipeline->pendingBindingFacts.empty()
            && pipeline->pendingShaderFacts.empty());
        assert(issued.semantics().groupCount == pipeline->bindGroupCount);
        if (zeroGroups)
            assert(!pipeline->bindGroupCount && issued.facts().empty() && issued.sets().empty());
        else
            assert(pipeline->bindGroupCount && !issued.facts().empty());
        for (const auto& fact : issued.facts()) {
            assert(fact.mapping.logicalBinding == fact.shape.binding && fact.shape.arrayCount);
            assert(fact.nativeDeclaredMinimumBytes
                == 0u); // Deferred shader-size check, never a range proof.
        }
        WebGpuOrdinaryPipelineBudget budget{2u,
            true,
            pipeline->bindGroupCount + 1u,
            static_cast<std::uint32_t>(issued.sets().size()),
            static_cast<std::uint32_t>(issued.bindings().size()),
            static_cast<std::uint32_t>(issued.tables().size()),
            metadataBytes,
            metadataBytes};
        WebGpuNativePipelineShaderSourceContract::Inventory inventory;
        assert(!WebGpuNativePipelineShaderSourceContract::inspect(
            issued.stages(), issued.graphics().graphics, inventory));
        assert(inventory.modules == 1u);
        assert(issued.stages().size() == (issued.graphics().graphics ? 2u : 1u));
        auto sourceFile = ordinary ? core::readTextFile(ordinary->artifacts.wgslPath)
                                   : core::TextFileReadResult{};
        if (ordinary)
            assert(sourceFile.success);
        for (const auto& stage : issued.stages()) {
            const auto* entry = stage.stage == rhi::ShaderStage::Compute ? "computeMain"
                : stage.stage == rhi::ShaderStage::Vertex                ? "vertexMain"
                                                                         : "fragmentMain";
            assert(stage.entry == entry);
            core::StringView source;
            core::pmr::String sourceDiagnostic;
            source = {sourceFile.text.data(), sourceFile.text.size()};
            const auto digest = core::Sha256::digest(source);
            assert(stage.sourceBytes == source.size()
                && std::equal(digest.begin(), digest.end(), stage.sourceSha256.begin()));
        }
        budget.maxShaderStages = issued.stages().size();
        budget.maxShaderModules = inventory.modules;
        budget.maxShaderSourceBytes = inventory.bytes;
        budget.maxColorTargets = issued.graphics().colorFormats.size();
        auto quota = core::makeShared<core::CpuMemoryQuota>(metadataBytes);
        const char* diagnostic = nullptr;
        auto observe = [&] {
            return WebGpuOrdinaryPipelineObservation::prepare(pipeline, budget, quota, diagnostic);
        };
        auto expect = [&](const char* id) {
            const auto before = quota->liveBytes();
            assert(
                !observe() && std::string_view(diagnostic) == id && quota->liveBytes() == before);
        };
        budget.contractVersion = 1u;
        expect("RHI-WEBGPU-ORDINARY-PIPELINE-VERSION");
        budget.contractVersion = 2u;
        --budget.maxShaderStages;
        expect(budget.maxShaderStages ? "RHI-WEBGPU-ORDINARY-PIPELINE-SOURCE-CAPACITY"
                                      : "RHI-WEBGPU-ORDINARY-PIPELINE-BUDGET");
        ++budget.maxShaderStages;
        --budget.maxShaderModules;
        expect(budget.maxShaderModules ? "RHI-WEBGPU-ORDINARY-PIPELINE-SOURCE-CAPACITY"
                                       : "RHI-WEBGPU-ORDINARY-PIPELINE-BUDGET");
        ++budget.maxShaderModules;
        --budget.maxShaderSourceBytes;
        expect("RHI-WEBGPU-ORDINARY-PIPELINE-SOURCE-CAPACITY");
        ++budget.maxShaderSourceBytes;
        if (budget.maxColorTargets) {
            --budget.maxColorTargets;
            expect("RHI-WEBGPU-ORDINARY-PIPELINE-SOURCE-CAPACITY");
            ++budget.maxColorTargets;
        }
        budget.maxCpuMetadataBytes--;
        expect("RHI-WEBGPU-ORDINARY-PIPELINE-QUOTA");
        budget.maxCpuMetadataBytes++;
        budget.maxOriginalMetadataBytes--;
        expect("RHI-WEBGPU-ORDINARY-PIPELINE-ORIGINAL-QUOTA");
        budget.maxOriginalMetadataBytes++;
        if (!zeroGroups) {
            budget.maxGroups = pipeline->bindGroupCount - 1u;
            expect(budget.maxGroups ? "RHI-WEBGPU-ORDINARY-PIPELINE-CAPACITY"
                                    : "RHI-WEBGPU-ORDINARY-PIPELINE-BUDGET");
            budget.maxGroups = pipeline->bindGroupCount;
            budget.maxSets--;
            expect("RHI-WEBGPU-ORDINARY-PIPELINE-CAPACITY");
            budget.maxSets++;
            budget.maxBindings--;
            expect("RHI-WEBGPU-ORDINARY-PIPELINE-CAPACITY");
            budget.maxBindings++;
        }
        if (budget.maxTables) {
            budget.maxTables--;
            expect("RHI-WEBGPU-ORDINARY-PIPELINE-CAPACITY");
            budget.maxTables++;
        }
        CpuQuotaFactoryFixture admission(quota);
        const auto snapshotPeak = admission.measure(observe);
        admission.verify(snapshotPeak, observe);
        {
            core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes());
            assert(pressure.charged());
            expect("RHI-WEBGPU-ORDINARY-PIPELINE-PREPARATION-ALLOCATION");
        }
        auto canonical = pipeline;
        pipeline = std::shared_ptr<Pipeline>(quota, canonical.get());
        expect("RHI-WEBGPU-ORDINARY-PIPELINE-ORIGINAL-OWNER");
        pipeline = core::makeShared<Pipeline>();
        expect("RHI-WEBGPU-ORDINARY-PIPELINE-UNISSUED");
        pipeline.reset();
        expect("RHI-WEBGPU-ORDINARY-PIPELINE-ORIGINAL-OWNER");
        pipeline = factory(); // Legacy, without a source quota, remains unadmitted.
        assert(pipeline && !pipeline->issuedContract()->quota());
        expect("RHI-WEBGPU-ORDINARY-PIPELINE-ORIGINAL-QUOTA");
        pipeline = std::move(canonical);
        auto observed = observe();
        assert(observed && !observed->validateForDevice(issued.nativeDevice()));
        assert(std::string_view(observed->validateForDevice(nullptr))
            == "RHI-WEBGPU-ORDINARY-PIPELINE-DEVICE-MISMATCH");
        assert(std::string_view(observed->validateForDevice(issued.nativeObject()))
            == "RHI-WEBGPU-ORDINARY-PIPELINE-DEVICE-MISMATCH");
        if (ordinary) {
            const auto originalPath = ordinary->artifacts.wgslPath;
            const auto originalHash = issued.stages()[0].sourceSha256;
            ordinary->artifacts.wgslPath = "/not-the-consumed-original.wgsl";
            assert(!observed->validate() && issued.stages()[0].sourceSha256 == originalHash);
            ordinary->artifacts.wgslPath = originalPath;
        }
        for (std::uint32_t group = 0u; group < pipeline->bindGroupCount; ++group) {
            WGPUBindGroupLayout native = nullptr;
            if constexpr (std::is_same_v<Pipeline, WebGpuNativeComputePipelinePayload>)
                native = wgpuComputePipelineGetBindGroupLayout(pipeline->pipeline, group);
            else
                native = wgpuRenderPipelineGetBindGroupLayout(pipeline->pipeline, group);
            assert(native);
            wgpuBindGroupLayoutRelease(native);
        }
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        {
            core::CpuMemoryQuotaScope scope(quota);
            core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes() - quota->liveBytes());
            assert(pressure.charged());
            auto changed = [&] {
                assert(std::string_view(observed->validate())
                    == "RHI-WEBGPU-ORDINARY-PIPELINE-IDENTITY-CHANGED");
            };
            const auto object = pipeline->pipeline;
            pipeline->pipeline = nullptr;
            changed();
            pipeline->pipeline = object;
            const auto layout = pipeline->layout;
            pipeline->layout = nullptr;
            changed();
            pipeline->layout = layout;
            ++pipeline->shaderPackageHash;
            changed();
            --pipeline->shaderPackageHash;
            ++pipeline->bindGroupCount;
            changed();
            --pipeline->bindGroupCount;
            ++pipeline->pushConstantGroup;
            changed();
            --pipeline->pushConstantGroup;
            ++pipeline->pushConstantBinding;
            changed();
            --pipeline->pushConstantBinding;
            pipeline->usesPushConstantGroup = !pipeline->usesPushConstantGroup;
            changed();
            pipeline->usesPushConstantGroup = !pipeline->usesPushConstantGroup;
            pipeline->hasValidatedInputAttachmentLowering =
                !pipeline->hasValidatedInputAttachmentLowering;
            changed();
            pipeline->hasValidatedInputAttachmentLowering =
                !pipeline->hasValidatedInputAttachmentLowering;
            if (!pipeline->descriptorBindings.empty()) {
                ++pipeline->descriptorBindings[0].webGpuBinding;
                changed();
                --pipeline->descriptorBindings[0].webGpuBinding;
                assert(issued.facts()[0].mapping == issued.bindings()[0]);
            }
            if (!pipeline->descriptorSetGroups.empty()) {
                ++pipeline->descriptorSetGroups[0].logicalSet;
                changed();
                --pipeline->descriptorSetGroups[0].logicalSet;
            }
            if (!pipeline->descriptorTables.empty()) {
                ++pipeline->descriptorTables[0].capacity;
                changed();
                --pipeline->descriptorTables[0].capacity;
            }
            if constexpr (std::is_same_v<Pipeline, WebGpuNativeRenderPipelinePayload>) {
                pipeline->hasViewport = !pipeline->hasViewport;
                changed();
                pipeline->hasViewport = !pipeline->hasViewport;
                pipeline->hasScissor = !pipeline->hasScissor;
                changed();
                pipeline->hasScissor = !pipeline->hasScissor;
                auto field = [&](auto& value) {
                    const auto saved = value;
                    ++value;
                    changed();
                    value = saved;
                };
                field(pipeline->viewport.x);
                field(pipeline->viewport.y);
                field(pipeline->viewport.width);
                field(pipeline->viewport.height);
                field(pipeline->viewport.minDepth);
                field(pipeline->viewport.maxDepth);
                field(pipeline->scissor.x);
                field(pipeline->scissor.y);
                field(pipeline->scissor.width);
                field(pipeline->scissor.height);
                field(pipeline->vertexBufferCount);
                field(pipeline->sampleCount);
                const auto topology = pipeline->primitiveTopology;
                pipeline->primitiveTopology = rhi::PrimitiveTopology::PointList;
                changed();
                pipeline->primitiveTopology = topology;
                const auto depth = pipeline->depthStencilFormat;
                pipeline->depthStencilFormat = rhi::TextureFormat::D32Float;
                changed();
                pipeline->depthStencilFormat = depth;
                if (!pipeline->colorFormats.empty()) {
                    const auto color = pipeline->colorFormats[0];
                    pipeline->colorFormats[0] = rhi::TextureFormat::Rgba16Float;
                    changed();
                    pipeline->colorFormats[0] = color;
                }
            }
            assert(!observed->validate()
                && core::defaultCpuAllocator().stats().allocationCount == allocations);
        }
        std::weak_ptr<Pipeline> original = pipeline;
        pipeline.reset();
        assert(!original.expired() && originalQuota->liveBytes() && !observed->validate());
        observed.reset();
        assert(original.expired() && !quota->liveBytes());
        original.reset();
        assert(!originalQuota->liveBytes());
        pipeline = originalFactory();
        observed = observe();
        pipeline.reset();
        assert(observed);
        std::printf("BINDLESS_RHI_ORDINARY_PIPELINE_CASE_OK %s %llu %llu\n",
            name,
            static_cast<unsigned long long>(originalPeak),
            static_cast<unsigned long long>(snapshotPeak));
        return observed;
    }
#endif
private:
    // Explicit fixture ceiling; exact/one-less values are measured from each
    // real factory and cold observation, never interpreted as driver GPU bytes.
    static constexpr std::uint64_t metadataBytes = 1024u * 1024u;
};
} // namespace arp::test
