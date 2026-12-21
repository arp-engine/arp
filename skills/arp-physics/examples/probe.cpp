#include "2d/physics_components.h"
#include "physics/2d/physics_world_2d.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <new>
#include <stdexcept>
#include <string_view>

int main(int argc, char** argv)
{
    using namespace arp::physics2d;
    WorldConfig config{{0, 0}, 32, 32, 8, 32, 64, 32, 16, 4, 1.f / 60};
    if (argc == 3 && std::string_view(argv[1]) == "--position") {
        const std::string_view mode = argv[2];
        if (mode != "live" && mode != "stale")
            return 2;
        auto world = arp::core::makeShared<PhysicsWorld2D>(config);
        BodyDesc desc;
        desc.type = BodyType::Dynamic;
        RigidBody2DComponent body(world, desc);
        arp::core::Vec2 output{12, 34};
        try {
            if (mode == "live") {
                if (!body.initializeForOwner({}, arp::scene::GameObjectId::fromValue(1)))
                    throw std::runtime_error("ARP-PROBE-BODY");
                body.position_into(output);
                if (output.x != 0 || output.y != 0 || !body.set_pose({3, -2}, 0))
                    throw std::runtime_error("ARP-PROBE-POSE");
            }
            const auto before = arp::core::defaultCpuAllocator().stats().allocationCount;
            body.position_into(output);
            const auto allocations =
                arp::core::defaultCpuAllocator().stats().allocationCount - before;
            if (mode != "live" || output.x != 3 || output.y != -2 || allocations != 0)
                throw std::runtime_error("ARP-PROBE-POSITION-READ");
            std::printf("{\"x\":%g,\"y\":%g,\"readAllocations\":0}\n", output.x, output.y);
            return 0;
        } catch (const std::runtime_error& error) {
            const bool changed = mode == "stale" && (output.x != 12 || output.y != 34);
            std::fprintf(stderr, "%s\n", changed ? "ARP-PROBE-OUTPUT-CHANGED" : error.what());
            return 1;
        }
    }
    const bool buffered = argc == 3 && std::string_view(argv[1]) == "--buffer";
    const bool snapshot = buffered || (argc == 3 && std::string_view(argv[1]) == "--snapshot");
    if (!snapshot && argc != 2)
        return 2;
    const std::string_view token(argv[argc - 1]);
    const auto* end = token.data() + token.size();
    std::uint64_t bytes = 0;
    float x = 0;
    const auto parsed = snapshot ? std::from_chars(token.data(), end, bytes)
                                 : std::from_chars(token.data(), end, x);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(x) || std::abs(x) > 10) {
        std::fputs(snapshot ? "ARP-PROBE-BYTES\n" : "ARP-PROBE-POSITION\n", stderr);
        return 1;
    }
    PhysicsWorld2D world(config);
    BodyDesc fixed;
    fixed.objectId = 1;
    const auto body = world.createBody(fixed);
    ShapeDesc obstacle;
    obstacle.radius = 0.5f;
    ShapeDesc probe;
    probe.radius = 0.25f;
    if (!body || !world.createCollider(body, obstacle) || !world.overlap(probe, {x, 0}, 0, {})) {
        std::fprintf(stderr, "ARP-PROBE-WORLD %s\n", world.diagnostic());
        return 1;
    }
    const auto overlaps = world.queryResults().size();
    if (!world.shapeCast(probe, {-2, 0}, 0, {4, 0}, {}))
        return 1;
    if (!snapshot) {
        std::printf(
            "{\"overlaps\":%zu,\"sweepHits\":%zu}\n", overlaps, world.queryResults().size());
        return 0;
    }
    if (world.queryResults().size() != 1)
        return 1;
    const auto expected = world.queryResults().front();
    auto quota = arp::core::makeShared<arp::core::CpuMemoryQuota>(bytes);
    try {
        PhysicsQueryHit hit;
        if (buffered) {
            PhysicsQueryBuffer buffer;
            arp::core::CpuMemoryQuotaScope scope(quota);
            const auto completed = world.telemetry().completedShapeCasts;
            const auto sweep = [&] {
                world.shape_cast_into(probe, {-2, 0}, 0, {4, 0}, {}, buffer);
                if (buffer.count() != 1)
                    throw std::runtime_error("ARP-PROBE-SNAPSHOT");
            };
            sweep();
            const auto before = arp::core::defaultCpuAllocator().stats().allocationCount;
            for (int i = 0; i < 100; ++i) {
                sweep();
                hit = buffer.hit(0);
                world.overlap_into(probe, {2, 0}, 0, {}, buffer);
                if (buffer.count() || !quota->liveBytes())
                    throw std::runtime_error("ARP-PROBE-SNAPSHOT");
            }
            // One warm-up followed by 100 measured sweeps. Overlaps are independent.
            if (world.telemetry().completedShapeCasts - completed != 101) {
                std::fputs("ARP-PROBE-SHAPE-CAST-COUNT\n", stderr);
                return 1;
            }
            if (arp::core::defaultCpuAllocator().stats().allocationCount != before) {
                std::fputs("ARP-PROBE-REALLOCATION\n", stderr);
                return 1;
            }
        } else {
            const auto hits = [&] {
                arp::core::CpuMemoryQuotaScope scope(quota);
                return world.shape_cast_hits(probe, {-2, 0}, 0, {4, 0}, {});
            }();
            if (!world.overlap(probe, {2, 0}, 0, {}) || !world.queryResults().empty()
                || hits.size() != 1 || !hits.front().is<PhysicsQueryHit>() || !quota->liveBytes()) {
                std::fputs("ARP-PROBE-SNAPSHOT\n", stderr);
                return 1;
            }
            hit = hits.front().cast<const PhysicsQueryHit&>();
        }
        if (hit.objectId != fixed.objectId || hit.fraction != expected.fraction
            || hit.point.x != expected.point.x || hit.point.y != expected.point.y
            || hit.normal.x != expected.normal.x || hit.normal.y != expected.normal.y) {
            std::fputs("ARP-PROBE-HIT\n", stderr);
            return 1;
        }
    } catch (const std::bad_alloc&) {
        std::fputs(quota->liveBytes() ? "ARP-PROBE-LEAK\n" : "ARP-PROBE-QUOTA\n", stderr);
        return 1;
    } catch (const std::runtime_error& error) {
        std::fprintf(stderr, "ARP-PROBE-WORLD %s\n", error.what());
        return 1;
    }
    if (quota->liveBytes()) {
        std::fputs("ARP-PROBE-LEAK\n", stderr);
        return 1;
    }
    std::printf("{\"snapshotHits\":1,\"nextHits\":0,%s\"peakBytes\":%llu,\"released\":true}\n",
        buffered ? "\"warmedAllocations\":0," : "",
        static_cast<unsigned long long>(quota->peakBytes()));
}
