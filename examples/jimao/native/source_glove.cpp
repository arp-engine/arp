#include "source_glove.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr core::Vec3 back{31, 21.5f, 12.5f}, pad{5.6f, 5.3f, 5}, guardColor{3.2f, 3.1f, 3},
    palmColor{12.5f, 10, 7.6f}, sideColor{16, 11, 6.6f}, edgeColor{3, 2.6f, 2.2f},
    stitch{36, 27, 16}, leather{20, 14, 8.4f}, cuffColor{4.8f, 4.5f, 4.2f},
    pullColor{30, 9.5f, 2.2f}, sleeveColor{5, 6.9f, 9}, sleeveRed{30, 9.5f, 2.2f},
    sleeveGrey{26, 26, 25};
constexpr double gridValues[] = {-1, -.9, -.5, 0, .5, .9, 1};
constexpr double angles[] = {
    12, 34, 44, 68, 90, 112, 136, 146, 168, 192, 220, 245, 270, 295, 320, 348};
constexpr double fingerStations[] = {.14, .22, .27, .73, .78, .88};
constexpr std::array<core::Vec3, 4> fingerBases = {core::Vec3{-.031f, 0, -.094f},
    {-.0105f, .001f, -.099f},
    {.0105f, 0, -.095f},
    {.03f, -.002f, -.086f}};
constexpr std::array<std::array<double, 3>, 4> lengths = {std::array<double, 3>{.044, .026, .022},
    {.049, .030, .023},
    {.045, .028, .022},
    {.035, .021, .02}};
constexpr std::array<std::array<double, 4>, 4> radii = {
    std::array<double, 4>{.0096, .009, .0083, .0076},
    {.0097, .0091, .0084, .0077},
    {.0094, .0088, .0081, .0074},
    {.0084, .0078, .0072, .0066}};

void require(bool v, const char* d)
{
    if (!v)
        throw core::DiagnosticError(d);
}

double unit(double x)
{
    return std::clamp(x, 0., 1.);
}

double smooth(double a, double b, double x)
{
    x = unit((x - a) / (b - a));
    return x * x * (3 - 2 * x);
}

double signedPower(double x, double e)
{
    return std::copysign(std::pow(std::abs(x), e), x);
}

double cm(double x)
{
    return std::abs(x) > .95 ? -1 : std::abs(x) > .8 ? .82 : 1;
}

double rootEdge(double x)
{
    return -.0975 + .0125 * std::pow((x + .008) / .04, 2);
}

double palmEdge(double x)
{
    return rootEdge(x) + .006;
}

double palmWidth(double t)
{
    return .029 + .014 * smooth(.05, .85, t);
}

double palmTop(double t)
{
    return .0185 - .0065 * smooth(.1, 1, t);
}

double palmBottom(double t)
{
    return .0185 + .003 * std::sin(pi * unit(t * 1.6)) - .0055 * smooth(.3, 1, t);
}

double topSurface(double x, double z)
{
    const double t = unit((.006 - z) / (.006 - palmEdge(x))),
                 n = std::min(.999, std::abs(x / palmWidth(t)));
    return palmTop(t) * std::pow(1 - std::pow(n, 2.5), .4);
}

double bottomSurface(double x, double z)
{
    const double t = unit((.006 - z) / (.006 - palmEdge(x))), n = palmWidth(t),
                 s = std::min(.999, std::abs(x / n));
    return palmBottom(t) * std::pow(1 - std::pow(s, 2.5), .4)
        * (1 + .14 * std::max(0., x / n) * std::sin(pi * t));
}

core::Vec3 addScaled(core::Vec3 a, core::Vec3 b, double t)
{
    return a + core::scale(b, float(t));
}

template <class Map>
SourceColoredGeometry grid(
    GeometryBudget budget, std::span<const double> u, std::span<const double> v, Map map)
{
    SourceModelGeometry builder(budget);
    for (double y : v)
        for (double x : u) {
            const auto [p, c] = map(x, y);
            builder.vertex(p, c);
        }
    return builder.grid(unsigned(u.size()), unsigned(v.size()));
}

