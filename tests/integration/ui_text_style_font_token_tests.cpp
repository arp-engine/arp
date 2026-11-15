#include "../fixtures/ui_document_fixture.h"
#include "renderer/ui/ui_draw_plan.h"
#include "ui/draw_plan_lowerer.h"
#include "ui/ui_document.h"

#include <cassert>

namespace {

arp::core::pmr::String text(const char* value)
{
    return arp::core::pmr::String(value, &arp::core::defaultCpuMemoryResource());
}

arp::ui::DrawRecord textRecord(const char* styleId)
{
    arp::ui::DrawRecord record;
    record.kind = arp::ui::DrawRecordKind::Text;
    record.widgetId = arp::ui::WidgetId::fromValue(42);
    record.rect = arp::ui::LayoutRect::fromOriginSize(0.0f, 0.0f, 96.0f, 20.0f);
    record.clipRect = record.rect;
    record.text = text("Score");
    record.styleId = text(styleId);
    return record;
}

arp::renderer::ui::UiDrawPlanLoweringDesc loweringDesc()
{
    arp::renderer::ui::UiDrawPlanLoweringDesc desc;
    desc.extent = {320u, 180u};

    arp::renderer::ui::UiDrawStyleFont font;
    font.styleId = text("text.hud");
    font.fontToken = text("font.ui.body");
    desc.styleFonts.push_back(std::move(font));
    return desc;
}

void text_draw_record_carries_resolved_font_token_to_renderer_command()
{
    arp::ui::DrawPlan plan;
    auto record = textRecord("text.hud");
    record.fontToken = text("font.ui.body");
    plan.addRecord(std::move(record));

    const auto lowered = arp::ui::DrawPlanLowerer().lower(plan, loweringDesc());
    assert(lowered.ok());
    assert(lowered.commands().size() == 1u);
    assert(lowered.commands()[0].kind == arp::renderer::ui::UiDrawCommandKind::Text);
    assert(lowered.commands()[0].styleId == text("text.hud"));
    assert(lowered.commands()[0].fontToken == text("font.ui.body"));
}

void text_draw_lowering_resolves_font_token_from_style_binding()
{
    arp::ui::DrawPlan plan;
    plan.addRecord(textRecord("text.hud"));

    const auto lowered = arp::ui::DrawPlanLowerer().lower(plan, loweringDesc());
    assert(lowered.ok());
    assert(lowered.commands()[0].fontToken == text("font.ui.body"));
}

void text_draw_lowering_fails_without_font_token()
{
    arp::ui::DrawPlan plan;
    plan.addRecord(textRecord("text.missing"));

    auto desc = loweringDesc();
    const auto lowered = arp::ui::DrawPlanLowerer().lower(plan, desc);
    assert(!lowered.ok());
    assert(lowered.diagnostics()
        == text("UI text draw lowering requires an explicit font token binding."));
}

void text_draw_lowering_fails_for_missing_style_token()
{
    arp::ui::DrawPlan plan;
    auto record = textRecord("");
    plan.addRecord(std::move(record));

    const auto lowered = arp::ui::DrawPlanLowerer().lower(plan, loweringDesc());
    assert(!lowered.ok());
    assert(lowered.diagnostics()
        == text("UI text draw record requires style id before font token resolution."));
}

void renderer_commands_survive_ui_source_destruction()
{
    const auto lowered = [] {
        arp::ui::DrawPlan plan;
        plan.addRecord(textRecord("text.hud"));
        auto desc = loweringDesc();
        auto output = arp::ui::DrawPlanLowerer().lower(plan, desc);
        assert(output.ok());
        plan.mutableRecords()[0].text = text("Changed after lowering");
        plan.mutableRecords()[0].rect.x = 200;
        desc.styleFonts[0].fontToken = text("font.changed");
        return output;
    }();
    assert(lowered.commands().size() == 1);
    const auto& command = lowered.commands()[0];
    assert(command.text == text("Score"));
    assert(command.fontToken == text("font.ui.body"));
    assert(command.rect.x == 0 && command.widgetId == arp::ui::WidgetId::fromValue(42));
    // Retaining a packet for further displays needs no Canvas or DrawPlan.
    for (unsigned display = 0; display != 30; ++display) {
        const auto retained = lowered;
        assert(retained.commands()[0].text == text("Score"));
    }
}

void ui_runtime_builds_owned_draws_without_a_scene()
{
    const auto lowered = [] {
        arp::ui::UiArpuiRuntimeLoadDesc desc;
        desc.sourceYamlProvided = true;
        desc.sourceYaml = arp::tests::uiDocumentFixture();
        auto loaded = arp::ui::UiArpuiRuntimeLoader().load(desc);
        assert(loaded.ok());
        auto plan = arp::ui::buildUiDrawPlan(loaded);
        assert(plan.ok() && plan.plan().recordCount() == 3);
        const auto& image = plan.plan().records().back();
        assert(image.hasTextureSourceRect);
        assert(image.textureSourceRect == arp::ui::LayoutRect::fromOriginSize(8, 16, 64, 24));
        auto lowering = loweringDesc();
        lowering.styleFonts[0].styleId = text("body");
        return arp::ui::DrawPlanLowerer().lower(plan.plan(), lowering);
    }();
    assert(lowered.ok() && !lowered.commands().empty());
    bool foundText = false, foundImage = false;
    for (const auto& command : lowered.commands()) {
        foundText |= command.text == text("Score") && command.fontToken == text("font.ui.body");
        foundImage |= command.kind == arp::renderer::ui::UiDrawCommandKind::Image
            && command.textureResourceId == text("22222222-2222-4222-8222-222222222222");
    }
    assert(foundText && foundImage);
    const auto missingRuntime = arp::ui::buildUiDrawPlan(arp::ui::UiArpuiRuntimeLoadResult{});
    assert(!missingRuntime.ok());
    assert(missingRuntime.diagnostic().message == text("UI-DOCUMENT-RUNTIME-REQUIRED"));
}

} // namespace

int main()
{
    text_draw_record_carries_resolved_font_token_to_renderer_command();
    text_draw_lowering_resolves_font_token_from_style_binding();
    text_draw_lowering_fails_without_font_token();
    text_draw_lowering_fails_for_missing_style_token();
    renderer_commands_survive_ui_source_destruction();
    ui_runtime_builds_owned_draws_without_a_scene();
    return 0;
}
