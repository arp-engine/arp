#pragma once

#include "renderer/render_graph/render_graph.h"
#include "renderer/renderer_common.h"
#include "renderer/volumetric_cloud/cloud_gpu_contract.h"
#include "tests/fixtures/submission_outcome_queue.h"
#include "tests/fixtures/vulkan_heap_owner_fixture.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace arp::tests::cloud {

// Real public compute/transfer through either FrameGraph or direct recording.
// Native retirement and GPU-only chains use the same production queue/completion.
// Private dispatch-admission regressions remain until their API coverage migrates.
class ComputeProbe final {
    friend class GraphicsProbe;

public:
    ComputeProbe(rhi::GpuDevice& device,
        const char* name,
        rhi::Extent2D extent,
        std::uint64_t inputBytes,
        bool previous,
        bool directRecording = false,
        bool sampledDepth = false)
        : device_(device), extent_(extent), inputBytes_(inputBytes),
          directRecording_(directRecording), sampledDepth_(sampledDepth),
          outputBytes_(
              std::uint64_t(extent.width) * extent.height * sizeof(renderer::cloud::CloudGpuSample))
    {
        using D = rhi::DescriptorType;
        bindings_.name = name;
        bindings_.bindings = {{0u, D::UniformBuffer, rhi::ShaderStage::Compute},
            {1u, D::ReadOnlyStorageBuffer, rhi::ShaderStage::Compute},
            {3u, D::StorageBuffer, rhi::ShaderStage::Compute}};
        if (previous)
            bindings_.bindings.push_back({2u, D::ReadOnlyStorageBuffer, rhi::ShaderStage::Compute});
        if (sampledDepth_) {
            assert(directRecording_ && !previous);
            rhi::DescriptorBindingDesc depth{2u, D::SampledTexture, rhi::ShaderStage::Compute};
            depth.textureViewDimensionConstrained = true;
            depth.textureViewDimension = rhi::TextureViewDimension::Texture2D;
            depth.depthTexture = true;
            depth.sampledTextureFilterable = false;
            bindings_.bindings.push_back(depth);
        }
        rhi::PipelineLayoutDesc ld;
        ld.descriptorLayouts.push_back(bindings_);
        ld.descriptorSets.push_back({0u, bindings_.name});
        layout_ = device_.createPipelineLayout(ld).takeValue();
        assert(layout_);
        const auto path = core::pmr::String(ARP_CLOUD_SHADER_DIR) + "/" + name + ".slang";
        package_.label = name;
        package_.slangModulePath = path;
        package_.entrypoints.push_back(
            {path, "computeMain", rhi::ShaderStage::Compute, rhi::ShaderSourceLanguage::Slang});
        package_.artifacts.spirvPath = renderer::detail::replaceShaderExtension(path, ".spv");
        package_.artifacts.mslPath = renderer::detail::replaceShaderExtension(path, ".metal");
        package_.artifacts.wgslPath = renderer::detail::replaceShaderExtension(path, ".wgsl");
        package_.artifacts.reflectionPath =
            renderer::detail::replaceShaderExtension(path, ".reflection.yaml");
        assert(renderer::hydrateShaderPackageReflectionFromArtifact(package_));
        for (const auto& binding : bindings_.bindings)
            package_.reflection.descriptorBindings.push_back(
                rhi::makeShaderReflectionBinding(0u, binding));
        rhi::ComputePipelineDesc pd;
        pd.label = name;
        pd.layout = layout_.get();
        pd.shaderPackage = &package_;
        pd.computeShader = package_.entrypoints.front();
        pipeline_ = device_.createComputePipeline(pd).takeValue();
        arena_ = device_.createDescriptorArena({name, 1u, 4u}).takeValue();
        assert(pipeline_ && arena_);
        set_ = arena_->allocateDescriptorSet({name, bindings_}).takeValue();
        assert(set_);
        constants_ = buffer("Cloud.ProbeConstants",
            sizeof(renderer::cloud::CloudGpuConstants),
            rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu);
        input_ = buffer("Cloud.ProbeInput",
            inputBytes_,
            rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu);
        if (previous)
            previous_ = buffer("Cloud.ProbePrevious",
                outputBytes_,
                rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopyDst,
                rhi::MemoryUsage::CpuToGpu);
        output_ = buffer("Cloud.ProbeOutput",
            outputBytes_,
            rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopySrc,
            rhi::MemoryUsage::GpuOnly,
            directRecording_ ? rhi::ResourceState::ShaderWrite : rhi::ResourceState::Undefined);
        staging_ = buffer("Cloud.ProbeReadback",
            outputBytes_,
            rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::GpuToCpu,
            directRecording_ ? rhi::ResourceState::CopyDst : rhi::ResourceState::Undefined);
        bind(0u, D::UniformBuffer, constants_);
        bind(1u, D::ReadOnlyStorageBuffer, input_);
        if (previous_)
            bind(2u, D::ReadOnlyStorageBuffer, previous_);
        bind(3u, D::StorageBuffer, output_);
        if (sampledDepth_) {
            depth_ = core::shareUnique(device_
                    .createTexture({"Cloud.ProbeDepth",
                        {extent.width, extent.height, 1u},
                        rhi::TextureFormat::D32Float,
                        rhi::TextureUsage::Sampled | rhi::TextureUsage::RenderAttachment})
                    .takeValue());
            assert(depth_);
            rhi::TextureViewDesc vd;
            vd.label = "Cloud.ProbeDepthView";
            vd.format = rhi::TextureFormat::D32Float;
            vd.usage = rhi::TextureUsage::Sampled;
            vd.aspect = rhi::TextureAspect::Depth;
            depthView_ = device_.createTextureView(*depth_, vd).takeValue();
            assert(depthView_
                && set_
                    ->write({2u,
                        D::SampledTexture,
                        depthView_->id(),
                        rhi::DescriptorResourceKind::TextureView})
                    .success);
        }
    }

