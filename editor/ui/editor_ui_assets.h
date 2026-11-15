#pragma once

#include "editor/ui/editor_atlas_layout.h"
#include "renderer/ui/ui_atlas_runtime.h"
#include "rhi/frontend/memory/memory_upload_staging_budget.h"
#include "ui/ui_font.h"

#include <array>
#include <filesystem>
#include <optional>

namespace arp::editor {
class EditorShell;
struct EditorUiContent;

class EditorUiAssets final {
public:
    static constexpr std::uint32_t dynamicGlyphBudgetPerFrame = 512u;
    // One base-atlas-height request (8 MiB of aligned RGBA8 rows). The combined
    // base/glyph atlas records three requests through the same transfer pass.
    static constexpr std::uint32_t atlasUploadRowsPerRequest = editor_atlas::kBaseHeight;
    static constexpr std::uint32_t atlasUploadRequestCount =
        1u + (editor_atlas::kHeight - 1u) / atlasUploadRowsPerRequest;
    // Admit the startup atlas and up to four full dynamic batches per pool page;
    // actual completion, rather than a frame count, releases occupied entries.
    static constexpr rhi::semantics::UploadStagingMetadataBudget uploadStagingMetadata{
        atlasUploadRequestCount + 4u * dynamicGlyphBudgetPerFrame, 2u * 1024u * 1024u};

    static EditorUiAssets build(EditorShell& shell,
        const std::filesystem::path& root,
        const core::pmr::Vector<renderer::ui::UiDrawCommand>& commands);
    static EditorUiAssets buildPrepared(EditorShell&,
        const EditorUiContent&,
        const core::pmr::Vector<renderer::ui::UiDrawCommand>& commands);

    bool ok() const { return atlas_.has_value(); }

    const char* stage() const { return stage_; }

    const core::pmr::String& diagnostic() const { return diagnostic_; }

    renderer::ui::UnifiedUiAtlasRuntime& atlas() { return *atlas_; }

    void applyTextMetrics(EditorShell&) const;

private:
    static EditorUiAssets buildInputs(EditorShell&,
        renderer::GuiAtlasTextureDesc,
        std::array<ui::UiFontFaceDesc, 4>,
        const core::pmr::Vector<renderer::ui::UiDrawCommand>&);
    static EditorUiAssets failure(const char* stage, const core::pmr::String& diagnostic);
    std::optional<renderer::ui::UnifiedUiAtlasRuntime> atlas_;
    const char* stage_ = "ASSETS";
    core::pmr::String diagnostic_{&core::defaultCpuMemoryResource()};
    float codeAdvance_ = 0, cjkAdvance_ = 0;
};
} // namespace arp::editor
