#include "renderer/ui/ui_text_layout.h"
#include "tests/fixtures/ui_prepared_fonts.h"

#include <cassert>

namespace {

arp::core::pmr::String text(const char* value)
{
    return arp::core::pmr::String(value, &arp::core::defaultCpuMemoryResource());
}

arp::renderer::ui::TextLayoutKey layoutKey(const char* value)
{
    arp::renderer::ui::TextLayoutKey key;
    key.text = text(value);
    key.styleId = text("text.hud");
    key.fontToken = text("font.ui.body");
    key.locale = text("en-US");
    key.sizePx = 16u;
    key.maxWidthPx = 256u;
    key.scaleBucket = 1u;
    key.direction = arp::renderer::ui::TextDirection::LeftToRight;
    key.script = arp::renderer::ui::TextScript::Latin;
    return key;
}

void repeated_layout_requests_hit_cache()
{
    arp::renderer::ui::TextLayoutCache cache(arp::tests::preparedUiFontFaces("font.ui.body"));

    auto first = cache.resolve(layoutKey("Score"));
    auto second = cache.resolve(layoutKey("Score"));

    assert(first.ok());
    assert(second.ok());
    assert(first.run().runId == second.run().runId);
    assert(first.run().glyphQuads.size() == 5u);
    assert(cache.cacheHitCount() == 1u);
    assert(cache.cacheMissCount() == 1u);
    assert(!first.exposesNativeBackendHandles());
}

void borrowed_runs_avoid_owned_copies_and_keep_snapshot_semantics()
{
    arp::renderer::ui::TextLayoutCache cache(arp::tests::preparedUiFontFaces("font.ui.body"));
    const auto key = layoutKey("A repeated long label with many visible glyphs");
    const auto first = cache.resolveBorrowed(key);
    assert(first.ok() && !first.cacheHit());
    const auto* glyphs = first.run().glyphQuads.data();
    const auto id = first.run().runId;
    const auto start = arp::core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0; i < 100u; ++i) {
        const auto hit = cache.resolveBorrowed(key);
        assert(hit.ok() && hit.cacheHit() && hit.run().runId == id);
        assert(hit.run().glyphQuads.data() == glyphs);
    }
    assert(arp::core::defaultCpuAllocator().stats().allocationCount == start);
    const auto owned = cache.resolve(key);
    assert(owned.ok() && owned.run().glyphQuads.data() != glyphs);
    cache.setShapingCapability(arp::renderer::ui::TextShapingCapability::BasicLatinUtf8);
    assert(cache.runCount() == 0u);
    assert(owned.run().runId == id && !owned.run().glyphQuads.empty());
    auto invalid = key;
    invalid.locale.clear();
    const auto failure = cache.resolveBorrowed(invalid);
    assert(!failure.ok()
        && failure.diagnostics() == text("UI text layout requires an explicit locale."));
    assert(cache.resolveBorrowed(key).ok());
}

void style_width_and_text_changes_produce_distinct_runs()
{
    arp::renderer::ui::TextLayoutCache cache(arp::tests::preparedUiFontFaces("font.ui.body"));

    auto base = cache.resolve(layoutKey("Score"));
    auto styleKey = layoutKey("Score");
    styleKey.styleId = text("text.menu");
    auto style = cache.resolve(styleKey);
    auto widthKey = layoutKey("Score");
    widthKey.maxWidthPx = 128u;
    auto width = cache.resolve(widthKey);
    auto textChanged = cache.resolve(layoutKey("HP"));

    assert(base.ok() && style.ok() && width.ok() && textChanged.ok());
    assert(cache.runCount() == 4u);
    assert(base.run().runId != style.run().runId);
    assert(base.run().runId != width.run().runId);
    assert(base.run().runId != textChanged.run().runId);
}

void font_metrics_drive_advance_without_clipping_cell_width()
{
    arp::renderer::ui::TextLayoutCache cache(arp::tests::preparedUiFontFaces("font.ui.body"));

    auto result = cache.resolve(layoutKey("PIKA"));

    assert(result.ok());
    assert(result.run().glyphQuads.size() == 4u);
    assert(
        result.run().glyphQuads[0].localRect.width < static_cast<float>(result.run().key.sizePx));
    assert(result.run().glyphQuads[1].localRect.x < static_cast<float>(result.run().key.sizePx));
    assert(result.run().widthPx < static_cast<float>(result.run().key.sizePx) * 4.0f);
}

void unsupported_text_layout_semantics_fail_deterministically()
{
    arp::renderer::ui::TextLayoutCache cache(arp::tests::preparedUiFontFaces("font.ui.body"));

    auto missingFont = layoutKey("Score");
    missingFont.fontToken.clear();
    auto missing = cache.resolve(missingFont);
    assert(!missing.ok());
    assert(missing.diagnostics() == text("UI text layout requires an explicit font token."));

    auto newline = layoutKey("Score\nNext");
    auto unsupportedNewline = cache.resolve(newline);
    assert(!unsupportedNewline.ok());
    assert(unsupportedNewline.diagnostics()
        == text("UI text layout cache supports single-line text only."));

    auto missingLocale = layoutKey("Score");
    missingLocale.locale.clear();
    auto localeFailure = cache.resolve(missingLocale);
    assert(!localeFailure.ok());
    assert(localeFailure.diagnostics() == text("UI text layout requires an explicit locale."));

    auto nonAscii = layoutKey(u8"Caf\xC3\xA9");
    auto unsupportedScript = cache.resolve(nonAscii);
    assert(!unsupportedScript.ok());
    assert(unsupportedScript.diagnostics()
        == text("UI text layout requires explicit UTF-8 shaping capability for non-ASCII text."));

    auto rtl = layoutKey("abc");
    rtl.direction = arp::renderer::ui::TextDirection::RightToLeft;
    rtl.script = arp::renderer::ui::TextScript::Arabic;
    auto rtlFailure = cache.resolve(rtl);
    assert(!rtlFailure.ok());
    assert(rtlFailure.diagnostics()
        == text(
            "UI text layout shaping supports only declared Latin and Han scripts at this stage."));

    auto clippedSingleLine = layoutKey("This text is too wide");
    clippedSingleLine.maxWidthPx = 12u;
    auto clipped = cache.resolve(clippedSingleLine);
    assert(clipped.ok());
    assert(clipped.run().widthPx > static_cast<float>(clippedSingleLine.maxWidthPx));
}

