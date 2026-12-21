#include "renderer/scene_2d_renderer.h"

#include "rhi/frontend/transfer/cold_texture_initialization.h"
#include "rhi/semantics/owned_graphics_command_batch.h"
#include "rhi/semantics/render_target_coordinates.h"

namespace arp::renderer {
namespace {
rhi::DescriptorLayoutDesc atlasLayout()
{
    return {"SpriteAtlasSet",
        {{0, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment},
            {1, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment}}};
}

RendererResult failure(const char* id)
{
    return {false, id};
}
} // namespace

Scene2DRenderer::~Scene2DRenderer()
{
    for (auto& s : slots_)
        if (s.pending)
            s.completion->wait().requireSuccess();
}

bool Scene2DRenderer::releaseCompletedReferences() noexcept
{
    if (ordered_)
        return releaseOrderedReferences();
    for (auto& s : slots_)
        if (s.pending && (!s.completion || !s.completion->completed()))
            return false;
    for (auto& s : slots_) {
        s.commands.reset();
        s.pending = false;
    }
    return true;
}

bool Scene2DRenderer::retireAtlas(const SpriteAtlasLease& image) noexcept
{
    if (ordered_)
        return retireOrderedAtlas(image);
    for (auto it = atlases_.begin(); it != atlases_.end(); ++it)
        if (it->source == image) {
            if (!releaseCompletedReferences())
                return false;
            atlases_.erase(it);
            break;
        }
    return true;
}

RendererResult Scene2DRenderer::create(const Scene2DRendererDesc& d)
{
    return createImpl(d, nullptr);
}

RendererResult Scene2DRenderer::create(
    const Scene2DRendererDesc& d, const ShaderPackagePreparationDesc& preparation)
{
    rhi::ShaderPackageDesc candidate;
    const auto prepared = detail::prepareGraphicsShaderPackage(candidate,
        "Scene2D",
        d.shaderPath,
        16,
        preparation,
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
    if (!prepared.success)
        return prepared;
    return createImpl(d, &candidate);
}

RendererResult Scene2DRenderer::createImpl(
    const Scene2DRendererDesc& d, const rhi::ShaderPackageDesc* preparedPackage)
{
    if (pipeline_ || ordered_ || !d.maxInstances || !d.maxAtlases || !d.frameSlots
        || d.shaderPath.empty() || d.colorFormat == rhi::TextureFormat::Unknown)
        return failure("ARP-2D-RENDERER-CONFIG");
    if (device_.backend() == rhi::Backend::Null)
        return failure("ARP-2D-NULL-VALIDATOR-ONLY");
    const auto& caps = device_.capabilities();
    if (!caps.core.graphics || (!d.ownedBatch && !caps.features.timelineSync))
        return failure("ARP-2D-EXECUTION-CAPABILITY");
    if (d.ownedBatch) {
        const auto decision = rhi::OwnedGraphicsCommandBatchContract::lowering(
            device_.backend(), *d.ownedBatch, caps.ownedGraphicsCommandBatch);
        if (!decision.executable)
            return failure(decision.diagnostic);
    }
    const auto created = [&]() -> RendererResult {
        desc_ = d;
        rhi::PipelineLayoutDesc layout;
        layout.descriptorLayouts.push_back(atlasLayout());
        layout.descriptorSets.push_back({0, "SpriteAtlasSet"});
        layout.pushConstantRanges.push_back(
            {rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 16});
        auto objectCreation0 = device_.createPipelineLayout(layout);
        if (!objectCreation0)
            return failure(objectCreation0.status().diagnosticId());
        layout_ = std::move(objectCreation0).takeValue();
        package_ = preparedPackage ? *preparedPackage
                                   : detail::makeGraphicsShaderPackage("Scene2D", d.shaderPath, 16);
        if (!package_.generatedReflectionHydrated)
            return failure("ARP-2D-SHADER-REFLECTION");
        package_.reflection.descriptorBindings.push_back(
            {0, 0, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment});
        package_.reflection.descriptorBindings.push_back(
            {0, 1, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment});
        auto pipeline = detail::makeRenderPipelineDesc(
            "Scene2D", *layout_, package_, d.colorFormat, {1280, 720});
        pipeline.hasViewport = false;
        pipeline.hasScissor = false;
        pipeline.dynamicViewportScissor = true;
        pipeline.cullMode = rhi::CullMode::None;
        pipeline.frontFace = rhi::FrontFace::CounterClockwise;
        pipeline.topology = rhi::PrimitiveTopology::TriangleList;
        pipeline.depthFormat = rhi::TextureFormat::Unknown;
        rhi::ColorTargetState color;
        color.format = d.colorFormat;
        color.blendEnabled = true;
        color.writeMask = rhi::ColorWriteMask::All;
        color.colorBlend = {
            rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        color.alphaBlend = color.colorBlend;
        pipeline.colorTargets.push_back(color);
        rhi::VertexBufferLayoutDesc stream;
        stream.slot = 0;
        stream.strideBytes = sizeof(SpriteInstance);
        stream.inputRate = rhi::VertexInputRate::Instance;
        for (std::uint32_t i = 0; i < 6; ++i)
            stream.attributes.push_back({i, i * 16, rhi::VertexFormat::Float32x4});
        pipeline.vertexBuffers.push_back(std::move(stream));
        auto objectCreation1 = device_.createRenderPipeline(pipeline);
        if (!objectCreation1)
            return failure(objectCreation1.status().diagnosticId());
        pipeline_ = std::move(objectCreation1).takeValue();
        auto samplerCreation = device_.createSampler({"SpriteNearest",
            rhi::SamplerFilter::Nearest,
            rhi::SamplerFilter::Nearest,
            rhi::SamplerAddressMode::ClampToEdge,
            rhi::SamplerAddressMode::ClampToEdge,
            rhi::SamplerAddressMode::ClampToEdge,
            rhi::CompareOp::Never,
            rhi::SamplerMipFilter::None,
            0});
        if (!samplerCreation)
            return failure(samplerCreation.status().diagnosticId());
        sampler_ = std::move(samplerCreation).takeValue();
        atlases_.reserve(d.maxAtlases);
        slots_.reserve(d.frameSlots);
        for (std::uint32_t i = 0; i < d.frameSlots; ++i) {
            Slot slot;
            auto bufferCreation0 = device_.createBuffer({"SpriteInstances",
                std::uint64_t(d.maxInstances) * sizeof(SpriteInstance),
                rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
                rhi::MemoryUsage::CpuToGpu,
                rhi::ResourceState::ShaderRead});
            if (!bufferCreation0)
                return failure(bufferCreation0.status().diagnosticId());
            slot.instances = core::shareUnique(std::move(bufferCreation0).takeValue());
            slots_.push_back(std::move(slot));
        }
        return {true, {}};
    }();
    if (!created.success) {
        slots_.clear();
        sampler_.reset();
        pipeline_.reset();
        layout_.reset();
        package_ = {};
        desc_ = {};
    }
    return created;
}

RendererResult Scene2DRenderer::prepareAtlas(SpriteAtlasLease source)
{
    if (ordered_)
        return prepareOrderedAtlas(source);
    if (!source || !pipeline_)
        return failure("ARP-2D-ATLAS-NOT-READY");
    for (auto& a : atlases_)
        if (a.source.get() == source.get())
            return {true, {}};
    if (atlases_.size() >= desc_.maxAtlases)
        return failure("ARP-2D-ATLAS-CAPACITY");
    Atlas a;
    a.source = source;
    const auto& image = source->image();
    const rhi::TextureDesc textureDesc{source->label(),
        {image.width, image.height, 1},
        image.srgb ? rhi::TextureFormat::Rgba8UnormSrgb : rhi::TextureFormat::Rgba8Unorm,
        rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined};
    const auto packed = packRgba8TextureRows(
        image.rgba8.data(), image.rgba8.size(), image.width, image.height, UINT32_MAX);
    if (!packed.success())
        return failure("ARP-2D-UPLOAD-BUDGET");
    // The owning graphics profile cannot record ordinary transfer commands.
    // Initialize its immutable atlas before the first frame references it.
    auto texture = desc_.ownedBatch
        ? rhi::ColdTextureInitializationFactory::create(
              device_, textureDesc, {1, packed.bytesPerRow, packed.pixels.size(), packed.pixels})
        : device_.createTexture(textureDesc);
    if (!texture)
        return failure(texture.status().diagnosticId());
    a.texture = core::shareUnique(std::move(texture).takeValue());
    if (!desc_.ownedBatch) {
        const auto uploaded = uploadTextureRgba8Graph(device_, a.texture, packed);
        if (!uploaded.success)
            return uploaded;
    }
    auto textureCreation1 = device_.createTextureView(*a.texture,
        {"SpriteAtlasView",
            a.texture->desc().format,
            rhi::TextureUsage::Sampled,
            rhi::TextureViewDimension::Texture2D});
    if (!textureCreation1)
        return failure(textureCreation1.status().diagnosticId());
    a.view = std::move(textureCreation1).takeValue();
    auto objectCreation3 = device_.createDescriptorArena({"SpriteAtlasArena", 1, 2});
    if (!objectCreation3)
        return failure(objectCreation3.status().diagnosticId());
    a.arena = std::move(objectCreation3).takeValue();
    auto descriptorCreation0 = a.arena->allocateDescriptorSet({"SpriteAtlasSet", atlasLayout()});
    if (!descriptorCreation0)
        return failure(descriptorCreation0.status().diagnosticId());
    a.set = std::move(descriptorCreation0).takeValue();
    auto written = a.set->write({0,
        rhi::DescriptorType::SampledTexture,
        a.view->id(),
        rhi::DescriptorResourceKind::TextureView});
    if (!written.success)
        return {false, written.diagnostics};
    written = a.set->write(
        {1, rhi::DescriptorType::Sampler, sampler_->id(), rhi::DescriptorResourceKind::Sampler});
    if (!written.success)
        return {false, written.diagnostics};
    atlases_.push_back(std::move(a));
    return {true, {}};
}

RendererResult Scene2DRenderer::draw(rhi::GpuTexture& target,
    const SpriteDrawPacket& plan,
    const Viewport2DMapping& mapping,
    core::Vec2 camera,
    float ppu,
    std::uint64_t frameIndex)
{
    if (!pipeline_ || slots_.empty() || !mapping.valid() || !std::isfinite(ppu) || ppu <= 0
        || plan.validate() || plan.instances.size() > desc_.maxInstances
        || target.desc().format != desc_.colorFormat)
        return failure("ARP-2D-DRAW-CONFIG");
    auto& slot = slots_[frameIndex % slots_.size()];
    const auto prepared = prepareFrame(slot, plan);
    if (!prepared.success)
        return prepared;
    // Packet validation proves every nonempty batch belongs to this frame.
    // Reserve target/pipeline/instance and atlas view/parent/sampler per batch;
    // exact repeated identities share their already reserved owner slot.
    constexpr std::uint32_t fixedCommands = 8u;
    constexpr std::uint32_t commandsPerBatch = 3u;
    if (plan.batches.size() > (UINT32_MAX - fixedCommands) / commandsPerBatch)
        return failure("ARP-2D-RECORDING-BUDGET-RANGE");
    const auto batches = static_cast<std::uint32_t>(plan.batches.size());
    rhi::CommandEncoderDesc recording{"Scene2D"};
    recording.maxVertexBufferSlots = 1u; // One instance stream at slot zero.
    recording.ownedBatch = desc_.ownedBatch;
    if (!recording.ownedBatch) {
        recording.maxRecordedCommandCount = fixedCommands + commandsPerBatch * batches;
        recording.maxDescriptorStorageBytes = 0u;
        if (device_.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
            recording.maxResourceOwners = 3u + 3u * batches;
    }
    auto created = device_.createCommandEncoder(recording);
    if (!created)
        return failure(created.status().diagnosticId());
    auto encoder = std::move(created).takeValue();
    auto transition =
        encoder->transition(target, {}, target.state(), rhi::ResourceState::ColorAttachment);
    if (!transition.ok())
        return {false,
            core::pmr::String(
                transition.status().diagnosticIdView(), &core::defaultCpuMemoryResource())};
    rhi::RenderPassDesc passDesc;
    passDesc.label = "Scene2D";
    passDesc.colorTargetName = target.desc().label;
    passDesc.colorAttachments.push_back({"Scene2DColor",
        target.id(),
        target.desc().format,
        desc_.preserveColorAttachment ? rhi::LoadOp::Load : rhi::LoadOp::Clear,
        rhi::StoreOp::Store,
        false,
        {},
        {0.012f, 0.018f, 0.025f, 1}});
    auto pass = encoder->beginRenderPass(passDesc);
    if (!pass)
        return {false,
            arp::core::pmr::String(
                pass.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    const auto extent = target.desc().extent;
    const auto status = recordSprites(
        *pass.value(), slot, plan, mapping, camera, ppu, {extent.width, extent.height});
    if (!status.ok())
        return {false,
            arp::core::pmr::String(
                status.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    auto ended = pass.value()->end();
    if (!ended.ok())
        return {false,
            arp::core::pmr::String(
                ended.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    transition = encoder->transition(
        target, {}, rhi::ResourceState::ColorAttachment, rhi::ResourceState::Present);
    if (!transition.ok())
        return {false,
            core::pmr::String(
                transition.status().diagnosticIdView(), &core::defaultCpuMemoryResource())};
    auto finished = encoder->finish();
    if (!finished)
        return {false, finished.status().diagnosticId()};
    slot.commands = std::move(finished).takeValue();
    const auto submitted = device_.queue().submit(*slot.commands);
    slot.pending = submitted.accepted();
    if (slot.pending)
        slot.completion = submitted.completion();
    return {submitted.success,
        core::pmr::String(submitted.diagnostics, &core::defaultCpuMemoryResource())};
}

RendererResult Scene2DRenderer::drawGraph(render_graph::FrameGraph& graph,
    rhi::AcquiredSwapchainImage image,
    const SpriteDrawPacket& plan,
    const Viewport2DMapping& mapping,
    core::Vec2 camera,
    float ppu,
    std::uint64_t frameIndex)
{
    if (!pipeline_ || slots_.empty() || !mapping.valid() || !std::isfinite(ppu) || ppu <= 0
        || plan.validate() || plan.instances.size() > desc_.maxInstances || !image.success
        || !image.texture || image.ref.format != desc_.colorFormat)
        return failure("ARP-2D-GRAPH-DRAW-CONFIG");
    auto& slot = slots_[frameIndex % slots_.size()];
    const auto prepared = prepareFrame(slot, plan);
    if (!prepared.success)
        return prepared;
    try {
        graph.resetForNextFrame();
        constexpr std::uint32_t passCommands = 8u;
        constexpr std::uint32_t commandsPerBatch = 3u;
        constexpr std::uint32_t resourceCommandsPerAtlas = 2u;
        constexpr std::uint32_t passOwners = 4u; // Target, attachment view, pipeline, instances.
        constexpr std::uint32_t ownersPerAtlas = 3u; // Image, image view and sampler.
        const auto maxCommands = std::uint64_t{passCommands}
            + std::uint64_t{commandsPerBatch} * plan.batches.size()
            + std::uint64_t{resourceCommandsPerAtlas} * atlases_.size();
        const auto maxOwners =
            std::uint64_t{passOwners} + std::uint64_t{ownersPerAtlas} * atlases_.size();
        if (maxCommands > UINT32_MAX || maxOwners > UINT32_MAX)
            return failure("ARP-2D-RECORDING-BUDGET-RANGE");
        rhi::CommandEncoderDesc recording{"Scene2D"};
        recording.maxVertexBufferSlots = 1u;
        recording.ownedBatch = desc_.ownedBatch;
        if (!recording.ownedBatch) {
            recording.maxRecordedCommandCount = static_cast<std::uint32_t>(maxCommands);
            recording.maxDescriptorStorageBytes = 0u;
            if (device_.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
                recording.maxResourceOwners = static_cast<std::uint32_t>(maxOwners);
        }
        graph.setCommandEncoderDesc(std::move(recording));
        const auto target = graph.importSwapchainTexture(std::move(image.texture), image.ref);
        auto pass = graph.addPass("Scene2D");
        pass.writeAttachment(target,
            rhi::ResourceState::ColorAttachment,
            desc_.preserveColorAttachment ? rhi::LoadOp::Load : rhi::LoadOp::Clear,
            rhi::StoreOp::Store,
            {},
            {0.012f, 0.018f, 0.025f, 1});
        if (!plan.instances.empty()) {
            pass.access(graph.importBufferRef(slot.instances),
                {rhi::ResourceState::ShaderRead,
                    rhi::PipelineStage::VertexInput,
                    rhi::ResourceAccess::VertexAttributeRead},
                0,
                plan.instances.size() * sizeof(SpriteInstance));
            for (const auto& atlas : atlases_) {
                const auto used =
                    std::any_of(plan.batches.begin(), plan.batches.end(), [&](const auto& batch) {
                        return batch.atlas == atlas.source;
                    });
                if (used)
                    pass.access(graph.importTextureRef(atlas.texture),
                        {rhi::ResourceState::ShaderRead,
                            rhi::PipelineStage::FragmentShader,
                            rhi::ResourceAccess::ShaderRead},
                        {});
            }
        }
        pass.executeRenderPass([&](render_graph::RenderPassContext& context) {
            recordSprites(context.renderPass(), slot, plan, mapping, camera, ppu, image.ref.extent)
                .status()
                .requireSuccess();
        });
        // The callback borrows the frame packet only for synchronous recording.
        try {
            graph.execute();
        } catch (...) {
            pass.executeRenderPass({});
            throw;
        }
        pass.executeRenderPass({});
    } catch (const std::exception& error) {
        slot.completion = graph.submissionCompletion();
        slot.pending = bool(slot.completion);
        return failure(error.what());
    }
    slot.completion = graph.submissionCompletion();
    slot.pending = bool(slot.completion);
    return slot.pending ? RendererResult{true, {}} : failure("ARP-2D-GRAPH-NOT-SUBMITTED");
}

RendererResult Scene2DRenderer::prepareFrame(Slot& slot, const SpriteDrawPacket& plan)
{
    if (slot.pending && (!slot.completion || !slot.completion->completed()))
        return RendererResult::deferred("2D frame slot is still in flight", "ARP-2D-FRAME-PENDING");
    for (const auto& batch : plan.batches) {
        if (std::none_of(atlases_.begin(), atlases_.end(), [&](const auto& a) {
                return a.source.get() == batch.atlas.get();
            }))
            return failure("ARP-2D-DRAW-ATLAS-UNPREPARED");
    }
    slot.commands.reset();
    slot.completion.reset();
    slot.pending = false;
    lastDrawCount_ = 0;
    if (!plan.instances.empty()) {
        auto written = device_.writeBuffer(
            *slot.instances, plan.instances.data(), plan.instances.size() * sizeof(SpriteInstance));
        if (!written.ok())
            return {false, written.diagnosticId()};
    }
    return {true, {}};
}

rhi::CommandValidationResult Scene2DRenderer::recordSprites(rhi::RenderPassEncoder& pass,
    Slot& slot,
    const SpriteDrawPacket& plan,
    const Viewport2DMapping& mapping,
    core::Vec2 camera,
    float ppu,
    rhi::Extent2D extent)
{
    const auto w = extent.width, h = extent.height;
    const float sx = 2 * ppu * mapping.scale() / w;
    const float canonicalY = -2 * ppu * mapping.scale() / h;
    const float sy =
        rhi::semantics::projectionRequiresYFlip(device_.backend()) ? -canonicalY : canonicalY;
    core::Vec4 push{sx, sy, -camera.x * sx, -camera.y * sy};
    rhi::CommandValidationResult status = pass.setPipeline(*pipeline_);
    if (status.ok())
        status = pass.setViewport({0, 0, float(w), float(h), 0, 1});
    const auto origin = mapping.origin();
    if (status.ok())
        status = pass.setScissor({std::int32_t(origin.x),
            std::int32_t(origin.y),
            std::uint32_t(w - 2 * origin.x),
            std::uint32_t(h - 2 * origin.y)});
    if (status.ok())
        status =
            pass.pushConstants(rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 16, &push);
    for (const auto& batch : plan.batches) {
        if (!status.ok())
            break;
        for (auto& a : atlases_)
            if (a.source.get() == batch.atlas.get()) {
                status = pass.bindDescriptorSet(0, *a.set);
                break;
            }
        if (status.ok())
            status = pass.bindVertexBuffer(
                0, *slot.instances, std::uint64_t(batch.first) * sizeof(SpriteInstance));
        if (status.ok())
            status = pass.draw(6, batch.count, 0, 0);
        if (status.ok())
            ++lastDrawCount_;
    }
    return status;
}
} // namespace arp::renderer
