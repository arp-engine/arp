#include "core/encoding/yaml_contract.h"
#include "core/io/file_io.h"
#include "renderer/gui/bitmap_text_resolver.h"

#include <cstdio>
#include <string_view>

namespace {
constexpr std::size_t kMaxMetadataBytes = 128u * 1024u;
constexpr std::size_t kMaxAtlasBytes = 16u * 1024u * 1024u;
constexpr std::uint32_t kMaxGlyphs = 95u;

class BitmapFontCheck final {
public:
    using Y = arp::core::YamlContract;

    int run(const std::filesystem::path& folder,
        std::wstring_view text,
        std::wstring_view profile = {}) const
    try {
        using namespace arp;
        resource::ResourceSourceSet snapshot;
        const auto acquire = [&](const char* name, std::size_t limit) {
            auto input = core::readBinaryFile(folder / name, limit);
            if (!input.success)
                return false;
            resource::ResourceSourceBuffer file;
            file.path = name;
            file.pathScope = core::io::FilePathScope::HostFilesystem;
            file.bytes = std::move(input.bytes);
            return snapshot.add(std::move(file));
        };
        if (!acquire("font.yaml", kMaxMetadataBytes)
            || !acquire("font.atlas.yaml", kMaxMetadataBytes)
            || !acquire("font.png", kMaxAtlasBytes))
            return fail("ARP-UI-FONT-PREVIEW-READ");
        const auto& meta = snapshot.find("font.yaml")->bytes;
        const auto font =
            Y::parseSingleDocument({reinterpret_cast<const char*>(meta.data()), meta.size()});
        const auto fontId = Y::text(font, "resourceId");
        const auto atlasId = Y::text(font, "atlasResourceId");
        if (!profile.empty()
            && (fontId != "5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee"
                || atlasId != "36236de0-5cd5-42b1-a6e1-9f25554dbcc5"))
            return fail("ARP-UI-FONT-PROJECT-ID");
        resource::ResourceManager resources;
        resource::ResourceLoadContext context;
        context.sources = &snapshot;
        context.requirePreloadedSources = true;
        context.maxDecodedBytes = kMaxAtlasBytes;
        const auto loadedAtlas = resources.load<scene2d::SpriteAtlasResource>(
            context, atlasId, "font.atlas.yaml", "font.png", kMaxAtlasBytes);
        if (!loadedAtlas.success)
            return fail(loadedAtlas.diagnostics.c_str());
        const auto loadedFont = resources.load<ui::UiBitmapFontResource>(
            context, fontId, "font.yaml", atlasId, kMaxMetadataBytes, kMaxGlyphs);
        if (!loadedFont.success)
            return fail(loadedFont.diagnostics.c_str());
        const auto bound = resources.find<ui::UiBitmapFontResource>(fontId);
        if (!bound.ready())
            return fail("ARP-UI-FONT-PREVIEW-NOT-READY");
        if (!profile.empty()) {
            if (!bound.get()->valid() || bound.get()->fontToken() != "ui.menu"
                || (profile == L"skyrelay" && bound.get()->sizePx() != 24))
                return fail("ARP-UI-FONT-PROJECT-BINDING");
            if (text.empty()) {
                std::puts("ARP-UI-FONT-PROJECT-READY");
                return 0;
            }
        }

        renderer::ui::UiDrawCommand command;
        command.kind = renderer::ui::UiDrawCommandKind::Text;
        command.fontToken = bound.get()->fontToken();
        const auto utf8 = std::filesystem::path(text).u8string();
        command.text.assign(utf8.begin(), utf8.end());
        command.rect = command.clipRect = {0, 0, 1024, 128};
        if (command.text.empty() || command.text.size() > 512u)
            return fail("ARP-UI-FONT-PREVIEW-TEXT");
        core::pmr::Vector<renderer::ui::UiDrawCommand> input;
        input.push_back(std::move(command));
        core::pmr::Vector<renderer::ui::UiDrawCommand> output;
        const auto resolved =
            renderer::BitmapTextResolver::resolve(input, *bound.get(), 512, output);
        if (!resolved.success)
            return fail(resolved.diagnostics.c_str());
        std::printf("ARP-UI-FONT-READY glyphs=%zu token=%s sizePx=%u\n",
            output.size(),
            bound.get()->fontToken().c_str(),
            bound.get()->sizePx());
        return 0;
    } catch (...) {
        return fail("ARP-UI-FONT-PREVIEW-SCHEMA");
    }

private:
    static int fail(const char* diagnostic)
    {
        std::fprintf(stderr, "%s\n", diagnostic);
        return 1;
    }
};
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if ((argc == 4 || argc == 5) && std::wstring_view(argv[1]) == L"--project") {
        const std::wstring_view profile = argv[2];
        if (profile != L"ui" && profile != L"sprite2d" && profile != L"mixed2d"
            && profile != L"skyrelay")
            return 2;
        return BitmapFontCheck{}.run(argv[3], argc == 5 ? argv[4] : L"", profile);
    }
    if (argc != 3) {
        std::fputs(
            "Usage: arp_bitmap_font_check <cooked-directory> <text> | --project <profile> <cooked-directory> [text]\n",
            stderr);
        return 2;
    }
    return BitmapFontCheck{}.run(argv[1], argv[2]);
}