    core::pmr::Vector<renderer::cloud::CloudGpuSample> run(
        const renderer::cloud::CloudGpuConstants& constants,
        const void* input,
        const void* previous = nullptr,
        float depth = 1.0f)
    {
        assert(device_.writeBuffer(*constants_, &constants, sizeof(constants)).ok());
        assert(device_.writeBuffer(*input_, input, inputBytes_).ok());
        if (previous_)
            assert(previous && device_.writeBuffer(*previous_, previous, outputBytes_).ok());
        if (sampledDepth_)
            produceDepth(depth);
        if (directRecording_)
            return runDirect();
        render_graph::FrameGraph graph(device_);
        rhi::CommandEncoderDesc budget{"Cloud.ProbeGraph"};
        // One barrier per authored use at most; compute (5) and transfer (3).
        budget.maxRecordedCommandCount = 3u + (previous_ ? 1u : 0u) + 2u + 5u + 3u;
        budget.maxResourceOwners = 4u + (previous_ ? 1u : 0u) + 2u;
        budget.maxVertexBufferSlots = 0u;
        budget.maxDescriptorStorageBytes = 0u;
        graph.setCommandEncoderDesc(budget);
        const auto outputHandle = graph.importBufferRef(output_);
        auto pass = graph.addPass("Cloud.ProbeCompute");
        pass.read(graph.importBufferRef(constants_), rhi::ResourceState::ShaderRead)
            .read(graph.importBufferRef(input_), rhi::ResourceState::ShaderRead)
            .write(outputHandle, rhi::ResourceState::ShaderWrite);
        if (previous_)
            pass.read(graph.importBufferRef(previous_), rhi::ResourceState::ShaderRead);
        pass.execute([&](render_graph::RenderContext& rc) {
            auto compute = rc.commands().beginComputePass({"Cloud.ProbeCompute"});
            assert(compute && compute.value()->setPipeline(*pipeline_).ok()
                && compute.value()->bindDescriptorSet(0u, *set_).ok()
                && compute.value()
                    ->dispatch((extent_.width + 7u) / 8u, (extent_.height + 7u) / 8u, 1u)
                    .ok()
                && compute.value()->end().ok());
        });
        graph.addPass("Cloud.ProbeCopy")
            .read(outputHandle, rhi::ResourceState::CopySrc)
            .write(graph.importBufferRef(staging_), rhi::ResourceState::CopyDst)
            .externalSideEffects()
            .execute([&](render_graph::RenderContext& rc) {
                auto transfer = rc.commands().beginTransferPass({"Cloud.ProbeCopy"});
                assert(transfer
                    && transfer.value()
                        ->copyBufferToBuffer({output_->id(), staging_->id(), 0u, 0u, outputBytes_})
                        .ok()
                    && transfer.value()->end().ok());
            });
        graph.execute();
        device_.waitIdle();
        return readback(*staging_);
    }

