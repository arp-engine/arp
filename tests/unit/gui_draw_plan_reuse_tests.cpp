#include "renderer/gui/gui_draw_plan.h"

#include <cassert>

int main()
{
    // A reused plan owns its resource text and records each backend's current
    // coordinates. Stable-sized frames must reuse both vector and string storage.
    {
        using namespace arp;
        core::pmr::Vector<renderer::ui::UiDrawCommand> input(2u);
        auto& image = input[0];
        image.kind = renderer::ui::UiDrawCommandKind::Image;
        image.rect = {10, 20, 30, 40};
        image.textureResourceId = "ui/atlas/reusable-resource-identity-beyond-inline-storage";
        image.hasTextureSourceRect = true;
        image.textureSourceRect = {0, 0, 1, 1};
        renderer::GuiDrawPlan reused;
        for (const auto backend :
            {rhi::Backend::Null, rhi::Backend::Vulkan, rhi::Backend::Metal, rhi::Backend::WebGPU}) {
            renderer::updateGuiDrawPlan(input, {640, 360}, backend, reused);
            assert(reused.success && reused.commands.size() == 2u);
            const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
            for (unsigned frame = 0; frame < 16u; ++frame)
                renderer::updateGuiDrawPlan(input, {640, 360}, backend, reused);
            assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
            const auto first = reused.commands[0].textureResourceId.front();
            image.textureResourceId.front() = 'X';
            assert(reused.commands[0].textureResourceId.front() == first);
            image.textureResourceId.front() = first;
            image.kind = renderer::ui::UiDrawCommandKind::Text;
            image.hasTextureSourceRect = false;
            renderer::updateGuiDrawPlan(input, {640, 360}, backend, reused);
            assert(!reused.success && reused.commands.empty());
            image.hasTextureSourceRect = true;
            renderer::updateGuiDrawPlan(input, {640, 360}, backend, reused);
            assert(reused.success && reused.commands[0].text);
            image.kind = renderer::ui::UiDrawCommandKind::Image;
        }
    }
    {
        using namespace arp;
        gui::DebugDrawData input;
        gui::DebugDrawQuad image;
        image.rect = {10, 20, 30, 40};
        image.textured = true;
        image.textureResourceId = "gui/debug/reusable-resource-identity-beyond-inline-storage";
        input.quads.push_back(image);
        gui::DebugDrawTextQuad text;
        text.rect = {50, 60, 70, 80};
        input.textQuads.push_back(text);
        renderer::GuiDrawPlan reused;
        for (const auto backend :
            {rhi::Backend::Null, rhi::Backend::Vulkan, rhi::Backend::Metal, rhi::Backend::WebGPU}) {
            const auto expected = renderer::buildGuiDrawPlan(input, {640, 360}, backend);
            renderer::updateGuiDrawPlan(input, {640, 360}, backend, reused);
            assert(expected.success && reused.success && reused.commands.size() == 2u);
            const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
            for (unsigned frame = 0; frame < 16u; ++frame) {
                reused.commands[0].instanceCount = 3u;
                reused.commands[0].firstInstance = 5u;
                reused.commands[0].externalTexture = true;
                renderer::updateGuiDrawPlan(input, {640, 360}, backend, reused);
            }
            assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
            for (std::size_t i = 0u; i < reused.commands.size(); ++i) {
                const auto& actual = reused.commands[i];
                assert(actual.instanceCount == 1u && actual.firstInstance == 0u
                    && !actual.externalTexture && actual.text == (i == 1u));
                assert(actual.pushConstants.rectOrigin[1]
                    == expected.commands[i].pushConstants.rectOrigin[1]);
                assert(actual.pushConstants.uvOrigin[1]
                    == expected.commands[i].pushConstants.uvOrigin[1]);
                assert(
                    actual.pushConstants.uvSize[1] == expected.commands[i].pushConstants.uvSize[1]);
            }
            assert(reused.commands[0].textured && !reused.commands[1].textured
                && reused.commands[1].textureResourceId.empty());
            input.quads[0].textureResourceId.front() = 'X';
            assert(reused.commands[0].textureResourceId.front() == 'g');
            input.quads[0].textureResourceId.front() = 'g';
        }
        renderer::updateGuiDrawPlan(gui::DebugDrawData{}, {640, 360}, rhi::Backend::Null, reused);
        assert(!reused.success && reused.commands.empty()
            && reused.diagnostics == "GUI draw data is empty");
        renderer::updateGuiDrawPlan(input, {640, 360}, rhi::Backend::Null, reused);
        assert(reused.success && reused.diagnostics.empty() && reused.commands.size() == 2u);
    }
    return 0;
}
