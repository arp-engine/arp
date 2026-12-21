#include "tile_room/tile_room.h"

#include <cstdio>

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) {
        std::fputs("Usage: arp_level_check <room-directory>\n", stderr);
        return 2;
    }
    std::error_code error;
    const auto root = std::filesystem::canonical(argv[1], error);
    if (error) {
        std::fputs("ARP-ROOM-READ\n", stderr);
        return 1;
    }
    arp::resource::ResourceManager resources;
    arp::examples::TileRoom room;
    if (!room.load(root, resources, nullptr))
        return 1;
    std::printf("{\"chunks\":%zu,\"cells\":%zu,\"colliders\":%u,\"probes\":%zu}\n",
        room.runtime->residentCount(),
        room.runtime->items().size(),
        room.world->telemetry().colliders,
        room.probeCount);
    return 0;
}