    void verifyNativeTemporalChain(const renderer::cloud::CloudGpuConstants& constants,
        const core::pmr::Vector<renderer::cloud::CloudGpuSample>& expected,
        const std::shared_ptr<rhi_vulkan::VulkanRhiRuntime>& runtime,
        bool dropWrapper)
    {
        using namespace rhi_vulkan;
        assert(directRecording_ && sampledDepth_ && !previous_
            && expected.size() * sizeof(expected.front()) == outputBytes_);
        ComputeProbe next(device_, "cloud_temporal", extent_, outputBytes_, true, true);
        auto reset = constants;
        reset.previousCamera.w = 0.0f;
        assert(device_.writeBuffer(*next.constants_, &reset, sizeof(reset)).ok());
        assert(device_.writeBuffer(*next.previous_, expected.data(), outputBytes_).ok());
        next.bind(1u, rhi::DescriptorType::ReadOnlyStorageBuffer, output_);
        rhi::ResourceBarrierDesc read;
        read.resource = output_->id();
        read.before = rhi::ResourceState::ShaderWrite;
        read.after = rhi::ResourceState::ShaderRead;
        read.sourceStages = read.destinationStages = rhi::PipelineStage::ComputeShader;
        read.sourceAccess = rhi::ResourceAccess::ShaderWrite;
        read.destinationAccess = rhi::ResourceAccess::ShaderRead;
        auto restore = read;
        std::swap(restore.before, restore.after);
        std::swap(restore.sourceAccess, restore.destinationAccess);
        rhi::CommandEncoderDesc budget{"Cloud.PublicTemporalChain"};
        // Raw depth/pipeline/set/output, temporal pipeline/set/output, readback.
        // Descriptor owners themselves retain their immutable resource closure.
        constexpr std::uint32_t owners = 4u + 3u + 1u;
        budget.maxResourceOwners = owners;
        budget.maxVertexBufferSlots = 0u;
        budget.maxDescriptorStorageBytes = 0u;
        // Depth round trip (2), raw dispatch (5), read (1), temporal dispatch
        // (5), readback with restore (5), raw restore (1). Finish adds no unit.
        budget.maxRecordedCommandCount = 2u + 5u + 1u + 5u + 5u + 1u;
        {
            auto shortBudget = budget;
            shortBudget.maxResourceOwners = owners - 1u;
            auto command = device_.createCommandEncoder(shortBudget).takeValue();
            assert(recordOrdinaryDispatch(*command).ok() && command->transition(*output_, read).ok()
                && next.recordOrdinaryDispatch(*command).ok());
            const auto copies =
                inspectVulkanRhiNativeResourceStats(device_).nativeBufferCopyRecordCount;
            const auto refused = next.recordOrdinaryReadback(*command);
            assert(!refused && refused.diagnosticIdView() == "RHI-RECORDING-RESOURCE-OWNER-CAPACITY"
                && inspectVulkanRhiNativeResourceStats(device_).nativeBufferCopyRecordCount
                    == copies);
        }
        assert(vulkanRhiBufferStateCommitted(*output_)
            && vulkanRhiBufferStateCommitted(*next.output_)
            && output_->state() == rhi::ResourceState::ShaderWrite
            && next.output_->state() == rhi::ResourceState::ShaderWrite);
        auto command = device_.createCommandEncoder(budget).takeValue();
        assert(recordOrdinaryDispatch(*command).ok() && command->transition(*output_, read).ok()
            && next.recordOrdinaryDispatch(*command).ok()
            && next.recordOrdinaryReadback(*command).ok()
            && command->transition(*output_, restore).ok()
            && command->recordedCommandCount() == *budget.maxRecordedCommandCount);
        auto commands = command->finish().takeValue();
        command.reset();
        auto gate = device_.createTimelineSemaphore(0u).takeValue();
        const auto submitted =
            device_.queue().submit(*commands, gate.get(), 1u, nullptr, 0u, nullptr);
        assert(submitted.accepted() && submitted.ok() && submitted.completion()
            && submitted.completion()->kind() == rhi::GpuCompletionKind::Native);
        const auto completion = submitted.completion();
        if (dropWrapper)
            commands.reset();
        retireCompletedVulkanRhiSubmittedCommands(*runtime);
        const bool pending = completion->poll().state == rhi::GpuCompletionState::Pending;
        gate->signal(1u);
        assert(completion->wait().ok() && pending && completion->completed());
        commands.reset();
        const auto actual = next.readback(*next.staging_);
        assert(std::memcmp(actual.data(), expected.data(), outputBytes_) == 0);
        std::printf("public GPU-only raymarch -> temporal reset -> staging: %llu exact bytes, "
                    "ordinary owner capacity rollback, command dropped=%d PASS\n",
            static_cast<unsigned long long>(outputBytes_),
            dropWrapper);
    }