template <class Color, class Surface, class Transform>
SourceColoredGeometry patch(GeometryBudget budget,
    double x,
    double z,
    double width,
    double length,
    double height,
    Color color,
    Surface surface,
    Transform transform,
    bool underside = false,
    std::span<const double> us = gridValues,
    std::span<const double> vs = gridValues)
{
    return grid(budget, us, vs, [&](double u, double v) {
        const double px = x + u * width, pz = z + (underside ? v : -v) * length,
                     g = std::min(cm(u), cm(v)),
                     py = surface(px, pz) + (g < 0 ? -.0022 : height * g);
        const auto p = transform(core::Vec3{float(px), float(underside ? -py : py), float(pz)});
        return std::pair{p, core::scale(color(u, v), g < 0 ? .5f : g < 1 ? .8f : 1.f)};
    });
}
} // namespace

struct SourceGloveFactory::Finger {
    core::Vec3 base;
    std::array<core::Quat, 4> rotations;
    std::array<double, 3> len, bump{.1, .17, .1};
    std::array<double, 4> rad;
    std::array<bool, 3> pads{true, true, false};
    unsigned patchJoint = 1;
    double tipWidth = 1, tipHeight = 1, rootBack = .012, rootScale = 1, rootAo = 0;
    bool saddle = false;
};

SourceColoredGeometry SourceGloveFactory::finger(
    unsigned index, const std::array<double, 4>& pose) const
{
    require(index < 4, "JIMAO-GLOVE-FINGER");
    Finger f;
    f.base = fingerBases[index];
    f.len = lengths[index];
    f.rad = radii[index];
    f.rotations[0] = core::Quat::fromAxisAngle({0, 1, 0}, float(pose[3]));
    for (unsigned i = 0; i < 3; ++i)
        f.rotations[i + 1] = f.rotations[i] * core::Quat::fromAxisAngle({1, 0, 0}, float(-pose[i]));
    return finger(f);
}

