#pragma once
#include "animation/animation.h"
#include "animation/skinned_mesh_player.h"
#include "character_limits.h"
#include "platform/render_system.h"
#include "platform/renderdoc_capture_scope.h"
#include "renderer/postprocess/display_transfer_renderer.h"
#include "renderer/scene/skin_mesh_resource.h"
#include "renderer/scene/surface_mesh_resource_capture.h"
#include "renderer/world/animation/animation_pose_capture.h"
#include "resource/internal_asset_package.h"
#include "resource/mesh_asset_resources.h"
#include "scene_materials.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

namespace project {
using namespace arp;
constexpr auto meshId = "dd543b6c-a07c-4ade-a271-8a4f1750f53f";
constexpr std::uint32_t width = 640, height = 360;

inline int fail(const char* id, const char* detail = "")
{
    std::fprintf(stderr, "%s %s\n", id, detail);
    return 1;
}

constexpr std::uint64_t memory = 32u * 1024 * 1024;
constexpr std::uint32_t maxVertices = 65536, maxIndices = 196608, maxSections = 64, slots = 2;

inline const char* freezeSurface(const assets::MeshAsset& source,
    const Materials& materials,
    renderer::SurfaceResourceVersions& frozen,
    bool landscape = false)
{
    renderer::BasicWorldMeshProfile profile{1,
        false,
        renderer::BasicWorldMeshIndexPolicy::Uint16Exact,
        maxVertices,
        maxIndices,
        maxSections,
        static_cast<std::uint32_t>(materials.size()),
        1,
        maxVertices * sizeof(assets::MeshVertex),
        maxIndices * sizeof(std::uint16_t)};
    return renderer::SurfaceMeshResourceCapture::capture(source,
        profile,
        materials,
        landscape ? renderer::RenderResourceKind::Terrain : renderer::RenderResourceKind::Mesh,
        {1, maxSections, memory, core::makeShared<core::CpuMemoryQuota>(memory)},
        frozen);
}

// One playback instance per character. Bind geometry and pose must retain the same rig.
class Character {
public:
    const char* bind(const resource::AnimatedMeshSourceResource& mesh,
        std::string_view clipName,
        const renderer::SurfaceResourceVersions& frozen,
        renderer::RenderProxy& proxy)
    {
        const auto& asset = *mesh.asset();
        core::SharedPtr<const animation::AnimationClip> selected;
        for (std::size_t index = 0; index < asset.clips.size(); ++index) {
            if (asset.clips[index].name != clipName)
                continue;
            if (selected)
                return "ARP-PBR-CLIP-AMBIGUOUS";
            selected = mesh.clip(index);
        }
        if (!selected || !(selected->durationSeconds > 0))
            return "ARP-PBR-CLIP";
        sampler_ = core::makeUnique<animation::PreparedClipSampler>(std::move(selected));
        player_ = core::makeUnique<animation::SkinnedMeshPlayer>(asset);
        if (!player_->valid())
            return "ARP-PBR-PLAYER";
        core::SharedPtr<const renderer::SkinRigResource> rig;
        constexpr std::size_t bytes = 16u * 1024 * 1024;
        constexpr std::size_t maxJoints = 512;
        if (auto* error = renderer::AnimationRigCapture::capture(asset.skeleton,
                {1, maxJoints, 65536, bytes, core::makeShared<core::CpuMemoryQuota>(bytes)},
                rig))
            return error;
        core::pmr::Vector<renderer::GpuSkinningInfluenceVertex> weights{
            &core::defaultCpuMemoryResource()};
        weights.reserve(asset.skinnedVertices.size());
        for (const auto& v : asset.skinnedVertices) {
            auto& vertex = weights.emplace_back();
            for (unsigned lane = 0; lane < 4; ++lane)
                vertex.joints[lane] = static_cast<float>(v.joints[lane]);
            vertex.weights = v.weights;
        }
        core::SharedPtr<const renderer::SkinMeshResource> skin;
        if (auto* error = renderer::SkinMeshResource::capture(frozen.mesh,
                weights,
                player_->jointCount(),
                {1, 65536, maxJoints, bytes, core::makeShared<core::CpuMemoryQuota>(bytes), rig},
                skin))
            return error;
        capture_ = core::makeUnique<renderer::AnimationPoseCapture>(renderer::SkinPoseCaptureDesc{
            1, maxJoints, bytes, core::makeShared<core::CpuMemoryQuota>(bytes), rig});
        proxy.payload =
            renderer::SkinnedMeshProxy{{{0, 1, 1}, skin}, {{1, 1, 1}, frozen.material}, {}};
        return sample(proxy, 0, false);
    }

