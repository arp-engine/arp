#include "core/io/filesystem_path.h"
#include "sprite_view.h"
#include "tile_room.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace {
using namespace arp;

int failure(const char* code, const char* details = "")
{
    std::fprintf(stderr, "%s %s\n", code, details);
    return 1;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    using namespace arp;
    const bool probe = argc == 5 && std::wstring_view(argv[1]) == L"--probe";
    const bool view = argc == 6 && std::wstring_view(argv[1]) == L"--view";
    const bool render = (argc == 2 || argc == 3) && std::wstring_view(argv[1]) == L"--render";
    const bool sample = argc == 4 && std::wstring_view(argv[1]) == L"--sample";
    const bool show = argc == 2 && std::wstring_view(argv[1]) == L"--show";
    const bool capture =
        (argc == 3 || argc == 4) && std::wstring_view(argv[1]) == L"--capture" && *argv[2];
    if (!probe && !view && !render && !show && !capture && !sample) {
        std::fputs(
            "ARP-TILE-ARGS expected --probe X Y RADIUS, --view X Y WIDTH HEIGHT, --sample SECONDS SPRITE_ID, --show, --render [SECONDS] or --capture PATH [SECONDS]\n",
            stderr);
        return 2;
    }
    const auto parse = [&](int i, auto& value) {
        const auto input = core::FilePath::utf8(argv[i]);
        const auto end = input.data() + input.size();
        const auto parsed = std::from_chars(input.data(), end, value);
        return parsed.ec == std::errc{} && parsed.ptr == end && std::isfinite(value);
    };
    float args[4]{};
    for (int i = 2; (probe || view) && i < argc; ++i) {
        if (!parse(i, args[i - 2])) {
            std::fputs("ARP-TILE-ARGS expected finite numbers\n", stderr);
            return 2;
        }
    }
    double seconds = 0;
    const bool timed = sample || (capture && argc == 4) || (render && argc == 3);
    if (timed && !parse(capture ? 3 : 2, seconds)) {
        std::fputs("ARP-TILE-ARGS expected finite seconds\n", stderr);
        return 2;
    }

    std::error_code error;
    const auto root =
        std::filesystem::canonical(std::filesystem::path(argv[0]).parent_path() / "assets", error);
    if (error) {
        std::fputs("ARP-ROOM-READ\n", stderr);
        return 1;
    }
    resource::ResourceManager resources;
    examples::TileRoom room;
    if (!room.load(root, resources, nullptr))
        return 1;
    if (timed && !room.runtime->extract(seconds))
        return failure(room.runtime->diagnostic());
    if (sample) {
        const auto id = core::FilePath::utf8(argv[3]);
        if (!resources.find<scene2d::SpriteResource>(id).ready())
            return failure("ARP-TILE-SPRITE-ID");
        const auto& items = room.runtime->items();
        const auto matches = std::count_if(items.begin(), items.end(), [&](const auto& item) {
            return item.sprite.id() == id;
        });
        std::printf("{\"instances\":%zu}\n", static_cast<std::size_t>(matches));
        return 0;
    }
    if (show || render || capture) {
        core::pmr::String path;
        if (capture)
            path = core::FilePath::utf8(std::filesystem::absolute(argv[2]));
        project::SpriteView screen{resources,
            resources.find<scene2d::SpriteAtlasResource>(room.atlas),
            room.runtime->items(),
            room.area,
            "TileMap",
            "ARP-TILE-"};
        core::SharedCallback<const char*(double)> sample;
        if (room.animated)
            sample = [&room](double seconds) -> const char* {
                return room.runtime->extract(seconds) ? nullptr : room.runtime->diagnostic();
            };
        const int status = screen.render(root.parent_path(), show, path, sample);
        if (!status && !show)
            std::printf("{\"frames\":3,\"cells\":%zu,\"draws\":%u,\"colliders\":%u}\n",
                room.runtime->items().size(),
                screen.draws,
                room.world->telemetry().colliders);
        return status;
    }
    if (view) {
        // Reconcile chunk bodies outside a physics step, then rebuild the CPU draw list.
        if (!room.runtime->updateResidency({args[0], args[1], args[2], args[3]})
            || !room.runtime->extract(0)) {
            std::fprintf(stderr, "%s\n", room.runtime->diagnostic());
            return 1;
        }
        std::printf("{\"chunks\":%zu,\"cells\":%zu,\"colliders\":%u}\n",
            room.runtime->residentCount(),
            room.runtime->items().size(),
            room.world->telemetry().colliders);
        return 0;
    }

    const core::Vec2 position{args[0], args[1]};
    physics2d::ShapeDesc circle;
    circle.radius = args[2];
    if (!room.contains(position, circle.radius)) {
        std::fputs("ARP-ROOM-PROBE-BOUNDS\n", stderr);
        return 1;
    }
    if (!room.world->overlap(circle, position, 0, {})) {
        std::fprintf(stderr, "%s\n", room.world->diagnostic());
        return 1;
    }
    std::printf("{\"hits\":%zu}\n", room.world->queryResults().size());
    return 0;
}