SourceColoredGeometry SourceGloveFactory::finger(const Finger& f) const
{
    SourceModelGeometry builder(budget_);
    std::array<core::Vec3, 3> origins, directions, planes;
    auto point = f.base;
    for (unsigned i = 0; i < 3; ++i) {
        origins[i] = point;
        directions[i] = core::rotate(f.rotations[i + 1], {0, 0, -1});
        point = addScaled(point, directions[i], f.len[i]);
    }
    const auto initial = core::rotate(f.rotations[0], {0, 0, -1});
    const auto incoming = [&](unsigned i) {
        return i ? directions[i - 1] : initial;
    };
    for (unsigned i = 0; i < 3; ++i)
        planes[i] = core::normalize(incoming(i) + directions[i]);

    struct Ring {
        int a = -1, b = -1;
        double dorsal = 1, palmar = 1, ao = 1, palmAo = 1, width = 1, height = 1;
        bool pad = false, patch = false, saddle = false, edge = false, stitch = false;
    };

    const auto emit = [&](core::Quat q, core::Vec3 center, double radius, Ring ring) {
        for (unsigned j = 0; j < 16; ++j) {
            const double angle = angles[j] * pi / 180, u = std::cos(angle), v = std::sin(angle);
            const bool dorsal = j >= 1 && j <= 7, middle = j >= 2 && j <= 6;
            double x = radius * u,
                   y = v > 0
                ? radius * .96 * v * (middle ? ring.dorsal : 1 + (ring.dorsal - 1) * .4)
                : radius * .98 * v * ring.palmar;
            if (ring.pad && middle) {
                x += u * .0012;
                y += v * .0012;
            }
            x *= ring.width;
            y *= ring.height;
            auto p = center + core::rotate(q, {float(x), float(y), 0});
            if (ring.a >= 0) {
                const auto i = unsigned(ring.a);
                const double distance = core::dot(p - origins[i], planes[i]);
                if (distance > 0)
                    p = addScaled(p, incoming(i), -distance / core::dot(incoming(i), planes[i]));
            }
            if (ring.b >= 0) {
                const auto i = unsigned(ring.b);
                const double distance = core::dot(p - origins[i], planes[i]);
                if (distance < 0)
                    p = addScaled(
                        p, directions[i], -distance / core::dot(directions[i], planes[i]));
            }
            auto color = dorsal ? back : j >= 10 && j <= 14 ? palmColor : sideColor;
            double ao = ring.ao;
            if (ring.pad && middle)
                color = pad;
            else if (ring.patch && middle) {
                color = sideColor;
                ao *= .9;
            }
            if ((ring.pad && dorsal && !middle) || (ring.edge && dorsal))
                color = edgeColor;
            if (ring.saddle && j >= 8) {
                color = palmColor;
                ao *= .9;
            }
            if (ring.stitch && dorsal) {
                color = stitch;
                ao *= .8;
            }
            if (j == 0 || j == 8 || j == 9 || j == 15)
                ao *= .72;
            if (j >= 9)
                ao *= ring.palmAo;
            builder.vertex(p, color, ao);
        }
    };
    Ring root;
    root.a = 0;
    root.ao = f.rootAo ? f.rootAo : .5;
    emit(f.rotations[0], addScaled(origins[0], initial, -f.rootBack - .002), 1e-5, root);
    root.saddle = f.saddle;
    emit(f.rotations[0], addScaled(origins[0], initial, -f.rootBack), f.rad[0] * f.rootScale, root);
    for (unsigned joint = 0; joint < 3; ++joint) {
        for (unsigned station = 0; station < 4; ++station) {
            const double t = station / 3.;
            Ring r;
            r.a = t < .5 ? int(joint) : -1;
            r.b = t < .5 ? -1 : int(joint);
            r.dorsal = 1 + f.bump[joint] * (station == 0 || station == 3 ? .55 : 1);
            r.patch = joint == f.patchJoint;
            r.saddle = f.saddle && joint < 2;
            r.width = joint == 2 ? 1 + (f.tipWidth - 1) * .5 : 1;
            r.height = joint == 2 ? 1 + (f.tipHeight - 1) * .5 : 1;
            r.ao = joint == 0 && !f.rootAo ? .62 + .1 * station : 1;
            r.palmAo = station == 1 || station == 2 ? .55 : .8;
            emit(core::quat_slerp(f.rotations[joint], f.rotations[joint + 1], float(t)),
                addScaled(origins[joint],
                    station < 2 ? incoming(joint) : directions[joint],
                    (station - 1.5) * 4e-4),
                f.rad[joint],
                r);
        }
        if (joint < 2) {
            for (unsigned j = 0; j < 6; ++j) {
                const double t = fingerStations[j],
                             radius = (f.rad[joint] + (f.rad[joint + 1] - f.rad[joint]) * t)
                    * (1 - .06 * std::sin(pi * t));
                Ring r;
                r.a = int(joint + 1);
                r.b = int(joint);
                r.pad = f.pads[joint] && (j == 2 || j == 3);
                r.edge = f.pads[joint] && (j == 1 || j == 4);
                r.saddle = f.saddle && joint == 0;
                r.ao = joint == 0 && !f.rootAo ? .86 + .14 * smooth(0, .5, t) : 1;
                emit(f.rotations[joint + 1],
                    addScaled(origins[joint], directions[joint], f.len[joint] * t),
                    radius,
                    r);
            }
        } else {
            const double endRadius = f.rad[3], start = f.len[2] - endRadius;
            Ring r;
            r.b = 2;
            r.stitch = true;
            r.width = f.tipWidth;
            r.height = f.tipHeight;
            emit(f.rotations[3],
                addScaled(origins[2], directions[2], f.len[2] * .2),
                f.rad[2] * .97,
                r);
            r.stitch = false;
            r.palmar = 1.08;
            emit(f.rotations[3],
                addScaled(origins[2], directions[2], f.len[2] * .42),
                (f.rad[2] + endRadius) * .5,
                r);
            r.b = -1;
            r.palmar = 1.06;
            for (double angle : {0., .6, 1.05, 1.36})
                emit(f.rotations[3],
                    addScaled(
                        origins[2], directions[2], start + endRadius * 1.08 * std::sin(angle)),
                    endRadius * std::cos(angle),
                    r);
            r.palmar = 1;
            emit(f.rotations[3],
                addScaled(origins[2], directions[2], start + endRadius * 1.08),
                1e-5,
                r);
        }
    }
    const unsigned collapse[] = {0, unsigned(builder.size() / 16 - 1)};
    return builder.rings(16, false, collapse);
}

