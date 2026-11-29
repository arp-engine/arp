#include "renderer/animation/gpu_animation_graph.h"
#include "renderer/animation/gpu_animation_surface.h"
#include "rhi/frontend/command/command_sources.h"
#include "rhi/frontend/descriptor/descriptor_general_write_validation.h"
#include "rhi/gpu_bindless.h"
#include "rhi/gpu_extensions.h"
#include "tests/fixtures/gpu_animation_pose_fixture.h"
#include "tests/fixtures/renderdoc_capture.h"
#include "tests/fixtures/vulkan_heap_owner_fixture.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <stdexcept>

namespace {
using namespace arp;
using namespace rhi;
using Lease = OriginalCommandBufferLease;
using Sources = OriginalCommandResourceSources;
using PipelineSource = OriginalCommandComputePipelineSource;
constexpr std::uint64_t bytes = 8u << 20;

void require(const char* id)
{
    if (id)
        throw std::runtime_error(id);
}

void require(const Status& s)
{
    s.requireSuccess();
}

auto quota()
{
    return core::makeShared<core::CpuMemoryQuota>(bytes);
}

struct Completion final : render_graph::PassSubmissionObserver {
    core::SharedPtr<const GpuCompletion> value;

    void onSubmitted(render_graph::PassSubmissionToken,
        const core::SharedPtr<const GpuCompletion>& next) noexcept override
    {
        value = next;
    }
};

render_graph::OriginalFrameGraphBudget graphBudget()
{
    render_graph::OriginalFrameGraphBudget b;
    b.contractVersion = 1;
    b.prototypeOptIn = true;
    b.maxCpuIntentBytes = bytes;
    b.inputs = {10, true, 3, 3};
    b.states = {5, true, 1, 128, 128, 128, 4096, bytes};
    auto& c = b.states.descriptorConsumption;
    c = {4, true, 1, 1, true, true, 3, 18};
    c.generalShaderResourcesVersion = 2;
    c.generalShaderResourcesOptIn = true;
    auto& r = b.states.renderDescriptorUsage;
    r = {4, true, 1, 1, true, true, 128, 1, 18};
    r.generalShaderResourcesVersion = 2;
    r.generalShaderResourcesOptIn = true;
    auto& s = b.stream;
    s.contractVersion = 5;
    s.prototypeOptIn = true;
    s.maxCommands = s.maxDescriptors = s.maxReferences = 128;
    s.maxPipelineBinds = s.maxDescriptorBinds = s.maxConsumptions = 3;
    s.maxImplicitAccesses = 36;
    s.maxRetainedOwners = 4096;
    s.maxCpuMetadataBytes = bytes;
    s.descriptorConsumption = c;
    s.renderDescriptorUsage = r;
    s.stateSequence = {5, true, 128, 0, 128, 128, 36};
    b.preparation = {6,
        true,
        {1, true, 1, 0, 1, {1, true, 1, 0, 0, 0, 4096, bytes}},
        10,
        3,
        OriginalRenderPassContentBudget{3, true, 1, 1, 128, 512, 512},
        OriginalRenderPassRecordingBudget{3, true, 512, 1024}};
    return b;
}

struct Round {
    std::array<core::SharedPtr<const Lease>, 13> buffers;
    core::pmr::Vector<std::array<float, 4>> expectedSurfaceRows;
    std::uint32_t surfaceStrideRows = 0;
    Completion completion;
};

void executeRound(GpuDevice& device,
    const renderer::GpuAnimationPipelines& pipelines,
    const renderer::GpuAnimationClip& clip,
    tests::GpuAnimationPoseFixture& f,
    Round& round,
    core::SharedPtr<const Lease> previous = {})
{
    const auto historyJoints = previous ? f.batch.totalJoints * 2 : f.history.size();
    require(clip.validateJobs(f.jobs, historyJoints, f.batch, f.budget));
    const auto* extension =
        static_cast<const BindlessCrossExtension*>(device.queryInterface(kExtensionBindlessCross));
    tests::animationCheck(extension && extension->capabilities().limitsQueried,
        "Public buffer alignment limits unavailable");
    const auto alignment = extension->capabilities().uniformBufferOffsetAlignment;
    tests::animationCheck(alignment != 0, "Missing uniform offset alignment");
    const auto rowAlignment = std::lcm<std::uint64_t>(alignment, 16);
    const auto strideBytes =
        (sizeof(renderer::GpuSkinningPalette) + rowAlignment - 1) / rowAlignment * rowAlignment;
    tests::animationCheck(strideBytes / 16 <= UINT32_MAX, "Surface stride overflow");
    round.surfaceStrideRows = std::uint32_t(strideBytes / 16);
    core::pmr::Vector<renderer::GpuAnimationSurfaceRecord> records;
    const std::array<std::uint32_t, 13> mapping{69, 2, 0, 17, 5, 63, 12, 7, 33, 1, 9, 42, 25};
    std::array<core::Mat4, 1> uv{core::Mat4::identity()};
    uv[0].m[0] = .75f;
    uv[0].m[1] = .125f;
    uv[0].m[3] = .33f;
    uv[0].m[5] = 1.25f;
    uv[0].m[7] = -.2f;
    round.expectedSurfaceRows.resize(f.jobs.size() * round.surfaceStrideRows);
    for (std::size_t i = 0; i < f.jobs.size(); ++i) {
        renderer::GpuAnimationSurfaceRecord record;
        record.jointCount = mapping.size();
        record.poseOffset = f.jobs[i].outputOffset;
        record.sourceJointCount = f.jobs[i].jointCount;
        record.outputRowOffset = std::uint32_t(i * round.surfaceStrideRows);
        record.uvCount = 1;
        record.flags = i % 2;
        if (record.flags) {
            record.parentWorld.m[0] = 1.25f;
            record.parentWorld.m[1] = .25f;
            record.parentWorld.m[3] = float(i) + .125f;
            record.parentWorld.m[5] = .75f;
            record.parentWorld.m[7] = -2.5f;
            record.parentWorld.m[10] = 1.5f;
        } else {
            record.worldTranslationAndScale = {float(i), -3, 7, .75f};
            record.worldRotation = {0, 0, .6f, .8f};
        }
        renderer::GpuSkinningPalette expected;
        for (std::size_t j = 0; j < mapping.size(); ++j) {
            const auto& skin = f.expectedPalette[record.poseOffset + mapping[j]].skin;
            expected.skinMatrices[j] =
                record.flags ? core::multiply(record.parentWorld, skin).m : skin.m;
        }
        expected.skinMatrices[mapping.size()] = uv[0].m;
        expected.worldTranslationAndScale = record.worldTranslationAndScale;
        expected.worldRotation = record.worldRotation;
        expected.jointCount = record.jointCount;
        std::memcpy(
            round.expectedSurfaceRows.data() + record.outputRowOffset, &expected, sizeof(expected));
        records.push_back(record);
    }
    const renderer::GpuAnimationSurfaceBatch surfaceBatch{std::uint32_t(records.size()),
        std::uint32_t(round.expectedSurfaceRows.size()),
        f.batch.totalJoints,
        std::uint32_t(mapping.size()),
        1,
        round.surfaceStrideRows,
        0,
        0};
    const renderer::GpuAnimationSurfaceBudget surfaceBudget{surfaceBatch.surfaceCount,
        f.batch.totalJoints,
        std::uint32_t(mapping.size()),
        1,
        round.expectedSurfaceRows.size() * 16,
        alignment};
    require(
        renderer::validateGpuAnimationSurfaces(records, mapping, uv, surfaceBatch, surfaceBudget));
    const std::array<std::size_t, 13> sizes{sizeof(f.batch),
        clip.joints().size() * sizeof(renderer::GpuAnimationJoint),
        clip.tracks().size() * sizeof(renderer::GpuAnimationTracks),
        clip.keys().size() * sizeof(renderer::GpuAnimationKey),
        f.jobs.size() * sizeof(renderer::GpuAnimationJob),
        historyJoints * sizeof(renderer::GpuAnimationLocal),
        f.expectedLocal.size() * sizeof(renderer::GpuAnimationLocal),
        f.expectedPalette.size() * sizeof(renderer::GpuAnimationPalette),
        sizeof(surfaceBatch),
        records.size() * sizeof(records[0]),
        sizeof(mapping),
        sizeof(uv),
        round.expectedSurfaceRows.size() * 16};
    core::pmr::Vector<std::byte> zero(std::max({sizes[6], sizes[7], sizes[12]}));
    const std::array<const void*, 13> initial{&f.batch,
        clip.joints().data(),
        clip.tracks().data(),
        clip.keys().data(),
        f.jobs.data(),
        f.history.data(),
        zero.data(),
        zero.data(),
        &surfaceBatch,
        records.data(),
        mapping.data(),
        uv.data(),
        zero.data()};
    const auto sourceQuota = previous ? previous->originalMetadataQuota() : quota();
    std::array<Sources::Source, 13> prefix;
    for (unsigned i = 0; i < 13; ++i) {
        const bool writable = i == 6 || i == 7 || i == 12;
        if (i == 5 && previous) {
            round.buffers[i] = previous;
        } else {
            BufferDesc d;
            d.label = i == 6 ? "Animation.Locals"
                : i == 7     ? "Animation.Palettes"
                : i == 12    ? "Animation.SurfaceRows"
                             : "Animation.Input";
            d.sizeBytes = sizes[i];
            d.memory = MemoryUsage::CpuToGpu;
            d.usage =
                i == 0 || i == 8 ? ResourceUsage::UniformBuffer : ResourceUsage::StorageBuffer;
            if (i == 12)
                d.usage = d.usage | ResourceUsage::UniformBuffer;
            d.initialState = writable ? ResourceState::ShaderWrite : ResourceState::ShaderRead;
            auto object = device.createBuffer(d).takeValue();
            require(device.writeBuffer(*object, initial[i], sizes[i]));
            if (!writable)
                object->sealWrites();
            else
                object->sealHostWrites();
            const char* id = nullptr;
            round.buffers[i] = Lease::prepareOriginal(object, {1, true, 2, bytes}, sourceQuota, id);
            require(id);
        }
        prefix[i] = round.buffers[i];
    }
    OriginalCommandAdmissionBudget admission;
    admission.contractVersion = 1;
    admission.prototypeOptIn = true;
    admission.maxCommands = admission.maxReferences = admission.maxInputDescriptors = 128;
    admission.maxStateObservations = admission.maxTextureRanges = 128;
    admission.maxLabelBytes = 4096;
    admission.maxGraphOwners = 4096;
    admission.maxCpuBytes.fill(bytes);
    admission.maxSourceOwners[std::size_t(CommandReferenceDomain::Buffer)] = 13;
    admission.maxSourceOwners[std::size_t(CommandReferenceDomain::Pipeline)] = 3;
    admission.maxSourceOwners[std::size_t(CommandReferenceDomain::Descriptor)] = 3;
    const char* id = nullptr;
    auto inventory = Sources::prepareColdOriginalTyped(
        prefix.data(), prefix.size(), admission, {8, true, 6}, sourceQuota, id);
    require(id);
    for (const auto& p : {pipelines.sample(), pipelines.palette(), pipelines.surface()}) {
        const auto source = PipelineSource::prepareOriginal(p,
            {2,
                true,
                PipelineSource::kind,
                p->originalResourceRegistration().generation(),
                bytes,
                PipelineSource::exclusiveOwnerCount},
            sourceQuota,
            device,
            id);
        require(id);
        require(Sources::appendOriginalTyped(inventory, source, device));
    }
    auto arena =
        core::shareUnique(device.createOriginalDescriptorArena({"Animation", 3, 18}).takeValue());
    for (unsigned pass = 0; pass < 3; ++pass) {
        const auto& pipeline = pass == 0 ? pipelines.sample()
            : pass == 1                  ? pipelines.palette()
                                         : pipelines.surface();
        const auto& layout = pipeline->originalLayoutOwner()->desc().descriptorLayouts.front();
        auto set = device.allocateOriginalDescriptorSet(arena, {layout.name, layout}).takeValue();
        std::array<OriginalCommandDescriptorSetElement, 8> elements;
        unsigned count = 0;
        for (const auto& binding : layout.bindings) {
            constexpr std::array<unsigned, 6> surfaceSources{8, 9, 7, 10, 11, 12};
            const auto i = pass < 2 ? binding.binding : surfaceSources[binding.binding];
            auto& e = elements[count++];
            e.sourceIndex = i;
            e.write.binding = binding.binding;
            e.write.type = binding.type;
            e.write.resource = round.buffers[i]->resource();
            e.write.resourceKind = DescriptorResourceKind::Buffer;
            const bool writable = binding.type == DescriptorType::StorageBuffer;
            e.write.resourceState =
                writable ? ResourceState::ShaderWrite : ResourceState::ShaderRead;
            e.write.bufferBindingRange = {2, 0, sizes[i]};
            e.bufferAccessBytes = sizes[i];
            e.registrationGeneration =
                round.buffers[i]->originalObject()->originalResourceRegistration().generation();
            e.stages = PipelineStage::ComputeShader;
            e.access = writable ? ResourceAccess::ShaderRead | ResourceAccess::ShaderWrite
                                : ResourceAccess::ShaderRead;
        }
        OriginalGeneralDescriptorWriteRequest write;
        write.contractVersion = 4;
        write.prototypeOptIn = true;
        write.maxBindings = count;
        write.maxRetainedOwnerSlots = OriginalGeneralDescriptorWriteContract::ownerSlots(count, 4);
        write.maxCpuBytes.fill(bytes);
        write.maxRetainedAllocationBytes = bytes;
        const std::array writerQuotas{quota(), quota(), quota()};
        require(device.beginOriginalGeneralDescriptorWrite(
            *set, pipeline, inventory, 0, elements.data(), count, write, writerQuotas));
        require(set->finishOriginalGeneralWrite());
        OriginalCommandDescriptorSourceBudget budget{7,
            true,
            count,
            count,
            OriginalCommandSourceAssembly::finiteDescriptorRetainedOwners(),
            bytes};
        budget.finitePipelineSourceIndex = 13 + pass;
        budget.finiteFootprintContractVersion = 2;
        budget.finiteFullBoundViewOptIn = true;
        std::size_t index = SIZE_MAX;
        require(OriginalCommandSourceAssembly::appendDescriptorSet(
            set, arena, inventory, elements.data(), count, budget, device, index));
        tests::animationCheck(index == 16 + pass, "Descriptor source order");
    }
    render_graph::FrameGraph graph(device);
    const auto intent = quota(), state = quota(), record = quota();
    render_graph::OriginalFrameGraphExecution execution(graph, inventory, intent);
    renderer::GpuAnimationGraphContext context{execution, device, pipelines, clip};
    context.sources = inventory;
    context.jobs = f.jobs;
    context.batch = f.batch;
    context.budget = f.budget;
    context.contractVersion = 1;
    context.prototypeOptIn = true;
    context.historyJoints = historyJoints;
    context.buffers = {0, 1, 2, 3, 4, 5, 6, 7};
    context.pipelineSources = {13, 14};
    context.descriptorSources = {16, 17};
    context.observer = &round.completion;
    context.surface.emplace();
    auto& surface = *context.surface;
    surface.records = records;
    surface.mappedJoints = mapping;
    surface.uvMatrices = uv;
    surface.batch = surfaceBatch;
    surface.budget = surfaceBudget;
    surface.buffers = {8, 9, 7, 10, 11, 12};
    surface.pipelineSource = 15;
    surface.descriptorSource = 18;
    require(renderer::GpuAnimationGraph::validate(context));
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0; i < 100; ++i)
        require(renderer::GpuAnimationGraph::validate(context));
    tests::animationCheck(allocations == core::defaultCpuAllocator().stats().allocationCount,
        "Repeated graph preflight allocated");
    auto invalid = context;
    invalid.sources = {sourceQuota, inventory.get()};
    tests::animationCheck(
        !renderer::GpuAnimationGraph::validate(invalid), "Forged source owner accepted");
    auto aliased = context;
    aliased.buffers[7] = 6;
    tests::animationCheck(!renderer::GpuAnimationGraph::validate(aliased), "Output alias accepted");
    auto swapped = context;
    std::swap(swapped.descriptorSources[0], swapped.descriptorSources[1]);
    tests::animationCheck(
        !renderer::GpuAnimationGraph::validate(swapped), "Wrong descriptor accepted");
    auto implicit = context;
    implicit.prototypeOptIn = false;
    tests::animationCheck(
        !renderer::GpuAnimationGraph::validate(implicit), "Implicit prototype enabled");
    auto wrongSurface = context;
    wrongSurface.surface->buffers[2] = 6;
    tests::animationCheck(!renderer::GpuAnimationGraph::validate(wrongSurface),
        "Exporter accepted local transforms as skin matrices");
    auto foreignSurface = context;
    foreignSurface.surface->descriptorSource = 16;
    tests::animationCheck(!renderer::GpuAnimationGraph::validate(foreignSurface),
        "Exporter accepted sampling descriptor");
    auto badAlignment = context;
    badAlignment.surface->budget.uniformOffsetAlignment *= 2;
    tests::animationCheck(!renderer::GpuAnimationGraph::validate(badAlignment),
        "Exporter accepted forged device alignment");
    renderer::GpuAnimationGraphOutputs outputs;
    require(renderer::GpuAnimationGraph::contribute(context, outputs));
    tests::animationCheck(bool(outputs.surfacePalettes), "Public surface output missing");
    require(execution.prepare(graphBudget(), intent, state, record));
    execution.execute();
    tests::animationCheck(bool(round.completion.value), "No real submission completion");
}