    void verifyNativeRetirement(
        const std::shared_ptr<rhi_vulkan::VulkanRhiRuntime>& runtime, bool dropWrapper)
    {
        using namespace rhi_vulkan;
        assert(directRecording_);
        rhi::CommandEncoderDesc budget{"Cloud.PublicComputeCustody"};
        // Pipeline and descriptor aggregate, output and readback, optional depth.
        budget.maxResourceOwners = 2u + 2u + (sampledDepth_ ? 1u : 0u);
        budget.maxVertexBufferSlots = 0u;
        budget.maxDescriptorStorageBytes = 0u;
        budget.maxRecordedCommandCount = (sampledDepth_ ? 2u : 0u) + 5u + 5u;
        const std::array<std::weak_ptr<void>, 8u> owners{vulkanRhiNativePayload(*set_),
            vulkanRhiNativePayload(*pipeline_),
            vulkanRhiNativePayload(*constants_),
            vulkanRhiNativePayload(*input_),
            vulkanRhiNativePayload(*output_),
            vulkanRhiNativePayload(*staging_),
            depth_ ? vulkanRhiNativePayload(*depth_) : nullptr,
            depthView_ ? vulkanRhiNativePayload(*depthView_) : nullptr};
        {
            auto cancelled = device_.createCommandEncoder(budget).takeValue();
            assert(
                recordOrdinaryDispatch(*cancelled).ok() && recordOrdinaryReadback(*cancelled).ok());
        }
        assert(vulkanRhiBufferStateCommitted(*output_)
            && output_->state() == rhi::ResourceState::ShaderWrite);
        auto encoder = device_.createCommandEncoder(budget).takeValue();
        assert(recordOrdinaryDispatch(*encoder).ok() && recordOrdinaryReadback(*encoder).ok()
            && encoder->recordedCommandCount() == *budget.maxRecordedCommandCount);
        auto commands = encoder->finish().takeValue();
        encoder.reset();
        auto gate = device_.createTimelineSemaphore(0u).takeValue();
        SubmissionOutcomeQueue queue(device_.queue());
        // This fixture is not a device-issued queue. Its outcome hook delegates
        // accepted work to the original queue's public submit/admission path.
        const auto submissions = queue.submitCount();
        queue.reject = true;
        const auto rejected = queue.executeSubmit(*commands, gate.get(), 1u, nullptr, 0u, nullptr);
        assert(!rejected.accepted() && !rejected.completion()
            && rejected.status().diagnosticIdView() == "test-submit-rejected"
            && queue.submitCount() == submissions);
        queue.reject = false;
        queue.failAfterAcceptance = true;
        const auto submitted = queue.executeSubmit(*commands, gate.get(), 1u, nullptr, 0u, nullptr);
        assert(submitted.accepted() && !submitted.ok() && submitted.completion()
            && submitted.status().diagnosticIdView() == "test-post-submit-report-failed"
            && submitted.completion()->kind() == rhi::GpuCompletionKind::Native);
        const auto completion = submitted.completion();
        set_.reset();
        arena_.reset();
        pipeline_.reset();
        layout_.reset();
        constants_.reset();
        input_.reset();
        output_.reset();
        staging_.reset();
        previous_.reset();
        depthView_.reset();
        depth_.reset();
        if (dropWrapper)
            commands.reset();
        retireCompletedVulkanRhiSubmittedCommands(*runtime);
        const bool pending = completion->poll().state == rhi::GpuCompletionState::Pending;
        const auto retainedCount = sampledDepth_ ? owners.size() : owners.size() - 2u;
        const bool retained =
            std::all_of(owners.begin(), owners.begin() + retainedCount, [](const auto& owner) {
                return !owner.expired();
            });
        // Signal before assertions so a failed observation never strands the queue.
        gate->signal(1u);
        assert(completion->wait().ok() && pending && retained && completion->completed());
        assert(std::all_of(owners.begin(), owners.end(), [](const auto& owner) {
            return owner.expired();
        }));
        commands.reset();
        std::printf(
            "public cloud compute cancellation/delayed native retirement, wrappers destroyed, "
            "command dropped=%d PASS\n",
            dropWrapper);
    }

private:
    rhi::Status recordOrdinaryDispatch(rhi::CommandEncoder& command)
    {
        if (sampledDepth_) {
            rhi::ResourceBarrierDesc state;
            state.resource = depth_->id();
            state.textureSubresources = rhi::defaultTextureSubresourceRange(depth_->desc());
            state.before = rhi::ResourceState::ShaderRead;
            state.after = rhi::ResourceState::DepthAttachment;
            state.sourceStages = rhi::PipelineStage::ComputeShader;
            state.destinationStages = rhi::PipelineStage::DepthStencil;
            state.sourceAccess = rhi::ResourceAccess::ShaderRead;
            state.destinationAccess = rhi::ResourceAccess::DepthStencilWrite;
            if (const auto result = command.transition(*depth_, state); !result.ok())
                return result.status();
            std::swap(state.before, state.after);
            std::swap(state.sourceStages, state.destinationStages);
            std::swap(state.sourceAccess, state.destinationAccess);
            if (const auto result = command.transition(*depth_, state); !result.ok())
                return result.status();
        }
        auto created = command.beginComputePass({"Cloud.PublicDispatch"});
        if (!created)
            return created.status();
        auto pass = std::move(created).takeValue();
        if (const auto result = pass->setPipeline(*pipeline_); !result.ok())
            return result.status();
        if (const auto result = pass->bindDescriptorSet(0u, *set_); !result.ok())
            return result.status();
        if (const auto result =
                pass->dispatch((extent_.width + 7u) / 8u, (extent_.height + 7u) / 8u, 1u);
            !result.ok())
            return result.status();
        return pass->end().status();
    }