SourceColoredGeometry SourceGloveFactory::thumb(const std::array<core::Vec3, 3>& input) const
{
    std::array<core::Vec3, 3> direction;
    for (unsigned i = 0; i < 3; ++i) {
        require(core::length(input[i]) > 0, "JIMAO-GLOVE-THUMB-DIRECTION");
        direction[i] = core::normalize(input[i]);
    }
    core::Vec3 reference{-.72f, .69f, 0};
    const auto change = direction[2] - direction[0];
    if (core::length(change) > .12f)
        reference = core::scale(reference, .25f) - core::normalize(change);
    Finger f;
    f.base = {-.028f, -.007f, -.014f};
    f.len = {.044, .031, .026};
    f.rad = {.0165, .0118, .011, .01};
    f.pads = {false, true, false};
    f.patchJoint = 2;
    f.bump = {0, .2, .2};
    f.tipWidth = 1.12;
    f.tipHeight = .86;
    f.saddle = true;
    f.rootBack = .01;
    f.rootScale = .72;
    f.rootAo = .9;
    for (unsigned i = 0; i < 3; ++i) {
        const auto forward = core::scale(direction[i], -1);
        auto right = core::cross(reference, forward);
        if (core::dot(right, right) < 1e-6f)
            right = {1, 0, 0};
        right = core::normalize(right);
        const auto up = core::cross(forward, right);
        f.rotations[i + 1] = core::quatLookAt(forward, up);
    }
    f.rotations[0] = f.rotations[1];
    return finger(f);
}

SourceColoredGeometry SourceGloveFactory::palm() const
{
    SourceModelGeometry builder(budget_);
    const double stations[][4] = {{0, 0, 1, 1},
        {.1, 0, 1, 1},
        {.22, 0, 1, 1},
        {.36, 0, 1, 1},
        {.5, 0, 1, 1},
        {.64, 0, 1, 1},
        {.77, 0, 1, 1},
        {.89, 0, 1, 1},
        {1, 0, 1, 1},
        {1, -.005, .8, 1},
        {1, -.009, .45, .985},
        {1, -.0105, .04, .97}};
    for (const auto& station : stations) {
        const auto [t, offset, scale, widthScale] =
            std::array{station[0], station[1], station[2], station[3]};
        const double width = palmWidth(t) * widthScale, top = palmTop(t) * scale,
                     bottom = palmBottom(t) * scale;
        for (unsigned i = 0; i < 24; ++i) {
            const double a = (i + .5) / 24 * 2 * pi, c = std::cos(a), s = std::sin(a),
                         x = width * signedPower(c, .8),
                         y = s >= 0 ? top * signedPower(s, .8)
                                    : bottom * signedPower(s, .8)
                    * (1 + .14 * std::max(0., x / width) * std::sin(pi * t));
            auto color = s > .3 ? back : s < -.3 ? palmColor : sideColor;
            double ao = 1;
            if (t == .1 && s > .3) {
                color = stitch;
                ao = .75;
            }
            if (offset < 0) {
                color = sideColor;
                ao = .7 + offset * 30;
            }
            if (s < -.3)
                ao *= .82 + .18 * std::abs(c);
            builder.vertex(MappedPoint{x, y, .006 + (palmEdge(x) - .006) * t + offset}, color, ao);
        }
    }
    return builder.rings(24);
}