    // A joint-local attachment uses modelPose, not the inverse-bind-adjusted skin palette.
    const char* jointPoint(
        std::string_view name, animation::Vec3 local, animation::Vec3& model) const
    {
        if (!player_ || !player_->valid())
            return "ARP-PBR-PLAYER";
        const auto& joints = player_->asset().skeleton.joints;
        const auto& pose = player_->modelPose();
        if (pose.size() != joints.size())
            return "ARP-PBR-POSE";
        const animation::Mat4* joint = nullptr;
        for (std::size_t i = 0; i < joints.size(); ++i) {
            if (joints[i].name != name)
                continue;
            if (joint)
                return "ARP-PBR-JOINT-AMBIGUOUS";
            joint = &pose[i];
        }
        if (!joint)
            return "ARP-PBR-JOINT-MISSING";
        model = animation::transformPoint(*joint, local);
        return std::isfinite(model.x) && std::isfinite(model.y) && std::isfinite(model.z)
            ? nullptr
            : "ARP-PBR-JOINT-POINT";
    }

    const char* sample(renderer::RenderProxy& proxy, float seconds, bool loop)
    {
        if (!loop && seconds > sampler_->clip().durationSeconds)
            return "ARP-PBR-TIME";
        if (!(loop ? player_->updateLooping(*sampler_, seconds)
                   : player_->update(*sampler_, seconds)))
            return "ARP-PBR-POSE";
        core::SharedPtr<const renderer::SkinPoseResource> pose;
        if (auto* issue = capture_->capture(*player_, pose))
            return issue;
        std::get<renderer::SkinnedMeshProxy>(proxy.payload).pose = {
            {2, 1, ++revision_}, std::move(pose)};
        return nullptr;
    }

private:
    core::UniquePtr<animation::SkinnedMeshPlayer> player_;
    core::UniquePtr<animation::PreparedClipSampler> sampler_;
    core::UniquePtr<renderer::AnimationPoseCapture> capture_;
    std::uint32_t revision_ = 0;
};

// Shared window, geometry, and submission ownership for the material probe and Dock Shift.
struct PbrStage {
    std::filesystem::path root;
    core::Vec3 eye{}, target{};
    renderer::BasicForwardLighting sun{};
    core::pmr::String capturePath;
    unsigned captureFrame = 1, frame = 0, frameLimit = 4;
    std::size_t sections = 0;
    bool show = false, animated = false;
    bool unloadBeforePublish = false;
    const char* title = "PBR Scene";