    rhi::Status recordOrdinaryReadback(rhi::CommandEncoder& command)
    {
        rhi::ResourceBarrierDesc barrier;
        barrier.resource = output_->id();
        barrier.before = rhi::ResourceState::ShaderWrite;
        barrier.after = rhi::ResourceState::CopySrc;
        barrier.sourceStages = rhi::PipelineStage::ComputeShader;
        barrier.destinationStages = rhi::PipelineStage::Transfer;
        barrier.sourceAccess = rhi::ResourceAccess::ShaderWrite;
        barrier.destinationAccess = rhi::ResourceAccess::TransferRead;
        if (const auto result = command.transition(*output_, barrier); !result.ok())
            return result.status();
        auto created = command.beginTransferPass({"Cloud.PublicReadback"});
        if (!created)
            return created.status();
        auto pass = std::move(created).takeValue();
        if (const auto result =
                pass->copyBufferToBuffer({output_->id(), staging_->id(), 0u, 0u, outputBytes_});
            !result.ok())
            return result.status();
        if (const auto result = pass->end(); !result.ok())
            return result.status();
        pass.reset();
        std::swap(barrier.before, barrier.after);
        std::swap(barrier.sourceStages, barrier.destinationStages);
        std::swap(barrier.sourceAccess, barrier.destinationAccess);
        return command.transition(*output_, barrier).status();
    }

    // Depth production is a separate public graph submission with its own budget.
    void produceDepth(float value)
    {
        render_graph::FrameGraph graph(device_);
        rhi::CommandEncoderDesc budget{"Cloud.ProbeDepth"};
        budget.maxRecordedCommandCount = 2u + 2u; // Two uses and begin/end clear.
        budget.maxResourceOwners = 1u;
        budget.maxVertexBufferSlots = 0u;
        budget.maxDescriptorStorageBytes = 0u;
        graph.setCommandEncoderDesc(budget);
        const auto depth = graph.importTextureRef(depth_);
        graph.addPass("Cloud.ProbeDepthClear")
            .write(depth, rhi::ResourceState::DepthAttachment)
            .execute([&](render_graph::RenderContext& rc) {
                rhi::RenderPassDesc pass;
                pass.label = "Cloud.ProbeDepthClear";
                pass.hasDepthStencilAttachment = true;
                pass.depthStencilAttachment = {"Depth",
                    depth_->id(),
                    rhi::TextureFormat::D32Float,
                    rhi::LoadOp::Clear,
                    rhi::StoreOp::Store};
                pass.depthStencilAttachment.depthClearValue = value;
                auto encoder = rc.commands().beginRenderPass(pass);
                assert(encoder && encoder.value()->end().ok());
            });
        graph.addPass("Cloud.ProbeDepthRead")
            .read(depth, rhi::ResourceState::ShaderRead)
            .externalSideEffects()
            .execute([](render_graph::RenderContext&) {});
        graph.execute();
        device_.waitIdle();
    }