SourceColoredGeometry SourceGloveFactory::web(core::Vec3 direction) const
{
    SourceModelGeometry builder(budget_);
    const auto axis = core::normalize(direction - core::Vec3{0, 0, 1});
    const double stations[] = {-.12, 0, .2, .4, .6, .78, .9};
    for (unsigned j = 0; j < 7; ++j) {
        const double t = stations[j];
        const bool collapsed = j == 0 || j == 6;
        const auto a = addScaled({-.028f, -.007f, -.014f}, direction, .044 * t),
                   b = core::Vec3{-.03f, -.003f, float(-.022 - .06 * t)};
        const double width = core::length(a - b) * .5 + .005;
        const auto across = core::normalize(a - b), up = core::normalize(core::cross(across, axis));
        const double height = collapsed ? 1e-5 : .0085 * (1 - .55 * t),
                     radius = collapsed ? 1e-5 : width * (1 - .3 * t * t);
        for (unsigned i = 0; i < 12; ++i) {
            const double angle = (i + .5) / 12 * 2 * pi, c = std::cos(angle), s = std::sin(angle);
            const auto p =
                addScaled(addScaled(core::scale(a + b, .5f), across, c * radius), up, s * height);
            const bool underside = up.y * s < 0;
            builder.vertex(p, underside ? palmColor : back, underside ? .85 : .92);
        }
    }
    const unsigned collapsed[] = {0, 6};
    auto data = builder.rings(12, false, collapsed);
    double volume = 0;
    for (std::size_t i = 0; i < data.mesh.indices.size(); i += 3) {
        core::Vec3 v[3];
        for (unsigned j = 0; j < 3; ++j) {
            const auto& p = data.mesh.vertices[data.mesh.indices[i + j]].position;
            v[j] = {p[0], p[1], p[2]};
        }
        volume += core::dot(v[0], core::cross(v[1], v[2]));
    }
    if (volume < 0) {
        for (std::size_t i = 0; i < data.mesh.indices.size(); i += 3)
            std::swap(data.mesh.indices[i + 1], data.mesh.indices[i + 2]);
        SourceGeometryFactory::recomputeNormals(data.mesh);
    }
    return data;
}