    int run(
        resource::ResourceManager& resources, renderer::RenderDrawPacket& packet, auto&& onFrame)
    {
        core::SharedPtr<const renderer::ScenePbrGeometry> geometry;
        const auto shader = resources.find<resource::ShaderPackageResource>(project::shaderId);
        if (!shader.ready())
            return fail("SCENE-PBR-WINDOW-SHADER");
        if (auto* issue = renderer::ScenePbrGeometry::create(packet,
                *shader.get(),
                project::shaderId,
                {1,
                    true,
                    static_cast<std::uint32_t>(packet.proxies.size()),
                    maxIndices,
                    maxSections,
                    memory,
                    core::makeShared<core::CpuMemoryQuota>(memory),
                    animated,
                    animated ? 512u : 0u},
                geometry))
            return fail(issue);
        sections = geometry->sections().size();
        core::SharedPtr<const renderer::ScenePbrWindowAssets> assets;
        const auto captured = renderer::ScenePbrWindowAssets::capture(resources,
            geometry,
            {2,
                true,
                slots,
                maxSections,
                imageBudget,
                imageBudget,
                memory,
                core::makeShared<core::CpuMemoryQuota>(memory)},
            assets);
        if (!captured.success)
            return fail("ARP-PBR-PUBLICATION", captured.diagnostics.c_str());
        if (unloadBeforePublish && !resources.unload(project::shaderId).success)
            return fail("ARP-PBR-UNLOAD");
        if (auto* issue = assets->validateCurrent(resources))
            return fail(issue);
        platform::WindowSystem windows;
        if (!windows.initialize().success)
            return fail("ARP-PBR-WINDOW-SYSTEM");
        auto window = windows.createWindow({title, width, height, !show, true, false, false});
        if (!window.valid())
            return fail("ARP-PBR-WINDOW");
        const rhi::semantics::UploadStagingMetadataBudget staging{1, 65536};
        auto rendering = platform::createDefaultRenderSystem(
            windows, window, title, rhi::PresentationMode::VSync, nullptr, nullptr, &staging);
        if (!rendering.valid() || !rendering.gpuDevice() || !rendering.swapchain())
            return fail("ARP-PBR-DEVICE", rendering.diagnostics().c_str());

        renderer::ScenePbrWindowPipeline pipeline;
        renderer::DisplayTransferRenderer display;
        auto run = [&]() -> int {
            auto& device = *rendering.gpuDevice();
            const auto created = pipeline.create({device,
                                                     rhi::TextureFormat::Rgba16Float,
                                                     rhi::TextureFormat::D32Float,
                                                     {width, height}},
                assets);
            if (!created.success)
                return fail("ARP-PBR-PIPELINE", created.diagnostics.c_str());
            assets.reset();
            display.create(device,
                core::FilePath::utf8(root / "shaders" / "display_transfer.slang"),
                rendering.colorFormat(),
                {width, height},
                slots,
                rhi::semantics::textureUvYTransformForBackend(device.backend()));
            auto projection = core::perspectiveRightHanded(45, float(width) / height, .1f, 20);
            rhi::semantics::applyProjectionYConvention(projection.m.data(), device.backend());
            render_graph::FrameGraph graph(
                device, nullptr, render_graph::FrameGraph::BarrierTracing::Disabled);
            graph.reserveBuildStorage(3 + 5 * maxSections, 2 + 3 * maxSections, 2);
            platform::RenderDocCaptureScope capture;
            platform::WindowEventBatch events;
            const auto started = std::chrono::steady_clock::now();
            const auto deadline = started + std::chrono::seconds(frameLimit > 4 ? 75 : 15);
            while (show || frame < frameLimit) {
                if (!show && std::chrono::steady_clock::now() > deadline)
                    return fail("ARP-PBR-TIMEOUT");
                if (!pipeline.frameInputsReady(frame)) {
                    std::this_thread::yield();
                    continue;
                }
                events.clear();
                windows.pumpEvents(events);
                for (const auto& event : events.windowEvents)
                    if (event.type == platform::WindowEventType::CloseRequested)
                        return 0;
                if (window.pixelWidth() != width || window.pixelHeight() != height)
                    return fail("ARP-PBR-EXTENT");
                if (!onFrame(window.id(), events, packet, frame, started))
                    return fail("ARP-PBR-UPDATE");
                const auto vp = core::multiply(projection, core::lookAtRightHanded(eye, target));
                const bool capturing = frame == captureFrame && !capturePath.empty();
                if (capturing && !capture.begin(capturePath))
                    return fail("ARP-PBR-CAPTURE-BEGIN");
                const auto acquired = rendering.swapchain()->acquireNextFrame();
                if (!acquired.success)
                    return fail("ARP-PBR-ACQUIRE");
                auto image = rendering.swapchain()->acquiredImage(acquired);
                if (!image.success || !image.texture)
                    return fail("ARP-PBR-TARGET");
                graph.resetForNextFrame();
                rhi::CommandEncoderDesc recording{"PbrWindow"};
                recording.maxRecordedCommandCount = 32 + 12 * maxSections;
                if (device.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
                    recording.maxResourceOwners = 20 + 16 * maxSections;
                graph.setCommandEncoderDesc(std::move(recording));
                const auto target =
                    graph.importSwapchainTexture(std::move(image.texture), image.ref);
                const auto slot = frame % slots;
                const auto hdr = graph.importTextureRef(display.linearTarget(slot));
                const auto pass = pipeline.addPass(graph,
                    hdr,
                    frame,
                    vp,
                    sun,
                    {renderer::ScenePbrView::Kind::Perspective, eye},
                    {.012f, .025f, .055f, 1},
                    animated ? &packet : nullptr);
                if (!pass.success)
                    return fail("ARP-PBR-PASS", pass.diagnostics.c_str());
                graph.addPass("DisplayTransfer")
                    .read(hdr, rhi::ResourceState::ShaderRead)
                    .writeAttachment(target,
                        rhi::ResourceState::ColorAttachment,
                        rhi::LoadOp::Clear,
                        rhi::StoreOp::Store)
                    .executeRenderPass([&display, slot](render_graph::RenderPassContext& context) {
                        display.record(context.renderPass(), slot);
                    });
                graph.execute();
                if (!graph.submissionCompletion()
                    || !rendering.swapchain()
                        ->present(acquired, {graph.submissionCompletion()})
                        .success)
                    return fail("ARP-PBR-PRESENT");
                if (capturing && !capture.end())
                    return fail("ARP-PBR-CAPTURE-END");
                ++frame;
            }
            return 0;
        };
        int status;
        try {
            status = run();
        } catch (const std::exception& error) {
            status = fail("ARP-PBR-GRAPH", error.what());
        }
        rhi::semantics::ShutdownDrainRequest drain;
        drain.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        const auto drained = rendering.drainGpuForShutdown(drain);
        return drained.completed() ? status : fail("ARP-PBR-DRAIN", drained.diagnosticId.c_str());
    }
};
} // namespace project