template <class T> void compare(const Lease& lease, const core::pmr::Vector<T>& expected)
{
    const auto payload = rhi_vulkan::vulkanRhiNativePayload(*lease.originalObject());
    core::pmr::String diagnostic;
    tests::animationCheck(
        payload && payload->backendInvalidateMappedRead(0, expected.size() * sizeof(T), diagnostic),
        "Read-only diagnostic map failed");
    const auto* actual = static_cast<const float*>(payload->backendMappedData());
    const auto* oracle = reinterpret_cast<const float*>(expected.data());
    float error = 0;
    for (std::size_t i = 0; i < expected.size() * sizeof(T) / sizeof(float); ++i) {
        tests::animationCheck(std::isfinite(actual[i]), "Nonfinite public dispatch output");
        error = std::max(error, std::fabs(actual[i] - oracle[i]));
    }
    std::printf(
        "public-animation scalars=%zu error=%.9g\n", expected.size() * sizeof(T) / 4, error);
    tests::animationCheck(error < .003f, "Public dispatch differs from original CPU oracle");
}
} // namespace

int main(int argc, char** argv)
try {
    tests::animationCheck(argc == 4, "Expected three original entry publications");
    tests::VulkanHeadlessRuntime native;
    const semantics::DirectObjectBudget objects{1, "GpuAnimationGraph/1", 8, 36};
    auto device =
        tests::VulkanHeapOwnerFixture::makeDevice(native.runtime(), false, 64u << 20, &objects);
    require(device->prepareOriginalDeviceLifetime({1, true, 1, 2, bytes}, quota()));
    require(device->prepareOriginalDeviceNativeResultLoss({1, true, 1, 2, bytes}, quota()));
    OriginalResourceRegistrationBudget reg;
    reg.contractVersion = 10;
    reg.prototypeOptIn = true;
    reg.maxCpuMetadataBytes = bytes;
    reg.maxBuffers = 25;
    reg.maxComputePipelines = 3;
    reg.maxPipelineLayouts = 3;
    reg.maxDescriptorArenas = 2;
    reg.maxDescriptorSets = 6;
    reg.maxRetainedOwners = OriginalResourceRegistrationContract::fixedOwnerCount;
    for (const auto [kind, count] : {std::pair{OriginalRegisteredResourceKind::Buffer, 25u},
             {OriginalRegisteredResourceKind::ComputePipeline, 3u},
             {OriginalRegisteredResourceKind::PipelineLayout, 3u},
             {OriginalRegisteredResourceKind::DescriptorArena, 2u},
             {OriginalRegisteredResourceKind::Descriptor, 6u}})
        reg.maxRetainedOwners += count * OriginalResourceRegistrationContract::ownerCount(kind, 10);
    const auto loss = device->observeOriginalDeviceNativeLoss();
    tests::animationCheck(bool(loss), "Missing native loss observation");
    require(
        device->prepareOriginalTypedNativeLossRegistration({3, true}, reg, quota(), loss.value()));
    renderer::GpuAnimationPipelineCreateContext pc{*device};
    core::pmr::String diagnostic;
    for (unsigned i = 0; i < 3; ++i) {
        auto artifact = shader::SingleEntryShaderArtifact::load(
            argv[i + 1], {bytes, bytes * 4, bytes, 8}, quota(), diagnostic);
        tests::animationCheck(bool(artifact), diagnostic.c_str());
        auto input =
            OriginalSingleEntryPipelineInput::prepare(artifact, {1, bytes}, quota(), diagnostic);
        tests::animationCheck(bool(input), diagnostic.c_str());
        if (i < 2) {
            pc.inputs[i] = input;
            pc.quotas[i] = {quota(), quota(), quota()};
        } else {
            pc.surfaceInput = input;
            pc.surfaceQuotas = {quota(), quota(), quota()};
        }
    }
    pc.creation = {1, true, bytes * 4, 256, bytes, bytes};
    pc.wrapper = {2, true, bytes};
    pc.maxCpuPreparationBytes = bytes;
    pc.preparationQuota = quota();
    renderer::GpuAnimationPipelines pipelines;
    tests::animationCheck(renderer::GpuAnimationPipelines::validateSurfaceInput(pc.inputs[0]),
        "Pose entry accepted as surface exporter");
    auto forged = pc.surfaceInput;
    forged = {quota(), pc.surfaceInput.get()};
    tests::animationCheck(renderer::GpuAnimationPipelines::validateSurfaceInput(forged),
        "Forged surface owner accepted");
    // Third-kernel failure must not publish the already-created pair.
    pc.surfaceQuotas.wrapper->setLimitBytes(bytes - 1);
    const auto failed = pipelines.create(pc);
    tests::animationCheck(
        !failed && !pipelines.created() && !pipelines.palette() && !pipelines.surface(),
        "Partial three-kernel set escaped");
    for (const auto& q : pc.quotas)
        tests::animationCheck(
            !q.owner->liveBytes() && !q.native->liveBytes() && !q.wrapper->liveBytes(),
            "Failed prefix leaked owners");
    pc.surfaceQuotas.wrapper->setLimitBytes(bytes);
    require(pipelines.create(pc));
    tests::GpuAnimationPoseFixture f;
    renderer::GpuAnimationClip clip(f.skeleton, f.bind, f.clip, f.budget);
    Round first, second;
    tests::RenderDocCaptureScope capture;
    executeRound(*device, pipelines, clip, f, first);
    const auto firstLocal = f.expectedLocal;
    const auto firstPalette = f.expectedPalette;
    // Cold fixture only: the public committed-state contract requires the
    // predecessor's real completion before importing its history again. A
    // production scheduler must poll and keep drawing the last ready result;
    // it must not introduce this wait into a display update. No CPU readback
    // or history upload occurs between these two GPU submissions.
    require(first.completion.value->wait());
    for (auto& job : f.jobs) {
        job.time = 1.125f;
        job.flags = 2;
        job.displayAlpha = .375f;
        job.historyOffset = job.outputOffset;
        core::pmr::Vector<animation::JointTransform> sampled;
        for (const auto& bind : f.bind)
            sampled.push_back({bind.translation, bind.rotation, bind.scale});
        tests::animationCheck(
            animation::sampleClip(f.clip, job.time, sampled), "Second CPU oracle");
        core::pmr::Vector<animation::LocalTransform> displayed;
        for (unsigned j = 0; j < job.jointCount; ++j) {
            const auto& p = firstLocal[job.outputOffset + j];
            animation::LocalTransform previous{
                {p.translation[0], p.translation[1], p.translation[2]},
                {p.rotation[0], p.rotation[1], p.rotation[2], p.rotation[3]},
                {p.scale[0], p.scale[1], p.scale[2]}};
            animation::LocalTransform current{
                sampled[j].translation, sampled[j].rotation, sampled[j].scale};
            f.expectedLocal[job.outputOffset + j] = renderer::GpuAnimationClip::pack(current);
            displayed.push_back(animation::lerp(previous, current, job.displayAlpha));
            f.expectedLocal[f.batch.totalJoints + job.outputOffset + j] =
                renderer::GpuAnimationClip::pack(displayed.back());
        }
        const auto model = animation::buildModelPose(f.skeleton, displayed);
        const auto skin = animation::buildSkinMatrices(f.skeleton, model);
        for (unsigned j = 0; j < job.jointCount; ++j)
            for (unsigned row = 0; row < 4; ++row)
                for (unsigned col = 0; col < 4; ++col) {
                    f.expectedPalette[job.outputOffset + j].model.m[row * 4 + col] =
                        model[j].m[col * 4 + row];
                    f.expectedPalette[job.outputOffset + j].skin.m[row * 4 + col] =
                        skin[j].m[col * 4 + row];
                }
    }
    executeRound(*device, pipelines, clip, f, second, first.buffers[6]);
    device->waitIdle();
    capture.end();
    tests::animationCheck(
        first.completion.value->completed() && second.completion.value->completed(),
        "GPU completion pending");
    compare(*first.buffers[6], firstLocal);
    compare(*first.buffers[7], firstPalette);
    compare(*second.buffers[6], f.expectedLocal);
    compare(*second.buffers[7], f.expectedPalette);
    for (const auto* round : {&first, &second}) {
        compare(*round->buffers[12], round->expectedSurfaceRows);
        const auto payload =
            rhi_vulkan::vulkanRhiNativePayload(*round->buffers[12]->originalObject());
        const auto* actual = static_cast<const std::byte*>(payload->backendMappedData());
        for (std::size_t actor = 0; actor < f.jobs.size(); ++actor) {
            const auto row = actor * round->surfaceStrideRows + 1026;
            tests::animationCheck(
                std::memcmp(actual + row * 16, round->expectedSurfaceRows.data() + row, 16) == 0,
                "Surface joint count/header uint bits differ");
        }
    }
    std::puts(
        "PASS public RHI three-pass animation, GPU-to-GPU canonical history, exact surface export, real completion");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