SourceGlove SourceGloveFactory::build(const SourceGlovePose& pose) const
{
    require(std::isfinite(pose.sleeve) && pose.sleeve > 0 && pose.sleeve <= 1
            && core::length(pose.forearm) > 0,
        "JIMAO-GLOVE-POSE");
    for (const auto& finger : pose.fingers)
        for (double v : finger)
            require(std::isfinite(v), "JIMAO-GLOVE-FINGER-POSE");
    SourceGlove result;
    const auto append = [&](const SourceColoredGeometry& data) {
        SourceModelGeometry::append(result.fabric, data, budget_);
    };
    append(palm());
    const auto identity = [](core::Vec3 p) {
        return p;
    };
    const auto flatColor = [](core::Vec3 color) {
        return [=](double, double) {
            return color;
        };
    };
    std::array<double, 31> guardColumns;
    for (unsigned i = 0; i < 31; ++i)
        guardColumns[i] = -1 + i / 15.;
    append(grid(budget_, guardColumns, gridValues, [&](double u, double v) {
        const double x = -.0005 + u * .0405, z = rootEdge(x) + .0045 - v * .011,
                     g = std::min(cm(u), cm(v));
        double amplitude = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const double a = (x - fingerBases[i].x) / .0058;
            amplitude += (i == 3 ? .8 : 1) * std::exp(-a * a);
        }
        amplitude = std::min(1., amplitude) * (1 - .55 * v * v);
        const double y = topSurface(x, z)
            + (g < 0 ? (v > .95 ? -.008 : -.003) : (.0016 + .006 * amplitude) * g),
                     ao = g < 0 ? .6 : .85 + 1.3 * amplitude;
        return std::pair{
            core::Vec3{float(x), float(y), float(z)}, core::scale(guardColor, float(ao))};
    }));
    for (unsigned i = 0; i < 3; ++i)
        append(patch(budget_,
            .001,
            -.034 - i * .015,
            .023 + i * .0025,
            .0052,
            .0019,
            flatColor(pad),
            topSurface,
            identity));
    const double seamStations[] = {-.9, 0, .9};
    append(patch(budget_,
        0,
        -.0225,
        .027,
        .0013,
        .0009,
        flatColor(core::scale(stitch, .8f)),
        topSurface,
        identity,
        false,
        gridValues,
        seamStations));
    append(patch(
        budget_, .013, -.03, .0135, .017, .0017, flatColor(pad), bottomSurface, identity, true));
    for (unsigned i = 0; i < 4; ++i) {
        if (i == 0 && pose.indexPoses) {
            result.index.emplace();
            for (unsigned j = 0; j < 2; ++j) {
                for (double v : (*pose.indexPoses)[j])
                    require(std::isfinite(v), "JIMAO-GLOVE-INDEX-POSE");
                (*result.index)[j] = finger(0, (*pose.indexPoses)[j]);
            }
        } else
            append(finger(i, pose.fingers[i]));
    }
    append(thumb(pose.thumb));
    append(web(core::normalize(pose.thumb[0])));
    const auto forearm = core::normalize(pose.forearm);
    const auto bend = core::quatFromToRotation({0, 0, 1}, forearm);
    const auto warp = [&](core::Vec3 p) {
        const auto q = core::quat_slerp({}, bend, float(smooth(.002, .042, p.z)));
        p.z -= .022f;
        p = core::rotate(q, p);
        p.z += .022f;
        return p;
    };
    {
        SourceModelGeometry builder(budget_);

        struct Station {
            double z, offset;
            core::Vec3 color;
            double gain;
        };

        const Station stations[] = {{-.0085, -.0015, cuffColor, .6},
            {-.009, .0022, cuffColor, 1.3},
            {-.006, .0026, cuffColor, 1.3},
            {-.0052, .002, leather, .75},
            {.004, .0014, leather, 1},
            {.011, .0016, leather, .7},
            {.0122, .003, cuffColor, 1.2},
            {.0305, .0032, cuffColor, 1.2},
            {.0317, .0018, leather, .7},
            {.04, .002, leather, 1},
            {.054, .0024, leather, 1},
            {.058, .0026, stitch, .7},
            {.058, -.004, leather, .4}};
        for (const auto& s : stations)
            for (unsigned i = 0; i < 24; ++i) {
                const double angle = (i + .5) / 24 * 2 * pi, sine = std::sin(angle);
                builder.vertex(warp({float((.0296 + s.offset) * signedPower(std::cos(angle), .8)),
                                   float((sine >= 0 ? .0185 + s.offset : .0204 + s.offset)
                                       * signedPower(sine, .8)),
                                   float(s.z)}),
                    s.color,
                    s.gain);
            }
        append(builder.rings(24, true));
    }
    append(patch(
        budget_,
        .009,
        .0215,
        .0135,
        .0076,
        .0017,
        [](double u, double) {
            return u > .55 ? core::scale(stitch, .75f) : core::Vec3{9, 9, 9.6f};
        },
        [](double x, double) {
            return .0217 * std::pow(1 - std::pow(std::min(.999, std::abs(x / .0328)), 2.5), .4);
        },
        warp));
    append(patch(
        budget_,
        .003,
        .004,
        .0065,
        .0115,
        .0022,
        flatColor(pullColor),
        [](double, double) {
            return .022;
        },
        warp,
        true));
    {
        core::pmr::Vector<double> azimuth{&core::defaultCpuMemoryResource()};
        azimuth.reserve(28);
        for (unsigned i = 0; i < 24; ++i) {
            azimuth.push_back(i * 15);
            if (i == 4 || i == 16)
                azimuth.push_back(i * 15 + 11.5);
            if (i == 5 || i == 17)
                azimuth.push_back(i * 15 + 3.5);
        }
        std::sort(azimuth.begin(), azimuth.end());
        const auto a75 = std::find(azimuth.begin(), azimuth.end(), 75) - azimuth.begin(),
                   a255 = std::find(azimuth.begin(), azimuth.end(), 255) - azimuth.begin();
        const double end = .04 + pose.sleeve;
        core::pmr::Vector<std::array<double, 2>> stations{&core::defaultCpuMemoryResource()};
        stations = {{.0415, 0},
            {.04, 1},
            {.044, 2},
            {.049, 3},
            {.055, 3},
            {.061, 3},
            {.0655, 4},
            {.0685, 5}};
        constexpr double trim[] = {.1415, .143, .157, .1582, .1662, .1674, .181, .1825};
        core::pmr::Vector<double> longitudinal(
            std::begin(trim), std::end(trim), &core::defaultCpuMemoryResource());
        const double countValue = std::ceil((end - .074) / .0052);
        require(countValue > 0 && countValue <= budget_.vertices / azimuth.size(),
            "JIMAO-GLOVE-SLEEVE-BUDGET");
        const unsigned count = unsigned(countValue);
        for (unsigned i = 0; i <= count; ++i) {
            const double z = .074 + (end - .074) * i / count;
            if (std::none_of(std::begin(trim), std::end(trim), [&](double p) {
                    return std::abs(p - z) < .0016;
                }))
                longitudinal.push_back(z);
        }
        std::sort(longitudinal.begin(), longitudinal.end());
        for (double z : longitudinal)
            stations.push_back({z, 6});
        SourceModelGeometry builder(budget_);
        unsigned ordinal = 0;
        for (const auto& station : stations) {
            const auto z = station[0], kind = station[1];
            for (std::size_t i = 0; i < azimuth.size(); ++i) {
                const double a = azimuth[i] * pi / 180;
                double radius = 0, gain = 1;
                auto color = sleeveColor;
                if (kind == 0) {
                    radius = .0292;
                    gain = .4;
                } else if (kind == 1) {
                    radius = .0372;
                    gain = 1.15;
                } else if (kind == 2) {
                    radius = .0377;
                    gain = 1.1;
                } else if (kind == 3) {
                    const double rib = std::cos(a * 12);
                    radius = .0368 + .0012 * rib;
                    gain = .62 + .26 * rib;
                } else if (kind == 4) {
                    radius = .0356;
                    gain = .55;
                } else if (kind == 5) {
                    radius = .038;
                    gain = .9;
                } else {
                    const double t = (z - .0685) / (end - .0685),
                                 g = .0048 * std::exp(-std::pow((t - .13) / .11, 2)),
                                 j = .0048 * smooth(.62, .85, t),
                                 n = std::pow(
                                         std::abs(std::sin(pi * z / .027 + 1.7 * std::sin(a + .5)
                                             + .8 * std::sin(2 * a + 1.3))),
                                         .6)
                            * 2
                        - 1.25,
                                 q = std::pow(std::abs(std::sin(pi * z / .034
                                                  + 1.9 * std::sin(a - .8) + .7 * std::sin(2 * a))),
                                         .6)
                            * 2
                        - 1.25,
                                 k = std::sin(z * 40 + 2 * std::sin(a * 2 + 1))
                        + .6 * std::sin(3 * a + z * 25);
                    radius = .0405 + .012 * std::pow(t, .85)
                        + .0025 * std::exp(-std::pow((z - .082) / .012, 2)) + g * n + j * q
                        + .0016 * k;
                    gain =
                        .78 + .26 * smooth(-1.1, .5, (g * n + j * q) / (g + j + .0008)) + .04 * k;
                    const double noise = std::sin(ordinal * 127.1 + 311.7) * 43758.5453,
                                 random = noise - std::floor(noise);
                    if (z > .1575 && z < .167) {
                        color = sleeveGrey;
                        gain *= .85 + .25 * random;
                    } else if (z > .1425 && z < .1815) {
                        color = sleeveRed;
                        gain *= .78 + .3 * random;
                    }
                }
                if (kind > 0) {
                    const auto index = std::ptrdiff_t(i);
                    if (index == a75 || index == a255) {
                        radius += .0019;
                        gain *= 1.3;
                    } else if (std::abs(index - a75) == 1 || std::abs(index - a255) == 1)
                        gain *= .52;
                }
                builder.vertex(
                    MappedPoint{std::cos(a) * radius, std::sin(a) * radius * .84, z}, color, gain);
                ++ordinal;
            }
        }
        for (unsigned i = 0; i < azimuth.size(); ++i)
            builder.vertex(MappedPoint{0, 0, end + .006}, sleeveColor, .3);
        const unsigned collapsed[] = {unsigned(builder.size() / azimuth.size() - 1)};
        auto sleeve = builder.rings(unsigned(azimuth.size()), true, collapsed);
        const auto r = core::Mat4::rotation(bend),
                   matrix = core::multiply(core::Mat4::translation({0, 0, .022f}),
                       core::multiply(r, core::Mat4::translation({0, 0, -.022f})));
        SourceGeometryRecipe::transform(sleeve.mesh, matrix, r);
        append(sleeve);
    }
    result.knuckle = fingerBases[0];
    if (pose.mirror) {
        SourceModelGeometry::mirror(result.fabric);
        if (result.index)
            for (auto& p : *result.index)
                SourceModelGeometry::mirror(p);
        result.knuckle.x *= -1;
    }
    return result;
}
} // namespace arp::jimao::native
