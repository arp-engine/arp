#include "renderer/render_graph/render_graph.h"
#include "renderer/world/proxy_render_runtime.h"
#include "renderer/world/render_world.h"
#include "rhi/backends/null/null_backend.h"
#include "scene/scene_render_publisher.h"
#include "ui/draw_plan_lowerer.h"

#include <iostream>
#include <stdexcept>

namespace {
void check(bool value)
{
    if (!value)
        throw std::runtime_error("ARP-SDK-RUNTIME-CONTRACT");
}
} // namespace

int main()
try {
    using namespace arp;
    renderer::SceneRenderExchange exchange(4);
    {
        scene::Scene logic("SDK producer");
        auto& object = logic.createObject("published light");
        object.transform().setLocalTranslation({11, 22, 33});
        scene::SceneRenderPublisher publisher({7, 2, 4, 4}, exchange);
        scene::SceneRenderBinding binding;
        binding.object = object.id();
        binding.payload = renderer::LightProxy{};
        check(publisher.publishState(logic, {&binding, 1}, 1, .05));
    }
    renderer::ProxyRenderRuntime runtime({2, 4, 8});
    renderer::
        RenderWorld<renderer::RenderState, renderer::RenderEvents, renderer::ProxyRenderRuntime>
            world({7, 4, 4}, exchange, runtime);
    check(world.update(.01) == renderer::RenderWorldUpdateStatus::Committed);
    check(exchange.acknowledged() == 1);
    renderer::RenderView view;
    view.cull = false;
    renderer::RenderDrawPacket packet(2);
    for (int frame = 0; frame < 30; ++frame) {
        check(world.update(1. / 60) == renderer::RenderWorldUpdateStatus::NoNewState);
        check(runtime.renderScene().buildDrawPacket(view, packet)
            == renderer::RenderSceneStatus::Success);
        check(packet.proxies.size() == 1);
        const auto position = core::transformPoint(packet.proxies[0].properties.worldTransform, {});
        check(position.x == 11 && position.y == 22 && position.z == 33);
    }
    auto device = rhi::createNullDevice();
    check(device && device->backend() == rhi::Backend::Null);
    render_graph::FrameGraph graph(*device);
    graph.reset();
    ui::DrawPlanLowerer lowerer;
    ui::DrawPlan emptyPlan;
    check(!lowerer.lower(emptyPlan, rhi::Extent2D{320, 180}).ok());
    std::cout << "ARP installed SDK: source destroyed, reliable commit, 30 independent packets, "
                 "Null device, FrameGraph and UI lowering passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