    core::pmr::Vector<renderer::cloud::CloudGpuSample> readback(const rhi::GpuBuffer& buffer)
    {
        const auto payload = rhi_vulkan::vulkanRhiNativePayload(buffer);
        core::pmr::String diagnostic;
        assert(payload && payload->backendInvalidateMappedRead(0u, outputBytes_, diagnostic));
        core::pmr::Vector<renderer::cloud::CloudGpuSample> result(
            outputBytes_ / sizeof(renderer::cloud::CloudGpuSample));
        std::memcpy(result.data(), payload->backendMappedData(), outputBytes_);
        return result;
    }

    std::shared_ptr<rhi::GpuBuffer> buffer(const char* label,
        std::uint64_t bytes,
        rhi::ResourceUsage usage,
        rhi::MemoryUsage memory,
        rhi::ResourceState state = rhi::ResourceState::Undefined)
    {
        const auto initial =
            memory == rhi::MemoryUsage::CpuToGpu ? rhi::ResourceState::ShaderRead : state;
        auto result = core::shareUnique(
            device_.createBuffer({label, bytes, usage, memory, initial}).takeValue());
        assert(result);
        return result;
    }

    void verifyDispatchAdmission()
    {
        if (dispatchAdmissionChecked_)
            return;
        using namespace rhi_vulkan;
        // Every refusal uses production recording and emits no native dispatch.
        const auto publicDispatch = [&](rhi::Extent3D groups, bool bindSet, const char* id) {
            rhi::CommandEncoderDesc budget{"Cloud.PublicDispatchAdmission"};
            budget.maxRecordedCommandCount = 5u;
            budget.maxResourceOwners = 2u;
            budget.maxVertexBufferSlots = 0u;
            budget.maxDescriptorStorageBytes = 0u;
            auto encoder = device_.createCommandEncoder(budget).takeValue();
            assert(encoder);
            auto pass = encoder->beginComputePass({}).takeValue();
            assert(pass && pass->setPipeline(*pipeline_).ok());
            if (bindSet)
                assert(pass->bindDescriptorSet(0u, *set_).ok());
            const auto before = inspectVulkanRhiNativeResourceStats(device_);
            const auto count = encoder->recordedCommandCount();
            const auto result = pass->dispatch(groups.width, groups.height, groups.depth);
            assert(!result.ok());
            if (id)
                assert(result.status().diagnosticIdView() == id);
            const auto after = inspectVulkanRhiNativeResourceStats(device_);
            assert(encoder->recordedCommandCount() == count
                && after.nativeExecutableDispatchRecordCount
                    == before.nativeExecutableDispatchRecordCount
                && after.nativeCommandBufferRecordCount == before.nativeCommandBufferRecordCount);
        };
        publicDispatch({1u, 1u, 1u}, false, nullptr);
        for (const auto groups :
            {rhi::Extent3D{0u, 1u, 1u}, rhi::Extent3D{1u, 0u, 1u}, rhi::Extent3D{1u, 1u, 0u}})
            publicDispatch(groups, true, "RHI-COMPUTE-DISPATCH-GROUPS");
        const auto& published = device_.capabilities().computeResources;
        const std::array limits{published.maxComputeWorkgroupCountX,
            published.maxComputeWorkgroupCountY,
            published.maxComputeWorkgroupCountZ};
        for (unsigned axis = 0u; axis < limits.size(); ++axis) {
            assert(limits[axis]);
            if (limits[axis] == UINT32_MAX)
                continue;
            rhi::Extent3D groups{1u, 1u, 1u};
            if (axis == 0u)
                groups.width = limits[axis] + 1u;
            if (axis == 1u)
                groups.height = limits[axis] + 1u;
            if (axis == 2u)
                groups.depth = limits[axis] + 1u;
            publicDispatch(groups, true, "RHI-COMPUTE-DISPATCH-LIMIT");
        }
        for (const auto owners : {0u, 1u}) {
            rhi::CommandEncoderDesc budget{"Cloud.PublicOwnerAdmission"};
            budget.maxRecordedCommandCount = 5u;
            budget.maxResourceOwners = owners;
            budget.maxVertexBufferSlots = 0u;
            budget.maxDescriptorStorageBytes = 0u;
            auto encoder = device_.createCommandEncoder(budget).takeValue();
            assert(encoder);
            auto pass = encoder->beginComputePass({}).takeValue();
            assert(pass);
            const auto before = inspectVulkanRhiNativeResourceStats(device_);
            const auto pipeline = pass->setPipeline(*pipeline_);
            const auto refused = owners ? pass->bindDescriptorSet(0u, *set_) : pipeline;
            assert((owners ? pipeline.ok() : !pipeline.ok()) && !refused.ok()
                && refused.status().diagnosticIdView() == "RHI-RECORDING-RESOURCE-OWNER-CAPACITY"
                && inspectVulkanRhiNativeResourceStats(device_).nativeExecutableDispatchRecordCount
                    == before.nativeExecutableDispatchRecordCount);
        }
        // Wrong committed state and a foreign journal are separate refusals.
        rhi::ResourceBarrierDesc changed;
        changed.resource = output_->id();
        changed.before = rhi::ResourceState::ShaderWrite;
        changed.after = rhi::ResourceState::ShaderRead;
        assert(transitionVulkanRhiBuffer(*output_, changed).ok());
        publicDispatch({1u, 1u, 1u}, true, "RHI-VULKAN-DESCRIPTOR-BUFFER-STATE");
        std::swap(changed.before, changed.after);
        assert(transitionVulkanRhiBuffer(*output_, changed).ok());
        const auto foreignJournal = [&](rhi::GpuBuffer* buffer, rhi::GpuTexture* texture) {
            rhi::CommandEncoderDesc budget{"Cloud.PublicForeignJournal"};
            budget.maxRecordedCommandCount = 1u;
            budget.maxResourceOwners = 1u;
            budget.maxVertexBufferSlots = 0u;
            budget.maxDescriptorStorageBytes = 0u;
            auto encoder = device_.createCommandEncoder(budget).takeValue();
            assert(encoder);
            rhi::ResourceBarrierDesc same;
            same.resource = buffer ? buffer->id() : texture->id();
            same.before = same.after =
                buffer ? rhi::ResourceState::ShaderWrite : rhi::ResourceState::ShaderRead;
            same.sourceStages = same.destinationStages = rhi::PipelineStage::ComputeShader;
            same.sourceAccess = same.destinationAccess =
                buffer ? rhi::ResourceAccess::ShaderWrite : rhi::ResourceAccess::ShaderRead;
            if (texture)
                same.textureSubresources = rhi::defaultTextureSubresourceRange(texture->desc());
            const auto result =
                buffer ? encoder->transition(*buffer, same) : encoder->transition(*texture, same);
            assert(result.ok());
            publicDispatch({1u, 1u, 1u},
                true,
                buffer ? "RHI-VULKAN-DESCRIPTOR-BUFFER-STATE"
                       : "RHI-VULKAN-DESCRIPTOR-TEXTURE-STATE");
            encoder.reset();
            assert(buffer ? vulkanRhiBufferStateCommitted(*buffer)
                          : vulkanRhiTextureStateCommitted(*texture));
        };
        foreignJournal(output_.get(), nullptr);
        if (sampledDepth_) {
            changed.resource = depth_->id();
            changed.textureSubresources = rhi::defaultTextureSubresourceRange(depth_->desc());
            changed.before = rhi::ResourceState::ShaderRead;
            changed.after = rhi::ResourceState::DepthAttachment;
            assert(transitionVulkanRhiTexture(*depth_, changed).ok());
            publicDispatch({1u, 1u, 1u}, true, "RHI-VULKAN-DESCRIPTOR-TEXTURE-STATE");
            std::swap(changed.before, changed.after);
            assert(transitionVulkanRhiTexture(*depth_, changed).ok());
            foreignJournal(nullptr, depth_.get());
        }
        dispatchAdmissionChecked_ = true;
    }

