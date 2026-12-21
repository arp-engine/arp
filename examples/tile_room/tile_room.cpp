#include "tile_room.h"

#include "core/hash/sha256.h"
#include "core/io/file_io.h"
#include "core/io/filesystem_path.h"

#include <cmath>
#include <cstdio>

namespace arp::examples {
using Y = core::YamlContract;

namespace {
constexpr std::size_t metadataBytes = 128u * 1024u;
constexpr std::size_t imageBytes = 16u * 1024u * 1024u;
constexpr std::uint32_t maxChunks = 16, maxCells = 256;
// Animated room v2: a 2 MiB map and two full 8x8 layers per resident chunk.
constexpr std::size_t animatedMapBytes = 2u * 1024u * 1024u;
constexpr std::uint32_t animatedCells = maxChunks * 8 * 8 * 2;

bool fail(const char* issue)
{
    std::fprintf(stderr, "%s\n", issue);
    return false;
}
} // namespace

bool TileRoom::contains(core::Vec2 point, float radius) const
{
    return std::isfinite(radius) && radius > 0 && point.x - radius >= area.x
        && point.x + radius <= area.x + area.width && point.y - radius >= area.y
        && point.y + radius <= area.y + area.height;
}

bool TileRoom::load(const std::filesystem::path& root,
    resource::ResourceManager& resources,
    const Y::Node* seal,
    const Y::Node* portal)
try {
    if (world)
        return fail("ARP-ROOM-ALREADY-LOADED");
    if (portal && !seal)
        return fail("ARP-ROOM-PORTAL-SEAL");
    if (portal)
        Y::onlyKeys(*seal,
            {"room.yaml", "atlas.yaml", "atlas.png", "tileset.yaml", "map.yaml", "next.yaml"});
    else if (seal)
        Y::onlyKeys(*seal, {"room.yaml", "atlas.yaml", "atlas.png", "tileset.yaml", "map.yaml"});
    resource::ResourceSourceSet sources;
    std::size_t mapBytes = metadataBytes;
    for (const auto* name :
        {"room.yaml", "atlas.yaml", "atlas.png", "tileset.yaml", "map.yaml", "next.yaml"}) {
        if (!portal && std::string_view(name) == "next.yaml")
            continue;
        std::error_code error;
        const auto filePath = std::filesystem::canonical(root / name, error);
        if (error || !core::FilePath::contains(root, filePath))
            return fail("ARP-ROOM-READ");
        const std::string_view key(name);
        auto data = core::readBinaryFile(filePath,
            key == "atlas.png"               ? imageBytes
                : key == "map.yaml" && !seal ? animatedMapBytes
                                             : metadataBytes);
        if (!data.success)
            return fail("ARP-ROOM-READ");
        if (seal) {
            const auto digest = Y::text(*seal, name);
            if (!core::Sha256::isHexDigest(digest)
                || !core::Sha256::matchesHexDigest(
                    {reinterpret_cast<const char*>(data.bytes.data()), data.bytes.size()}, digest))
                return fail("ARP-ROOM-FINGERPRINT");
        }
        resource::ResourceSourceBuffer file;
        file.path = name;
        file.pathScope = core::io::FilePathScope::HostFilesystem;
        file.bytes = std::move(data.bytes);
        if (!sources.add(std::move(file)))
            return fail("ARP-ROOM-SOURCE");
    }
    const auto& bytes = sources.find("room.yaml")->bytes;
    const auto room =
        Y::parseSingleDocument({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
    const auto version = Y::uint32(room, "contractVersion");
    if (version == 1) {
        Y::onlyKeys(room,
            {"type",
                "contractVersion",
                "atlasId",
                "sprites",
                "tileSetId",
                "mapId",
                "view",
                "probes"});
        if (sources.find("map.yaml")->bytes.size() > metadataBytes)
            return fail("ARP-ROOM-READ");
    } else if (version == 2 && !seal) {
        Y::onlyKeys(room,
            {"type",
                "contractVersion",
                "atlasId",
                "sprites",
                "animations",
                "tileSetId",
                "mapId",
                "view",
                "probes"});
        mapBytes = animatedMapBytes;
    } else {
        return fail("ARP-ROOM-CONTRACT");
    }
    animated = version == 2;
    atlas = Y::text(room, "atlasId");
    const auto set = Y::text(room, "tileSetId"), map = Y::text(room, "mapId");
    const auto& sprites = Y::sequence(room, "sprites");
    const auto& probes = Y::sequence(room, "probes");
    if (Y::text(room, "type") != "arp.skill.tile-room" || !resource::isResourceUuid(atlas)
        || !resource::isResourceUuid(set) || !resource::isResourceUuid(map) || sprites.empty()
        || sprites.size() > maxCells || probes.empty() || probes.size() > maxCells)
        return fail("ARP-ROOM-CONTRACT");
    resource::ResourceLoadContext context;
    context.sources = &sources;
    context.requirePreloadedSources = true;
    context.maxDecodedBytes = imageBytes;
    auto result = resources.load<scene2d::SpriteAtlasResource>(
        context, atlas, "atlas.yaml", "atlas.png", imageBytes);
    if (!result.success)
        return fail(result.diagnostics.c_str());
    for (const auto& sprite : sprites) {
        Y::onlyKeys(sprite, {"resourceId", "slice"});
        const auto id = Y::text(sprite, "resourceId");
        if (!resource::isResourceUuid(id) || resources.find<scene2d::SpriteResource>(id).ready())
            return fail("ARP-ROOM-SPRITE-ID");
        result =
            resources.load<scene2d::SpriteResource>(context, id, atlas, Y::text(sprite, "slice"));
        if (!result.success)
            return fail(result.diagnostics.c_str());
    }
    if (animated) {
        const auto& animations = Y::sequence(room, "animations");
        if (animations.empty() || animations.size() > maxCells)
            return fail("ARP-ROOM-ANIMATIONS");
        for (const auto& animation : animations) {
            Y::onlyKeys(animation, {"resourceId", "loop", "frames"});
            const auto id = Y::text(animation, "resourceId");
            if (!resource::isResourceUuid(id) || id == set || id == map || id == atlas
                || resources.find<scene2d::SpriteResource>(id).ready()
                || resources.find<scene2d::SpriteAnimationResource>(id).ready())
                return fail("ARP-ROOM-ANIMATION-ID");
            if (!Y::boolean(animation, "loop"))
                return fail("ARP-2D-TILEMAP-ANIMATION-CONTRACT");
            core::pmr::Vector<scene2d::SpriteAnimationFrame> frames;
            for (const auto& frame : Y::sequence(animation, "frames")) {
                Y::onlyKeys(frame, {"spriteId", "seconds", "eventId"});
                frames.push_back({Y::text(frame, "spriteId"),
                    Y::number(frame, "seconds"),
                    Y::uint32(frame, "eventId")});
            }
            result = resources.load<scene2d::SpriteAnimationResource>(
                context, id, std::move(frames), true);
            if (!result.success)
                return fail(result.diagnostics.c_str());
        }
    }
    result = resources.load<scene2d::TileSetResource>(context, set, "tileset.yaml", metadataBytes);
    if (!result.success)
        return fail(result.diagnostics.c_str());
    result = resources.load<scene2d::TileMapResource>(context, map, set, "map.yaml", mapBytes);
    if (!result.success)
        return fail(result.diagnostics.c_str());
    const auto& view = Y::required(room, "view");
    Y::onlyKeys(view, {"x", "y", "width", "height"});
    area = {float(Y::number(view, "x")),
        float(Y::number(view, "y")),
        float(Y::number(view, "width")),
        float(Y::number(view, "height"))};
    if (!prepareMap(resources, map))
        return false;
    if (portal) {
        Y::onlyKeys(*portal,
            {"destinationId", "sensorRadius", "wallMask", "Portal", "Arrival", "objective"});
        walls.mask = Y::uint64(Y::required(*portal, "wallMask"));
        if (!walls.mask || (walls.mask & physics2d::CollisionFilter{}.category))
            return fail("ARP-ROOM-WALL-MASK");
        const auto next = Y::text(*portal, "destinationId");
        const auto point = [&](const char* key) {
            const auto& marker = Y::required(*portal, key);
            Y::onlyKeys(marker, {"x", "y"});
            return core::Vec2{float(Y::number(marker, "x")), float(Y::number(marker, "y"))};
        };
        entry_ = point("Portal");
        arrival = point("Arrival");
        sensorRadius_ = float(Y::number(*portal, "sensorRadius"));
        if (!resource::isResourceUuid(next) || next == map || !contains(entry_, sensorRadius_))
            return fail("ARP-ROOM-PORTAL-CONTRACT");
        result = resources.load<scene2d::TileMapResource>(
            context, next, set, "next.yaml", metadataBytes);
        if (!result.success)
            return fail(result.diagnostics.c_str());
        destination = core::makeUnique<TileRoom>();
        destination->area = area;
        destination->atlas = atlas;
        destination->walls = walls;
        if (!destination->prepareMap(resources, next))
            return false;
        if (portal->contains("objective")) {
            const auto& objective = Y::required(*portal, "objective");
            Y::onlyKeys(objective, {"id", "spriteId", "sensorRadius"});
            destination->objectiveId = Y::text(objective, "id");
            destination->sensorRadius_ = float(Y::number(objective, "sensorRadius"));
            const auto marker = Y::text(objective, "spriteId");
            if (destination->objectiveId.empty() || !resource::isResourceUuid(marker))
                return fail("ARP-ROOM-OBJECTIVE-CONTRACT");
            // Bind to the unique loaded marker's authored pivot, never to a guessed grid coordinate.
            const scene2d::SpriteDrawItem* found = nullptr;
            for (const auto& item : destination->runtime->items()) {
                if (item.sprite.id() != marker)
                    continue;
                if (found)
                    return fail("ARP-ROOM-OBJECTIVE-AMBIGUOUS");
                found = &item;
            }
            if (!found)
                return fail("ARP-ROOM-OBJECTIVE-MISSING");
            destination->entry_ = {found->world.translation.x, found->world.translation.y};
            if (!destination->contains(destination->entry_, destination->sensorRadius_))
                return fail("ARP-ROOM-OBJECTIVE-BOUNDS");
        }
    }
    probeCount = 0;
    for (const auto& probe : probes) {
        Y::onlyKeys(probe, {"x", "y", "radius", "hits"});
        const core::Vec2 point{float(Y::number(probe, "x")), float(Y::number(probe, "y"))};
        physics2d::ShapeDesc circle;
        circle.radius = float(Y::number(probe, "radius"));
        if (!contains(point, circle.radius))
            return fail("ARP-ROOM-PROBE-BOUNDS");
        if (!world->overlap(circle, point, 0, {}))
            return fail(world->diagnostic());
        const auto count = world->queryResults().size();
        const auto expected = Y::uint32(probe, "hits");
        if (count != expected) {
            std::fprintf(stderr,
                "ARP-ROOM-HITS probe=%zu expected=%u actual=%zu\n",
                probeCount,
                expected,
                count);
            return false;
        }
        ++probeCount;
    }

    return true;
} catch (const core::YamlContractError& issue) {
    std::fprintf(stderr, "ARP-ROOM-CONTRACT %s\n", issue.diagnostic);
    return false;
} catch (const std::exception& issue) {
    std::fprintf(stderr, "ARP-ROOM-CONTRACT %s\n", issue.what());
    return false;
}

bool TileRoom::prepareMap(resource::ResourceManager& resources, const core::pmr::String& map)
{
    // Each world owns one player and at most one portal or objective sensor.
    const auto capacity = animated ? animatedCells : maxCells;
    physics2d::WorldConfig budget;
    budget.maxBodies = maxChunks + 2;
    budget.maxNativeShapes = budget.maxColliders = budget.maxQueryResults = capacity + 2;
    budget.maxEvents = capacity + 2;
    budget.maxJoints = 1;
    budget.maxChainPoints = 4;
    world = core::makeUnique<physics2d::PhysicsWorld2D>(budget);
    if (!world->valid())
        return fail("ARP-ROOM-WORLD");
    runtime = core::makeUnique<scene2d::TileMapRuntime>(resources,
        resources.find<scene2d::TileMapResource>(map),
        *world,
        scene2d::TileMapRuntimeDesc{maxChunks, capacity, 1});
    if (!runtime->updateResidency(area) || !runtime->extract(0))
        return fail(runtime->diagnostic());
    return runtime->residentCount() || fail("ARP-ROOM-NO-CHUNKS");
}

bool TileRoom::startPlayer(core::Vec2 start, const physics2d::ShapeDesc& shape, float step)
{
    if (step != physics2d::WorldConfig{}.fixedSeconds || !contains(start, shape.radius)
        || !world->overlap(shape, start, 0, {}) || !world->queryResults().empty())
        return fail("PLAYER-ROOM-SPAWN");
    if (destination && !destination->startPlayer(arrival, shape, step))
        return false;
    if (destination || !objectiveId.empty()) {
        if (!objectiveId.empty()
            && std::hypot(start.x - entry_.x, start.y - entry_.y) <= shape.radius + sensorRadius_)
            return fail("PLAYER-ROOM-OBJECTIVE-AT-SPAWN");
        physics2d::ShapeDesc trigger;
        trigger.radius = sensorRadius_;
        trigger.sensor = true;
        if (!world->overlap(trigger, entry_, 0, {}) || !world->queryResults().empty())
            return fail(
                destination ? "PLAYER-ROOM-PORTAL-BLOCKED" : "PLAYER-ROOM-OBJECTIVE-BLOCKED");
        physics2d::BodyDesc door;
        door.position = entry_;
        const auto handle = world->createBody(door);
        if (!handle || !(sensor_ = world->createCollider(handle, trigger)))
            return fail("PLAYER-ROOM-SENSOR");
    }
    physics2d::BodyDesc actor;
    actor.type = physics2d::BodyType::Dynamic;
    actor.fixedRotation = true;
    actor.gravityScale = 0;
    actor.position = start;
    body_ = world->createBody(actor);
    if (!body_ || !(player_ = world->createCollider(body_, shape)))
        return fail("PLAYER-ROOM-BODY");
    return true;
}

bool TileRoom::advancePlayer(core::Vec2 displacement, core::Vec2& position, bool& entered)
{
    const float seconds = physics2d::WorldConfig{}.fixedSeconds;
    physics2d::BodyState state;
    if (!world->setVelocity(body_, {displacement.x / seconds, displacement.y / seconds})
        || !world->step() || !world->state(body_, state))
        return false;
    position = state.position;
    entered = false;
    for (const auto& event : world->events()) {
        if (sensor_ && event.type == physics2d::EventType::SensorBegin
            && ((event.a == sensor_ && event.b == player_)
                || (event.a == player_ && event.b == sensor_)))
            entered = true;
    }
    return true;
}
} // namespace arp::examples