void utf8_latin_requires_explicit_capability_and_decodes_to_codepoints()
{
    arp::renderer::ui::TextLayoutCache cache(arp::tests::preparedUiFontFaces("font.ui.body"));

    auto cafe = layoutKey(u8"Caf\xC3\xA9");
    auto unsupported = cache.resolve(cafe);
    assert(!unsupported.ok());
    assert(unsupported.diagnostics()
        == text("UI text layout requires explicit UTF-8 shaping capability for non-ASCII text."));

    cache.setShapingCapability(arp::renderer::ui::TextShapingCapability::BasicLatinUtf8);
    auto supported = cache.resolve(cafe);
    assert(supported.ok());
    assert(supported.run().glyphQuads.size() == 4u);
    assert(supported.run().glyphQuads[3].glyph.glyphId == 0x00E9u);
}

void combining_marks_and_complex_scripts_fail_deterministically()
{
    arp::renderer::ui::TextLayoutCache cache(arp::tests::preparedUiFontFaces("font.ui.body"));
    cache.setShapingCapability(arp::renderer::ui::TextShapingCapability::BasicLatinUtf8);

    auto combining = layoutKey(u8"e\xCC\x81");
    auto combiningFailure = cache.resolve(combining);
    assert(!combiningFailure.ok());
    assert(combiningFailure.diagnostics()
        == text("UI text layout requires complex shaping support for combining marks."));

    auto han = layoutKey(u8"\xE4\xBD\xA0\xE5\xA5\xBD");
    han.script = arp::renderer::ui::TextScript::Han;
    auto hanFailure = cache.resolve(han);
    assert(!hanFailure.ok());
    assert(hanFailure.diagnostics()
        == text(
            "UI text layout fallback chain exhausted for font token: font.ui.body; last diagnostic: UI font does not contain the requested glyph"));
}

void changing_counters_reuse_metrics_without_changing_layout()
{
    namespace ui = arp::renderer::ui;
    auto faces = arp::tests::preparedUiFontFaces("font.ui.body");
    arp::ui::UiFontFaceCache faceCache;
    ui::TextLayoutCache cached(faces), reference(faces, {0});
    cached.setFontFaceCache(&faceCache);
    reference.setFontFaceCache(&faceCache);
    for (auto value : {"10", "01", "11", "100"}) {
        const auto key = layoutKey(value);
        const auto a = cached.resolve(key), b = reference.resolve(key);
        assert(a.ok() && b.ok());
        assert(a.run().widthPx == b.run().widthPx && a.run().heightPx == b.run().heightPx);
        assert(a.run().glyphQuads.size() == b.run().glyphQuads.size());
        for (std::size_t i = 0; i < a.run().glyphQuads.size(); ++i) {
            const auto& x = a.run().glyphQuads[i];
            const auto& y = b.run().glyphQuads[i];
            assert(x.glyph == y.glyph && x.advanceX == y.advanceX);
            assert(x.localRect.x == y.localRect.x && x.localRect.y == y.localRect.y
                && x.localRect.width == y.localRect.width
                && x.localRect.height == y.localRect.height);
        }
    }
    assert(cached.glyphMetricCount() == 2 && cached.glyphMetricMissCount() == 2
        && cached.glyphMetricHitCount() == 7 && reference.glyphMetricCount() == 0);
    auto key = layoutKey("10");
    key.sizePx *= 2;
    assert(cached.resolve(key).ok() && cached.glyphMetricCount() == 4);
    key.renderMode = ui::GlyphRenderMode::Sdf;
    assert(cached.resolve(key).ok() && cached.glyphMetricCount() == 6);

    // Rebinding the face/cache must reject stale metrics, including a source
    // reloaded under the same font token. Failures are not memoized.
    cached.setFontFaceCache(&faceCache);
    assert(cached.glyphMetricCount() == 0 && cached.glyphMetricHitCount() == 0);
    assert(cached.resolve(key).ok());
    arp::tests::setCorruptUiFontSource(faces[0]);
    cached.setFontFaces(faces);
    assert(cached.glyphMetricCount() == 0 && !cached.resolve(key).ok());
    assert(cached.glyphMetricCount() == 0 && !cached.resolve(key).ok());

    ui::TextLayoutCache bounded(arp::tests::preparedUiFontFaces("font.ui.body"), {2});
    for (auto value : {"01", "23", "45", "67", "89", "01"}) {
        assert(bounded.resolve(layoutKey(value)).ok());
        assert(bounded.glyphMetricCount() <= 2);
    }
}

} // namespace

int main()
{
    repeated_layout_requests_hit_cache();
    borrowed_runs_avoid_owned_copies_and_keep_snapshot_semantics();
    style_width_and_text_changes_produce_distinct_runs();
    font_metrics_drive_advance_without_clipping_cell_width();
    unsupported_text_layout_semantics_fail_deterministically();
    utf8_latin_requires_explicit_capability_and_decodes_to_codepoints();
    combining_marks_and_complex_scripts_fail_deterministically();
    changing_counters_reuse_metrics_without_changing_layout();
    return 0;
}