    core::pmr::Vector<renderer::cloud::CloudGpuSample> runDirect()
    {
        verifyDispatchAdmission();
        constexpr std::uint32_t repeats = 32u;
        rhi::CommandEncoderDesc budget{"Cloud.PublicCompute"};
        // Each repetition has optional depth barriers, compute begin/bind/bind/
        // dispatch/end and one write dependency; readback adds five units.
        budget.maxRecordedCommandCount = repeats * ((sampledDepth_ ? 2u : 0u) + 5u + 1u) + 5u;
        budget.maxResourceOwners = 2u + 2u + (sampledDepth_ ? 1u : 0u);
        budget.maxVertexBufferSlots = 0u;
        budget.maxDescriptorStorageBytes = 0u;
        auto encoder = device_.createCommandEncoder(budget).takeValue();
        const rhi::ResourceMemoryBarrierDesc dependency{output_->id(),
            rhi::PipelineStage::ComputeShader,
            rhi::PipelineStage::ComputeShader,
            rhi::ResourceAccess::ShaderWrite,
            rhi::ResourceAccess::ShaderWrite};
        for (std::uint32_t repeat = 0u; repeat < repeats; ++repeat) {
            assert(recordOrdinaryDispatch(*encoder).ok()
                && encoder->memoryBarrier(*output_, dependency).ok());
        }
        assert(recordOrdinaryReadback(*encoder).ok()
            && encoder->recordedCommandCount() == *budget.maxRecordedCommandCount);
        auto commands = encoder->finish().takeValue();
        encoder.reset();
        core::UniquePtr<rhi::GpuTextureView> replacementDepthView;
        if (sampledDepth_) {
            replacementDepthView =
                device_.createTextureView(*depth_, depthView_->desc()).takeValue();
            const auto result = set_->write({2u,
                rhi::DescriptorType::SampledTexture,
                replacementDepthView->id(),
                rhi::DescriptorResourceKind::TextureView});
            assert(!result.success
                && result.diagnostics.find("RHI-DESCRIPTOR-RECORDED-STORAGE-IN-USE:") == 0u);
        }
        auto replacement = buffer("Cloud.ProbeReplacement",
            sizeof(renderer::cloud::CloudGpuConstants),
            rhi::ResourceUsage::UniformBuffer,
            rhi::MemoryUsage::CpuToGpu);
        const rhi::DescriptorBindingWrite rewrite{0u,
            rhi::DescriptorType::UniformBuffer,
            replacement->id(),
            rhi::DescriptorResourceKind::Buffer};
        assert(!set_->write(rewrite).success);
        bind(0u, rhi::DescriptorType::UniformBuffer, constants_);
        const auto submitted = device_.queue().submit(*commands);
        assert(submitted.accepted() && submitted.ok() && submitted.completion()
            && submitted.completion()->kind() == rhi::GpuCompletionKind::Native
            && submitted.completion()->wait().ok());
        if (sampledDepth_) {
            assert(
                set_->write({2u,
                                rhi::DescriptorType::SampledTexture,
                                replacementDepthView->id(),
                                rhi::DescriptorResourceKind::TextureView})
                    .success);
            assert(
                set_->write({2u,
                                rhi::DescriptorType::SampledTexture,
                                depthView_->id(),
                                rhi::DescriptorResourceKind::TextureView})
                    .success);
        }
        assert(set_->write(rewrite).success);
        bind(0u, rhi::DescriptorType::UniformBuffer, constants_);
        assert(rhi_vulkan::vulkanRhiBufferStateCommitted(*output_));
        return readback(*staging_);
    }

    void bind(std::uint32_t binding,
        rhi::DescriptorType type,
        const std::shared_ptr<rhi::GpuBuffer>& buffer)
    {
        assert(set_->write({binding, type, buffer->id(), rhi::DescriptorResourceKind::Buffer})
                .success);
    }

    rhi::GpuDevice& device_;
    rhi::Extent2D extent_;
    std::uint64_t inputBytes_, outputBytes_;
    bool directRecording_ = false, dispatchAdmissionChecked_ = false;
    bool sampledDepth_ = false;
    rhi::DescriptorLayoutDesc bindings_;
    rhi::ShaderPackageDesc package_;
    core::UniquePtr<rhi::PipelineLayout> layout_;
    core::UniquePtr<rhi::ComputePipeline> pipeline_;
    core::UniquePtr<rhi::DescriptorArena> arena_;
    core::UniquePtr<rhi::DescriptorSet> set_;
    std::shared_ptr<rhi::GpuBuffer> constants_, input_, previous_, output_, staging_;
    std::shared_ptr<rhi::GpuTexture> depth_;
    core::UniquePtr<rhi::GpuTextureView> depthView_;
};

} // namespace arp::tests::cloud
