#pragma once

#include "renderer/particles/particle_renderer.h"
#include "tests/fixtures/capability_override_device.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstring>

namespace arp::tests {

// Test-only snapshots of real writes and successful render commands. Snapshots
// own copied bytes/IDs, never GPU resources, and cannot certify native execution.
// This replaces production per-draw/texture accessors in contract and smoke tests.
class ParticleRecordingTrace final {
public:
    struct Draw {
        const rhi::RenderPipeline* pipeline = nullptr;
        rhi::GpuResourceId vertices, indices, texture, depth;
        std::uint32_t count = 0;
        bool indexed = false;
        std::variant<renderer::ParticlePushConstants,
            renderer::TrailBeamPushConstants,
            renderer::MeshParticlePushConstants>
            push;
    };

    void observeWrites(CapabilityOverrideDevice& device)
    {
        device.observeBufferWrites(this,
            [](void* context,
                const rhi::GpuBuffer& buffer,
                const void* data,
                std::uint64_t bytes,
                std::uint64_t offset) {
                if (buffer.desc().label != "PreparedParticleVertices"
                    && buffer.desc().label != "PreparedParticleIndices")
                    return;
                assert(offset == 0 && bytes == buffer.desc().sizeBytes);
                // Tracing belongs to the test, not the candidate's production
                // CPU quota. Restore the caller's quota on callback return.
                core::CpuMemoryQuotaScope observationQuota(nullptr);
                auto& trace = *static_cast<ParticleRecordingTrace*>(context);
                const auto* begin = static_cast<const std::byte*>(data);
                trace.writes_.push_back({buffer.id(),
                    core::pmr::Vector<std::byte>(
                        begin, begin + bytes, &core::defaultCpuMemoryResource())});
            });
    }

    const core::pmr::Vector<std::byte>& geometry(rhi::GpuResourceId buffer) const
    {
        const auto found = std::find_if(writes_.begin(), writes_.end(), [&](const auto& write) {
            return write.buffer == buffer;
        });
        assert(found != writes_.end());
        return found->bytes;
    }

    void observeCommands(CommandRecordFailure& commands, std::size_t maxDraws)
    {
        draws_.clear();
        draws_.reserve(maxDraws);
        commands.observeRenderCommands(this, observeRender);
    }

    const core::pmr::Vector<Draw>& draws() const noexcept { return draws_; }

    core::pmr::Vector<Draw> record(rhi::GpuDevice& device,
        renderer::ParticleRenderer& particleRenderer,
        const renderer::PreparedParticleFrame& prepared,
        const renderer::ParticleRendererDesc& desc,
        std::size_t maxDraws)
    {
        auto target = device
                          .createTexture({"ParticleObservation.Target",
                              {desc.extent.width, desc.extent.height, 1},
                              desc.colorFormat,
                              rhi::TextureUsage::RenderAttachment,
                              rhi::MemoryUsage::GpuOnly,
                              rhi::ResourceState::ColorAttachment})
                          .takeValue();
        rhi::CommandEncoderDesc budget{"ParticleObservation"};
        budget.maxVertexBufferSlots = 1;
        budget.maxIndexContentObservations = 1;
        budget.maxIndexContentMetadataBytes =
            rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(1);
        auto inner = device.createCommandEncoder(budget).takeValue();
        CommandRecordFailure commands(device, *inner, CommandRecordFailure::Point::None);
        observeCommands(commands, maxDraws);
        rhi::RenderPassDesc clear;
        clear.colorAttachments.push_back({target->desc().label,
            target->id(),
            desc.colorFormat,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store});
        auto pass = commands.beginRenderPass(clear);
        assert(pass && pass.value()->end().ok());
        renderer::RenderFrameContext frame;
        frame.frame.success = true;
        frame.colorTexture = target.get();
        frame.colorTarget.extent = desc.extent;
        frame.colorTarget.format = desc.colorFormat;
        frame.colorTarget.finalState = rhi::ResourceState::ColorAttachment;
        render_graph::RenderContext context(device, commands);
        assert(particleRenderer.recordPass(context, frame, prepared).success);
        assert(commands.finish());
        // No submit: this helper proves forwarded recording and leaves queue
        // counters/cache-admission tests untouched. The real smoke submits work.
        return std::move(draws_);
    }

private:
    static void observeRender(void* context, const CommandRecordFailure::RenderObservation& event)
    {
        using Point = CommandRecordFailure::Point;
        using namespace renderer;
        auto& trace = *static_cast<ParticleRecordingTrace*>(context);
        auto& draw = trace.current_;
        switch (event.point) {
        case Point::RenderBegin:
            draw = {};
            break;
        case Point::RenderPipeline:
            draw.pipeline = event.pipeline;
            break;
        case Point::Vertex:
            assert(event.parameter == 0);
            draw.vertices = event.buffer->id();
            break;
        case Point::Index:
            draw.indices = event.buffer->id();
            break;
        case Point::RenderDescriptor: {
            assert(event.parameter == kParticleTextureSetIndex
                || event.parameter == kParticleDepthSetIndex);
            const char* diagnostic = nullptr;
            const auto written = event.descriptors->observeSuccessfulBindingWrite(0, 0, diagnostic);
            assert(written && !diagnostic && !written->diagnostic());
            const auto& binding = written->write();
            assert(binding.resourceKind == rhi::DescriptorResourceKind::TextureView);
            (event.parameter == kParticleTextureSetIndex ? draw.texture : draw.depth) =
                binding.resource;
            break;
        }
        case Point::RenderPushConstants: {
            static_assert(offsetof(ParticlePushConstants, visualFamily)
                == offsetof(TrailBeamPushConstants, visualFamily));
            static_assert(offsetof(ParticlePushConstants, visualFamily)
                == offsetof(MeshParticlePushConstants, visualFamily));
            std::uint32_t family;
            assert(
                event.parameter >= offsetof(ParticlePushConstants, visualFamily) + sizeof(family));
            std::memcpy(&family,
                static_cast<const std::byte*>(event.constants)
                    + offsetof(ParticlePushConstants, visualFamily),
                sizeof(family));
            if (family == static_cast<std::uint32_t>(ParticleVisualFamily::MeshParticle))
                draw.push = MeshParticlePushConstants{};
            else if (family == static_cast<std::uint32_t>(ParticleVisualFamily::Trail)
                || family == static_cast<std::uint32_t>(ParticleVisualFamily::Beam))
                draw.push = TrailBeamPushConstants{};
            else
                draw.push = ParticlePushConstants{};
            std::visit(
                [&](auto& push) {
                    assert(event.parameter == sizeof(push));
                    std::memcpy(&push, event.constants, sizeof(push));
                },
                draw.push);
            break;
        }
        case Point::Draw:
            assert(draw.pipeline && draw.vertices.isValid());
            draw.count = event.parameter;
            draw.indexed = event.indexed;
            assert(draw.indexed == draw.indices.isValid());
            assert(trace.draws_.size() < trace.draws_.capacity());
            trace.draws_.push_back(draw);
            break;
        default:
            assert(false);
        }
    }

