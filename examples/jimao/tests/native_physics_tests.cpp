#include "reference/source_physics.h"

#include <cassert>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

using namespace arp;
using namespace arp::jimao::native;
using namespace arp::jimao::test_reference;

namespace {
Point point(std::istream& input)
{
    Point result;
    input >> result.x >> result.y >> result.z;
    return result;
}

void print(Point p)
{
    std::cout << p.x << ' ' << p.y << ' ' << p.z << ' ';
}

void oracle()
{
    auto world = core::makeUnique<CollisionWorld>(512);
    core::pmr::Vector<Point> path{&core::defaultCpuMemoryResource()};
    path.reserve(PhysicsContract::navigationCells);
    std::cout << std::setprecision(17);
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream input(line);
        std::string operation;
        input >> operation;
        if (operation == "box") {
            BoxDefinition box;
            box.minimum = point(input);
            box.maximum = point(input);
            std::string surface;
            input >> surface >> box.noNavigation >> box.bulletOnly >> box.playerOnly;
            box.surface = surface;
            std::cout << world->addBox(box);
        } else if (operation == "remove") {
            std::uint32_t id;
            input >> id;
            world->removeBox(id);
            std::cout << "removed";
        } else if (operation == "ray") {
            const auto origin = point(input), direction = point(input);
            double distance;
            input >> distance;
            const auto hit = world->raycast(origin, direction, distance);
            if (hit) {
                std::cout << "hit " << hit->distance << ' ';
                print(hit->point);
                print(hit->normal);
                std::cout << hit->surface << ' ' << (hit->box ? static_cast<int>(*hit->box) : -1);
            } else
                std::cout << "miss";
        } else if (operation == "move") {
            auto position = point(input), velocity = point(input);
            double dt, radius, height;
            bool step;
            input >> dt >> radius >> height >> step;
            const auto contact = world->moveCapsule(position, velocity, dt, radius, height, step);
            print(position);
            print(velocity);
            std::cout << contact.onGround << ' ' << contact.hitWall << ' ' << contact.hitCeiling
                      << ' ' << contact.surface;
        } else if (operation == "height") {
            double x, z, ceiling;
            input >> x >> z >> ceiling;
            std::cout << world->groundHeight(x, z, ceiling);
        } else if (operation == "los" || operation == "clear" || operation == "path") {
            const auto from = point(input), to = point(input);
            if (operation == "los")
                std::cout << world->lineOfSight(from, to);
            else if (operation == "clear")
                std::cout << world->navigation().clearLine(from, to);
            else if (!world->navigation().findPath(from, to, path))
                std::cout << "none";
            else {
                std::cout << path.size() << ' ';
                for (const auto p : path)
                    print(p);
            }
        } else if (operation == "walk") {
            double x, z;
            input >> x >> z;
            std::cout << world->navigation().isWalkable(x, z);
        } else if (operation == "grid") {
            for (const auto cell : world->navigation().occupancy())
                std::cout << static_cast<int>(cell);
        } else if (operation == "random") {
            std::uint32_t seed;
            unsigned count;
            input >> seed >> count;
            SourceRandom random(seed);
            for (unsigned i = 0; i < count; ++i)
                std::cout << random.next() << ' ';
            auto fork = random.fork();
            std::cout << fork.next() << ' ' << random.integer(-7, 11) << ' ' << random.sign();
        } else if (operation == "randomPoint") {
            const auto position = point(input);
            double radius;
            std::uint32_t seed;
            input >> radius >> seed;
            SourceRandom random(seed);
            print(world->navigation().randomPoint(position, radius, random));
        } else
            throw std::runtime_error("JIMAO-NATIVE-TEST-UNKNOWN-OPERATION");
        std::cout << '\n';
    }
}

void unit()
{
    auto world = core::makeUnique<CollisionWorld>(3);
    const auto box = world->addBox({{1, 2, 1}, {2, 0, -1}, "metal"});
    auto hit = world->raycast({0, 1, 0}, {1, 0, 0});
    assert(hit && hit->box == box && hit->distance == 1 && hit->normal.x == -1);
    assert(!world->raycast({1.5, 1, 0}, {1, 0, 0})); // Source ignores inside-box exits.
    assert(world->raycast({31, 1, 0}, {0, -1, 0})->surface == "water");
    assert(world->groundHeight(31, 0) == -1.6);
    assert(!world->lineOfSight({0, 1, 0}, {3, 1, 0}));
    assert(world->lineOfSight({0, 1, 0}, {0.001, 1, 0}));
    Point position{0.8, 0, 0}, velocity{2, -1, 0};
    const auto contact = world->moveCapsule(position, velocity, 0.1);
    assert(contact.onGround && contact.hitWall && std::abs(position.x - 0.68) < 1e-12
        && velocity.x == 0);
    assert(!world->navigation().isWalkable(1.5, 0));
    world->removeBox(box);
    assert(world->navigation().isWalkable(1.5, 0));
    world->addBox({{0, 0, 0}, {1, 1, 1}, "wood", "", false, true});
    assert(world->groundHeight(0.5, 0.5) == 0);
    world->addBox({{4, 0, 0}, {5, 2, 1}, "metal", "", false, false, true});
    assert(!world->raycast({3, 1, 0.5}, {1, 0, 0}));
    bool failed = false;
    try {
        world->moveCapsule(position, velocity, 0.1, 0);
    } catch (const std::invalid_argument&) {
        failed = true;
    }
    assert(failed);
    world->addBox({{7, 0, 0}, {8, 2, 1}});
    failed = false;
    try {
        world->addBox({{9, 0, 0}, {10, 2, 1}});
    } catch (const std::length_error&) {
        failed = true;
    }
    assert(failed);
    std::cout << "PASS native source physics unit and rejection contracts\n";
}

void smoke()
{
    auto world = core::makeUnique<CollisionWorld>(64);
    for (int i = 0; i < 24; ++i) {
        const double x = (i % 6) * 8 - 30, z = (i / 6) * 12 - 24;
        world->addBox({{x, 0, z}, {x + 5, 2.59, z + 2.44}, "metal"});
    }
    world->navigation().build();
    core::pmr::Vector<Point> path{&core::defaultCpuMemoryResource()};
    path.reserve(PhysicsContract::navigationCells);
    Point position{-32, 0, 6}, velocity{};
    SourceRandom random(1337);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    unsigned paths = 0, contacts = 0;
    for (int frame = 0; frame < 1200; ++frame) {
        velocity = {
            std::sin(frame * 0.03) * 6.4, velocity.y - 21.0 / 60, std::cos(frame * 0.03) * 6.4};
        const auto contact = world->moveCapsule(position, velocity, 1.0 / 60);
        contacts += contact.onGround;
        if (frame % 10 == 0) {
            const auto target = world->navigation().randomPoint(position, 10, random);
            paths += world->navigation().findPath(position, target, path);
        }
    }
    assert(paths > 0 && contacts > 0);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    std::cout << "PASS native hidden simulation: 1200 frames, " << paths
              << " paths; zero steady-state allocations\n";
}
} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc > 1 && std::string_view(argv[1]) == "--oracle")
            oracle();
        else if (argc > 1 && std::string_view(argv[1]) == "--smoke")
            smoke();
        else
            unit();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
