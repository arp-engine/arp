#include "../native/source_geometry.h"

#include <cassert>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

using namespace arp;
using namespace arp::jimao::native;

namespace {
constexpr GeometryBudget testBudget{200000, 1000000};

class TestMapper final : public LoftMapper {
public:
    explicit TestMapper(unsigned mode) : mode_(mode) {}

    MappedPoint map(double u, double v, double station, std::size_t index) const override
    {
        if (mode_ == 0)
            return {u, v, station};
        if (mode_ == 1)
            return {station, u * (1 + station * .02), v + double(index) * .03};
        return {u * std::cos(station), v + .2 * station, u * std::sin(station)};
    }

private:
    unsigned mode_;
};

template <class Function> void rejects(const char* diagnostic, Function&& function)
{
    bool rejected = false;
    try {
        function();
    } catch (const std::exception& error) {
        rejected = std::string_view(error.what()) == diagnostic;
    }
    assert(rejected);
}

void valid(const assets::MeshAsset& mesh)
{
    assert(!mesh.vertices.empty() && mesh.bounds.valid);
    assert(mesh.vertices.get_allocator().resource() == &core::defaultCpuMemoryResource());
    assert(mesh.indices.get_allocator().resource() == &core::defaultCpuMemoryResource());
    assert(mesh.submeshes.get_allocator().resource() == &core::defaultCpuMemoryResource());
    for (const auto& v : mesh.vertices) {
        for (auto p : v.position)
            assert(std::isfinite(p));
        for (auto n : v.normal)
            assert(std::isfinite(n));
        for (auto uv : v.uv)
            assert(std::isfinite(uv));
    }
    for (auto index : mesh.indices)
        assert(index < mesh.vertices.size());
}

void unit()
{
    SourceGeometryFactory factory(testBudget);
    const auto box = factory.box(2, 3, 4, GeometryAnchor::Bottom);
    // PAC-9 trigger-guard contours: bevel offsets cross at the narrow lip,
    // while the original source contours form a valid polygon with one hole.
    core::pmr::Vector<core::pmr::Vector<ProfilePoint>> guard{
        &core::defaultCpuMemoryResource()};
    guard.push_back({{.033, -.056}, {.033, -.093}, {.024, -.1005}, {-.031, -.1005},
        {-.041, -.09}, {-.041, -.06}});
    guard.push_back({{.028, -.059}, {.028, -.091}, {.022, -.096}, {-.029, -.096},
        {-.036, -.088}, {-.036, -.061}});
    const auto triggerGuard = factory.beveledShape(guard, .0154, .0008);
    valid(triggerGuard);
    assert(triggerGuard.vertices.size() == 288);
    assert(std::abs(triggerGuard.bounds.min[2] + .0008f) < 1e-7f);
    assert(std::abs(triggerGuard.bounds.max[2] - .0162f) < 1e-7f);
    valid(box);
    assert(box.vertices.size() == 24 && box.indices.size() == 36);
    assert(box.bounds.min[1] == 0 && box.bounds.max[1] == 3);
    // UVs must retain the pre-anchor local coordinates.
    assert(box.vertices.front().position[1] == 3 && box.vertices.front().uv[1] == 1.5f);
    const auto chamfer = factory.chamferBox(2, 3, 4, .1);
    valid(chamfer);
    assert(chamfer.vertices.size() == 24 && chamfer.indices.size() == 132);
    const auto rounded = factory.roundedBox(2, 3, 4, .1);
    valid(rounded);
    assert(rounded.vertices.size() == 96 && rounded.indices.size() == 324);
    auto segmented = factory.segmentedRoundedBox(
        .655, .19, .3, .075, 3, 3, 3, GeometryAnchor::Center, BoxFace::NegativeY);
    valid(segmented);
    assert(segmented.vertices.size() == 96 && segmented.indices.size() == 270);
    SourceGeometryFactory::weldCargoNormals(segmented);
    valid(segmented);
    const MappedPoint seam[] = {{0, 0, 0}, {1, .1, 0}, {2, .2, .3}};
    const auto ribbon = factory.ribbon(seam, 3, {.009, .001, 0});
    valid(ribbon);
    assert(ribbon.vertices.size() == 12 && ribbon.indices.size() == 24);
    for (unsigned axis = 0; axis < 3; ++axis)
        assert(ribbon.vertices[0].normal[axis] == -ribbon.vertices[6].normal[axis]);
    rejects("JIMAO-GEOMETRY-BOX-SEGMENTS", [&] {
        factory.segmentedRoundedBox(1, 1, 1, .03, 0);
    });
    rejects("JIMAO-GEOMETRY-BUDGET", [&] {
        factory.segmentedRoundedBox(1, 1, 1, .03, 0xffffffffu, 0xffffffffu, 0xffffffffu);
    });
    rejects("JIMAO-GEOMETRY-BOX-FACE", [&] {
        factory.segmentedRoundedBox(
            1, 1, 1, .03, 3, 3, 3, GeometryAnchor::Center, static_cast<BoxFace>(6));
    });
    rejects("JIMAO-GEOMETRY-RIBBON", [&] {
        factory.ribbon(seam, 3, {});
    });
    rejects("JIMAO-GEOMETRY-RIBBON", [&] {
        factory.ribbon(nullptr, 3, {.1, 0, 0});
    });
    auto invalidWeld = factory.box(1, 1, 1);
    invalidWeld.indices[0] = 100;
    rejects("JIMAO-GEOMETRY-NORMAL-INDEX", [&] {
        SourceGeometryFactory::weldCargoNormals(invalidWeld);
    });
    const auto cylinder = factory.cylinder(.3, .5, 2, 8);
    valid(cylinder);
    assert(cylinder.vertices.size() == 52 && cylinder.indices.size() == 96);
    const auto cone = factory.cylinder(0, .5, 2, 8);
    valid(cone);
    assert(cone.vertices.size() == 35 && cone.indices.size() == 48);
    valid(factory.cylinder(.5, 0, 2, 8, true, GeometryAnchor::Bottom));
    valid(factory.plane(2, 3, true));
    valid(factory.seaSurface());
    valid(factory.apron());
    valid(factory.quaySkirt());
    valid(factory.sphere(1));
    const MappedPoint path[] = {{0, 0, 0}, {.4, .1, .2}, {.8, .3, .5}, {1.3, .1, .7}};
    valid(factory.tube(path, 4, .03, 8, false, .5));
    valid(factory.tube(path, 4, .03, 8, true, .5));
    const auto panel = factory.roundedPanel(2, 3, 5);
    valid(panel);
    assert(panel.vertices.size() == 72 && panel.indices.empty());
    const ProfilePoint profile[] = {{-.3, -.2}, {.4, -.2}, {.4, .5}, {-.3, .5}};
    const double stations[] = {0, .4, 1.7};
    valid(factory.lathe(profile, 4, 9));
    const ProfilePoint revolution[] = {{0, 0}, {.1, 0}, {.1, .2}, {.2, .3}, {0, .3}};
    const auto revolved = factory.revolvedProfile(revolution, 5, 8);
    valid(revolved);
    assert(revolved.vertices.size() == 45 && revolved.indices.size() == 144);
    const ProfilePoint repeated[] = {{.1, 0}, {.1, .2}, {.1, .2}, {.2, .3}};
    assert(factory.revolvedProfile(repeated, 4, 8).indices.size() == 96);
    rejects("JIMAO-GEOMETRY-REVOLVED-PROFILE", [&] {
        factory.revolvedProfile(revolution, 5, 2);
    });
    TestMapper mapper(0);
    const auto loft = factory.loft(profile, 4, stations, 3, mapper, {true, false, true});
    valid(loft);
    assert(loft.vertices.size() == 72 && loft.indices.empty());
    const auto corr = factory.corrugatedProfile(-2, 2, .3, .04, .08, .04, -2);
    assert(corr.front()[0] == -2 && corr.back()[0] == 2);
    rejects("JIMAO-GEOMETRY-DIMENSIONS", [&] {
        factory.box(0, 1, 1);
    });
    rejects("JIMAO-GEOMETRY-PLANE-SEGMENTS", [&] {
        factory.plane(1, 1, false, 0, 1);
    });
    auto invalidNormal = factory.plane(1, 1);
    invalidNormal.indices[0] = 100;
    rejects("JIMAO-GEOMETRY-NORMAL-INDEX", [&] {
        SourceGeometryFactory::recomputeNormals(invalidNormal);
    });
    rejects("JIMAO-GEOMETRY-DIMENSIONS", [&] {
        factory.sphere(std::numeric_limits<double>::infinity());
    });
    rejects("JIMAO-GEOMETRY-CYLINDER", [&] {
        factory.cylinder(0, 0, 1);
    });
    rejects("JIMAO-GEOMETRY-LOFT", [&] {
        factory.loft(nullptr, 4, stations, 3, mapper);
    });
    rejects("JIMAO-GEOMETRY-CORRUGATION", [&] {
        factory.corrugatedProfile(0, 1, .1, .04, .08, .04, 0);
    });
    const MappedPoint zeroPath[] = {{0, 0, 0}, {0, 0, 0}};
    rejects("JIMAO-GEOMETRY-TUBE-DEGENERATE", [&] {
        factory.tube(zeroPath, 2);
    });
    rejects("JIMAO-GEOMETRY-BUDGET", [&] {
        factory.tube(path, 4, .03, 0xffffffffu);
    });
    SourceGeometryFactory tiny({24, 36});
    rejects("JIMAO-GEOMETRY-BUDGET", [&] {
        tiny.roundedBox(1, 1, 1);
    });
    rejects("JIMAO-GEOMETRY-BUDGET", [&] {
        factory.sphere(1, 0xffffffffu, 0xffffffffu);
    });
    rejects("JIMAO-GEOMETRY-BUDGET", [&] {
        factory.lathe(profile, 4, 0xffffffffu);
    });
    std::puts("PASS native geometry unit: topology, UV anchor, allocator, diagnostics");
}

void smoke()
{
    SourceGeometryFactory factory(testBudget);
    TestMapper mapper(1);
    const ProfilePoint profile[] = {
        {-.5, 0}, {-.4, .06}, {-.2, .06}, {-.1, 0}, {.2, 0}, {.3, .06}, {.5, .06}};
    const double stations[] = {-1, 0, 1};
    std::size_t vertices = 0, indices = 0;
    for (unsigned frame = 0; frame < 120; ++frame) {
        const double width = .2 + frame * .01;
        auto a = factory.chamferBox(width, 2, 1, .012);
        auto b = factory.cylinder(.2, .25, 1, 12);
        auto c = factory.loft(profile, 7, stations, 3, mapper);
        auto d = factory.sphere(.25, 10, 6);
        auto e = factory.roundedBox(.1, .2, .3, .02);
        auto f = factory.segmentedRoundedBox(
            .655, .19, .3, .075, 3, 3, 3, GeometryAnchor::Center, BoxFace::NegativeY);
        SourceGeometryFactory::weldCargoNormals(f);
        const MappedPoint seam[] = {{0, 0, 0}, {1, .1, 0}};
        auto g = factory.ribbon(seam, 2, {.009, .001, 0});
        for (const auto* mesh : {&a, &b, &c, &d, &e, &f, &g}) {
            valid(*mesh);
            vertices += mesh->vertices.size();
            indices += mesh->indices.size();
        }
    }
    std::printf("PASS native geometry hidden smoke: 120 frames, %zu vertices, %zu indices\n",
        vertices,
        indices);
}

void dump(const assets::MeshAsset& mesh)
{
    std::cout << mesh.vertices.size() << ' ' << mesh.indices.size();
    for (const auto& v : mesh.vertices) {
        for (auto x : v.position)
            std::cout << ' ' << x;
        for (auto x : v.normal)
            std::cout << ' ' << x;
        for (auto x : v.uv)
            std::cout << ' ' << x;
    }
    for (auto index : mesh.indices)
        std::cout << ' ' << index;
    std::cout << '\n';
}

void oracle()
{
    SourceGeometryFactory factory(testBudget);
    std::cout << std::setprecision(std::numeric_limits<float>::max_digits10);
    std::string command;
    while (std::cin >> command) {
        if (command == "box" || command == "rounded" || command == "chamfer") {
            double w, h, d, r;
            unsigned bottom;
            std::cin >> w >> h >> d >> r >> bottom;
            const auto a = bottom ? GeometryAnchor::Bottom : GeometryAnchor::Center;
            dump(command == "box"          ? factory.box(w, h, d, a)
                    : command == "rounded" ? factory.roundedBox(w, h, d, r, a)
                                           : factory.chamferBox(w, h, d, r, a));
        } else if (command == "segmented") {
            double w, h, d, radius;
            unsigned sx, sy, sz, bottom, weld, deform;
            int face;
            std::cin >> w >> h >> d >> radius >> sx >> sy >> sz >> bottom >> face >> weld >> deform;
            auto mesh = factory.segmentedRoundedBox(w,
                h,
                d,
                radius,
                sx,
                sy,
                sz,
                bottom ? GeometryAnchor::Bottom : GeometryAnchor::Center,
                face < 0 ? std::nullopt : std::optional<BoxFace>(static_cast<BoxFace>(face)));
            if (deform)
                for (auto& v : mesh.vertices)
                    v.position[2] = static_cast<float>(v.position[2]
                        + .02 * std::sin(double(v.position[0]) * 1.3)
                            * std::cos(double(v.position[1]) * .7));
            if (weld)
                SourceGeometryFactory::weldCargoNormals(mesh);
            SourceGeometryFactory::refreshBounds(mesh);
            dump(mesh);
        } else if (command == "ribbon") {
            unsigned count, doubleSurface;
            MappedPoint width;
            std::cin >> count >> width[0] >> width[1] >> width[2] >> doubleSurface;
            core::pmr::Vector<MappedPoint> points{&core::defaultCpuMemoryResource()};
            points.resize(count);
            for (auto& p : points)
                for (auto& x : p)
                    std::cin >> x;
            dump(factory.ribbon(points.data(), count, width, doubleSurface));
        } else if (command == "apron") {
            dump(factory.apron());
        } else if (command == "quay") {
            dump(factory.quaySkirt());
        } else if (command == "sea") {
            dump(factory.seaSurface());
        } else if (command == "cylinder") {
            double t, b, h;
            unsigned segments, open, bottom;
            std::cin >> t >> b >> h >> segments >> open >> bottom;
            dump(factory.cylinder(
                t, b, h, segments, open, bottom ? GeometryAnchor::Bottom : GeometryAnchor::Center));
        } else if (command == "plane") {
            double w, h;
            unsigned world;
            std::cin >> w >> h >> world;
            dump(factory.plane(w, h, world));
        } else if (command == "planegrid") {
            double w, h;
            unsigned sx, sy, deform;
            std::cin >> w >> h >> sx >> sy >> deform;
            auto mesh = factory.plane(w, h, false, sx, sy);
            if (deform) {
                for (auto& v : mesh.vertices)
                    v.position[2] = static_cast<float>(.02 * std::sin(double(v.position[0]) * 1.3)
                        * std::cos(double(v.position[1]) * .7));
                SourceGeometryFactory::recomputeNormals(mesh);
                SourceGeometryFactory::refreshBounds(mesh);
            }
            dump(mesh);
        } else if (command == "sphere") {
            double r, phi, theta, length;
            unsigned w, h;
            std::cin >> r >> w >> h >> phi >> theta >> length;
            dump(factory.sphere(r, w, h, phi, theta, length));
        } else if (command == "cargochamfer") {
            double w, h, d, bevel;
            unsigned bottom;
            std::cin >> w >> h >> d >> bevel >> bottom;
            dump(factory.chamferBox(w,
                h,
                d,
                bevel,
                bottom ? GeometryAnchor::Bottom : GeometryAnchor::Center,
                ChamferProfile::Cargo));
        } else if (command == "lathe" || command == "revolved") {
            unsigned count, segments;
            std::cin >> count >> segments;
            core::pmr::Vector<ProfilePoint> profile{&core::defaultCpuMemoryResource()};
            profile.resize(count);
            for (auto& p : profile)
                std::cin >> p[0] >> p[1];
            dump(command == "lathe" ? factory.lathe(profile.data(), count, segments)
                                    : factory.revolvedProfile(profile.data(), count, segments));
        } else if (command == "tube") {
            unsigned count, radial, closed;
            double radius, tension;
            std::cin >> count >> radius >> radial >> closed >> tension;
            core::pmr::Vector<MappedPoint> points{&core::defaultCpuMemoryResource()};
            points.resize(count);
            for (auto& p : points)
                for (auto& x : p)
                    std::cin >> x;
            dump(factory.tube(points.data(), count, radius, radial, closed, tension));
        } else if (command == "panel") {
            double w, h;
            unsigned segments;
            std::cin >> w >> h >> segments;
            dump(factory.roundedPanel(w, h, segments));
        } else if (command == "loft") {
            unsigned count, stationCount, mode, closed, inward, caps, center;
            std::cin >> count >> stationCount >> mode >> closed >> inward >> caps >> center;
            LoftOptions options{bool(closed), bool(inward), bool(caps), bool(center)};
            for (auto& x : options.center)
                std::cin >> x;
            core::pmr::Vector<ProfilePoint> profile{&core::defaultCpuMemoryResource()};
            profile.resize(count);
            core::pmr::Vector<double> stations{&core::defaultCpuMemoryResource()};
            stations.resize(stationCount);
            for (auto& p : profile)
                std::cin >> p[0] >> p[1];
            for (auto& s : stations)
                std::cin >> s;
            TestMapper mapper(mode);
            dump(factory.loft(
                profile.data(), count, stations.data(), stationCount, mapper, options));
        } else if (command == "corrugation") {
            double a, b, p, d, f, r, o;
            std::cin >> a >> b >> p >> d >> f >> r >> o;
            const auto profile = factory.corrugatedProfile(a, b, p, d, f, r, o);
            std::cout << profile.size();
            for (const auto& point : profile)
                for (auto x : point)
                    std::cout << ' ' << std::setprecision(17) << x;
            std::cout << std::setprecision(std::numeric_limits<float>::max_digits10) << '\n';
        } else
            throw std::runtime_error("JIMAO-GEOMETRY-ORACLE-COMMAND");
        if (!std::cin)
            throw std::runtime_error("JIMAO-GEOMETRY-ORACLE-INPUT");
    }
}
} // namespace

int main(int argc, char** argv)
{
    try {
        const std::string_view mode = argc > 1 ? argv[1] : "";
        if (mode == "--oracle") {
            oracle();
            return 0;
        }
        if (mode != "--smoke")
            unit();
        if (mode != "--unit")
            smoke();
        std::puts("JIMAO_NATIVE_GEOMETRY_PASS");
#if defined(__EMSCRIPTEN__)
        // clang-format off
        EM_ASM({if(typeof window!=='undefined')window.jimaoGeometryResult=({success:true,originalJs:false});});
        // clang-format on
#endif
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
