#include "core/memory/cpu_allocator.h"
#include "engine/distribution/package_manifest.h"

#include <cassert>
#include <string>

int main()
{
    using namespace arp::core;

    const auto manifest = buildDefaultPackageManifest();
    assert(manifest.name == std::pmr::string("AnimeRenderPipeline"));
    assert(!manifest.version.empty());
    assert(manifest.publicHeaders.size() >= 4);
    assert(containsPublicHeader(manifest, "rhi/gpu_device.h"));
    assert(containsPublicHeader(manifest, "renderer/render_graph/render_graph.h"));
    assert(!containsPublicHeader(manifest, "render_graph/render_graph.h"));
    assert(containsPublicHeader(manifest, "renderer/runtime_handles.h"));
    assert(containsPublicHeader(manifest, "scene/presentation/scene_resource_bindings.h"));
    // Consumers need both the owning renderer contract and the producer-side
    // adapters. Publishing only authoring handles hides the new public path.
    for (const auto* header : {"renderer/scene/render_scene.h",
             "renderer/scene/render_view.h",
             "renderer/scene/render_resource_registry.h",
             "renderer/pipeline/owned_render_payload.h",
             "renderer/sprites/sprite_scene_packet.h",
             "renderer/particles/particle_scene_draw_input.h",
             "renderer/ui/ui_render_scene.h",
             "renderer/world/render_world_object_id.h",
             "renderer/world/render_state.h",
             "renderer/world/render_exchange.h",
             "renderer/world/render_world.h",
             "renderer/world/proxy_render_runtime.h",
             "renderer/world/animation/animated_render_runtime.h",
             "scene/scene_render_publisher.h",
             "3d/animated_scene_render_publisher.h",
             "3d/surface_render_capture.h",
             "3d/light_render_capture.h",
             "3d/fog_render_capture.h",
             "3d/cloud_render_capture.h",
             "2d/sprite_render_publisher.h",
             "ui/draw_plan_lowerer.h"})
        assert(containsPublicHeader(manifest, header));
    assert(!containsPublicHeader(manifest, "renderer/runtime_scene.h"));
    assert(!containsPublicHeader(manifest, "renderer/terrain_runtime.h"));
    assert(!containsPublicHeader(manifest,
        "src/"
        "rhi/rhi.h"));
    assert(!containsPublicHeader(manifest, "rhi/backends/vulkan/vulkan_device.h"));
    assert(manifest.runtimeAssetDirectories.size() >= 1);
    assert(manifest.shaderPackage.includesReflection);
    assert(manifest.shaderPackage.includesPipelineCache);
    assert(manifest.backendNeutralPublicApi);

    const auto validation = validatePackageManifest(manifest);
    assert(validation.success);
    assert(validation.diagnostics.empty());

    auto invalid = manifest;
    invalid.publicHeaders.push_back("rhi/backends/vulkan/vulkan_device.h");
    const auto invalidResult = validatePackageManifest(invalid);
    assert(!invalidResult.success);
    assert(invalidResult.diagnostics.find("backend-native") != std::pmr::string::npos);

    return 0;
}