    struct Write {
        rhi::GpuResourceId buffer;
        core::pmr::Vector<std::byte> bytes;
    };

    core::pmr::Vector<Write> writes_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Draw> draws_{&core::defaultCpuMemoryResource()};
    Draw current_;
};

inline renderer::particles::ParticleResourceCaptureDesc particleCaptureBudget()
{
    constexpr std::size_t bytes = 65536;
    return {1, 64, 4096, 4096, bytes, core::makeShared<core::CpuMemoryQuota>(bytes)};
}

inline renderer::ParticleFramePreparationDesc particlePreparationBudget()
{
    constexpr std::size_t bytes = 4 * 1024 * 1024;
    return {2,
        16,
        64,
        64,
        65536,
        65536,
        4096,
        16,
        bytes,
        core::makeShared<core::CpuMemoryQuota>(bytes),
        true,
        16,
        8192};
}

inline core::SharedPtr<const renderer::particles::ParticleTextureImage> particleTestImage(
    std::uint8_t red = 255)
{
    using namespace renderer;
    std::array<std::uint8_t, rhi::kTextureUploadRowPitchAlignment> pixels{};
    pixels[0] = red;
    pixels[3] = 255;
    core::SharedPtr<const particles::ParticleTextureImage> image;
    assert(!particles::ParticleResourceCapture::captureTexture(pixels,
        {1, 1, rhi::TextureFormat::Rgba8Unorm, rhi::kTextureUploadRowPitchAlignment, 1},
        particleCaptureBudget(),
        image));
    return image;
}

// Build through real resource/Proxy validation. All fixture registry/scene owners
// are destroyed before the returned immutable input can be prepared or recorded.
inline renderer::particles::ParticleSceneDrawInput particleTestInput(
    core::ArrayView<renderer::ParticleInstance> values,
    const renderer::SceneConstants& camera,
    core::SharedPtr<const renderer::particles::ParticleTextureImage> image = {})
{
    using namespace renderer;
    constexpr std::size_t bytes = 65536;
    RenderResourceRegistry registry({3, 6, bytes * 4, 0});
    std::optional<RenderResourceLease> texture;
    if (image) {
        auto published = registry.publish({0, 1, 1}, std::move(image));
        assert(published.status == RenderResourceStatus::Success);
        texture = published.lease;
    }
    core::SharedPtr<const particles::ParticleDrawResource> data;
    assert(!particles::ParticleResourceCapture::captureParticles(
        values, particleCaptureBudget(), data));
    const auto publishedParticles = registry.publish({1, 1, 1}, std::move(data));
    assert(publishedParticles.status == RenderResourceStatus::Success);
    core::SharedPtr<const particles::ParticleMaterialResource> material;
    assert(!particles::ParticleResourceCapture::captureMaterial(
        texture, particleCaptureBudget(), material));
    const auto binding = registry.publish({2, 1, 1}, std::move(material));
    assert(binding.status == RenderResourceStatus::Success);
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.payload = ParticleProxy{publishedParticles.lease, binding.lease};
    RenderScene scene(1, &registry);
    RenderSceneUpdateBatch batch(1);
    batch.revision = 1;
    batch.upserts.push_back(std::move(proxy));
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    RenderView view;
    view.cull = false;
    RenderDrawPacket packet(1);
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    particles::ParticleSceneDrawInput input;
    assert(!particles::ParticleSceneDrawInput::build(packet,
        registry,
        camera,
        {1, 1, 64, bytes, core::makeShared<core::CpuMemoryQuota>(bytes)},
        input));
    return input;
}

} // namespace arp::tests
