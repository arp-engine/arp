#include "renderer/animation/gpu_local_skinning.h"

#include "core/diagnostics/diagnostic_error.h"
#include "renderer/shader_package_reflection.h"

#include <algorithm>
#include <cmath>

namespace arp::renderer {
namespace {
void require(bool value, const char* id)
{
    if (!value)
        throw core::DiagnosticError(id);
}

constexpr std::array<rhi::DescriptorType, 9> types{rhi::DescriptorType::UniformBuffer,
    rhi::DescriptorType::ReadOnlyStorageBuffer,
    rhi::DescriptorType::ReadOnlyStorageBuffer,
    rhi::DescriptorType::ReadOnlyStorageBuffer,
    rhi::DescriptorType::ReadOnlyStorageBuffer,
    rhi::DescriptorType::ReadOnlyStorageBuffer,
    rhi::DescriptorType::StorageBuffer,
    rhi::DescriptorType::ReadOnlyStorageBuffer,
    rhi::DescriptorType::ReadOnlyStorageBuffer};
} // namespace

GpuLocalSkinning::GpuLocalSkinning(GpuLocalSkinningDesc desc) : desc_(desc)
{
    require(desc.frameSlots && desc.maxSurfaces && desc.maxFrameJoints && desc.maxSkeletonJoints
            && desc.maxMappedJoints && desc.maxUvMatrices,
        "RENDER-LOCAL-SKINNING-BUDGET");
    const auto bytes = sizeof(GpuLocalSkinningBatch)
        + std::uint64_t(desc.maxSurfaces)
            * (sizeof(GpuLocalSkinningRecord) + sizeof(GpuSkinningPalette))
        + (desc.localEndpointUploads ? std::uint64_t(desc.maxFrameJoints) * 2 : 1)
            * sizeof(GpuAnimationLocal)
        + std::uint64_t(desc.maxUvMatrices) * sizeof(core::Mat4);
    require(bytes <= desc.maxSlotBytes && desc.maxFrameJoints <= UINT32_MAX / 2
            && desc.maxSurfaces <= UINT32_MAX / kGpuAnimationSurfaceRows,
        "RENDER-LOCAL-SKINNING-BYTES");
    slots_.resize(desc.frameSlots);
}

std::uint32_t GpuLocalSkinning::addModel(
    const animation::Skeleton& skeleton, core::ArrayView<std::uint32_t> mapping)
{
    require(!device_, "RENDER-LOCAL-SKINNING-MODELS-SEALED");
    require(skeleton.valid() && !mapping.empty() && mapping.size() <= 256,
        "RENDER-LOCAL-SKINNING-MODEL");
    require(skeleton.jointCount() <= desc_.maxSkeletonJoints - joints_.size()
            && mapping.size() <= desc_.maxMappedJoints - mapping_.size(),
        "RENDER-LOCAL-SKINNING-MODEL-CAPACITY");
    for (auto joint : mapping)
        require(joint < skeleton.jointCount(), "RENDER-LOCAL-SKINNING-MAP");
    for (const auto& joint : skeleton.joints)
        for (float value : joint.inverseBindMatrix.m)
            require(std::isfinite(value), "RENDER-LOCAL-SKINNING-INVERSE-BIND");
    const Model model{std::uint32_t(joints_.size()),
        std::uint32_t(mapping_.size()),
        std::uint32_t(skeleton.jointCount()),
        std::uint32_t(mapping.size())};
    // All fallible allocations precede mutation of the sealed inventories.
    joints_.reserve(joints_.size() + skeleton.jointCount());
    mapping_.reserve(mapping_.size() + mapping.size());
    models_.reserve(models_.size() + 1);
    for (const auto& source : skeleton.joints) {
        GpuAnimationJoint joint;
        joint.parent = source.parentIndex;
        packColumnMajorMatrixForShader(joint.inverseBind.m, source.inverseBindMatrix.m);
        joints_.push_back(joint);
    }
    mapping_.insert(mapping_.end(), mapping.begin(), mapping.end());
    models_.push_back(model);
    return std::uint32_t(models_.size() - 1);
}

void GpuLocalSkinning::addClips(std::uint32_t id,
    core::ArrayView<animation::LocalTransform> bind,
    core::ArrayView<animation::AnimationClip> clips)
{
    require(!device_ && id < models_.size() && !clips.empty(), "RENDER-ANIMATION-CLIP-ADMISSION");
    auto& model = models_[id];
    require(model.clips.empty() && bind.size() == model.jointCount && desc_.maxClipTracks
            && desc_.maxClipKeys && desc_.maxClipBytes,
        "RENDER-ANIMATION-CLIP-BUDGET");
    // Prepare all data transactionally; no partial inventory survives invalid keys.
    core::pmr::Vector<GpuAnimationLocal> packedBind;
    packedBind.reserve(bind.size());
    for (const auto& local : bind)
        packedBind.push_back(GpuAnimationClip::pack(local));
    animation::Skeleton skeleton;
    for (std::uint32_t j = 0; j < model.jointCount; ++j) {
        animation::Joint joint;
        joint.name = "GpuClip";
        joint.parentIndex = joints_[model.skeletonOffset + j].parent;
        joint.inverseBindMatrix = animation::Mat4::identity();
        skeleton.joints.push_back(joint);
    }
    core::pmr::Vector<GpuAnimationTracks> tracks;
    core::pmr::Vector<GpuAnimationKey> keys;
    core::pmr::Vector<std::uint32_t> offsets;
    core::pmr::Vector<float> durations;
    require(std::uint64_t(model.jointCount) * clips.size() <= desc_.maxClipTracks - tracks_.size(),
        "RENDER-ANIMATION-TRACK-CAPACITY");
    for (const auto& clip : clips) {
        GpuAnimationClip prepared(skeleton,
            bind,
            clip,
            {model.jointCount, desc_.maxClipKeys, 1, desc_.maxClipBytes, desc_.maxSlotBytes});
        require(prepared.keys().size() <= desc_.maxClipKeys - keys_.size() - keys.size(),
            "RENDER-ANIMATION-KEY-CAPACITY");
        offsets.push_back(std::uint32_t(tracks_.size() + tracks.size()));
        durations.push_back(prepared.duration());
        for (auto track : prepared.tracks()) {
            for (auto& path : track.paths)
                if (path.firstKey != UINT32_MAX)
                    path.firstKey += std::uint32_t(keys_.size() + keys.size());
            tracks.push_back(track);
        }
        keys.insert(keys.end(), prepared.keys().begin(), prepared.keys().end());
    }
    require((tracks_.size() + tracks.size()) * sizeof(GpuAnimationTracks)
                + (keys_.size() + keys.size()) * sizeof(GpuAnimationKey)
            <= desc_.maxClipBytes,
        "RENDER-ANIMATION-CLIP-BYTES");
    tracks_.reserve(tracks_.size() + tracks.size());
    keys_.reserve(keys_.size() + keys.size());
    model.clips = std::move(offsets);
    model.durations = std::move(durations);
    tracks_.insert(tracks_.end(), tracks.begin(), tracks.end());
    keys_.insert(keys_.end(), keys.begin(), keys.end());
    for (std::uint32_t j = 0; j < model.jointCount; ++j)
        joints_[model.skeletonOffset + j].bind = packedBind[j];
}

void GpuLocalSkinning::create(rhi::GpuDevice& device, core::StringView path)
{
    require(!device_ && !models_.empty(), "RENDER-LOCAL-SKINNING-CREATE");
    require(rhi::isFeatureSupported(device.capabilities(), rhi::EngineFeature::ComputeDispatch),
        "RENDER-LOCAL-SKINNING-COMPUTE-UNSUPPORTED");
    device_ = &device;
    rhi::DescriptorLayoutDesc bindings;
    bindings.name = "GpuLocalSkinning";
    for (std::uint32_t i = 0; i < types.size(); ++i)
        bindings.bindings.push_back({i, types[i], rhi::ShaderStage::Compute});
    shader_.label = "GpuLocalSkinning/1";
    shader_.slangModulePath = path;
    shader_.entrypoints.push_back({core::pmr::String(path),
        "localSkinningMain",
        rhi::ShaderStage::Compute,
        rhi::ShaderSourceLanguage::Slang});
    const auto stem = core::pmr::String(path.substr(0, path.find_last_of('.')));
    shader_.artifacts.spirvPath = stem + ".spv";
    shader_.artifacts.mslPath = stem + ".metal";
    shader_.artifacts.wgslPath = stem + ".wgsl";
    shader_.artifacts.reflectionPath = stem + ".reflection.yaml";
    core::pmr::String diagnostic;
    require(hydrateShaderPackageReflectionFromArtifact(shader_, diagnostic), diagnostic.c_str());
    for (const auto& binding : bindings.bindings)
        shader_.reflection.descriptorBindings.push_back(
            rhi::makeShaderReflectionBinding(0, binding));
    rhi::PipelineLayoutDesc layoutDesc;
    layoutDesc.descriptorSets.push_back({0, bindings.name});
    layoutDesc.descriptorLayouts.push_back(bindings);
    auto layout = device.createPipelineLayout(layoutDesc);
    layout.status().requireSuccess();
    layout_ = std::move(layout).takeValue();
    rhi::ComputePipelineDesc pipelineDesc;
    pipelineDesc.label = shader_.label;
    pipelineDesc.layout = layout_.get();
    pipelineDesc.shaderPackage = &shader_;
    pipelineDesc.computeShader = shader_.entrypoints.front();
    auto pipeline = device.createComputePipeline(pipelineDesc);
    pipeline.status().requireSuccess();
    pipeline_ = std::move(pipeline).takeValue();
    const auto buffer = [&](std::uint64_t bytes, rhi::ResourceUsage usage, bool output = false) {
        auto made = device.createBuffer({"GpuLocalSkinning",
            bytes,
            usage | rhi::ResourceUsage::CopyDst,
            output ? rhi::MemoryUsage::GpuOnly : rhi::MemoryUsage::CpuToGpu,
            output ? rhi::ResourceState::Undefined : rhi::ResourceState::ShaderRead});
        made.status().requireSuccess();
        return core::shareUnique(std::move(made).takeValue());
    };
    jointBuffer_ =
        buffer(joints_.size() * sizeof(GpuAnimationJoint), rhi::ResourceUsage::StorageBuffer);
    mapBuffer_ = buffer(mapping_.size() * sizeof(std::uint32_t), rhi::ResourceUsage::StorageBuffer);
    device.writeBuffer(*jointBuffer_, joints_.data(), joints_.size() * sizeof(GpuAnimationJoint))
        .requireSuccess();
    device.writeBuffer(*mapBuffer_, mapping_.data(), mapping_.size() * sizeof(std::uint32_t))
        .requireSuccess();
    if (tracks_.empty())
        tracks_.push_back({});
    if (keys_.empty())
        keys_.push_back({});
    trackBuffer_ =
        buffer(tracks_.size() * sizeof(GpuAnimationTracks), rhi::ResourceUsage::StorageBuffer);
    keyBuffer_ = buffer(keys_.size() * sizeof(GpuAnimationKey), rhi::ResourceUsage::StorageBuffer);
    device.writeBuffer(*trackBuffer_, tracks_.data(), tracks_.size() * sizeof(GpuAnimationTracks))
        .requireSuccess();
    device.writeBuffer(*keyBuffer_, keys_.data(), keys_.size() * sizeof(GpuAnimationKey))
        .requireSuccess();
    auto arena =
        device.createDescriptorArena({"GpuLocalSkinning", desc_.frameSlots, desc_.frameSlots * 9});
    arena.status().requireSuccess();
    arena_ = std::move(arena).takeValue();
    for (auto& slot : slots_) {
        slot.records.reserve(desc_.maxSurfaces);
        slot.destinations.reserve(desc_.maxSurfaces);
        if (desc_.localEndpointUploads)
            slot.endpoints.reserve(std::size_t(desc_.maxFrameJoints) * 2);
        slot.uv.reserve(desc_.maxUvMatrices);
        slot.buffers[0] = buffer(sizeof(GpuLocalSkinningBatch), rhi::ResourceUsage::UniformBuffer);
        slot.buffers[1] = buffer(std::uint64_t(desc_.maxSurfaces) * sizeof(GpuLocalSkinningRecord),
            rhi::ResourceUsage::StorageBuffer);
        slot.buffers[2] =
            buffer((desc_.localEndpointUploads ? std::uint64_t(desc_.maxFrameJoints) * 2 : 1)
                    * sizeof(GpuAnimationLocal),
                rhi::ResourceUsage::StorageBuffer);
        slot.buffers[3] = buffer(std::uint64_t(desc_.maxUvMatrices) * sizeof(core::Mat4),
            rhi::ResourceUsage::StorageBuffer);
        slot.buffers[4] = buffer(std::uint64_t(desc_.maxSurfaces) * sizeof(GpuSkinningPalette),
            rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopySrc,
            true);
        auto set = arena_->allocateDescriptorSet({"GpuLocalSkinning", bindings});
        set.status().requireSuccess();
        slot.descriptors = std::move(set).takeValue();
        const std::array buffers{slot.buffers[0],
            slot.buffers[1],
            jointBuffer_,
            slot.buffers[2],
            mapBuffer_,
            slot.buffers[3],
            slot.buffers[4],
            trackBuffer_,
            keyBuffer_};
        for (std::uint32_t i = 0; i < buffers.size(); ++i) {
            rhi::DescriptorBindingWrite write{
                i, types[i], buffers[i]->id(), rhi::DescriptorResourceKind::Buffer};
            write.bufferBindingRange = {1, 0, 0};
            auto written = slot.descriptors->write(write);
            require(written.success, written.diagnostics.c_str());
        }
    }

    // After the host writes, only the GPU buffers and model recipe metadata are needed.
    decltype(joints_)(joints_.get_allocator()).swap(joints_);
    decltype(mapping_)(mapping_.get_allocator()).swap(mapping_);
    decltype(tracks_)(tracks_.get_allocator()).swap(tracks_);
    decltype(keys_)(keys_.get_allocator()).swap(keys_);
}

bool GpuLocalSkinning::ready(std::uint32_t slot) const
{
    require(device_ && slot < slots_.size(), "RENDER-LOCAL-SKINNING-SLOT");
    const auto& completion = slots_[slot].completion;
    if (!completion)
        return true;
    const auto observed = completion->poll();
    observed.status.requireSuccess();
    const auto state = observed.state;
    require(state != rhi::GpuCompletionState::Failed, "RENDER-LOCAL-SKINNING-COMPLETION-FAILED");
    return state == rhi::GpuCompletionState::Completed;
}

void GpuLocalSkinning::begin(std::uint32_t index)
{
    require(ready(index), "RENDER-LOCAL-SKINNING-SLOT-PENDING");
    auto& slot = slots_[index];
    require(slot.generation != UINT64_MAX, "RENDER-LOCAL-SKINNING-GENERATION-EXHAUSTED");
    ++slot.generation;
    slot.accepted.fill(false);
    slot.composed = false;
    slot.completion.reset();
    slot.records.clear();
    slot.frameJoints = 0;
    slot.destinations.clear();
    slot.endpoints.clear();
    slot.uv.clear();
    slot.uploaded = false;
}

void GpuLocalSkinning::append(std::uint32_t index,
    std::uint32_t modelId,
    core::ArrayView<animation::LocalTransform> previous,
    core::ArrayView<animation::LocalTransform> current,
    float alpha,
    const GpuSkinningPalette& palette,
    std::uint32_t uvCount,
    core::SharedPtr<rhi::GpuBuffer> destination)
{
    require(desc_.localEndpointUploads, "RENDER-LOCAL-SKINNING-ENDPOINT-UPLOAD-DISABLED");
    auto record = prepareRecord(index, modelId, alpha, palette, uvCount, destination);
    auto& slot = slots_[index];
    const auto& model = models_[modelId];
    require(previous.size() == model.jointCount && current.size() == model.jointCount,
        "RENDER-LOCAL-SKINNING-ENDPOINTS");
    require(current.size() * 2 <= std::size_t(desc_.maxFrameJoints) * 2 - slot.endpoints.size(),
        "RENDER-LOCAL-SKINNING-FRAME-CAPACITY");
    record.previousOffset = std::uint32_t(slot.endpoints.size());
    record.currentOffset = record.previousOffset + model.jointCount;
    // Pack once into preallocated storage. A rejected endpoint leaves the
    // candidate unchanged, including endpoints already packed for this actor.
    try {
        for (const auto& endpoint : {previous, current})
            for (const auto& local : endpoint)
                slot.endpoints.push_back(GpuAnimationClip::pack(local));
    } catch (...) {
        slot.endpoints.resize(record.previousOffset);
        throw;
    }
    finishRecord(index, record, palette, uvCount, std::move(destination));
}

GpuLocalSkinningRecord GpuLocalSkinning::prepareRecord(std::uint32_t index,
    std::uint32_t modelId,
    float alpha,
    const GpuSkinningPalette& palette,
    std::uint32_t uvCount,
    const core::SharedPtr<rhi::GpuBuffer>& destination)
{
    require(device_ && index < slots_.size() && modelId < models_.size(),
        "RENDER-LOCAL-SKINNING-MODEL");
    auto& slot = slots_[index];
    const auto& model = models_[modelId];
    require(!slot.uploaded && !slot.composed && !slot.completion && std::isfinite(alpha)
            && alpha >= 0 && alpha <= 1,
        "RENDER-LOCAL-SKINNING-ENDPOINTS");
    require(
        slot.records.size() < desc_.maxSurfaces && uvCount <= desc_.maxUvMatrices - slot.uv.size(),
        "RENDER-LOCAL-SKINNING-FRAME-CAPACITY");
    require(palette.jointCount == model.mappedCount && !palette.pad0 && !palette.pad1
            && !palette.pad2 && palette.jointCount + uvCount <= 256 && destination
            && destination->desc().sizeBytes == sizeof(GpuSkinningPalette)
            && (destination->desc().usage & rhi::ResourceUsage::CopyDst)
                != rhi::ResourceUsage::None,
        "RENDER-LOCAL-SKINNING-DESTINATION");
    for (const auto& saved : slot.destinations)
        require(saved != destination, "RENDER-LOCAL-SKINNING-DESTINATION-ALIAS");
    for (auto value : palette.worldTranslationAndScale)
        require(std::isfinite(value), "RENDER-LOCAL-SKINNING-WORLD");
    for (auto value : palette.worldRotation)
        require(std::isfinite(value), "RENDER-LOCAL-SKINNING-WORLD");
    for (std::uint32_t i = 0; i < uvCount; ++i)
        for (auto value : palette.skinMatrices[palette.jointCount + i])
            require(std::isfinite(value), "RENDER-LOCAL-SKINNING-UV");
    GpuLocalSkinningRecord record;
    record.surface.jointCount = model.mappedCount;
    record.surface.mapOffset = model.mapOffset;
    record.surface.sourceJointCount = model.jointCount;
    record.surface.outputRowOffset = std::uint32_t(slot.records.size()) * kGpuAnimationSurfaceRows;
    record.surface.worldTranslationAndScale = palette.worldTranslationAndScale;
    record.surface.worldRotation = palette.worldRotation;
    record.surface.uvOffset = std::uint32_t(slot.uv.size());
    record.surface.uvCount = uvCount;
    record.skeletonOffset = model.skeletonOffset;
    record.alpha = alpha;
    return record;
}

void GpuLocalSkinning::finishRecord(std::uint32_t index,
    const GpuLocalSkinningRecord& record,
    const GpuSkinningPalette& palette,
    std::uint32_t uvCount,
    core::SharedPtr<rhi::GpuBuffer> destination)
{
    auto& slot = slots_[index];
    for (std::uint32_t i = 0; i < uvCount; ++i) {
        core::Mat4 matrix;
        matrix.m = palette.skinMatrices[palette.jointCount + i];
        slot.uv.push_back(matrix);
    }
    slot.frameJoints += record.surface.sourceJointCount;
    slot.records.push_back(record);
    slot.destinations.push_back(std::move(destination));
}

void GpuLocalSkinning::appendRecipes(std::uint32_t index,
    std::uint32_t modelId,
    const GpuAnimationRecipe& previous,
    const GpuAnimationRecipe& current,
    float alpha,
    const GpuSkinningPalette& palette,
    std::uint32_t uvCount,
    core::SharedPtr<rhi::GpuBuffer> destination)
{
    auto record = prepareRecord(index, modelId, alpha, palette, uvCount, destination);
    require(previous.valid() && current.valid(), "RENDER-ANIMATION-RECIPE");
    const auto& model = models_[modelId];
    const auto translate = [&](const GpuAnimationRecipe& source, auto& destination) {
        for (std::uint32_t i = 0; i < source.count; ++i) {
            auto step = source.steps[i];
            require(step.clip < model.clips.size() && step.duration == model.durations[step.clip],
                "RENDER-ANIMATION-RECIPE-CLIP");
            step.clip = model.clips[step.clip];
            destination[i] = step;
        }
    };
    translate(previous, record.previousSteps);
    translate(current, record.currentSteps);
    record.previousCount = previous.count;
    record.currentCount = current.count;
    record.surface.flags = 1;
    finishRecord(index, record, palette, uvCount, std::move(destination));
}

void GpuLocalSkinning::omitPrivateCopy(std::uint32_t index, std::size_t record)
{
    auto& slot = slots_.at(index);
    require(!slot.uploaded && !slot.composed && record < slot.destinations.size(),
        "RENDER-LOCAL-SKINNING-PRIVATE-COPY");
    slot.destinations[record].reset();
}

void GpuLocalSkinning::upload(std::uint32_t index)
{
    auto& slot = slots_.at(index);
    require(slot.generation && !slot.uploaded && !slot.composed && !slot.completion,
        "RENDER-LOCAL-SKINNING-UPLOAD-STATE");
    if (!slot.records.empty()) {
        const GpuLocalSkinningBatch batch{std::uint32_t(slot.records.size()),
            std::uint32_t(slot.records.size()) * kGpuAnimationSurfaceRows,
            std::uint32_t(slot.endpoints.size()),
            std::uint32_t(slot.uv.size())};
        device_->writeBuffer(*slot.buffers[0], &batch, sizeof(batch)).requireSuccess();
        device_
            ->writeBuffer(*slot.buffers[1],
                slot.records.data(),
                slot.records.size() * sizeof(GpuLocalSkinningRecord))
            .requireSuccess();
        if (!slot.endpoints.empty())
            device_
                ->writeBuffer(*slot.buffers[2],
                    slot.endpoints.data(),
                    slot.endpoints.size() * sizeof(GpuAnimationLocal))
                .requireSuccess();
        if (!slot.uv.empty())
            device_
                ->writeBuffer(*slot.buffers[3], slot.uv.data(), slot.uv.size() * sizeof(core::Mat4))
                .requireSuccess();
    }
    slot.uploaded = true;
}

std::size_t GpuLocalSkinning::count(std::uint32_t slot) const
{
    return slots_.at(slot).records.size();
}

const char* GpuLocalSkinning::validateSubmission(
    render_graph::PassSubmissionToken token) const noexcept
{
    return token.ownerId / 2 < slots_.size() && token.generation
            && token.generation == slots_[token.ownerId / 2].generation
            && slots_[token.ownerId / 2].uploaded && slots_[token.ownerId / 2].composed
            && !slots_[token.ownerId / 2].accepted[token.ownerId % 2]
        ? nullptr
        : "RENDER-LOCAL-SKINNING-SUBMISSION";
}

void GpuLocalSkinning::onSubmitted(render_graph::PassSubmissionToken token,
    const core::SharedPtr<const rhi::GpuCompletion>& completion) noexcept
{
    auto& slot = slots_[token.ownerId / 2];
    slot.completion = completion;
    slot.accepted[token.ownerId % 2] = true;
}

void GpuLocalSkinning::compose(render_graph::FrameGraph& graph, std::uint32_t index)
{
    auto& slot = slots_.at(index);
    require(slot.uploaded && !slot.completion, "RENDER-LOCAL-SKINNING-COMPOSE-STATE");
    slot.composed = true;
    if (slot.records.empty())
        return;
    auto compute = graph.addPass("Animation.LocalSkinning").kind(render_graph::PassKind::Compute);
    const std::array inputs{slot.buffers[0],
        slot.buffers[1],
        jointBuffer_,
        slot.buffers[2],
        mapBuffer_,
        slot.buffers[3],
        trackBuffer_,
        keyBuffer_};
    for (const auto& input : inputs)
        compute.access(graph.importBufferRef(input),
            {rhi::ResourceState::ShaderRead,
                rhi::PipelineStage::ComputeShader,
                rhi::ResourceAccess::ShaderRead},
            0,
            input->desc().sizeBytes);
    const auto output = graph.importBufferRef(slot.buffers[4]);
    compute.access(output,
        {rhi::ResourceState::ShaderWrite,
            rhi::PipelineStage::ComputeShader,
            rhi::ResourceAccess::ShaderRead | rhi::ResourceAccess::ShaderWrite},
        0,
        slot.buffers[4]->desc().sizeBytes);
    compute.onSubmitted(*this, {index * 2u, slot.generation});
    compute.execute([this, index](render_graph::RenderContext& context) {
        const auto& slot = slots_[index];
        auto pass = context.commands().beginComputePass({"Animation.LocalSkinning"});
        pass.status().requireSuccess();
        pass.value()->setPipeline(*pipeline_).status().requireSuccess();
        pass.value()->bindDescriptorSet(0, *slot.descriptors).status().requireSuccess();
        pass.value()->dispatch(1, std::uint32_t(slot.records.size()), 1).status().requireSuccess();
        pass.value()->end().status().requireSuccess();
    });
    if (std::none_of(
            slot.destinations.begin(), slot.destinations.end(), [](const auto& destination) {
                return bool(destination);
            }))
        return;
    auto copy = graph.addPass("Animation.PublishPalettes").kind(render_graph::PassKind::Copy);
    copy.read(output, rhi::ResourceState::CopySrc);
    for (const auto& destination : slot.destinations)
        if (destination)
            copy.write(graph.importBufferRef(destination), rhi::ResourceState::CopyDst);
    copy.onSubmitted(*this, {index * 2u + 1u, slot.generation});
    copy.execute([this, index](render_graph::RenderContext& context) {
        const auto& slot = slots_[index];
        auto pass = context.commands().beginTransferPass({"Animation.PublishPalettes"});
        pass.status().requireSuccess();
        for (std::size_t i = 0; i < slot.destinations.size(); ++i) {
            if (!slot.destinations[i])
                continue;
            pass.value()
                ->copyBufferToBuffer({slot.buffers[4]->id(),
                    slot.destinations[i]->id(),
                    std::uint64_t(i) * sizeof(GpuSkinningPalette),
                    0,
                    sizeof(GpuSkinningPalette)})
                .status()
                .requireSuccess();
        }
        pass.value()->end().status().requireSuccess();
    });
}
} // namespace arp::renderer
