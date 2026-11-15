#include "source_props.h"

#include "core/diagnostics/diagnostic_error.h"
#include "core/text/number_format.h"
#include "source_random.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;
using Color = MappedPoint;

double hash(double x, double y)
{
    const double value = std::sin(x * 127.1 + y * 311.7) * 43758.5453;
    return value - std::floor(value);
}

double noise(double x, double y)
{
    const double ix = std::floor(x), iy = std::floor(y), fx = x - ix, fy = y - iy;
    const double u = fx * fx * (3 - 2 * fx), v = fy * fy * (3 - 2 * fy);
    const double a = hash(ix, iy), b = hash(ix + 1, iy), c = hash(ix, iy + 1),
                 d = hash(ix + 1, iy + 1);
    return a + (b - a) * u + (c - a) * v + (a - b - c + d) * u * v;
}

double smooth(double start, double end, double value)
{
    const double t = std::clamp((value - start) / (end - start), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

Color mix(Color a, Color b, double weight)
{
    for (unsigned axis = 0; axis < 3; ++axis)
        a[axis] += (b[axis] - a[axis]) * weight;
    return a;
}

Color scaled(Color value, double factor)
{
    for (auto& component : value)
        component *= factor;
    return value;
}

struct CargoPaint {
    std::string_view material;
    Color tint;
};

CargoPaint cargoPaint(std::string_view color, std::string_view defaultColor)
{
    if (color.empty())
        color = defaultColor;
    constexpr std::string_view colors[] = {"red",
        "blue",
        "green",
        "yellow",
        "orange",
        "white",
        "grey",
        "teal",
        "rust",
        "black",
        "olive"};
    constexpr std::string_view materials[] = {"paint_red",
        "paint_blue",
        "paint_green",
        "paint_yellow",
        "paint_orange",
        "paint_white",
        "paint_grey",
        "paint_teal",
        "steel_rust",
        "paint_grey",
        "paint_green"};
    for (unsigned i = 0; i < std::size(colors); ++i)
        if (color == colors[i])
            return {materials[i],
                i == 9        ? Color{.2, .2, .22}
                    : i == 10 ? Color{.75, .8, .45}
                              : Color{1, 1, 1}};
    throw core::DiagnosticError("JIMAO-PROP-COLOR");
}

SourceRandom propRandom(std::uint32_t seed)
{
    // $a uses JS double multiplication followed by ToInt32, not imul.
    const double signedSeed = seed > 2147483647u ? double(seed) - 4294967296.0 : double(seed);
    double value = std::fmod(signedSeed * 2654435761.0, 4294967296.0);
    if (value < 0)
        value += 4294967296.0;
    return SourceRandom(static_cast<std::uint32_t>(value));
}

std::uint32_t sourceInteger(double value)
{
    double wrapped = std::fmod(value, 4294967296.0);
    if (wrapped < 0)
        wrapped += 4294967296.0;
    return static_cast<std::uint32_t>(wrapped);
}

double cargoHash(double x, double y, double z)
{
    auto value = (sourceInteger(x) * 374761393u) ^ (sourceInteger(y) * 668265263u)
        ^ (sourceInteger(z) * 2147483647u);
    value = (value ^ (value >> 13)) * 1274126177u;
    return double(value ^ (value >> 16)) / 4294967296.0;
}

double cargoNoise(double x, double y = 0, double z = 0)
{
    const double ix = std::floor(x), iy = std::floor(y), iz = std::floor(z);
    x -= ix;
    y -= iy;
    z -= iz;
    x = x * x * (3 - 2 * x);
    y = y * y * (3 - 2 * y);
    z = z * z * (3 - 2 * z);
    const auto lerp = [](double a, double b, double t) {
        return a + (b - a) * t;
    };
    const auto slice = [&](double plane) {
        return lerp(lerp(cargoHash(ix, iy, plane), cargoHash(ix + 1, iy, plane), x),
            lerp(cargoHash(ix, iy + 1, plane), cargoHash(ix + 1, iy + 1, plane), x),
            y);
    };
    return lerp(slice(iz), slice(iz + 1), z);
}

void cargoGrime(SourceProp& prop, std::uint32_t seed)
{
    const double offset = seed * 3.71;
    for (auto& part : prop.parts) {
        if (part.material.emission)
            continue;
        for (std::size_t i = 0; i < part.mesh.vertices.size(); ++i) {
            const auto& v = part.mesh.vertices[i];
            const double x = v.position[0], y = v.position[1], z = v.position[2], ny = v.normal[1];
            const double low = cargoNoise(x * 1.9 + offset, y * 1.9, z * 1.9 + 5.3),
                         high = cargoNoise(x * 9 + 2.1, y * 9 + offset, z * 9),
                         base = std::clamp(1 - y / .2, 0.0, 1.0);
            double factor = (.82 + .18 * low) * (.92 + .08 * high)
                * (.76 + .24 * std::clamp(ny * .6 + .62, 0.0, 1.0));
            factor *= 1 - .42 * base * base * (.55 + .45 * high);
            auto& color = part.colors[i];
            color.x = static_cast<float>(double(color.x) * factor);
            color.y = static_cast<float>(double(color.y) * factor * (1 - .05 * base));
            color.z = static_cast<float>(double(color.z) * factor * (1 - .12 * base));
        }
    }
}

class PropBuilder final {
public:
    PropBuilder(SourceProp& prop, const SourceGeometryFactory& geometry, std::size_t maximum)
        : prop_(prop), geometry_(geometry), maximum_(maximum)
    {
        stack_.push_back(core::Mat4::identity());
        normalStack_.push_back(core::Mat4::identity());
    }

    void push(core::Vec3 p, core::Vec3 euler = {}, core::Vec3 scale = {1, 1, 1})
    {
        if (stack_.size() >= maximum_)
            throw core::DiagnosticError("JIMAO-PROP-TRANSFORM-BUDGET");
        for (float value : {p.x, p.y, p.z, euler.x, euler.y, euler.z, scale.x, scale.y, scale.z})
            if (!std::isfinite(value))
                throw core::DiagnosticError("JIMAO-PROP-TRANSFORM-NONFINITE");
        if (scale.x <= 0 || scale.y <= 0 || scale.z <= 0)
            throw core::DiagnosticError("JIMAO-PROP-TRANSFORM-SCALE");
        const auto q = core::Quat::fromAxisAngle({1, 0, 0}, euler.x)
            * core::Quat::fromAxisAngle({0, 1, 0}, euler.y)
            * core::Quat::fromAxisAngle({0, 0, 1}, euler.z);
        const auto rotation = core::Mat4::rotation(q);
        const auto transform = core::multiply(
            core::Mat4::translation(p), core::multiply(rotation, core::Mat4::scale(scale)));
        const auto normal =
            core::multiply(rotation, core::Mat4::scale({1 / scale.x, 1 / scale.y, 1 / scale.z}));
        stack_.push_back(core::multiply(stack_.back(), transform));
        normalStack_.push_back(core::multiply(normalStack_.back(), normal));
    }

    void pop()
    {
        if (stack_.size() == 1)
            throw core::DiagnosticError("JIMAO-PROP-TRANSFORM-UNDERFLOW");
        stack_.pop_back();
        normalStack_.pop_back();
    }

    void label(std::string_view text,
        SourceLabelOptions options,
        double width,
        double height,
        core::Vec3 p,
        core::Vec3 euler = {})
    {
        if (prop_.labels.size() + prop_.parts.size() >= maximum_)
            throw core::DiagnosticError("JIMAO-PROP-PART-BUDGET");
        const auto q = core::Quat::fromAxisAngle({1, 0, 0}, euler.x)
            * core::Quat::fromAxisAngle({0, 1, 0}, euler.y)
            * core::Quat::fromAxisAngle({0, 0, 1}, euler.z);
        PropLabel label;
        label.group = group_;
        label.text = text;
        label.options = options;
        label.width = width;
        label.height = height;
        label.transform = core::multiply(
            stack_.back(), core::multiply(core::Mat4::translation(p), core::Mat4::rotation(q)));
        label.normalTransform = core::multiply(normalStack_.back(), core::Mat4::rotation(q));
        prop_.labels.push_back(std::move(label));
    }

    void decal(std::string_view name,
        double width,
        core::Vec3 p,
        core::Vec3 euler = {},
        double height = 0,
        double radius = 0)
    {
        label({}, {}, width, height, p, euler);
        auto& record = prop_.labels.back();
        record.decal = name;
        record.radius = radius;
        record.explicitHeight = height > 0;
    }

    template <class Paint>
    void add(PropMaterialBinding material,
        assets::MeshAsset mesh,
        core::Vec3 position,
        core::Vec3 euler,
        core::Vec3 scale,
        Paint&& paint,
        bool transform = true)
    {
        const auto q = core::Quat::fromAxisAngle({1, 0, 0}, euler.x)
            * core::Quat::fromAxisAngle({0, 1, 0}, euler.y)
            * core::Quat::fromAxisAngle({0, 0, 1}, euler.z);
        addOriented(
            material, std::move(mesh), position, q, scale, std::forward<Paint>(paint), transform);
    }

    template <class Paint>
    void addOriented(PropMaterialBinding material,
        assets::MeshAsset mesh,
        core::Vec3 position,
        core::Quat q,
        core::Vec3 scale,
        Paint&& paint,
        bool transform = true)
    {
        if (prop_.parts.size() + prop_.labels.size() >= maximum_)
            throw core::DiagnosticError("JIMAO-PROP-PART-BUDGET");
        const auto matrix = core::multiply(core::Mat4::translation(position),
            core::multiply(core::Mat4::rotation(q), core::Mat4::scale(scale)));
        PropPart part{material, std::move(mesh)};
        part.group = group_;
        if (material.emission)
            part.castShadow = false;
        part.colors.reserve(part.mesh.vertices.size());
        for (auto& vertex : part.mesh.vertices) {
            core::Vec3 p{vertex.position[0], vertex.position[1], vertex.position[2]};
            core::Vec3 n{vertex.normal[0], vertex.normal[1], vertex.normal[2]};
            if (transform) {
                p = core::transformPoint(matrix, p);
                n = core::rotate(q, {n.x / scale.x, n.y / scale.y, n.z / scale.z});
                const auto length = core::length(n);
                if (length > 0)
                    n = core::scale(n, 1 / length);
            }
            if (stack_.size() > 1) {
                p = core::transformPoint(stack_.back(), p);
                n = core::normalize(core::transformVector(normalStack_.back(), n));
            }
            vertex.position[0] = p.x;
            vertex.position[1] = p.y;
            vertex.position[2] = p.z;
            vertex.normal[0] = n.x;
            vertex.normal[1] = n.y;
            vertex.normal[2] = n.z;
            const auto color = paint(double(p.x), double(p.y), double(p.z));
            part.colors.push_back({static_cast<float>(color[0]),
                static_cast<float>(color[1]),
                static_cast<float>(color[2])});
        }
        SourceGeometryFactory::refreshBounds(part.mesh);
        prop_.parts.push_back(std::move(part));
    }

    void add(PropMaterialBinding material,
        assets::MeshAsset mesh,
        core::Vec3 p = {},
        core::Vec3 r = {},
        Color color = {1, 1, 1},
        core::Vec3 scale = {1, 1, 1})
    {
        add(material, std::move(mesh), p, r, scale, [&](double, double, double) {
            return color;
        });
    }

    template <class Paint>
    void addRaw(PropMaterialBinding material, assets::MeshAsset mesh, Paint&& paint)
    {
        add(material, std::move(mesh), {}, {}, {1, 1, 1}, std::forward<Paint>(paint), false);
    }

    void addRaw(PropMaterialBinding material, assets::MeshAsset mesh)
    {
        addRaw(material, std::move(mesh), [](double, double, double) -> Color {
            return {1, 1, 1};
        });
    }

    template <class Paint>
    void cylinder(PropMaterialBinding material,
        double top,
        double bottom,
        double h,
        core::Vec3 p,
        unsigned segments,
        bool open,
        core::Vec3 r,
        Paint&& paint)
    {
        add(material,
            geometry_.cylinder(top, bottom, h, segments, open),
            p,
            r,
            {1, 1, 1},
            std::forward<Paint>(paint));
    }

    void cylinder(PropMaterialBinding material,
        double top,
        double bottom,
        double h,
        core::Vec3 p,
        unsigned segments = 12,
        bool open = false,
        core::Vec3 r = {},
        Color color = {1, 1, 1})
    {
        cylinder(material, top, bottom, h, p, segments, open, r, [&](double, double, double) {
            return color;
        });
    }

    void box(PropMaterialBinding material,
        double w,
        double h,
        double d,
        core::Vec3 p,
        double bevel,
        Color color = {1, 1, 1})
    {
        add(material,
            bevel == 0 ? geometry_.box(w, h, d) : geometry_.chamferBox(w, h, d, bevel),
            p,
            {},
            color);
    }

    void rotatedBox(PropMaterialBinding material,
        double w,
        double h,
        double d,
        core::Vec3 p,
        core::Vec3 r,
        double bevel = 0)
    {
        add(material,
            bevel == 0 ? geometry_.box(w, h, d) : geometry_.chamferBox(w, h, d, bevel),
            p,
            r);
    }

    void along(PropMaterialBinding material,
        assets::MeshAsset mesh,
        core::Vec3 a,
        core::Vec3 b,
        Color color = {1, 1, 1})
    {
        const auto direction = (b - a);
        const auto length = core::length(direction);
        if (length == 0)
            throw core::DiagnosticError("JIMAO-PROP-DEGENERATE-BAR");
        const auto unit = core::scale(direction, 1 / length);
        // jn.bar/beam rotate the source +Y axis onto the authored segment.
        // This is a recipe-specific quaternion, not a second matrix convention.
        const auto q = unit.y < -.9999999f
            ? core::Quat{0, 0, 1, 0}
            : core::normalize(core::Quat{unit.z, 0, -unit.x, 1 + unit.y});
        addOriented(material,
            std::move(mesh),
            core::scale((a + b), .5f),
            q,
            {1, 1, 1},
            [color](double, double, double) -> Color {
                return color;
            });
    }

    void bar(PropMaterialBinding material,
        core::Vec3 a,
        core::Vec3 b,
        double radius,
        unsigned segments = 6,
        bool caps = false,
        Color color = {1, 1, 1})
    {
        along(material,
            geometry_.cylinder(radius, radius, core::length((b - a)), segments, !caps),
            a,
            b,
            color);
    }

    void cargoBox(PropMaterialBinding material,
        double w,
        double h,
        double d,
        core::Vec3 p,
        double bevel,
        Color color = {1, 1, 1},
        core::Vec3 rotation = {})
    {
        add(material,
            geometry_.chamferBox(w, h, d, bevel, GeometryAnchor::Center, ChamferProfile::Cargo),
            p,
            rotation,
            color);
    }

    void beam(
        PropMaterialBinding material, core::Vec3 a, core::Vec3 b, double w, double d, double bevel)
    {
        const double length = core::length((b - a));
        along(material,
            bevel == 0 ? geometry_.box(w, length, d) : geometry_.chamferBox(w, length, d, bevel),
            a,
            b);
    }

    void tube(PropMaterialBinding material,
        std::initializer_list<MappedPoint> points,
        double radius,
        unsigned segments = 8,
        bool closed = false,
        double tension = 0)
    {
        add(material,
            geometry_.tube(points.begin(), points.size(), radius, segments, closed, tension));
    }

    void cargoBeam(PropMaterialBinding material,
        core::Vec3 a,
        core::Vec3 b,
        double width,
        double depth,
        double bevel,
        Color color = {1, 1, 1})
    {
        const double length = core::length(b - a);
        along(material,
            bevel == 0
                ? geometry_.box(width, length, depth)
                : geometry_.chamferBox(
                      width, length, depth, bevel, GeometryAnchor::Center, ChamferProfile::Cargo),
            a,
            b,
            color);
    }

    template <class Paint>
    void paintedBox(PropMaterialBinding material,
        double w,
        double h,
        double d,
        core::Vec3 p,
        double bevel,
        Paint&& paint,
        core::Vec3 r = {})
    {
        add(material,
            bevel == 0 ? geometry_.box(w, h, d) : geometry_.chamferBox(w, h, d, bevel),
            p,
            r,
            {1, 1, 1},
            std::forward<Paint>(paint));
    }

    void cargoPallet(
        SourceRandom& random, bool bevel = false, bool broken = false, bool stamp = true)
    {
        const PropMaterialBinding wood{"wood_pallet", true};
        const auto paint = [&]() -> Color {
            const double value = random.range(.62, 1), tint = random.range(.9, 1);
            return {value, value * (.93 + .07 * tint), value * (.82 + .18 * tint)};
        };
        const auto jitter = [&](double radius = .003) {
            return random.range(-radius, radius);
        };
        const auto box = [&](double w, double h, double d) {
            return bevel
                ? geometry_.chamferBox(w, h, d, .004, GeometryAnchor::Center, ChamferProfile::Cargo)
                : geometry_.box(w, h, d);
        };
        for (const auto dimensions :
            {ProfilePoint{-.45, .1}, ProfilePoint{0, .145}, ProfilePoint{.45, .1}}) {
            const core::Vec3 p{float(jitter()), .011f, float(dimensions[0] + jitter())};
            const core::Vec3 r{0, float(jitter(.006)), 0};
            const auto color = paint();
            add(wood, box(1.2, .022, dimensions[1]), p, r, color);
        }
        for (double x : {-.5275, 0., .5275})
            for (double z : {-.45, 0., .45}) {
                constexpr double w = .145, f = .012;
                const double h = z == 0 ? .145 : .1;
                const ProfilePoint profile[] = {{-w / 2 + f, -h / 2},
                    {w / 2 - f, -h / 2},
                    {w / 2, -h / 2 + f},
                    {w / 2, h / 2 - f},
                    {w / 2 - f, h / 2},
                    {-w / 2 + f, h / 2},
                    {-w / 2, h / 2 - f},
                    {-w / 2, -h / 2 + f}};
                const core::Vec3 p{float(x + jitter()), .061f, float(z + jitter())};
                const core::Vec3 r{float(-pi / 2), float(jitter(.03)), 0};
                auto color = paint();
                for (auto& c : color)
                    c *= .8;
                add(wood, geometry_.openPolygonExtrusion(profile, 8, .078), p, r, color);
            }
        for (double x : {-.5275, 0., .5275}) {
            const core::Vec3 p{float(x + jitter()), .111f, float(jitter())};
            const core::Vec3 r{0, float(jitter(.006)), 0};
            const auto color = paint();
            add(wood, box(.145, .022, 1), p, r, color);
        }
        constexpr ProfilePoint boards[] = {
            {-.4275, .145}, {-.215, .1}, {0, .145}, {.215, .1}, {.4275, .145}};
        for (unsigned i = 0; i < 5; ++i) {
            if (broken && i == 3)
                continue;
            const core::Vec3 p{float(jitter()), .133f, float(boards[i][0] + jitter(.006))};
            const core::Vec3 r{float(jitter(.004)), float(jitter(.008)), 0};
            const auto color = paint();
            add(wood, box(1.2, .022, boards[i][1]), p, r, color);
        }
        if (stamp) {
            const SourceLabelOptions stampStyle{LabelFont::Sans, LabelColor::Black, .6};
            label("EUR", stampStyle, .085, 0, {-.5275f, .062f, .5015f});
            label("EUR", stampStyle, .085, 0, {.5275f, .062f, -.5015f}, {0, float(pi), 0});
        }
    }

    void group(unsigned group) { group_ = group; }

    unsigned groupValue() const { return group_; }

private:
    SourceProp& prop_;
    const SourceGeometryFactory& geometry_;
    std::size_t maximum_;
    unsigned group_ = 0;
    core::pmr::Vector<core::Mat4> stack_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::Mat4> normalStack_{&core::defaultCpuMemoryResource()};
};

class BarrierMapper final : public LoftMapper {
public:
    MappedPoint map(double u, double v, double t, std::size_t) const override
    {
        const double end = std::abs(t) > 1.49 ? 1 : 0;
        return {t, v - end * .022 * (v / .81), u * (1 - end * .09)};
    }
};

template <class Function> class RecipeLoftMapper final : public LoftMapper {
public:
    explicit RecipeLoftMapper(Function function) : function_(std::move(function)) {}

    MappedPoint map(double u, double v, double station, std::size_t) const override
    {
        return function_(u, v, station);
    }

private:
    Function function_;
};

template <class Profile, class Stations, class Function>
assets::MeshAsset mappedLoft(const SourceGeometryFactory& geometry,
    const Profile& profile,
    const Stations& stations,
    Function function,
    LoftOptions options)
{
    const RecipeLoftMapper mapper(std::move(function));
    return geometry.loft(std::data(profile),
        std::size(profile),
        std::data(stations),
        std::size(stations),
        mapper,
        options);
}
} // namespace

double ContainerDent::displacement(double px, double py, int face) const
{
    if (face != side)
        return 0;
    const double distance = std::hypot(px - x, (py - y) * .9) / radius;
    if (distance >= 1)
        return 0;
    const double t = 1 - distance * distance;
    return depth * t * t;
}

core::pmr::Vector<physics::PhysicsBodyHandle> SourceProp::createPhysics(
    EnginePhysics& world, core::Vec3 translation, float yaw) const
{
    if (!std::isfinite(translation.x) || !std::isfinite(translation.y)
        || !std::isfinite(translation.z) || !std::isfinite(yaw))
        throw core::DiagnosticError("JIMAO-PROP-PHYSICS-TRANSFORM");
    const auto matrix = core::multiply(core::Mat4::translation(translation),
        core::Mat4::rotation(core::Quat::fromAxisAngle({0, 1, 0}, yaw)));
    core::pmr::Vector<physics::PhysicsBodyHandle> bodies{&core::defaultCpuMemoryResource()};
    bodies.reserve(colliders.size());
    try {
        for (const auto& definition : colliders) {
            auto collider = definition;
            collider.minimum = {std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max()};
            collider.maximum = {std::numeric_limits<float>::lowest(),
                std::numeric_limits<float>::lowest(),
                std::numeric_limits<float>::lowest()};
            for (unsigned corner = 0; corner < 8; ++corner) {
                const auto p = core::transformPoint(matrix,
                    {corner & 1 ? definition.maximum.x : definition.minimum.x,
                        corner & 2 ? definition.maximum.y : definition.minimum.y,
                        corner & 4 ? definition.maximum.z : definition.minimum.z});
                collider.minimum = {std::min(collider.minimum.x, p.x),
                    std::min(collider.minimum.y, p.y),
                    std::min(collider.minimum.z, p.z)};
                collider.maximum = {std::max(collider.maximum.x, p.x),
                    std::max(collider.maximum.y, p.y),
                    std::max(collider.maximum.z, p.z)};
            }
            bodies.push_back(world.addBox(collider));
        }
    } catch (...) {
        for (auto body : bodies)
            world.remove(body);
        throw;
    }
    return bodies;
}

SourcePropFactory::SourcePropFactory(GeometryBudget geometry, std::size_t maximumParts)
    : geometry_(geometry), maximumParts_(maximumParts)
{
    if (maximumParts == 0)
        throw core::DiagnosticError("JIMAO-PROP-PART-BUDGET");
}

SourceProp SourcePropFactory::build(std::string_view name) const
{
    SourcePropOptions options;
    options.seedSpecified = false;
    return build(name, options);
}

SourceProp SourcePropFactory::build(std::string_view name, std::int32_t seed, bool stripe) const
{
    SourcePropOptions options;
    options.seed = seed;
    options.stripe = stripe;
    return build(name, options);
}

SourceProp SourcePropFactory::build(std::string_view name, const SourcePropOptions& options) const
{
    const auto seed = options.seed;
    const auto stripe = options.stripe;
    if (name == "jersey_barrier")
        return jerseyBarrier(seed, stripe);
    if (name == "bollard_post")
        return bollardPost(seed);
    if (name == "bollard_mooring")
        return bollardMooring(seed);
    if (name == "catwalk")
        return catwalk(options.rails);
    if (name == "fence_panel")
        return fencePanel(options);
    if (name == "stairs_metal")
        return stairsMetal();
    if (name == "tire_stack")
        return tireStack(options);
    if (name == "traffic_cone")
        return trafficCone(options);
    if (name == "sandbags")
        return sandbags(options);
    if (name == "pallet" || name == "pallet_stack")
        return pallet(options, name == "pallet_stack");
    if (name == "crate_wood" || name == "crate_stack")
        return crate(options, name == "crate_stack");
    if (name == "barrel")
        return barrel(options);
    if (name == "ibc_tote")
        return ibcTote(options);
    if (name == "cable_reel")
        return cableReel(options);
    if (name == "jerry_can")
        return jerryCan(options);
    if (name == "gas_cylinders")
        return gasCylinders(options);
    if (name == "pipe_stack")
        return pipeStack(options);
    if (name == "container20" || name == "container40" || name == "container40hc")
        return container(name, options);
    if (name == "sign_post")
        return signPost(options);
    if (name == "gate_arm")
        return gateArm(options);
    if (name == "floodlight_stand")
        return floodlightStand(options);
    if (name == "light_mast")
        return lightMast(options);
    if (name == "guard_booth")
        return guardBooth(options);
    if (name == "reefer_unit")
        return reeferUnit(options);
    if (name == "shelf_rack")
        return shelfRack(options);
    if (name == "generator")
        return generator(options);
    if (name == "toolbox_cart")
        return toolboxCart(options);
    if (name == "dumpster")
        return dumpster(options);
    if (name == "cardboard_boxes")
        return cardboardBoxes(options);
    if (name == "tarp_cargo")
        return tarpCargo(options);
    if (name == "forklift")
        return forklift(options);
    if (name == "relay_node")
        return relayNode(options);
    throw core::DiagnosticError("JIMAO-PROP-RECIPE-NOT-MIGRATED");
}

SourceProp SourcePropFactory::generator(const SourcePropOptions& options) const
{
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    SourceRandom rng((seed + 1u) * 7919u + 9u * 131u);
    const auto paint = cargoPaint(options.color, "yellow");
    const PropMaterialBinding body{paint.material, true}, dark{"steel_dark", true},
        steel{"steel_galv", true}, aluminium{"aluminium", true}, rust{"steel_rust", true};
    SourceProp prop{"generator", {2.2f, 1.4f, 1}};
    PropBuilder b(prop, geometry_, maximumParts_);
    const auto box = [&](PropMaterialBinding mat,
                         double w,
                         double h,
                         double d,
                         double x,
                         double y,
                         double z,
                         double bevel,
                         Color c,
                         core::Vec3 r = {}) {
        b.cargoBox(mat, w, h, d, {float(x), float(y), float(z)}, bevel, c, r);
    };
    const auto tint = [&](double value = 1) {
        return scaled(paint.tint, value);
    };
    constexpr double half = 1.03, depth = .46, bottom = .3, top = 1.16, middle = (bottom + top) / 2;
    for (const double side : {1., -1.}) {
        box(dark, 2.2, .14, .1, 0, .07, side * .4, .012, {.6, .6, .6});
        for (const double x : {-.45, .45})
            box(dark, .22, .075, .004, x, .075, side * .451, 0, {.12, .12, .12});
    }
    for (const double x : {-.85, 0., .85})
        box(dark, .1, .1, .72, x, .07, 0, 0, {.55, .55, .55});
    box(dark, 2.1, .17, .94, 0, .215, 0, .012, {.8, .8, .8});
    box(body, 2.06, top - bottom, depth * 2, 0, middle, 0, .025, tint());
    box(body, 2.13, .045, .99, 0, top + .02, 0, .014, tint(.9));
    for (const double x : {-.52, .52})
        box(body, .04, .012, .95, x, top + .046, 0, 0, tint(.85));
    for (const double side : {1., -1.}) {
        const core::Vec3 rotation{0, side > 0 ? 0.f : float(pi), 0};
        for (unsigned i = 0; i < 3; ++i) {
            const double x = -.66 + i * .66;
            box(body,
                .62,
                .72,
                .012,
                x,
                middle + .01,
                side * (depth + .004),
                .006,
                tint(rng.range(.9, 1)));
            box(dark, .03, .11, .016, x + .27, middle, side * (depth + .012), 0, {.6, .6, .6});
            box(steel,
                .012,
                .03,
                .006,
                x + .27,
                middle + .03,
                side * (depth + .022),
                0,
                {.8, .8, .8});
            for (const double y : {-.25, .25})
                b.cylinder(steel,
                    .009,
                    .009,
                    .06,
                    {float(x - .305), float(middle + y), float(side * (depth + .012))},
                    5,
                    true,
                    {},
                    {.7, .7, .7});
            if (i > 0) {
                const unsigned count = i == 2 ? 8 : 5;
                const double center = i == 2 ? middle + .14 : middle - .16;
                box(dark,
                    .42,
                    count * .05,
                    .004,
                    x - .03,
                    center,
                    side * (depth + .0105),
                    0,
                    {.12, .12, .12});
                for (unsigned j = 0; j < count; ++j)
                    box(body,
                        .42,
                        .04,
                        .005,
                        x - .03,
                        center + (double(j) - (count - 1) / 2.) * .05,
                        side * (depth + .018),
                        0,
                        tint(.82),
                        {float(side * .6), 0, 0});
                if (i == 2)
                    b.decal("rust_run",
                        .3,
                        {float(x - .03), float(center - .36), float(side * (depth + .011))},
                        rotation);
            }
        }
        core::pmr::String label{"GEN-0", &core::defaultCpuMemoryResource()};
        core::appendUnsigned(label, 1 + seed % 2);
        b.label(options.label ? *options.label : std::string_view(label),
            {LabelFont::Stencil, LabelColor::Black, .35},
            .5,
            .13,
            {float(-.66 * side), float(middle + .17), float(side * (depth + .0108))},
            rotation);
        b.decal("hazard_voltage",
            .15,
            {float(-.66 * side - side * .18), float(middle - .17), float(side * (depth + .0108))},
            rotation);
    }
    box(dark, .004, .66, .74, half + .001, middle, 0, 0, {.1, .1, .1});
    for (unsigned i = 0; i < 11; ++i)
        box(body,
            .006,
            .046,
            .74,
            half + .012,
            middle - .3 + i * .06,
            0,
            0,
            tint(.8),
            {0, 0, -.6f});
    for (const double side : {1., -1.}) {
        box(body, .03, .72, .03, half + .012, middle, side * .385, 0, tint(.9));
        box(body, .03, .03, .8, half + .012, middle + side * .345, 0, 0, tint(.9));
    }
    constexpr double panel = -half - .004, z = .14, front = panel - .0055;
    box(dark, .01, .44, .52, panel, .87, z, .004, {.45, .45, .45});
    box(body, .075, .014, .56, panel - .03, 1.1, z, .004, tint(.9), {0, 0, .12f});
    for (const double side : {1., -1.})
        box(body, .06, .44, .012, panel - .025, .87, z + side * .268, 0, tint(.9));
    const core::Vec3 screenRotation{0, float(-pi / 2), 0}, axisRotation{0, 0, float(pi / 2)};
    b.add({{}, false, false, {}, PropEmission{8840104, .32}},
        geometry_.plane(.13, .07),
        {float(front - .001), .99f, float(z - .12)},
        screenRotation);
    box(dark, .008, .09, .15, front + .003, .99, z - .12, .003, {.3, .3, .3});
    b.cylinder(steel,
        .02,
        .02,
        .012,
        {float(front - .004), 1, float(z + .19)},
        10,
        false,
        axisRotation,
        {.7, .7, .7});
    b.cylinder({{}, false, false, {}, PropEmission{4063082, 3.2}},
        .013,
        .013,
        .014,
        {float(front - .009), 1, float(z + .19)},
        10,
        false,
        axisRotation);
    b.cylinder(body,
        .042,
        .042,
        .006,
        {float(front - .003), .8f, float(z + .17)},
        12,
        false,
        axisRotation);
    const ProfilePoint stop[] = {
        {0, 0}, {.018, 0}, {.018, .018}, {.03, .02}, {.03, .034}, {.02, .042}, {0, .044}};
    b.add({"plastic_red", true},
        geometry_.revolvedProfile(stop, std::size(stop), 10),
        {float(front - .004), .8f, float(z + .17)},
        axisRotation,
        {.95, .95, .95});
    for (unsigned i = 0; i < 3; ++i) {
        const float at = float(z - .2 + i * .105);
        b.cylinder(aluminium,
            .04,
            .042,
            .012,
            {float(front - .004), .86f, at},
            10,
            false,
            axisRotation,
            {.8, .8, .8});
        b.cylinder(
            aluminium, .034, .034, .002, {float(front - .0105), .86f, at}, 10, false, axisRotation);
        box(dark,
            .002,
            .028,
            .004,
            front - .0125,
            .868,
            at + .005,
            0,
            {.3, .3, .3},
            {float(rng.range(-1, 1)), 0, 0});
    }
    for (unsigned i = 0; i < 5; ++i)
        box(i == 0 ? PropMaterialBinding{"plastic_red", true} : dark,
            .014,
            .04,
            .022,
            front - .006,
            .74,
            z - .2 + i * .03,
            0,
            {.8, .8, .8},
            {0, 0, rng.next() < .5 ? .25f : -.25f});
    b.decal("hazard_voltage", .13, {float(-half - .002), .95f, -.28f}, screenRotation);
    b.label("危险",
        {LabelFont::Stencil, LabelColor::Red, .3},
        .22,
        .05,
        {float(-half - .002), .82f, -.28f},
        screenRotation);
    const std::pair<std::string_view, double> sockets[] = {
        {"plastic_red", .02}, {"plastic_blue", .2}, {"plastic_blue", -.25}};
    for (const auto& [material, at] : sockets) {
        box(dark, .02, .12, .1, -half - .008, .5, at, .006, {.4, .4, .4});
        b.bar({material, true},
            {float(-half - .01), .5f, float(at)},
            {float(-half - .06), .47f, float(at)},
            .036,
            10,
            true,
            {.9, .9, .9});
    }
    b.along({"plastic_blue", true},
        geometry_.cylinder(.02, .03, .08, 8),
        {float(-half - .06), .47f, .2f},
        {float(-half - .068), .39f, .2f},
        {.85, .85, .85});
    b.tube({"rubber", true},
        {{-half - .066, .4, .2},
            {-half - .064, .25, .21},
            {-half - .05, .06, .26},
            {-half + .05, .016, .4},
            {-half + .3, .016, .478},
            {-.35, .016, .486}},
        .014,
        5,
        false,
        .5);
    constexpr double roof = top + .0425;
    box(dark, .2, .012, .14, 0, roof + .004, 0, .004, {.6, .6, .6});
    b.add(steel, geometry_.torus(.045, .014, 5, 10), {0, float(roof + .058), 0}, {}, {.7, .7, .7});
    b.cylinder(
        rust, .062, .066, .025, {.72f, float(roof + .012), .24f}, 12, false, {}, {.6, .6, .6});
    b.cylinder(rust,
        .04,
        .04,
        .17,
        {.72f, float(roof + .085), .24f},
        12,
        true,
        {},
        [&](double, double y, double) -> Color {
            const double c = .45 + .55 * std::clamp((roof + .17 - y) / .17, 0., 1.);
            return {c, c, c};
        });
    b.cylinder(
        rust, .034, .034, .002, {.72f, float(roof + .15), .24f}, 10, false, {}, {.08, .08, .08});
    b.cylinder(rust,
        .046,
        .046,
        .005,
        {.708f, float(roof + .186), .24f},
        12,
        false,
        {0, 0, .5f},
        {.6, .6, .6});
    b.decal("scorch", .3, {.72f, float(roof + .001), .24f}, {float(-pi / 2), 0, 0});
    b.bar(dark, {-.72f, .25f, .46f}, {-.72f, .32f, .5f}, .03, 8, true, {.6, .6, .6});
    b.bar({"plastic_red", true},
        {-.72f, .32f, .5f},
        {-.72f, .338f, .51f},
        .037,
        10,
        true,
        {.9, .9, .9});
    b.decal("hazard_flammable", .11, {-.52f, .215f, .4712f});
    b.label("柴油", {LabelFont::Stencil, LabelColor::White, .4}, .2, .05, {-.34f, .215f, .4712f});
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-1.1f, 0, -.5f}, {1.1f, 1.21f, .5f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::toolboxCart(const SourcePropOptions& options) const
{
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    SourceRandom rng((seed + 1u) * 7919u + 12u * 131u);
    const auto paint = cargoPaint(options.color, "red");
    const PropMaterialBinding body{paint.material, true}, dark{"steel_dark", true},
        steel{"steel_galv", true}, bare{"steel_bare", true}, aluminium{"aluminium", true},
        rubber{"rubber", true};
    SourceProp prop{"toolbox_cart", {.9f, .95f, .5f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    const auto box = [&](PropMaterialBinding mat,
                         double w,
                         double h,
                         double d,
                         double x,
                         double y,
                         double z,
                         double bevel,
                         Color c,
                         core::Vec3 r = {}) {
        b.cargoBox(mat, w, h, d, {float(x), float(y), float(z)}, bevel, c, r);
    };
    const auto tint = [&](double value = 1) {
        return scaled(paint.tint, value);
    };
    constexpr double center = .04, width = .74, bottom = .125, top = .785, depth = .23;
    box(body, width, top - bottom, depth * 2, center, (bottom + top) / 2, 0, .012, tint());
    box(dark, width + .01, .02, depth * 2 + .01, center, bottom + .004, 0, .006, {.5, .5, .5});
    constexpr double heights[] = {.075, .075, .1, .13, .19};
    double upper = top - .03;
    const unsigned open = 1 + seed % 3;
    for (unsigned i = 0; i < std::size(heights); ++i) {
        const double h = heights[i],
                     extension = i == open ? .05
            : rng.next() < .3              ? .004
                                           : 0,
                     y = upper - h / 2;
        box(body,
            width - .05,
            h - .01,
            .014,
            center,
            y,
            depth + .005 + extension,
            .004,
            tint(rng.range(.9, 1)));
        box(aluminium,
            width - .09,
            .016,
            .016,
            center,
            y + h / 2 - .02,
            depth + .019 + extension,
            .004,
            {.85, .85, .85});
        if (extension > .01) {
            box(dark,
                width - .07,
                h - .02,
                extension,
                center,
                y,
                depth + extension / 2,
                0,
                {.4, .4, .4});
            box({"polymer_black", true},
                width - .08,
                .004,
                extension,
                center,
                y + h / 2 - .012,
                depth + extension / 2,
                0,
                {.3, .3, .3});
            for (unsigned j = 0; j < 4; ++j)
                b.bar(bare,
                    {float(center - .25 + j * .15), float(y + h / 2 - .016), float(depth + .008)},
                    {float(center - .23 + j * .15),
                        float(y + h / 2 - .014),
                        float(depth + extension - .012)},
                    .007,
                    5,
                    true,
                    {.8, .8, .8});
        }
        upper -= h;
    }
    b.cylinder(bare,
        .011,
        .011,
        .008,
        {float(center + width / 2 - .06), float(top - .016), float(depth + .004)},
        8,
        false,
        {float(pi / 2), 0, 0},
        {.8, .8, .8});
    box(rubber, width - .04, .006, depth * 2 - .04, center, top + .003, 0, 0, {.9, .9, .9});
    box(body, width, .03, .014, center, top + .013, -depth + .007, .004, tint(.95));
    for (const double side : {1., -1.})
        box(body,
            .014,
            .03,
            depth * 2,
            center + side * (width / 2 - .007),
            top + .013,
            0,
            .004,
            tint(.95));
    b.tube(aluminium,
        {{center - width / 2, .56, -.17},
            {-.41, .6, -.17},
            {-.435, .73, -.17},
            {-.435, .73, .17},
            {-.41, .6, .17},
            {center - width / 2, .56, .17}},
        .012,
        6,
        false,
        .2);
    // NA's tint applies after baking the tube transform, before finish grime.
    for (auto& color : prop.parts.back().colors)
        color = {.85f, .85f, .85f};
    for (const double side : {1., -1.})
        for (const double end : {1., -1.}) {
            const double angle = side > 0 ? rng.next() * 6 : 0;
            b.push({float(center + side * (width / 2 - .07)), 0, float(end * (depth - .06))},
                {0, float(angle), 0});
            box(steel, .08, .008, .07, 0, .119, 0, .002, {.7, .7, .7});
            for (const double face : {1., -1.})
                b.cargoBeam(steel,
                    {0, .117f, float(face * .022)},
                    {.02f, .05f, float(face * .022)},
                    .035,
                    .004,
                    0,
                    {.65, .65, .65});
            b.cylinder(rubber,
                .05,
                .05,
                .03,
                {.02f, .05f, 0},
                12,
                false,
                {float(pi / 2), 0, 0},
                {.9, .9, .9});
            b.cylinder(steel,
                .02,
                .02,
                .034,
                {.02f, .05f, 0},
                6,
                false,
                {float(pi / 2), 0, 0},
                {.6, .6, .6});
            b.pop();
        }
    core::pmr::String label{"检修 ", &core::defaultCpuMemoryResource()};
    core::appendUnsigned(label, 1 + seed % 2);
    b.label(options.label ? *options.label : std::string_view(label),
        {LabelFont::Stencil, LabelColor::White, .4},
        .3,
        .07,
        {float(center + width / 2 + .002), .6f, 0},
        {0, float(pi / 2), 0});
    b.decal("logo_d", .2, {float(center + width / 2 + .002), .42f, 0}, {0, float(pi / 2), 0});
    b.decal("grime_streak", .3, {float(center), .45f, float(-depth - .002)}, {0, float(pi), 0});
    constexpr double tray = top + .006;
    b.push({float(center - .18), float(tray), .08f}, {0, .5f, 0});
    box(bare, .2, .006, .02, 0, .004, 0, .002, {.9, .9, .9});
    b.add(bare,
        geometry_.torus(.016, .006, 4, 10),
        {.11f, .005f, 0},
        {float(pi / 2), 0, 0},
        {.9, .9, .9});
    b.add(bare,
        geometry_.torus(.017, .006, 4, 7, pi * 1.4),
        {-.112f, .005f, 0},
        {float(pi / 2), 0, 2.2f},
        {.9, .9, .9});
    b.pop();
    b.push({float(center + .02), float(tray), -.1f}, {0, -.3f, 0});
    b.along({"wood_pallet", true},
        geometry_.cylinder(.01, .012, core::length(core::Vec3{.26f, .002f, 0}), 6),
        {-.14f, .014f, 0},
        {.12f, .016f, 0},
        {.9, .9, .9});
    box(dark, .032, .03, .1, .125, .017, .005, .006, {.8, .8, .8});
    b.pop();
    b.push({float(center + .2), float(tray), .1f}, {0, .12f, 0});
    box({"polymer_black", true}, .22, .014, .05, 0, .007, 0, .004, {.6, .6, .6});
    for (unsigned i = 0; i < 6; ++i)
        b.cylinder(bare,
            .008 + i * .0014,
            .008 + i * .0014,
            .03,
            {float(-.085 + i * .034), .029f, 0},
            8,
            false,
            {},
            {.9, .9, .9});
    b.pop();
    b.cylinder({"plastic_blue", true},
        .032,
        .032,
        .13,
        {float(center + .28), float(tray + .065), -.12f},
        12,
        false,
        {},
        {.9, .9, .9});
    const ProfilePoint cap[] = {
        {.032, 0}, {.028, .012}, {.014, .018}, {.014, .018}, {.014, .03}, {0, .03}};
    b.add(bare,
        geometry_.revolvedProfile(cap, std::size(cap), 10),
        {float(center + .28), float(tray + .13), -.12f},
        {},
        {.9, .9, .9});
    b.cylinder({"plastic_red", true},
        .012,
        .012,
        .014,
        {float(center + .28), float(tray + .165), -.12f},
        8,
        false,
        {},
        {.95, .95, .95});
    b.bar({"paint_yellow", true},
        {float(center - .3), float(tray + .012), -.13f},
        {float(center - .2), float(tray + .012), -.16f},
        .014,
        7,
        true,
        {.9, .9, .9});
    b.bar(bare,
        {float(center - .2), float(tray + .012), -.16f},
        {float(center - .08), float(tray + .01), -.196f},
        .004,
        5,
        true,
        {.9, .9, .9});
    auto cloth = geometry_.segmentedRoundedBox(.2, .02, .15, .009, 4, 3, 4);
    const double phase = rng.next() * 9;
    for (auto& v : cloth.vertices) {
        double x = v.position[0], y = v.position[1], z = v.position[2];
        y += .012 * cargoNoise(x * 30 + phase, z * 30) * (y > 0 ? 1 : 0);
        x += .012 * (cargoNoise(z * 20, phase) - .5);
        v.position[0] = float(x);
        v.position[1] = float(y);
    }
    SourceGeometryFactory::weldCargoNormals(cloth);
    b.add({"glove_fabric", true, false, 8203044},
        std::move(cloth),
        {float(center - .26), float(tray + .01), .12f},
        {0, .8f, 0},
        {.9, .9, .9});
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-.45f, 0, -.25f}, {.45f, .95f, .25f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::dumpster(const SourcePropOptions& options) const
{
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    SourceRandom rng((seed + 1u) * 7919u + 8u * 131u);
    const auto paint = cargoPaint(options.color, "green");
    const PropMaterialBinding body{paint.material, true}, steel{"steel_galv", true},
        worn{"steel_worn", true}, plastic{"plastic_grey", true};
    SourceProp prop{"dumpster", {1.9f, 1.35f, 1.1f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    const auto tint = [&](double value = 1) {
        return scaled(paint.tint, value);
    };
    const auto box = [&](PropMaterialBinding mat,
                         double w,
                         double h,
                         double d,
                         double x,
                         double y,
                         double z,
                         double bevel,
                         Color c) {
        b.cargoBox(mat, w, h, d, {float(x), float(y), float(z)}, bevel, c);
    };
    constexpr double half = .89, bottom = .2, top = 1.12, frontBottom = .3, frontTop = .5,
                     backBottom = -.44, backTop = -.5, thickness = .022;
    const ProfilePoint shell[] = {{-frontTop, top},
        {-frontBottom, bottom},
        {-backBottom, bottom},
        {-backTop, top},
        {-backTop - thickness, top},
        {-backBottom - thickness * .8, bottom + thickness},
        {-frontBottom + thickness * .8, bottom + thickness},
        {-frontTop + thickness, top}};
    b.add(body,
        geometry_.polygonExtrusion(shell, std::size(shell), half * 2),
        {},
        {0, float(pi / 2), 0},
        {1, 1, 1},
        [&](double x, double y, double) -> Color {
            return tint(.9 + .1 * cargoNoise(x * 3 + seed * 2.3, y * 3));
        });
    const ProfilePoint end[] = {
        {-frontTop, top}, {-frontBottom, bottom}, {-backBottom, bottom}, {-backTop, top}};
    for (const double side : {1., -1.}) {
        b.add(body,
            geometry_.polygonExtrusion(end, std::size(end), thickness),
            {float(side * (half - thickness / 2)), 0, 0},
            {0, float(pi / 2), 0},
            tint(.95));
        box(body, .05, .045, frontTop - backTop + .04, side * half, top, 0, .008, tint(.9));
        for (const double z : {-.22, .14})
            box(body, .03, .84, .05, side * (half + .012), .66, z, .006, tint(.9));
        box(body, .035, .1, .84, side * (half + .014), .93, 0, .008, tint(.85));
        b.bar(worn,
            {float(side * (half + .01)), .93f, .3f},
            {float(side * (half + .065)), .93f, .3f},
            .03,
            10,
            true,
            {.7, .7, .7});
        b.cylinder(worn,
            .042,
            .042,
            .008,
            {float(side * (half + .064)), .93f, .3f},
            10,
            false,
            {0, 0, float(pi / 2)},
            {.6, .6, .6});
    }
    for (const double z : {frontTop, backTop})
        box(body, half * 2 + .04, .045, .05, 0, top, z, .008, tint(.9));
    const double slope = std::atan2(frontTop - frontBottom, top - bottom);
    for (const float x : {-.6f, -.2f, .2f, .6f}) {
        b.cargoBeam(body,
            {x, float(bottom + .03), float(frontBottom + .022)},
            {x, float(top - .04), float(frontTop + .012)},
            .055,
            .03,
            .006,
            tint(.9));
        b.cargoBeam(body,
            {x, float(bottom + .03), float(backBottom - .016)},
            {x, float(top - .04), float(backTop - .012)},
            .055,
            .03,
            .006,
            tint(.9));
    }
    const float stiffener =
        float(frontBottom + .022 + .5 * (frontTop - frontBottom) / (top - bottom));
    b.cargoBeam(body,
        {float(-half), float(bottom + .5), stiffener},
        {float(half), float(bottom + .5), stiffener},
        .03,
        .06,
        .006,
        tint(.88));
    const auto surface = [](double y) {
        return frontBottom + (y - bottom) * (frontTop - frontBottom) / (top - bottom) + .003;
    };
    core::pmr::String label{"四号泊位废物 ", &core::defaultCpuMemoryResource()};
    core::appendUnsigned(label, 11 + seed % 2);
    b.label(options.label ? *options.label : std::string_view(label),
        {LabelFont::Stencil, LabelColor::White, .5},
        .36,
        .09,
        {-.4f, .93f, float(surface(.93))},
        {float(-slope), 0, 0});
    b.decal("grime_streak", .36, {.4f, .82f, float(surface(.82))}, {float(-slope), 0, 0});
    b.decal("rust_run", .3, {0, .5f, float(surface(.5))}, {float(-slope), 0, 0});
    b.decal("logo_c", .26, {.4f, .42f, float(surface(.42))}, {float(-slope), 0, 0});
    b.decal("leak_stain", .34, {-.4f, .45f, float(surface(.45))}, {float(-slope), 0, 0});
    constexpr double hingeY = top + .045, hingeZ = backTop - .02;
    b.bar(steel,
        {float(-half - .02), float(hingeY), float(hingeZ)},
        {float(half + .02), float(hingeY), float(hingeZ)},
        .013,
        6,
        true,
        {.7, .7, .7});
    const auto lid = [&](double x, double angle) {
        b.push({float(x), float(hingeY), float(hingeZ)}, {float(angle), 0, 0});
        constexpr double length = 1.07;
        auto mesh = geometry_.segmentedRoundedBox(.885, .04, length, .016, 3, 3, 4);
        for (auto& v : mesh.vertices)
            if (v.position[1] > 0)
                v.position[1] += float(.018 * std::cos(v.position[2] / length * pi)
                    * std::cos(v.position[0] / .885 * pi));
        SourceGeometryFactory::recomputeNormals(mesh);
        const double c = rng.range(.75, .95);
        b.add(plastic, std::move(mesh), {0, .005f, float(length / 2)}, {}, {c, c, c});
        for (const double rib : {-.26, .26})
            box(plastic,
                .07,
                .016,
                length - .16,
                rib,
                .036,
                length / 2,
                .006,
                {c * .9, c * .9, c * .9});
        box(plastic, .3, .035, .05, 0, .02, length + .01, .01, {c * .8, c * .8, c * .8});
        for (const double x : {-.3, .3})
            box(plastic, .08, .03, .09, x, .005, .03, .008, {c * .8, c * .8, c * .8});
        b.pop();
    };
    lid(-.45, 0);
    lid(.45, pi / 2 + .07 + rng.range(0, .05));
    for (const auto record : {std::array<double, 4>{.45, .93, .05, 1},
             std::array<double, 4>{.66, .9, -.24, .8},
             std::array<double, 4>{.22, .86, -.2, .85}}) {
        const double scale = record[3];
        auto bag = geometry_.segmentedRoundedBox(
            .46 * scale, .4 * scale, .42 * scale, .17 * scale, 3, 3, 3);
        const double phase = rng.next() * 20;
        for (auto& v : bag.vertices) {
            const double c =
                cargoNoise(v.position[0] * 9 + phase, v.position[1] * 9, v.position[2] * 9) - .5;
            v.position[0] += float(c * .06);
            v.position[2] += float(c * .06);
            v.position[1] += float(c * .04);
        }
        SourceGeometryFactory::weldCargoNormals(bag);
        const double pitch = rng.next() * .5, yaw = rng.next() * 6;
        b.add({"polymer_black", true},
            std::move(bag),
            {float(record[0]), float(record[1]), float(record[2])},
            {float(pitch), float(yaw), 0},
            {.8, .8, .8});
    }
    const MappedPoint cardboard[] = {{.2, .9, .2}, {.24, 1.14, .26}, {.3, 1.2, .33}};
    b.add(
        {"cardboard", true}, geometry_.ribbon(cardboard, 3, {.16, 0, -.05}), {}, {}, {.7, .7, .7});
    for (const float x : {-.7f, .7f})
        for (const float z : {-.3f, .17f}) {
            const double angle = rng.next() * 6;
            b.push({x, 0, z}, {0, float(angle), 0});
            box(steel, .13, .012, .11, 0, .194, 0, .003, {.7, .7, .7});
            for (const float side : {1.f, -1.f})
                b.cargoBeam(steel,
                    {0, .19f, side * .034f},
                    {.035f, .08f, side * .034f},
                    .05,
                    .006,
                    0,
                    {.65, .65, .65});
            b.cylinder({"rubber", true},
                .08,
                .08,
                .045,
                {.035f, .08f, 0},
                14,
                false,
                {float(pi / 2), 0, 0},
                {.9, .9, .9});
            b.cylinder(steel,
                .035,
                .035,
                .05,
                {.035f, .08f, 0},
                8,
                false,
                {float(pi / 2), 0, 0},
                {.6, .6, .6});
            b.pop();
        }
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-.95f, .05f, -.56f}, {.95f, 1.2f, .55f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::cardboardBoxes(const SourcePropOptions& options) const
{
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    SourceRandom rng((seed + 1u) * 7919u + 15u * 131u);
    const PropMaterialBinding card{"cardboard", true};
    SourceProp prop{"cardboard_boxes", {1, .8f, .8f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    const auto create = [&](double width,
                            double height,
                            double depth,
                            core::Vec3 position,
                            core::Vec3 rotation,
                            double crush,
                            double damp,
                            bool open,
                            std::string_view label,
                            bool arrow,
                            double tint) {
        const double phase = rng.next() * 40;
        b.push(position, rotation);
        const auto deform = [&](MappedPoint p) {
            if (crush == 0)
                return p;
            const double fraction = std::clamp(p[1] / height, 0., 1.),
                         squared = fraction * fraction;
            p[1] -= crush * height * .32 * squared
                * (.55 + .45 * std::cos(pi * p[0] / width * .9 + .5))
                * (.8 + .2 * std::cos(pi * p[2] / depth));
            p[2] *= 1 + .1 * crush * std::sin(pi * fraction);
            p[0] += .12 * crush * height * fraction
                + .02 * crush * std::sin(pi * fraction)
                    * (p[0] > 0        ? 1
                            : p[0] < 0 ? -1
                                       : 0);
            return p;
        };
        auto mesh = geometry_.segmentedRoundedBox(width,
            height,
            depth,
            .007,
            4,
            5,
            4,
            GeometryAnchor::Bottom,
            open ? std::optional<BoxFace>(BoxFace::PositiveY) : std::nullopt);
        if (crush != 0) {
            for (auto& v : mesh.vertices) {
                const auto p = deform({v.position[0], v.position[1], v.position[2]});
                for (unsigned axis = 0; axis < 3; ++axis)
                    v.position[axis] = float(p[axis]);
            }
            SourceGeometryFactory::weldCargoNormals(mesh);
        }
        core::pmr::Vector<core::Vec3> colors{&core::defaultCpuMemoryResource()};
        colors.reserve(mesh.vertices.size());
        const double boundary = damp * height;
        for (const auto& v : mesh.vertices) {
            const double x = v.position[0], y = v.position[1], z = v.position[2],
                         n = cargoNoise(x * 6 + phase, y * 3, z * 6 + phase),
                         wet = smooth(boundary - .03, boundary + .04, y + .08 * (n - .5)),
                         shade = (.86 + .14 * cargoNoise(x * 13, y * 13 + phase, z * 13)) * tint;
            colors.push_back({float(shade * (.5 + .5 * wet)),
                float(shade * (.47 + .53 * wet)),
                float(shade * (.42 + .58 * wet))});
        }
        b.add(card, std::move(mesh));
        prop.parts.back().colors = std::move(colors);
        constexpr double offset = .0025;
        if (open) {
            const double flap = std::min(.16, height * .6);
            b.add(card,
                geometry_.plane(width - .012, depth - .012, true),
                {0, float(height - flap), 0},
                {float(-pi / 2), 0, 0},
                scaled({1, 1, 1}, .45 * tint));
            for (const auto side : {MappedPoint{0, width, depth / 2},
                     MappedPoint{pi, width, depth / 2},
                     MappedPoint{pi / 2, depth, width / 2},
                     MappedPoint{-pi / 2, depth, width / 2}}) {
                auto inside = geometry_.plane(side[1] - .012, flap, true);
                for (std::size_t i = 0; i < inside.indices.size(); i += 3)
                    std::swap(inside.indices[i + 1], inside.indices[i + 2]);
                for (auto& v : inside.vertices)
                    for (float& n : v.normal)
                        n = -n;
                b.add(card,
                    std::move(inside),
                    {float(std::sin(side[0]) * (side[2] - .006)),
                        float(height - flap / 2),
                        float(std::cos(side[0]) * (side[2] - .006))},
                    {0, float(side[0]), 0},
                    scaled({1, 1, 1}, .55 * tint));
            }
            for (const double side : {1., -1.}) {
                const double angle = rng.range(.3, 1.9), span = depth / 2 - .01;
                const MappedPoint points[] = {{0, height, side * depth / 2},
                    {0,
                        height + std::sin(angle) * span * .5,
                        side * (depth / 2 + std::cos(angle) * span * .5)},
                    {0,
                        height + std::sin(angle) * span,
                        side * (depth / 2 + std::cos(angle) * span + .01)}};
                b.add(card,
                    geometry_.ribbon(points, 3, {width / 2 - .004, 0, 0}),
                    {},
                    {},
                    scaled({1, 1, 1}, .9 * tint));
            }
            for (const double side : {1., -1.}) {
                const double angle = rng.range(.9, 2.3), span = depth / 2 - .02;
                const MappedPoint points[] = {{side * width / 2, height, 0},
                    {side * (width / 2 + std::cos(angle) * span),
                        height + std::sin(angle) * span,
                        0}};
                b.add(card,
                    geometry_.ribbon(points, 2, {0, 0, depth / 2 - .004}),
                    {},
                    {},
                    scaled({1, 1, 1}, .82 * tint));
            }
        } else {
            MappedPoint strip[11];
            strip[0] = {-width / 2 - offset, height - .075, 0};
            for (unsigned i = 0; i <= 8; ++i)
                strip[i + 1] = {(-.5 + i / 8.) * (width + 2 * offset), height + offset, 0};
            strip[10] = {width / 2 + offset, height - .075, 0};
            for (auto& point : strip) {
                point = deform(point);
                if (crush != 0)
                    point[1] += .004;
            }
            b.add({"polymer_tan", true},
                geometry_.ribbon(strip, 11, {0, 0, .025}, false),
                {},
                {},
                {.9, .9, .9});
        }
        const double face = depth / 2 + offset, labelHeight = std::min(.055, height * .2);
        if (!label.empty() && crush == 0) {
            b.label(label,
                {LabelFont::Sans, LabelColor::Black, .3},
                width * .6,
                labelHeight,
                {float(-width * .1), float(height * .62), float(face)});
            b.add({"paint_white", true},
                geometry_.plane(.11, .075, true),
                {float(width * .26), float(height * .3), float(face - .001)},
                {},
                {.9, .9, .9});
            prop.parts.back().castShadow = false;
            b.decal(
                "numbers_0_9", .095, {float(width * .26), float(height * .3), float(face + .0006)});
        }
        if (arrow && crush == 0)
            for (const double side : {1., -1.})
                b.decal("arrow",
                    std::min(.09, height * .3),
                    {float(side * (width / 2 + offset)),
                        float(height * .55),
                        float(side * depth * .2)},
                    {0, float(side * pi / 2), float(pi / 2)});
        b.pop();
    };
    // Evaluate each source call's arguments before entering Oc, retaining RNG order.
    const auto jitter = [&]() {
        return rng.range(-.015, .015);
    };
    double x = -.23 + jitter(), z = -.16 + jitter(), angle = rng.range(-.05, .05),
           tint = rng.range(.82, 1);
    create(.5,
        .38,
        .44,
        {float(x), 0, float(z)},
        {0, float(angle), 0},
        0,
        .45,
        false,
        "易碎物品",
        true,
        tint);
    x = .26 + jitter();
    z = -.17 + jitter();
    angle = rng.range(-.08, .08);
    tint = rng.range(.82, 1);
    create(.42,
        .33,
        .4,
        {float(x), 0, float(z)},
        {0, float(angle), 0},
        0,
        .5,
        false,
        "保持干燥",
        false,
        tint);
    x = -.24 + jitter();
    z = -.15 + jitter();
    angle = rng.range(-.2, .2);
    tint = rng.range(.82, 1) * .92;
    create(.46,
        .28,
        .4,
        {float(x), .38f, float(z)},
        {0, float(angle), 0},
        1,
        .75,
        false,
        "",
        false,
        tint);
    x = .27 + jitter();
    z = -.18 + jitter();
    angle = rng.range(-.3, .3);
    tint = rng.range(.82, 1);
    create(.33,
        .26,
        .32,
        {float(x), .33f, float(z)},
        {0, float(angle), 0},
        0,
        .1,
        true,
        "",
        true,
        tint);
    x = -.26 + jitter();
    z = -.16 + jitter();
    angle = rng.range(-.5, .5);
    tint = rng.range(.82, 1);
    create(.3,
        .16,
        .24,
        {float(x), .565f, float(z)},
        {.03f, float(angle), -.09f},
        0,
        .2,
        false,
        "HX-2291",
        false,
        tint);
    x = .06 + jitter();
    angle = rng.range(-.25, .25);
    tint = rng.range(.82, 1) * .85;
    create(.36,
        .26,
        .3,
        {float(x), .105f, .2f},
        {.62f, float(angle), 0},
        .25,
        .9,
        false,
        "",
        false,
        tint);
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-.5f, 0, -.4f}, {.5f, .8f, .4f}, "wood"});
    return prop;
}

SourceProp SourcePropFactory::tarpCargo(const SourcePropOptions& options) const
{
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    SourceRandom rng((seed + 1u) * 7919u + 10u * 131u);
    const double phase = seed * 1.7;
    SourceProp prop{"tarp_cargo", {2.4f, 1.5f, 1.4f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    const std::array<double, 5> cargo[] = {{-1.06, -.12, -.58, .58, rng.range(.98, 1.12)},
        {-.06, 1.06, -.58, .12, rng.range(1.32, 1.42)},
        {.02, .62, .16, .58, rng.range(.72, .86)},
        {.66, 1.06, .18, .56, rng.range(.5, .62)}};
    for (const float x : {-.6f, .6f}) {
        b.push({x, 0, 0});
        b.cargoPallet(rng, false, false, false);
        b.pop();
    }
    const PropMaterialBinding wood{"wood_pallet", true};
    for (const auto& item : cargo) {
        const double w = item[1] - item[0], d = item[3] - item[2], h = item[4] - .144,
                     x = (item[0] + item[1]) / 2, z = (item[2] + item[3]) / 2,
                     c = rng.range(.7, .95);
        b.cargoBox(
            wood, w, h, d, {float(x), float(.144 + h / 2), float(z)}, .006, {c, c * .95, c * .88});
        b.box(wood,
            w + .012,
            .07,
            d + .012,
            {float(x), .184f, float(z)},
            0,
            {c * .75, c * .75, c * .75});
    }
    constexpr unsigned columns = 22, rows = 14, drops = 5, topCount = (columns + 1) * (rows + 1),
                       edgeCount = 2 * (columns + rows);
    const auto height = [&](double x, double z) {
        double h = .3;
        for (const auto& item : cargo) {
            const double dx = std::max({item[0] - x, 0., x - item[1]}),
                         dz = std::max({item[2] - z, 0., z - item[3]}),
                         distance = std::hypot(dx, dz);
            h = std::max(h, item[4] - .95 * distance - .9 * distance * distance);
        }
        return h + .016 + .022 * cargoNoise(x * 5 + phase, z * 5)
            + .008 * std::sin(x * 23 + z * 7 + phase) + .006 * std::sin(z * 31 - x * 5);
    };
    core::pmr::Vector<MappedPoint> positions{&core::defaultCpuMemoryResource()};
    positions.reserve(topCount + edgeCount * drops);
    core::pmr::Vector<ProfilePoint> uv{&core::defaultCpuMemoryResource()};
    uv.reserve(topCount + edgeCount * drops);
    core::pmr::Vector<std::uint32_t> indices{&core::defaultCpuMemoryResource()};
    indices.reserve(columns * rows * 6 + edgeCount * drops * 6);
    const auto at = [](unsigned x, unsigned z) {
        return z * (columns + 1) + x;
    };
    for (unsigned z = 0; z <= rows; ++z)
        for (unsigned x = 0; x <= columns; ++x) {
            const double px = -1.125 + 2.25 * x / columns, pz = -.645 + 1.29 * z / rows;
            positions.push_back({px, height(px, pz), pz});
            uv.push_back({px * 1.9, pz * 1.9});
        }
    for (unsigned z = 0; z < rows; ++z)
        for (unsigned x = 0; x < columns; ++x) {
            const auto a = at(x, z), c = at(x + 1, z + 1), d = at(x, z + 1), bb = at(x + 1, z);
            for (const auto index : {a, d, bb, bb, d, c})
                indices.push_back(index);
        }

    struct Edge {
        unsigned x, z;
        double dx, dz;
    };

    std::array<Edge, edgeCount> edges;
    unsigned cursor = 0;
    for (unsigned x = 0; x < columns; ++x)
        edges[cursor++] = {x, 0, 0, -1};
    for (unsigned z = 0; z < rows; ++z)
        edges[cursor++] = {columns, z, 1, 0};
    for (unsigned x = columns; x > 0; --x)
        edges[cursor++] = {x, rows, 0, 1};
    for (unsigned z = rows; z > 0; --z)
        edges[cursor++] = {0, z, -1, 0};
    std::array<int, topCount> boundary;
    boundary.fill(-1);
    const double crease = rng.next() * edgeCount;
    for (unsigned i = 0; i < edgeCount; ++i) {
        const auto& edge = edges[i];
        boundary[at(edge.x, edge.z)] = int(i);
        const bool corner = (edge.x == 0 || edge.x == columns) && (edge.z == 0 || edge.z == rows);
        const double dx = corner ? (edge.x == 0 ? -.707 : .707) : edge.dx,
                     dz = corner ? (edge.z == 0 ? -.707 : .707) : edge.dz;
        const auto top = positions[at(edge.x, edge.z)];
        double distance = std::abs(double(i) - crease);
        distance = std::min(distance, edgeCount - distance);
        const double hem = .17 + .07 * std::sin(i * .55 + phase)
            + .07 * cargoNoise(i * .31 + phase, 2.2) + .3 * std::exp(-distance * distance / 14),
                     random = rng.next() * 6;
        for (unsigned drop = 1; drop <= drops; ++drop) {
            const double t = double(drop) / drops,
                         y = top[1] + (hem - top[1]) * (.25 * t + .75 * t * t)
                - (drop == 1 ? .02 : 0),
                         strap = (edge.x == 5 || edge.x == 16) && edge.dx == 0
                ? .035 * std::sin(pi * t)
                : 0,
                         fold = t
                    * (.04 * std::sin(i * 1.7 + random * .2)
                        + .028 * std::sin(i * .83 + 1.3 + phase))
                + .02 * t * cargoNoise(i * .8, drop * .9 + phase) - strap,
                         outward =
                             (drop == 1 ? .028 : .04 + .03 * t) + fold + (corner ? .012 * t : 0),
                         down = top[1] - y;
            positions.push_back({std::clamp(top[0] + dx * outward, -1.2, 1.2),
                y,
                std::clamp(top[2] + dz * outward, -.7, .7)});
            uv.push_back(
                {(top[0] + dx * (outward + down)) * 1.9, (top[2] + dz * (outward + down)) * 1.9});
        }
    }
    const auto skirt = [&](unsigned edge, unsigned drop) {
        return drop == 0 ? at(edges[edge].x, edges[edge].z) : topCount + edge * drops + drop - 1;
    };
    for (unsigned edge = 0; edge < edgeCount; ++edge)
        for (unsigned drop = 0; drop < drops; ++drop) {
            const auto next = (edge + 1) % edgeCount, a = skirt(edge, drop), bb = skirt(next, drop),
                       c = skirt(next, drop + 1), d = skirt(edge, drop + 1);
            for (const auto index : {a, bb, d, bb, c, d})
                indices.push_back(index);
        }
    auto cloth = geometry_.indexedSurface(positions, uv, indices);
    const auto point = [&](unsigned i, double offset) -> MappedPoint {
        const auto& v = cloth.vertices[i];
        return {v.position[0] + v.normal[0] * offset,
            v.position[1] + v.normal[1] * offset,
            v.position[2] + v.normal[2] * offset};
    };
    std::array<core::pmr::Vector<MappedPoint>, 2> straps = {
        core::pmr::Vector<MappedPoint>{&core::defaultCpuMemoryResource()},
        core::pmr::Vector<MappedPoint>{&core::defaultCpuMemoryResource()}};
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned x = i == 0 ? 5 : 16, near = unsigned(boundary[at(x, 0)]),
                       far = unsigned(boundary[at(x, rows)]);
        auto& path = straps[i];
        path.reserve(2 * drops + rows + 3);
        path.push_back({cloth.vertices[skirt(near, drops)].position[0], .11, -.52});
        for (int drop = drops; drop >= 1; --drop)
            path.push_back(point(skirt(near, unsigned(drop)), .007));
        for (unsigned z = 0; z <= rows; ++z)
            path.push_back(point(at(x, z), .007));
        for (unsigned drop = 1; drop <= drops; ++drop)
            path.push_back(point(skirt(far, drop), .007));
        path.push_back({cloth.vertices[skirt(far, drops)].position[0], .11, .52});
    }
    core::pmr::Vector<MappedPoint> rope{&core::defaultCpuMemoryResource()};
    rope.reserve(20);
    constexpr unsigned row = 6;
    const unsigned left = unsigned(boundary[at(0, row)]),
                   right = unsigned(boundary[at(columns, row)]);
    rope.push_back({-1.1, .1, cloth.vertices[skirt(left, drops)].position[2]});
    for (int drop = drops; drop >= 1; drop -= 2)
        rope.push_back(point(skirt(left, unsigned(drop)), .012));
    for (unsigned x = 0; x <= columns; x += 2)
        rope.push_back(point(at(x, row), .012));
    for (unsigned drop = 1; drop <= drops; drop += 2)
        rope.push_back(point(skirt(right, drop), .012));
    rope.push_back({1.1, .1, cloth.vertices[skirt(right, drops)].position[2]});
    b.add({"tarp", true, true},
        std::move(cloth),
        {},
        {},
        {1, 1, 1},
        [&](double x, double y, double z) -> Color {
            const double c = (.72 + .28 * cargoNoise(x * 2.3 + phase, y * 2.3, z * 2.3))
                * (.9 + .1 * cargoNoise(x * 11, y * 11, z * 11 + phase))
                * (.8 + .2 * smooth(.15, .6, y));
            return {c, c, c};
        });
    for (const auto& path : straps) {
        b.add({"paint_orange", true},
            geometry_.ribbon(path.data(), path.size(), {.024, 0, 0}),
            {},
            {},
            {1, .82, .5});
        const auto& p = path[path.size() - 4];
        b.cargoBox({"steel_worn", true},
            .065,
            .1,
            .03,
            {float(p[0]), float(p[1]), float(p[2] + .014)},
            .006,
            {.8, .8, .8},
            {.25f, 0, 0});
        b.cargoBox({"steel_dark", true},
            .02,
            .09,
            .012,
            {float(p[0] + .03), float(p[1] + .06), float(p[2] + .04)},
            .003,
            {.8, .8, .8},
            {.9f, 0, 0});
    }
    b.add({"rope", true},
        geometry_.tube(rope.data(), rope.size(), .009, 4, false, .5),
        {},
        {},
        {.85, .85, .85});
    double maximum = 0;
    for (const auto& item : cargo)
        maximum = std::max(maximum, item[4]);
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-1.2f, 0, -.7f}, {1.2f, float(maximum + .04), .7f}, "dirt"});
    return prop;
}

SourceProp SourcePropFactory::forklift(const SourcePropOptions& options) const
{
    if (!std::isfinite(options.forksUp))
        throw core::DiagnosticError("JIMAO-FORKLIFT-HEIGHT");
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    SourceRandom rng((seed + 1u) * 7919u + 8u * 131u);
    const auto paint = cargoPaint(options.color, "yellow");
    const double lift = std::clamp(options.forksUp, 0., 1.) * 1.5, halfLift = lift / 2;
    const PropMaterialBinding body{paint.material, true}, dark{"steel_dark", true},
        steel{"steel_galv", true}, bare{"steel_bare", true}, worn{"steel_worn", true},
        rubber{"rubber", true};
    constexpr std::string_view numbers[] = {"04", "07", "12", "22"};
    const auto number = options.number.empty() ? numbers[seed % 4] : options.number;
    SourceProp prop{
        "forklift", {3.4f, float(std::max({2.2, .06 + lift + 1.36, 2.04 + halfLift})), 1.25f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    const auto tint = [&](double value = 1) {
        return scaled(paint.tint, value);
    };
    const auto shade = [&]() {
        const double c = rng.range(.68, .95);
        return Color{c, c, c};
    };
    const auto box = [&](PropMaterialBinding mat,
                         double w,
                         double h,
                         double d,
                         double x,
                         double y,
                         double z,
                         double bevel,
                         Color c,
                         core::Vec3 r = {}) {
        b.cargoBox(mat, w, h, d, {float(x), float(y), float(z)}, bevel, c, r);
    };
    const auto wheel = [&](double x,
                           double outer,
                           double width,
                           double span,
                           double side,
                           double inner,
                           unsigned segments) {
        auto tire = geometry_.tire(outer, width, inner, segments);
        b.push({float(x), float(outer), float(side * (span - width / 2))},
            {side > 0 ? float(pi / 2) : float(-pi / 2), 0, 0});
        const double angle = rng.next() * 6;
        b.push({}, {0, float(angle), 0});
        const double phase = rng.next() * 20;
        b.add({"tire", true},
            std::move(tire),
            {},
            {},
            {1, 1, 1},
            [&](double x, double, double z) -> Color {
                const double radius = std::hypot(x, z),
                             c = radius < inner + .01
                    ? .45
                    : .78 + .22 * cargoNoise(std::atan2(z, x) * 3 + phase, radius * 30);
                return {c, c, c};
            });
        const double rim = width * .8;
        const ProfilePoint profile[] = {{inner + .006, rim + .012},
            {inner - .012, rim + .016},
            {inner - .03, rim - .02},
            {inner * .62, rim - .05},
            {inner * .5, rim - .02},
            {inner * .42, rim - .012},
            {0, rim - .012}};
        b.add({"paint_yellow", true},
            geometry_.revolvedProfile(profile, std::size(profile), 14),
            {},
            {},
            {1, 1, 1},
            [&](double x, double, double z) -> Color {
                return std::hypot(x, z) > inner * .7 ? Color{.55, .5, .42} : Color{.8, .78, .7};
            });
        const ProfilePoint rear[] = {{0, width * .2}, {inner + .004, width * .2}};
        b.add(dark, geometry_.revolvedProfile(rear, std::size(rear), 10), {}, {}, {.4, .4, .4});
        b.cylinder(
            dark, inner * .2, inner * .24, .035, {0, float(rim), 0}, 8, false, {}, {.7, .7, .7});
        for (unsigned i = 0; i < 6; ++i) {
            const double angle = i * pi / 3, c = rng.range(.5, .8);
            b.cylinder(steel,
                .011,
                .012,
                .016,
                {float(std::cos(angle) * inner * .33),
                    float(rim - .006),
                    float(std::sin(angle) * inner * .33)},
                6,
                false,
                {},
                {c, c, c});
        }
        b.pop();
        b.pop();
    };
    for (const double side : {1., -1.}) {
        wheel(.22, .33, .23, .47, side, .195, 24);
        wheel(-1.1, .27, .18, .46, side, .155, 20);
    }
    b.bar(dark, {.22f, .33f, -.4f}, {.22f, .33f, .4f}, .07, 8, false, {.5, .5, .5});
    box(dark, .12, .1, .78, -1.1, .27, 0, .01, {.5, .5, .5});
    box(dark, 1.95, .34, .68, -.425, .37, 0, .02, {.55, .55, .55});
    for (const double side : {1., -1.}) {
        box(body, .6, .3, .17, -.47, .4, side * .42, .02, tint(.92));
        box({"diamond_plate", true}, .3, .012, .16, -.32, .556, side * .42, .003, {.7, .7, .7});
        b.cylinder(
            dark, .03, .03, .02, {-.62f, .56f, float(side * .42)}, 8, false, {}, {.6, .6, .6});
        std::array<ProfilePoint, 16> fender;
        for (unsigned i = 0; i <= 7; ++i) {
            const double angle = .12 + (pi - .5) * i / 7;
            fender[i] = {.22 + std::cos(angle) * (.33 + .06), .33 + std::sin(angle) * (.33 + .06)};
            fender[15 - i] = {
                .22 + std::cos(angle) * (.33 + .035), .33 + std::sin(angle) * (.33 + .035)};
        }
        b.add(body,
            geometry_.polygonExtrusion(fender.data(), fender.size(), .27, .7),
            {0, 0, float(side * .475)},
            {},
            tint(.95));
    }
    box({"diamond_plate", true}, .66, .016, .68, .2, .548, 0, 0, {.6, .6, .6});
    for (const double z : {-.12, .1})
        box(rubber, .1, .02, .07, .33, .6, z, .006, {.8, .8, .8}, {0, 0, .5f});
    auto counter = geometry_.segmentedRoundedBox(.62, .63, 1.12, .12, 3, 3, 3);
    for (auto& v : counter.vertices)
        if (v.position[1] > .1)
            v.position[0] += float(.03 * (v.position[1] - .1) / .215 * (v.position[0] < 0 ? 1 : 0));
    SourceGeometryFactory::weldCargoNormals(counter);
    b.add(body, std::move(counter), {-1.39f, .915f, 0}, {}, tint(.97));
    box(body, .56, .37, .64, -1.4, .43, 0, .05, tint(.85));
    box({"hazard_stripes", true}, .014, .085, .84, -1.702, .77, 0, .004, {.95, .95, .95});
    b.label(number,
        {LabelFont::Stencil, LabelColor::Black, .35},
        .4,
        .2,
        {-1.703f, .96f, 0},
        {0, float(-pi / 2), 0});
    for (const double side : {1., -1.}) {
        box({{}, false, false, {}, PropEmission{16722450, .16}},
            .012,
            .05,
            .11,
            -1.69,
            1.1,
            side * .37,
            .004,
            {1, 1, 1});
        box(dark, .016, .066, .126, -1.684, 1.1, side * .37, .004, {.4, .4, .4});
        b.label("几猫",
            {LabelFont::Sans, LabelColor::Black, .3},
            .42,
            .085,
            {-1.39f, .99f, float(side * .5625)},
            {0, side > 0 ? 0.f : float(pi), 0});
        box(dark, .06, .05, .02, -1.67, .44, side * .05, .004, {.5, .5, .5});
    }
    b.cylinder(worn, .02, .02, .13, {-1.68f, .44f, 0}, 8, false, {}, {.7, .7, .7});
    box(body, .98, .46, .94, -.59, .79, 0, .04, tint());
    for (const double side : {1., -1.}) {
        b.label(number,
            {LabelFont::Stencil, LabelColor::Black, .35},
            .3,
            .19,
            {-.84f, .8f, float(side * .4715)},
            {0, side > 0 ? 0.f : float(pi), 0});
        box(dark, .34, .2, .004, -.36, .8, side * .47, 0, {.2, .2, .2});
        for (unsigned i = 0; i < 5; ++i)
            box(body,
                .34,
                .03,
                .006,
                -.36,
                .72 + i * .04,
                side * .474,
                0,
                tint(.85),
                {float(side * .5), 0, 0});
    }
    box(dark, .4, .05, .4, -.54, 1.045, 0, .01, {.5, .5, .5});
    auto seat = geometry_.segmentedRoundedBox(.46, .1, .46, .04, 3, 3, 3);
    for (auto& v : seat.vertices)
        if (v.position[1] > 0)
            v.position[1] -=
                float(.018 * std::cos(v.position[0] * 5) * std::cos(v.position[2] * 5));
    SourceGeometryFactory::weldCargoNormals(seat);
    b.add(rubber, std::move(seat), {-.53f, 1.115f, 0});
    auto back = geometry_.segmentedRoundedBox(.1, .5, .44, .04, 3, 4, 3);
    for (auto& v : back.vertices)
        if (v.position[0] > 0)
            v.position[0] -= float(.02 * std::cos(v.position[2] * 5.5));
    SourceGeometryFactory::weldCargoNormals(back);
    b.add(rubber, std::move(back), {-.8f, 1.39f, 0}, {0, 0, .16f});
    for (const float side : {1.f, -1.f})
        b.cargoBeam(dark,
            {-.78f, 1.08f, side * .24f},
            {-.82f, 1.3f, side * .24f},
            .03,
            .012,
            .004,
            {.5, .5, .5});
    const ProfilePoint console[] = {
        {.2, .55}, {.54, .55}, {.54, 1}, {.46, 1.12}, {.3, 1.14}, {.21, 1.02}};
    b.add(body, geometry_.polygonExtrusion(console, std::size(console), .7, .5), {}, {}, tint());
    b.push({.253f, 1.082f, 0}, {0, 0, float(std::atan2(.12, .09))});
    box(dark, .012, .13, .44, -.006, 0, 0, .004, {.45, .45, .45});
    b.add({{}, false, false, {}, PropEmission{9429168, .3}},
        geometry_.plane(.09, .05),
        {-.0135f, .01f, .1f},
        {0, float(-pi / 2), 0});
    b.decal("csc_plate", .09, {-.0135f, 0, -.12f}, {0, float(-pi / 2), 0});
    b.cylinder({"plastic_red", true},
        .016,
        .016,
        .02,
        {-.02f, 0, .19f},
        8,
        false,
        {0, 0, float(pi / 2)},
        {.9, .9, .9});
    b.cylinder(bare,
        .009,
        .009,
        .02,
        {-.018f, -.03f, -.01f},
        6,
        false,
        {0, 0, float(pi / 2)},
        {.9, .9, .9});
    b.pop();
    b.bar(dark, {.3f, 1.1f, .04f}, {.1f, 1.31f, .04f}, .024, 8, false, {.5, .5, .5});
    b.push({.1f, 1.31f, .04f}, {0, 0, float(std::atan2(.21, -.2))});
    b.add(rubber, geometry_.torus(.165, .014, 6, 18), {}, {0, float(pi / 2), 0});
    for (unsigned i = 0; i < 3; ++i) {
        const double angle = i * pi * 2 / 3 + .5;
        b.bar(dark,
            {-.01f, 0, 0},
            {0, float(std::cos(angle) * .16), float(std::sin(angle) * .16)},
            .009,
            5,
            false,
            {.5, .5, .5});
    }
    b.cylinder(
        dark, .035, .04, .03, {-.005f, 0, 0}, 10, false, {0, 0, float(pi / 2)}, {.5, .5, .5});
    b.cylinder(rubber, .016, .014, .045, {.03f, .16f, .02f}, 8, false, {0, 0, float(pi / 2)});
    b.pop();
    for (unsigned i = 0; i < 3; ++i) {
        const float z = float(-.2 - i * .055);
        const core::Vec3 tip{float(.25 - i * .012), float(1.3 - i * .01), z - .01f};
        b.bar(bare, {.33f, 1.12f, z}, tip, .007, 5, false, {.8, .8, .8});
        b.add(rubber, geometry_.sphere(.02, 7, 5), tip);
    }
    b.bar(bare, {.3f, 1.1f, .27f}, {.2f, 1.24f, .29f}, .008, 5, false, {.8, .8, .8});
    b.cylinder({"plastic_red", true},
        .016,
        .016,
        .07,
        {.2f, 1.24f, .29f},
        7,
        false,
        {0, 0, .6f},
        {.9, .9, .9});
    constexpr double roof = 2.045;
    for (const double side : {1., -1.}) {
        b.cargoBeam(dark,
            {.47f, 1.08f, float(side * .4)},
            {.27f, float(roof), float(side * .46)},
            .06,
            .05,
            .01,
            shade());
        b.cargoBeam(dark,
            {-1, 1, float(side * .44)},
            {-.95f, float(roof), float(side * .46)},
            .06,
            .05,
            .01,
            shade());
        b.cargoBeam(dark,
            {.3f, float(roof), float(side * .46)},
            {-.98f, float(roof), float(side * .46)},
            .05,
            .06,
            .01,
            shade());
        box(dark, .09, .012, .08, .47, 1.085, side * .4, .003, {.5, .5, .5});
        box(dark, .09, .012, .08, -1, 1.024, side * .44, .003, {.5, .5, .5});
        b.add(dark,
            geometry_.segmentedRoundedBox(.085, .1, .13, .02, 3, 3, 3),
            {.405f, 1.66f, float(side * .47)},
            {},
            {.45, .45, .45});
        box({{}, false, false, {}, PropEmission{16773330, .7}},
            .006,
            .075,
            .105,
            .449,
            1.66,
            side * .47,
            .002,
            {1, 1, 1});
        b.bar(dark,
            {.385f, 1.5f, float(side * .42)},
            {.42f, 1.52f, float(side * .57)},
            .008,
            5,
            false,
            {.5, .5, .5});
        box(dark,
            .022,
            .17,
            .1,
            .42,
            1.52,
            side * .573,
            .006,
            {.5, .5, .5},
            {0, float(side * .25), 0});
        box(bare, .002, .15, .084, .408, 1.52, side * .57, 0, {1, 1, 1}, {0, float(side * .25), 0});
        prop.colliders.push_back({{-1.03f, 1, side > 0 ? .41f : -.5f},
            {-.92f, float(roof), side > 0 ? .5f : -.41f},
            "metal"});
        prop.colliders.push_back({{.24f, 1.08f, side > 0 ? .37f : -.5f},
            {.5f, float(roof), side > 0 ? .5f : -.37f},
            "metal"});
    }
    for (const double x : {.28, -.96})
        box(dark, .05, .06, .92, x, roof, 0, .01, shade());
    for (unsigned i = 0; i < 8; ++i)
        box(dark, .03, .028, .9, -.83 + i * .139, roof + .012, 0, .006, shade());
    b.tube(dark,
        {{.44, 1.2, .44}, {.47, 1.25, .49}, {.41, 1.55, .5}, {.36, 1.6, .455}},
        .011,
        5,
        false,
        .5);
    for (auto& c : prop.parts.back().colors)
        c = {.5f, .5f, .5f};
    b.cylinder(dark, .045, .05, .03, {-.86f, float(roof + .045), .3f}, 10, false, {}, {.5, .5, .5});
    const ProfilePoint beacon[] = {{.04, 0}, {.04, .06}, {.03, .082}, {0, .09}};
    b.add({{}, false, false, {}, PropEmission{16747026, .9}},
        geometry_.revolvedProfile(beacon, std::size(beacon), 10),
        {-.86f, float(roof + .06), .3f});
    constexpr double tankX = -1.4, tankY = 1.23 + .05 + .155;
    for (const double z : {-.2, .2}) {
        box(dark, .3, .07, .04, tankX, 1.262, z, .008, {.5, .5, .5});
        b.cylinder(dark,
            .159,
            .159,
            .035,
            {float(tankX), float(tankY), float(z)},
            16,
            true,
            {float(pi / 2), 0, 0},
            {.35, .35, .35});
    }
    const ProfilePoint tank[] = {{0, -.37},
        {.08, -.36},
        {.132, -.33},
        {.155, -.27},
        {.155, .27},
        {.132, .33},
        {.08, .36},
        {0, .37}};
    b.add(steel,
        geometry_.revolvedProfile(tank, std::size(tank), 16),
        {float(tankX), float(tankY), 0},
        {float(pi / 2), 0, 0},
        {1, 1, 1},
        [](double x, double y, double z) -> Color {
            const double c = .8 + .2 * cargoNoise(x * 8, y * 8, z * 8);
            return {c, c, c};
        });
    b.cylinder(steel,
        .09,
        .09,
        .07,
        {float(tankX), float(tankY), .39f},
        12,
        true,
        {float(pi / 2), 0, 0},
        {.7, .7, .7});
    b.cylinder(steel,
        .02,
        .02,
        .05,
        {float(tankX), float(tankY), .39f},
        8,
        false,
        {float(pi / 2), 0, 0},
        {.9, .9, .9});
    b.tube(rubber,
        {{tankX, tankY, .41},
            {tankX + .05, tankY - .02, .46},
            {tankX + .2, tankY - .15, .44},
            {-1.07, 1.1, .38},
            {-1, .98, .36}},
        .012,
        5,
        false,
        .5);
    b.push({float(tankX), float(tankY), 0}, {0, 0, .7f});
    b.decal("hazard_flammable", .12, {0, 0, -.05f}, {float(-pi / 2), 0, 0}, 0, .157);
    b.label("液化气",
        {LabelFont::Stencil, LabelColor::Red, .3},
        .16,
        0,
        {0, 0, .14f},
        {float(-pi / 2), 0, 0});
    prop.labels.back().radius = .157;
    b.pop();
    for (const double side : {1., -1.}) {
        const double z = side * .375;
        std::array<ProfilePoint, 8> rail = {ProfilePoint{.6, -z},
            {.73, -z},
            {.73, -(z - side * .065)},
            {.716, -(z - side * .065)},
            {.716, -(z - side * .014)},
            {.614, -(z - side * .014)},
            {.614, -(z - side * .065)},
            {.6, -(z - side * .065)}};
        double area = 0;
        for (unsigned i = 0; i < rail.size(); ++i)
            area += rail[i][0] * rail[(i + 1) % rail.size()][1]
                - rail[(i + 1) % rail.size()][0] * rail[i][1];
        if (area < 0)
            std::reverse(rail.begin(), rail.end());
        b.add(dark,
            geometry_.polygonExtrusion(rail.data(), rail.size(), 1.94),
            {0, 1.05f, 0},
            {float(-pi / 2), 0, 0},
            shade());
        box(dark,
            .085,
            1.86,
            .036,
            .665,
            .13 + halfLift + .93,
            side * .335,
            .006,
            scaled(shade(), 1.25));
        b.decal("hazard_general",
            .1,
            {.665f, 1.3f, float(side * .377)},
            {0, side > 0 ? 0.f : float(pi), 0});
        b.bar(dark,
            {.36f, .66f, float(side * .3)},
            {.5f, .777f, float(side * .317)},
            .034,
            8,
            true,
            {.55, .55, .55});
        b.bar(bare, {.5f, .777f, float(side * .317)}, {.6f, .86f, float(side * .33)}, .018, 6);
        const double chainZ = side * .13, chainTop = 1.9 + halfLift;
        constexpr double pulley = .055;
        core::pmr::Vector<MappedPoint> path{&core::defaultCpuMemoryResource()};
        path.reserve(10);
        path.push_back({.725, .5 + lift, chainZ});
        path.push_back({.725, chainTop, chainZ});
        for (double angle = .5; angle < pi; angle += .55)
            path.push_back(
                {.67 + std::cos(angle) * pulley, chainTop + std::sin(angle) * pulley, chainZ});
        path.push_back({.615, chainTop, chainZ});
        path.push_back({.615, 1, chainZ});
        unsigned link = 0;
        for (unsigned i = 0; i + 1 < path.size(); ++i) {
            const auto& a = path[i];
            const auto& c = path[i + 1];
            const double length = std::hypot(c[0] - a[0], c[1] - a[1]);
            const unsigned count = std::max(1u, unsigned(std::floor(length / .058 + .5)));
            for (unsigned j = 0; j < count; ++j, ++link) {
                const double t = double(j) / count, u = (j + .86) / count, c = link % 2 ? .55 : .75;
                const auto& start = path[i];
                const auto& end = path[i + 1];
                b.cargoBeam(worn,
                    {float(start[0] + (end[0] - start[0]) * t),
                        float(start[1] + (end[1] - start[1]) * t),
                        float(chainZ)},
                    {float(start[0] + (end[0] - start[0]) * u),
                        float(start[1] + (end[1] - start[1]) * u),
                        float(chainZ)},
                    .011,
                    link % 2 ? .034 : .022,
                    0,
                    {c, c, c});
            }
        }
        b.cylinder(dark,
            pulley - .006,
            pulley - .006,
            .04,
            {.67f, float(chainTop), float(chainZ)},
            12,
            false,
            {float(pi / 2), 0, 0},
            {.7, .7, .7});
    }
    box(dark, .04, .09, .78, .588, 1.96, 0, .008, shade());
    box(dark, .04, .12, .78, .588, .42, 0, .008, shade());
    box(dark, .07, .09, .66, .665, 1.99 + halfLift, 0, .008, shade());
    b.cylinder(dark, .048, .048, 1.15, {.645f, .72f, 0}, 10, false, {}, {.6, .6, .6});
    b.cylinder(dark, .055, .055, .05, {.645f, 1.3f, 0}, 10, false, {}, {.5, .5, .5});
    b.cylinder(
        bare, .027, .027, .64 + halfLift, {.645f, float(1.31 + (.64 + halfLift) / 2), 0}, 8, true);
    b.label("最大载重2500千克",
        {LabelFont::Stencil, LabelColor::Yellow, .3},
        .5,
        .05,
        {.567f, .42f, 0},
        {0, float(-pi / 2), 0});
    for (const double z : {.21, .245})
        b.tube(rubber,
            {{.6, 1.25, z},
                {.59, 1.65 + halfLift * .6, z},
                {.655, 1.86 + halfLift, z + .005},
                {.735, 1.6 + halfLift * 1.2, z},
                {.74, .56 + lift, z}},
            .011,
            5,
            false,
            .5);
    b.push({0, float(lift), 0});
    for (const double y : {.18, .56})
        box(dark, .04, .1, 1.02, .755, y, 0, .008, shade());
    box({"hazard_stripes", true}, .003, .06, .4, .7765, .56, 0, 0, {.9, .9, .9});
    for (const double side : {1., -1.}) {
        box(dark, .03, .5, .06, .745, .37, side * .3, .006, shade());
        box(dark, .11, .36, .022, .685, .37, side * .305, .005, shade());
        box(dark, .03, .78, .04, .755, 1, side * .5, .006, shade());
        b.cylinder(worn,
            .04,
            .04,
            .03,
            {.67f, .26f, float(side * .325)},
            10,
            false,
            {float(pi / 2), 0, 0},
            {.7, .7, .7});
    }
    box(dark, .03, .04, 1.04, .755, 1.39, 0, .006, shade());
    box(dark, .02, .03, 1, .755, 1, 0, .004, shade());
    for (int i = -2; i <= 2; ++i)
        box(dark, .02, .76, .02, .755, 1, i * .165, .004, shade());
    const ProfilePoint fork[] = {{.777, .035},
        {1.45, .035},
        {1.7, .041},
        {1.7, .051},
        {.87, .081},
        {.826, .11},
        {.822, .655},
        {.777, .655}};
    for (const double side : {1., -1.}) {
        b.add(worn,
            geometry_.polygonExtrusion(fork, std::size(fork), .1, .45),
            {0, 0, float(side * .26)},
            {},
            {1, 1, 1},
            [&](double x, double, double z) -> Color {
                const double c = (.5 + .5 * std::clamp((x - .8) / .9, 0., 1.))
                    * (.8 + .2 * cargoNoise(x * 14, z * 30 + side));
                return {c, c, c};
            });
        box(dark, .075, .05, .112, .772, .635, side * .26, .006, {.55, .55, .55});
        box(dark, .03, .04, .112, .79, .13, side * .26, .006, {.55, .55, .55});
    }
    b.pop();
    prop.colliders.insert(prop.colliders.begin(),
        {{{-1.7f, 0, -.6f}, {.58f, 1.24f, .6f}, "metal"},
            {{-1.56f, 1.24f, -.4f}, {-1.22f, 1.6f, .4f}, "metal"},
            {{-.88f, 1.24f, -.24f}, {-.7f, 1.66f, .24f}, "rubber"},
            {{.56f, 0, -.42f}, {.78f, float(2.04 + halfLift), .42f}, "metal"},
            {{.72f, float(lift), -.53f}, {.8f, float(lift + 1.42), .53f}, "metal"},
            {{.8f, float(lift), -.33f}, {1.7f, float(lift + .1), .33f}, "metal"},
            {{-1.02f, 2, -.5f}, {.32f, 2.1f, .5f}, "metal"}});
    cargoGrime(prop, seed);
    return prop;
}

SourceProp SourcePropFactory::relayNode(const SourcePropOptions& options) const
{
    const auto seed = options.seed;
    const double phase = seed * 1.9;
    std::string_view id = options.id.empty() ? options.label.value_or("") : options.id;
    constexpr std::string_view ids[] = {"A", "B", "C"};
    if (id.empty()) {
        if (seed < 0)
            throw core::DiagnosticError("JIMAO-RELAY-ID-SEED");
        id = ids[seed % 3];
    }
    const SourceRelayAnimation initial(seed, options.relayState);
    const auto& visual = initial.visual();
    const PropMaterialBinding grey{"paint_grey", true}, dark{"steel_dark"}, steel{"steel_galv"},
        aluminium{"aluminium"}, rubber{"rubber"},
        emission{{}, false, false, {}, PropEmission{visual.color, visual.intensity}, true};
    SourceProp prop{"relay_node", {1.2f, 2.4f, .8f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    prop.articulations.push_back(
        {1, {-.487f, 0, .296f}, core::Quat::fromAxisAngle({0, 1, 0}, float(-visual.doorAngle))});
    prop.articulations.push_back(
        {2, {-.3f, 2.61f, -.14f}, core::Quat::fromAxisAngle({0, 1, 0}, float(visual.fanAngle))});
    const auto color = [&](double x, double y, double z) -> Color {
        const double c =
            (.88 + .2 * noise(x * 3 + phase, y * 3 + z * 2)) * (.6 + .4 * smooth(.16, .7, y));
        return {c, c, c * .98};
    };
    const auto doorColor = [&](double x, double y, double) -> Color {
        const double c = .9 + .14 * noise(x * 4 + phase, y * 3);
        return {c, c, c};
    };
    const auto box = [&](double w,
                         double h,
                         double d,
                         double x,
                         double y,
                         double z,
                         double bevel,
                         core::Vec3 r = {}) {
        if (prop.parts.size() >= maximumParts_)
            throw core::DiagnosticError("JIMAO-PROP-PART-BUDGET");
        if (b.groupValue() == 1)
            b.paintedBox(grey, w, h, d, {float(x), float(y), float(z)}, bevel, doorColor, r);
        else
            b.paintedBox(grey, w, h, d, {float(x), float(y), float(z)}, bevel, color, r);
    };
    constexpr double bottom = .18, top = 1.62, back = -.3, front = .3, wall = .025, middle = .9,
                     height = 1.44;
    constexpr Color inset{.035, .035, .04};
    b.paintedBox({"concrete", true},
        1.36,
        .16,
        .96,
        {0, .08f, 0},
        .025,
        [](double x, double y, double z) -> Color {
            const double c = .6 + .38 * smooth(0, .15, y) + .1 * noise(x * 5, z * 5);
            return {c, c, c * .97};
        });
    b.decal("caution_stripes", 1.2, {0, .085f, .4815f}, {}, .1);
    for (const float x : {-1.f, 1.f})
        for (const float z : {-1.f, 1.f}) {
            b.cylinder(steel, .016, .016, .03, {x * .44f, .185f, z * .36f}, 6);
            b.box(steel, .1, .012, .1, {x * .44f, .166f, z * .36f}, 0);
        }
    box(1, height, wall, 0, middle, back + wall / 2, .006);
    for (const double side : {-1., 1.})
        box(wall, height, .6, side * (.5 - wall / 2), middle, 0, .006);
    box(1, wall, .6, 0, bottom + wall / 2, 0, .006);
    box(1, wall, .6, 0, top - wall / 2, 0, .006);
    box(wall, height, .58, 0, middle, 0, .004);
    box(1, .12, wall, 0, top - .06, front - wall / 2, .006);
    box(1, .07, wall, 0, bottom + .035, front - wall / 2, .006);
    b.box(dark, 1.04, .04, .64, {0, float(bottom - .01), 0}, .008);
    box(1.12, .05, .74, 0, top + .025, .01, .012);
    for (const double side : {-1., 1.})
        b.tube(steel,
            {{side * .4 - .04, top + .05, .2},
                {side * .4 - .03, top + .1, .2},
                {side * .4 + .03, top + .1, .2},
                {side * .4 + .04, top + .05, .2}},
            .008,
            5);
    b.add(grey,
        geometry_.plane(.45, height - .06),
        {-.25f, float(middle), float(back + wall + .002)},
        {},
        {.16, .16, .17});
    b.add(grey,
        geometry_.plane(.55, height - .06),
        {float(-.5 + wall + .002), float(middle), 0},
        {0, float(pi / 2), 0},
        {.16, .16, .17});
    b.add(grey,
        geometry_.plane(.55, height - .06),
        {float(-wall / 2 - .002), float(middle), 0},
        {0, float(-pi / 2), 0},
        {.16, .16, .17});
    for (unsigned i = 0; i < 5; ++i) {
        const double y = .42 + i * .22;
        b.box(dark, .42, .17, .4, {-.25f, float(y), -.05f}, .008);
        b.box(aluminium, .4, .02, .012, {-.25f, float(y + .06), .152f}, 0);
        for (unsigned j = 0; j < 4; ++j)
            b.add(emission,
                geometry_.plane(.012, .012),
                {float(-.41 + j * .035), float(y - .04), .1512f});
        for (unsigned j = 0; j < 3; ++j)
            b.add(dark,
                geometry_.roundedPanel(.03, .022, 2),
                {float(-.2 + j * .06), float(y - .03), .1512f},
                {},
                inset);
    }
    for (unsigned i = 0; i < 4; ++i)
        b.tube(rubber,
            {{-.2 + (i % 3) * .06, .39 + i * .22, .15},
                {-.14 + (i % 3) * .05, .36 + i * .22, .24},
                {-.07, .55 + i * .22, .22},
                {-.2 + ((i + 1) % 3) * .06, .61 + i * .22, .15}},
            .007,
            5);
    constexpr double doorWidth = .474, doorHeight = 1.3, doorY = .9;
    const auto door = [&](double left, bool right) {
        const double x = left + doorWidth / 2;
        box(doorWidth, doorHeight, .024, x, doorY, 0, .006);
        box(doorWidth - .07, doorHeight - .07, .006, x, doorY, .013, .003);
        for (const double y : {doorY + .36, doorY - .4}) {
            b.add(grey,
                geometry_.plane(doorWidth - .14, .3),
                {float(x), float(y), .0165f},
                {},
                inset);
            for (unsigned i = 0; i < 7; ++i)
                box(doorWidth - .13, .034, .005, x, y - .125 + i * .042, .027, 0, {.75f, 0, 0});
            for (const double side : {-1., 1.})
                box(.02, .31, .02, x + side * (doorWidth - .13) / 2, y, .022, .003);
        }
        const double handle = right ? left + .07 : left + doorWidth - .07;
        b.box(dark, .045, .2, .02, {float(handle), float(doorY - .02), .026f}, .006);
        b.box(steel, .028, .13, .018, {float(handle), float(doorY), .042f}, .006);
        b.cylinder(steel,
            .012,
            .012,
            .012,
            {float(handle), float(doorY - .09), .04f},
            8,
            false,
            {float(pi / 2), 0, 0});
        const double hinge = right ? left + doorWidth : left;
        for (const double y : {doorY - .5, doorY, doorY + .5})
            b.cylinder(steel, .011, .011, .09, {float(hinge), float(y), .016f}, 6);
    };
    b.push({0, 0, float(front - .004)});
    door(.013, true);
    core::pmr::String label{"中继 ", &core::defaultCpuMemoryResource()};
    label += id;
    b.label(label,
        {LabelFont::Stencil, LabelColor::Yellow, .15},
        doorWidth - .1,
        .12,
        {float(.013 + doorWidth / 2), float(doorY + .02), .018f});
    b.label("港区主控上行链路",
        {LabelFont::Sans, LabelColor::White, .15},
        doorWidth - .1,
        .034,
        {float(.013 + doorWidth / 2), float(doorY - .1), .018f});
    b.decal("hazard_voltage", .13, {float(.013 + doorWidth / 2 + .1), float(doorY + .14), .018f});
    b.pop();
    b.group(1);
    door(0, false);
    b.decal("hazard_general", .13, {float(doorWidth / 2), float(doorY + .1), .018f});
    for (const double y : {doorY + .55, doorY - .55})
        box(doorWidth - .1, .03, .014, doorWidth / 2, y, -.018, .003);
    for (const double x : {.07, doorWidth - .07})
        box(.03, 1.1, .014, x, doorY, -.018, .003);
    b.box(dark, .24, .3, .02, {float(doorWidth / 2), float(doorY - .05), -.02f}, .004);
    b.label("接线图 SLT-R4",
        {LabelFont::Sans, LabelColor::White, .1},
        .2,
        .03,
        {float(doorWidth / 2), float(doorY + .03), -.0305f},
        {0, float(pi), 0});
    prop.labels.back().explicitHeight = true;
    for (const double y : {doorY + .36, doorY - .4})
        b.add(grey,
            geometry_.plane(doorWidth - .14, .3),
            {float(doorWidth / 2), float(y), -.0125f},
            {0, float(pi), 0},
            inset);
    b.label("检修前请断电",
        {LabelFont::Sans, LabelColor::White, .15},
        doorWidth - .1,
        .03,
        {float(doorWidth / 2), float(doorY - .03), .018f});
    b.group(0);
    for (const double side : {-1., 1.}) {
        b.box(aluminium, .012, .98, .5, {float(side * .506), 1.06f, 0}, .003);
        for (int i = -6; i <= 6; ++i)
            b.box(aluminium, .06, .94, .007, {float(side * .54), 1.06f, float(i * .038)}, 0);
        box(.075, .03, .52, side * .54, 1.56, 0, .006);
    }
    for (unsigned i = 0; i < 3; ++i) {
        const double z = -.17 + i * .17, y = .44 - i * .02, x = .86 + i * .07;
        b.tube(rubber,
            {{.5, y, z},
                {.6, y, z},
                {.72 + i * .04, y - .06, z},
                {x - .02, .16, z + .02},
                {x, -.03, z + .02}},
            .04,
            8,
            false,
            .4);
        b.add(steel,
            geometry_.flatShaded(geometry_.cylinder(.055, .055, .05, 8)),
            {.515f, float(y), float(z)},
            {0, 0, float(pi / 2)});
        b.cylinder(steel, .06, .066, .03, {float(x), .015f, float(z + .02)}, 8);
    }
    b.tube(rubber,
        {{-.3, .35, back},
            {-.3, .33, back - .1},
            {-.34, .2, back - .2},
            {-.5, .165, back - .3},
            {-.9, .02, back - .36},
            {-1.5, .018, back - .2}},
        .022,
        6);
    b.box(dark, .3, .22, .1, {.2f, .75f, float(back - .05)}, .012);
    b.tube(rubber,
        {{.2, .86, back - .06}, {.2, 1.2, back - .04}, {-.1, 1.55, back - .03}, {-.3, 1.66, -.16}},
        .012,
        5);
    constexpr double towerX = -.3, towerZ = -.14, towerBase = top + .05, towerTop = 2.5;
    std::array<ProfilePoint, 3> corners;
    for (unsigned i = 0; i < 3; ++i)
        corners[i] = {
            towerX + std::cos(i * 2.094 + .52) * .085, towerZ + std::sin(i * 2.094 + .52) * .085};
    b.box(steel, .24, .012, .24, {float(towerX), float(towerBase + .006), float(towerZ)}, 0);
    for (unsigned i = 0; i < 3; ++i) {
        const auto& a = corners[i];
        const auto& c = corners[(i + 1) % 3];
        b.bar(steel,
            {float(a[0]), float(towerBase), float(a[1])},
            {float(a[0]), float(towerTop), float(a[1])},
            .011,
            6);
        constexpr unsigned steps = 5;
        const double step = (towerTop - towerBase) / steps;
        for (unsigned j = 0; j < steps; ++j) {
            b.bar(steel,
                {float(a[0]), float(towerBase + j * step), float(a[1])},
                {float(c[0]), float(towerBase + (j + 1) * step), float(c[1])},
                .005,
                4);
            b.bar(steel,
                {float(a[0]), float(towerBase + (j + 1) * step), float(a[1])},
                {float(c[0]), float(towerBase + (j + 1) * step), float(c[1])},
                .005,
                4);
        }
    }
    b.cylinder(steel, .11, .11, .014, {float(towerX), float(towerTop + .007), float(towerZ)}, 10);
    b.cylinder(dark, .05, .06, .1, {float(towerX), float(towerTop + .06), float(towerZ)}, 10);
    for (const auto antenna : {ProfilePoint{.4, 3.15}, ProfilePoint{.26, 2.72}}) {
        b.cylinder(dark, .016, .02, .07, {float(antenna[0]), float(top + .085), -.24f}, 8);
        b.cylinder(steel, .011, .011, .06, {float(antenna[0]), float(top + .15), -.24f}, 6);
        const core::Vec3 a{float(antenna[0]), float(top + .17), -.24f},
            c{float(antenna[0] + .02), float(antenna[1]), -.255f};
        b.along(dark, geometry_.cylinder(.0018, .005, core::length(c - a), 5), a, c);
    }
    b.cylinder(dark, .03, .03, .26, {.42f, float(top + .18), .18f}, 8);
    b.add(dark, geometry_.sphere(.03, 8, 4, pi * 2, 0, pi / 2), {.42f, float(top + .31), .18f});
    b.group(2);
    const ProfilePoint dish[] = {{0, 0},
        {.06, .006},
        {.12, .024},
        {.18, .054},
        {.215, .078},
        {.222, .078},
        {.185, .05},
        {.12, .016},
        {.06, -.003},
        {0, -.01}};
    auto antenna = geometry_.lathe(dish, std::size(dish), 18);
    SourceGeometryFactory::recomputeNormals(antenna);
    b.add(aluminium, std::move(antenna), {0, .3f, .02f}, {float(pi / 2 - .12), 0, 0});
    b.cylinder(aluminium, .022, .03, .2, {0, .1f, 0}, 8);
    b.box(aluminium, .07, .1, .06, {0, .26f, -.02f}, .01);
    for (const double angle : {.5, 2.6, 4.7})
        b.bar(aluminium,
            {float(std::cos(angle) * .2), float(.3 + std::sin(angle) * .2), .09f},
            {0, .325f, .25f},
            .0045,
            4);
    b.cylinder(aluminium, .022, .016, .05, {0, .325f, .25f}, 8, false, {float(pi / 2), 0, 0});
    b.group(0);
    b.box(dark, .9, .07, .03, {0, float(top - .06), float(front + .012)}, .008);
    b.add(emission, geometry_.plane(.84, .036), {0, float(top - .06), float(front + .0275)});
    for (unsigned i = 1; i < 6; ++i)
        b.box(dark,
            .008,
            .05,
            .006,
            {float(-.42 + i * .14), float(top - .06), float(front + .028)},
            0);
    b.box(dark, .6, .06, .03, {0, float(top - .06), float(back - .012)}, .008);
    b.add(emission,
        geometry_.plane(.54, .03),
        {0, float(top - .06), float(back - .0275)},
        {0, float(pi), 0});
    for (const double side : {-1., 1.}) {
        b.rotatedBox(dark,
            .03,
            1.2,
            .03,
            {float(side * .5), .86f, float(front)},
            {0, float(pi / 4), 0},
            .008);
        b.add(emission,
            geometry_.plane(.014, 1.14),
            {float(side * (.5 + .0152)), .86f, float(front + .0215)},
            {0, float(side * pi / 4), 0});
        b.add(emission,
            geometry_.plane(.014, .9),
            {float(side * .5715), 1.06f, .262f},
            {0, float(side * pi / 2), 0});
        b.box(dark, .03, .06, .46, {float(side * .587), float(top - .01), 0}, .008);
        b.add(emission,
            geometry_.plane(.4, .032),
            {float(side * .6025), float(top - .01), 0},
            {0, float(side * pi / 2), 0});
    }
    b.cylinder(dark, .028, .028, .02, {float(towerX + .2), float(top + .06), float(towerZ)}, 8);
    b.bar(steel,
        {float(towerX + .2), float(top + .06), float(towerZ)},
        {float(towerX + .2), 2.64f, float(towerZ)},
        .009,
        6);
    b.cylinder(emission, .045, .045, .1, {float(towerX + .2), 2.69f, float(towerZ)}, 10);
    for (const float y : {2.747f, 2.633f})
        b.cylinder(dark, .05, .05, .014, {float(towerX + .2), y, float(towerZ)}, 10);
    b.decal("rust_run", .14, {.5135f, .3f, .2f}, {0, float(pi / 2), 0}, .5);
    b.decal("grime_streak", .2, {-.2f, 1.2f, float(back - .001)}, {0, float(pi), 0}, .6);
    prop.colliders = {{{-.68f, 0, -.48f}, {.68f, .16f, .48f}, "concrete"},
        {{-.57f, .16f, -.32f}, {.57f, 1.67f, .33f}, "metal"},
        {{-.42f, 1.67f, -.26f}, {-.18f, 2.5f, -.02f}, "metal", {}, false, true}};
    return prop;
}

SourceProp SourcePropFactory::lightMast(const SourcePropOptions& options) const
{
    const PropMaterialBinding steel{"steel_galv"}, concrete{"concrete", true}, dark{"steel_dark"},
        emission{{}, false, false, {}, PropEmission{16769981, options.on ? 8. : .02}};
    SourceProp prop{"light_mast", {.5f, 14, .5f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    b.paintedBox(
        concrete, .8, .32, .8, {0, .16f, 0}, .03, [](double x, double y, double z) -> Color {
            const double c = .62 + .36 * smooth(0, .3, y) + .1 * noise(x * 5, z * 5);
            return {c, c, c * .97};
        });
    b.box(steel, .5, .03, .5, {0, .335f, 0}, .006);
    for (unsigned i = 0; i < 8; ++i) {
        const double angle = (i + .5) * pi / 4;
        const float x = float(std::cos(angle) * .215), z = float(std::sin(angle) * .215);
        b.cylinder(steel, .014, .014, .1, {x, .38f, z}, 6);
        b.add(steel, geometry_.flatShaded(geometry_.cylinder(.027, .027, .024, 6)), {x, .362f, z});
    }
    const auto radius = [](double y) {
        return .168 + (.07 - .168) * (y - .35) / (13.3 - .35);
    };
    for (const auto section :
        {MappedPoint{.35, 4.75, 0}, MappedPoint{4.6, 9.15, .007}, MappedPoint{9, 13.3, .014}})
        b.add(steel,
            geometry_.flatShaded(geometry_.cylinder(radius(section[1]) + section[2],
                radius(section[0]) + section[2],
                section[1] - section[0],
                8,
                true)),
            {0, float((section[0] + section[1]) / 2), 0},
            {0, float(pi / 8), 0});
    for (unsigned i = 0; i < 4; ++i) {
        const double angle = i * pi / 2;
        b.rotatedBox(steel,
            .012,
            .2,
            .12,
            {float(std::cos(angle) * .2), .45f, float(-std::sin(angle) * .2)},
            {0, float(angle + pi / 2), 0});
    }
    b.cylinder(steel, .2, .2, .02, {0, .36f, 0}, 8, false, {0, float(pi / 8), 0});
    b.cylinder(steel, .09, .09, .03, {0, 13.3f, 0}, 8, false, {0, float(pi / 8), 0});
    const float door = float(radius(1.05) * .924);
    b.box(steel, .13, .52, .012, {0, 1.05f, door + .005f}, .004);
    b.box(dark, .03, .045, .012, {.04f, 1.05f, door + .013f}, .003);
    b.decal("hazard_voltage", .09, {-.01f, 1.2f, door + .0125f});
    b.tube(dark, {{-.3, .3, .28}, {-.3, .52, .28}, {-.24, .72, .2}, {-.1, .8, .1}}, .024, 6);
    b.cylinder(dark, .034, .034, .03, {-.3f, .335f, .28f}, 8);
    for (const float z : {-.13f, .13f}) {
        b.bar(steel, {.1f, 3, z}, {.42f, 3, z}, .012);
        b.bar(steel, {.42f, 3, z}, {.42f, 3.09f, z}, .012, 6, true);
    }
    b.bar(steel, {.42f, 3, -.16f}, {.42f, 3, .16f}, .012, 6, true);
    b.cylinder(
        steel, radius(3) + .012, radius(3) + .012, .05, {0, 3, 0}, 8, false, {0, float(pi / 8), 0});
    unsigned rung = 0;
    for (double y = 3.45; y < 12.9; y += .38, ++rung) {
        const double side = rung % 2 ? 1 : -1;
        b.bar(steel,
            {0, float(y), float(side * radius(y) * .8)},
            {0, float(y), float(side * (radius(y) + .15))},
            .009,
            5,
            true);
    }
    constexpr float cross = 13.42f;
    b.box(steel, .1, .1, 1.9, {0, cross, 0}, .012);
    for (const float z : {-.55f, .55f}) {
        b.box(steel, .5, .07, .07, {0, cross + .085f, z}, .01);
        b.beam(steel,
            {0, 12.8f, z < 0 ? -.08f : .08f},
            {0, cross - .03f, z < 0 ? -.7f : .7f},
            .04,
            .04,
            0);
        for (const float side : {1.f, -1.f}) {
            b.push({side * .22f, cross - .14f, z}, {0, side > 0 ? 0.f : float(pi), 0});
            b.push({}, {0, 0, -.62f});
            b.box(dark, .1, .34, .46, {.09f, 0, 0}, .014);
            b.add(emission, geometry_.plane(.4, .28), {.1415f, 0, 0}, {0, float(pi / 2), 0});
            for (const float y : {-.156f, .156f})
                b.box(dark, .012, .018, .47, {.146f, y, 0}, 0);
            for (const float edge : {-.222f, .222f})
                b.box(dark, .012, .33, .018, {.146f, 0, edge}, 0);
            b.rotatedBox(dark, .09, .008, .48, {.17f, .175f, 0}, {0, 0, -.12f});
            for (int i = -3; i <= 3; ++i)
                b.box(dark, .045, .3, .008, {.02f, 0, float(i * .062)}, 0);
            b.pop();
            b.box(steel, .03, .05, .56, {.02f, -.02f, 0}, .004);
            for (const float edge : {-1.f, 1.f})
                b.rotatedBox(steel, .1, .05, .012, {.05f, -.02f, edge * .275f}, {0, 0, -.31f});
            b.pop();
        }
    }
    b.box(dark, .16, .2, .12, {0, 13.05f, -.14f}, .01);
    b.along(steel, geometry_.cylinder(.003, .012, .58, 5), {0, cross, 0}, {0, 14, 0});
    for (const float z : {-.55f, .55f})
        for (const float side : {-1.f, 1.f})
            prop.lamps.push_back(
                {{side * .34f, cross - .22f, z}, {side * .81f, -.58f, 0}, 16769981});
    prop.colliders = {{{-.4f, 0, -.4f}, {.4f, .32f, .4f}, "concrete"},
        {{-.17f, .32f, -.17f}, {.17f, 14, .17f}, "metal"}};
    return prop;
}

SourceProp SourcePropFactory::guardBooth(const SourcePropOptions& options) const
{
    if (!options.color.empty() && options.color != "white" && options.color != "grey"
        && options.color != "teal")
        throw core::DiagnosticError("JIMAO-BOOTH-COLOR");
    const PropMaterialBinding paint{cargoPaint(options.color, "white").material, true},
        dark{"steel_dark"}, steel{"steel_galv"}, glass{"glass", false, true}, wood{"wood_dark"},
        polymer{"polymer_black"};
    SourceProp prop{"guard_booth", {2.6f, 2.7f, 2.2f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    const double phase = options.seed * 1.3;
    const auto color = [&](double x, double y, double z) -> Color {
        const double c = (.9 + .14 * noise(x * 2 + phase, y * 2 + z))
            * (.6 + .4 * smooth(.1, .7, y)) * (1 - .25 * smooth(2.25, 2.45, y));
        return {c, c * .985, c * .96};
    };
    const auto box = [&](double w, double h, double d, double x, double y, double z, double bevel) {
        b.paintedBox(paint, w, h, d, {float(x), float(y), float(z)}, bevel, color);
    };
    constexpr double half = 1.3, depth = 1.1, bottom = .12, sill = 1, lintel = 2.08, top = 2.42,
                     doorLeft = .3, doorRight = 1.12;
    b.box(dark, 2.6, .12, 2.2, {0, .06f, 0}, .015);
    for (const float z : {-.7f, .7f})
        b.box(dark, 2.66, .06, .1, {0, .03f, z}, .01);
    for (const double side : {-1., 1.})
        for (const double end : {-1., 1.})
            box(.09,
                top - bottom,
                .09,
                side * (half - .045),
                (top + bottom) / 2,
                end * (depth - .045),
                .012);
    for (const double side : {1., -1.}) {
        const double z = side * (depth - .03), start = -half + .09,
                     end = side > 0 ? doorLeft - .04 : half - .09;
        box(end - start, sill - bottom, .05, (start + end) / 2, (sill + bottom) / 2, z, .006);
        box(end - start, .05, .075, (start + end) / 2, sill + .01, z + side * .005, .008);
        b.box(glass,
            end - start,
            lintel - sill - .03,
            .008,
            {float((start + end) / 2), float((sill + lintel) / 2 + .01), float(z)},
            0);
        const unsigned mullions = end - start > 1.6 ? 2 : 1;
        for (unsigned i = 1; i <= mullions; ++i)
            box(.04,
                lintel - sill,
                .05,
                start + (end - start) * i / (mullions + 1),
                (sill + lintel) / 2,
                z,
                .006);
        for (unsigned i = 1; i < 3; ++i)
            box(.006,
                sill - bottom - .04,
                .056,
                start + (end - start) * i / 3,
                (sill + bottom) / 2,
                z,
                0);
        box(2.42, top - lintel, .05, 0, (top + lintel) / 2, z, .006);
    }
    for (const double side : {-1., 1.}) {
        const double x = side * (half - .03);
        box(.05, sill - bottom, 2.02, x, (sill + bottom) / 2, 0, .006);
        box(.075, .05, 2.02, x + side * .005, sill + .01, 0, .008);
        b.box(glass,
            .008,
            lintel - sill - .03,
            2.02,
            {float(x), float((sill + lintel) / 2 + .01), 0},
            0);
        box(.05, lintel - sill, .04, x, (sill + lintel) / 2, 0, .006);
        box(.05, top - lintel, 2.02, x, (top + lintel) / 2, 0, .006);
    }
    constexpr double face = depth - .03, doorWidth = doorRight - doorLeft - .02,
                     doorCenter = (doorLeft + doorRight) / 2;
    box(.05, lintel - bottom, .07, doorLeft - .015, (lintel + bottom) / 2, face, .006);
    box(.05, lintel - bottom, .07, doorRight + .015, (lintel + bottom) / 2, face, .006);
    box(half - .09 - doorRight - .04,
        lintel - bottom,
        .05,
        (half - .09 + doorRight + .04) / 2,
        (lintel + bottom) / 2,
        face,
        .006);
    box(doorWidth, sill - bottom - .01, .04, doorCenter, (sill + bottom) / 2, face + .005, .006);
    box(doorWidth, .07, .04, doorCenter, lintel - .04, face + .005, .006);
    for (const double side : {-1., 1.})
        box(.07,
            lintel - sill,
            .04,
            doorCenter + side * (doorWidth / 2 - .035),
            (sill + lintel) / 2,
            face + .005,
            .006);
    b.box(glass,
        doorWidth - .12,
        lintel - sill - .08,
        .008,
        {float(doorCenter), float((sill + lintel) / 2 - .02), float(face + .005)},
        0);
    b.box(steel,
        doorWidth - .06,
        .22,
        .004,
        {float(doorCenter), float(bottom + .14), float(face + .027)},
        0);
    b.box(steel, .03, .14, .02, {float(doorLeft + .09), 1.05f, float(face + .035)}, .004);
    b.bar(steel,
        {float(doorLeft + .09), 1, float(face + .06)},
        {float(doorLeft + .2), 1, float(face + .06)},
        .009,
        6,
        true);
    for (const float y : {.4f, 1.75f})
        b.cylinder(steel, .012, .012, .1, {float(doorRight + .002), y, float(face + .03)}, 6);
    b.box(dark, .9, .03, .3, {float(doorCenter), .105f, float(depth + .15)}, .006);
    b.paintedBox(paint,
        2.96,
        .1,
        2.6,
        {0, float(top + .05), 0},
        .02,
        [&](double x, double, double z) -> Color {
            const double c = .72 + .2 * noise(x * 1.5, z * 1.5 + phase);
            return {c, c, c * .97};
        });
    b.box(dark, 2.9, .03, 2.54, {0, float(top + .112), 0}, .01);
    for (const double side : {-1., 1.})
        b.box(steel, 2.96, .06, .08, {0, float(top - .005), float(side * (depth + .23))}, .012);
    b.tube(steel,
        {{-half - .16, top - .03, depth + .23},
            {-half - .1, top - .2, depth + .1},
            {-half - .03, top - .4, depth + .03},
            {-half - .03, .2, depth + .03},
            {-half - .1, .06, depth + .1}},
        .03,
        6,
        false,
        .2);
    constexpr double ac = -half - .17;
    box(.3, .52, .78, ac, .62, -.25, .02);
    b.add(paint,
        geometry_.roundedPanel(.44, .44, 6),
        {float(ac - .151), .62f, -.14f},
        {0, float(-pi / 2), 0},
        {.06, .06, .06});
    for (int i = -3; i <= 3; ++i)
        b.box(dark,
            .006,
            .008,
            2 * std::sqrt(.22 * .22 - (i * .06) * (i * .06)),
            {float(ac - .154), float(.62 + i * .06), -.14f},
            0);
    b.cylinder(
        dark, .05, .05, .012, {float(ac - .156), .62f, -.14f}, 8, false, {0, 0, float(pi / 2)});
    for (const float z : {-.55f, .05f})
        b.beam(dark, {float(-half), .32f, z}, {float(ac - .1), .34f, z}, .03, .03, 0);
    b.tube({"rubber"},
        {{ac + .05, .86, .14},
            {ac + .06, 1, .2},
            {-half - .02, 1.25, .24},
            {-half - .02, 2.2, .24}},
        .014,
        5);
    b.add({"floor_epoxy"}, geometry_.plane(2.5, 2.1, true), {0, .122f, 0}, {float(-pi / 2), 0, 0});
    b.box(wood, .6, .04, 1.9, {float(-half + .4), .76f, 0}, .008);
    for (const float z : {-.85f, .85f})
        b.box(dark, .5, .64, .03, {float(-half + .4), .44f, z}, .005);
    b.rotatedBox(polymer, .05, .32, .5, {float(-half + .3), 1.02f, -.3f}, {0, .25f, 0}, .01);
    b.add({{}, false, false, {}, PropEmission{9418984, 1.6}},
        geometry_.plane(.45, .27),
        {float(-half + .327), 1.02f, -.307f},
        {0, float(pi / 2 + .25), 0});
    b.box(polymer, .05, .1, .06, {float(-half + .28), .83f, -.3f}, .008);
    b.box(polymer, .18, .015, .22, {float(-half + .28), .787f, -.3f}, .004);
    b.box(polymer, .14, .02, .42, {float(-half + .52), .79f, -.25f}, .004);
    b.rotatedBox(polymer, .46, .07, .46, {float(-half + 1), .5f, -.2f}, {0, .3f, 0}, .02);
    b.rotatedBox(polymer, .07, .55, .42, {float(-half + 1.22), .86f, -.13f}, {0, .3f, -.12f}, .02);
    b.cylinder(dark, .025, .025, .36, {float(-half + 1), .3f, -.2f}, 6);
    for (unsigned i = 0; i < 5; ++i) {
        const double angle = i * pi * .4;
        b.beam(dark,
            {float(-half + 1), .16f, -.2f},
            {float(-half + 1 + std::cos(angle) * .26), .14f, float(-.2 + std::sin(angle) * .26)},
            .03,
            .025,
            0);
    }
    b.box(dark, .2, .07, .1, {float(doorCenter), float(lintel + .19), float(depth + .03)}, .012);
    b.add({{}, false, false, {}, PropEmission{16767398, options.on ? 5. : .02}},
        geometry_.plane(.17, .05),
        {float(doorCenter), float(lintel + .152), float(depth + .035)},
        {float(pi / 2), 0, 0});
    b.label("门禁控制",
        {LabelFont::Stencil, LabelColor::Black, .2},
        .9,
        .1,
        {-.45f, float((top + lintel) / 2), float(depth - .003)});
    b.decal("berth4", .34, {float(half - .003), .56f, .3f}, {0, float(pi / 2), 0});
    b.decal("no_entry", .2, {float(doorCenter), .72f, float(face + .0265)});
    b.decal("grime_streak", .3, {-.6f, .55f, float(depth - .003)}, {}, .7);
    b.decal("rust_run", .25, {float(-half + .003), .6f, .55f}, {0, float(-pi / 2), 0}, .6);
    prop.lamps.push_back(
        {{float(doorCenter), float(lintel + .14), float(depth + .04)}, {0, -1, .2f}, 16767398});
    prop.colliders.push_back(
        {{float(-half), 0, float(-depth)}, {float(half), 2.54f, float(depth)}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::shelfRack(const SourcePropOptions& options) const
{
    if (options.seed < 0)
        throw core::DiagnosticError("JIMAO-SHELF-NEGATIVE-SEED");
    auto rng = propRandom(std::uint32_t(options.seed) + 21);
    const PropMaterialBinding blue{"paint_blue", true}, orange{"paint_orange"}, steel{"steel_galv"},
        wood{"wood_pallet"}, card{"cardboard"}, tape{"polymer_tan"}, polymer{"polymer_black"},
        wrap{"glass_dirty"}, dark{"steel_dark"};
    SourceProp prop{"shelf_rack", {2.7f, 4.2f, 1.1f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    constexpr double upright = 1.305, depth = .5, height = 4.2;
    for (const double side : {-1., 1.}) {
        for (const double end : {-1., 1.}) {
            b.paintedBox(blue,
                .09,
                height,
                .07,
                {float(side * upright), float(height / 2), float(end * depth)},
                .008,
                [](double, double y, double) -> Color {
                    const double c = .7 + .3 * smooth(0, .5, y);
                    return {c, c, c};
                });
            b.box(steel, .14, .01, .12, {float(side * upright), .005f, float(end * depth)}, 0);
            for (const double x : {-.05, .05})
                b.cylinder(steel,
                    .01,
                    .01,
                    .02,
                    {float(side * upright + x), .016f, float(end * depth)},
                    6);
            for (double y = .12; y < height - .05; y += .1)
                for (const double x : {-.022, .022})
                    b.add(blue,
                        geometry_.plane(.014, .034),
                        {float(side * upright + x), float(y), float(end * (depth + .0356))},
                        {0, end > 0 ? 0.f : float(pi), 0},
                        {.04, .04, .05});
        }
        const double stations[] = {.2, 1.1, 2, 2.9, 3.8};
        for (unsigned i = 0; i < std::size(stations); ++i) {
            const double y = stations[i];
            b.box(blue, .03, .03, 2 * depth - .07, {float(side * upright), float(y), 0}, 0);
            if (i + 1 < std::size(stations))
                b.beam(blue,
                    {float(side * upright), float(y), float(i % 2 ? depth - .04 : -depth + .04)},
                    {float(side * upright),
                        float(stations[i + 1]),
                        float(i % 2 ? -depth + .04 : depth - .04)},
                    .03,
                    .03,
                    0);
        }
        b.box(
            {"paint_yellow"}, .14, .4, .02, {float(side * upright), .2f, float(depth + .06)}, .006);
    }
    for (const double y : {1.45, 2.86}) {
        for (const double end : {-1., 1.}) {
            b.box(orange,
                2 * upright - .09,
                .12,
                .05,
                {0, float(y), float(end * (depth + .01))},
                .008);
            for (const double side : {-1., 1.})
                b.box(orange,
                    .012,
                    .2,
                    .065,
                    {float(side * (upright - .051)), float(y - .02), float(end * (depth + .005))},
                    0);
        }
        for (const float x : {-.85f, 0.f, .85f})
            b.box(steel, .04, .025, 2 * depth, {x, float(y + .045), 0}, 0);
        for (double z = -.45; z <= .451; z += .1)
            b.box(steel, 2 * upright - .1, .005, .005, {0, float(y + .062), float(z)}, 0);
        for (double x = -1.2; x <= 1.201; x += .2)
            b.box(steel, .005, .005, 2 * depth + .04, {float(x), float(y + .066), 0}, 0);
    }
    core::pmr::String label{"货位 ", &core::defaultCpuMemoryResource()};
    label += char('A' + options.seed % 6);
    label += '-';
    core::appendUnsigned(label, 10 + options.seed % 40);
    b.label(label,
        {LabelFont::Sans, LabelColor::Black, .1},
        .34,
        .07,
        {0, 1.45f, float(depth + .0365)});
    b.label("每层限重2000千克",
        {LabelFont::Sans, LabelColor::Black, .1},
        .5,
        .045,
        {.6f, 2.86f, float(depth + .0365)});
    const auto pallet = [&](double x, double y, double z) {
        for (int i = -2; i <= 2; ++i)
            b.box(wood,
                .14 + (i == 0 ? .02 : 0),
                .022,
                1,
                {float(x + i * .2525), float(y + .133), float(z)},
                0);
        for (int i = -1; i <= 1; ++i)
            b.box(wood, 1.15, .022, .1, {float(x), float(y + .111), float(z + i * .45)}, 0);
        for (int i = -1; i <= 1; ++i)
            for (int j = -1; j <= 1; ++j)
                b.box(wood,
                    .14,
                    .078,
                    .1,
                    {float(x + j * .505), float(y + .061), float(z + i * .45)},
                    0);
        for (int i = -1; i <= 1; ++i)
            b.box(wood, 1.15, .022, .1, {float(x), float(y + .011), float(z + i * .45)}, 0);
    };
    constexpr std::string_view styles[] = {
        "cartons", "wrapped", "drums", "cartons", "wrapped", "pallets", "none"};
    const double floors[] = {0, 1.518, 2.928};
    for (unsigned level = 0; level < 3; ++level)
        for (const double side : {-1., 1.}) {
            auto style = styles[unsigned(std::floor(rng.next() * std::size(styles)))];
            if (level == 2 && style == "drums")
                style = "wrapped";
            if (style == "none")
                continue;
            const double x = side * .615 + (rng.next() - .5) * .03, y = floors[level],
                         z = (rng.next() - .5) * .05, base = y + .144;
            pallet(x, y, z);
            if (style == "cartons") {
                const unsigned levels = 2 + unsigned(std::floor(rng.next() * 2));
                constexpr double step = .36;
                for (unsigned i = 0; i < levels; ++i)
                    for (const double sx : {-1., 1.})
                        for (const double sz : {-1., 1.}) {
                            if (i + 1 == levels && rng.next() < .25)
                                continue;
                            const double cx = x + sx * .272 + (rng.next() - .5) * .02,
                                         cz = z + sz * .237 + (rng.next() - .5) * .02,
                                         angle = (rng.next() - .5) * .05;
                            b.rotatedBox(card,
                                .53,
                                step - .006,
                                .46,
                                {float(cx), float(base + step * (i + .5)), float(cz)},
                                {0, float(angle), 0},
                                .008);
                            b.box(tape,
                                .535,
                                .002,
                                .05,
                                {float(x + sx * .272),
                                    float(base + step * (i + 1) - .004),
                                    float(z + sz * .237)},
                                0);
                        }
                for (const double dx : {-.3, .3})
                    for (const double sz : {1., -1.})
                        b.box(polymer,
                            .016,
                            levels * step + .004,
                            .002,
                            {float(x + dx), float(base + levels * step / 2), float(z + sz * .475)},
                            0);
            } else if (style == "wrapped") {
                const double h = .9 + rng.next() * .25;
                b.box(card, 1.08, h, .92, {float(x), float(base + h / 2), float(z)}, .012);
                b.box(wrap,
                    1.1,
                    h + .012,
                    .94,
                    {float(x), float(base + h / 2 + .002), float(z)},
                    .03);
                for (const double sx : {-1., 1.})
                    for (const double sz : {-1., 1.})
                        b.box(card,
                            .05,
                            h * .96,
                            .05,
                            {float(x + sx * .535), float(base + h / 2), float(z + sz * .455)},
                            .004);
                core::pmr::String batch{"批次 ", &core::defaultCpuMemoryResource()};
                core::appendUnsigned(batch, 1000 + unsigned(std::floor(rng.next() * 8999)));
                b.label(batch,
                    {LabelFont::Sans, LabelColor::Black, .1},
                    .3,
                    .06,
                    {float(x + .2), float(base + h * .7), float(z + .474)});
            } else if (style == "drums") {
                for (const double sx : {-1., 1.})
                    for (const double sz : {-1., 1.}) {
                        const double cx = x + sx * .285, cz = z + sz * .24;
                        const PropMaterialBinding drum{
                            rng.next() < .3 ? "paint_red" : "plastic_blue"};
                        b.cylinder(drum,
                            .225,
                            .225,
                            .86,
                            {float(cx), float(base + .43), float(cz)},
                            14,
                            true);
                        for (const double y : {.29, .58})
                            b.cylinder(drum,
                                .233,
                                .233,
                                .022,
                                {float(cx), float(base + y), float(cz)},
                                14,
                                true);
                        for (const double y : {.85, .01})
                            b.cylinder(drum,
                                .232,
                                .232,
                                .02,
                                {float(cx), float(base + y), float(cz)},
                                14,
                                true);
                        b.add(dark,
                            geometry_.roundedPanel(.44, .44, 4),
                            {float(cx), float(base + .845), float(cz)},
                            {float(-pi / 2), 0, 0});
                        b.cylinder(dark,
                            .03,
                            .03,
                            .02,
                            {float(cx + .13), float(base + .855), float(cz)},
                            6);
                    }
                for (const double sz : {1., -1.})
                    b.box(polymer,
                        1.04,
                        .03,
                        .002,
                        {float(x), float(base + .6), float(z + sz * .468)},
                        0);
            } else if (style == "pallets") {
                const unsigned count = 2 + unsigned(std::floor(rng.next() * 4));
                for (unsigned i = 0; i < count; ++i) {
                    const double px = x + (rng.next() - .5) * .04, pz = z + (rng.next() - .5) * .04;
                    pallet(px, base + i * .146, pz);
                }
            }
        }
    prop.colliders.push_back({{-1.35f, 0, -.55f}, {1.35f, 4.2f, .55f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::reeferUnit(const SourcePropOptions& options) const
{
    const PropMaterialBinding white{"paint_white", true}, dark{"steel_dark"}, steel{"steel_galv"},
        grey{"paint_grey"}, brass{"brass"}, rubber{"rubber"}, aluminium{"aluminium"};
    SourceProp prop{"reefer_unit", {.5f, 2.3f, 2.3f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    if (!options.flip)
        b.push({}, {0, float(pi), 0});
    const double phase = options.seed * 2.3;
    const auto color = [&](double, double y, double z) -> Color {
        const double c = (.86 + .18 * noise(z * 2 + phase, y * 2)) * (.62 + .38 * smooth(0, .6, y));
        return {c, c * .985, c * .955};
    };
    const auto box = [&](double w,
                         double h,
                         double d,
                         double x,
                         double y,
                         double z,
                         double bevel,
                         core::Vec3 r = {}) {
        b.paintedBox(white, w, h, d, {float(x), float(y), float(z)}, bevel, color, r);
    };
    constexpr double face = .13;
    const Color inset{.05, .05, .055};
    box(.38, 2.3, 2.3, -.06, 1.15, 0, .012);
    for (const double side : {-1., 1.})
        box(.12, 2.3, .09, .19, 1.15, side * 1.105, .012);
    box(.12, .09, 2.12, .19, 2.255, 0, .012);
    box(.12, .1, 2.12, .19, .05, 0, .012);
    box(.1, .06, 2.12, .18, 1.42, 0, .01);
    box(.1, .06, 2.12, .18, .9, 0, .01);
    for (const float y : {.3f, .9f, 1.5f, 2.1f})
        for (const float side : {-1.f, 1.f})
            b.cylinder(steel,
                .014,
                .014,
                .012,
                {.255f, y, side * 1.105f},
                6,
                false,
                {0, 0, float(pi / 2)});
    for (const float z : {-.8f, -.3f, .3f, .8f})
        for (const float y : {.05f, 2.255f})
            b.cylinder(steel, .014, .014, .012, {.255f, y, z}, 6, false, {0, 0, float(pi / 2)});
    for (const double side : {-1., 1.}) {
        const double z = side * .53, y = 1.83;
        b.add(white,
            geometry_.roundedPanel(.66, .66, 6),
            {float(face + .004), float(y), float(z)},
            {0, float(pi / 2), 0},
            inset);
        // Both open rings use the same weathered paint as the chassis.
        b.cylinder(white,
            .335,
            .345,
            .1,
            {float(face + .05), float(y), float(z)},
            20,
            true,
            {0, 0, float(pi / 2)},
            color);
        b.cylinder(white,
            .36,
            .36,
            .014,
            {float(face + .006), float(y), float(z)},
            20,
            true,
            {0, 0, float(pi / 2)},
            color);
        for (unsigned i = 0; i < 3; ++i)
            b.rotatedBox(dark,
                .012,
                .6,
                .12,
                {float(face + .04), float(y), float(z)},
                {float(i * pi / 3 + side * .4), .5f, 0});
        b.cylinder(dark,
            .07,
            .07,
            .06,
            {float(face + .05), float(y), float(z)},
            10,
            false,
            {0, 0, float(pi / 2)});
        for (unsigned i = 0; i < 8; ++i)
            b.rotatedBox(steel,
                .005,
                .66,
                .005,
                {float(face + .098), float(y), float(z)},
                {float(i * pi / 4), 0, 0});
        for (const double radius : {.12, .22, .32})
            b.cylinder(steel,
                radius,
                radius,
                .006,
                {float(face + .1), float(y), float(z)},
                20,
                true,
                {0, 0, float(pi / 2)});
    }
    b.label("几猫船用制冷",
        {LabelFont::Sans, LabelColor::Black, .2},
        1.2,
        .05,
        {.2505f, 2.255f, 0},
        {0, float(pi / 2), 0});
    for (const double side : {-1., 1.}) {
        b.add(white,
            geometry_.plane(.98, .44),
            {float(face + .004), 1.16f, float(side * .53)},
            {0, float(pi / 2), 0},
            inset);
        for (unsigned i = 0; i < 9; ++i)
            box(.06, .006, .98, face + .035, .965 + i * .049, side * .53, 0, {0, 0, -.75f});
        box(.05, .46, .03, face + .03, 1.16, side * .53, .005);
    }
    b.add(white,
        geometry_.plane(1, .76),
        {float(face + .004), .49f, -.53f},
        {0, float(pi / 2), 0},
        inset);
    b.cylinder(
        dark, .15, .15, .46, {float(face + .1), .36f, -.58f}, 14, true, {float(pi / 2), 0, 0});
    for (const double side : {-1., 1.})
        b.add(dark,
            geometry_.sphere(.15, 14, 6),
            {float(face + .1), .36f, float(-.58 + side * .23)},
            {},
            {1, 1, 1},
            {1, 1, .45f});
    b.box(dark, .26, .03, .5, {float(face + .1), .19f, -.58f}, .006);
    b.cylinder(aluminium, .07, .07, .4, {float(face + .07), .5f, -.17f}, 10);
    b.tube(brass,
        {{face + .1, .5, -.5},
            {face + .1, .68, -.5},
            {face + .08, .78, -.4},
            {face + .08, .8, -.2},
            {face + .07, .72, -.17}},
        .012,
        6);
    b.tube(brass,
        {{face + .12, .42, -.36},
            {face + .14, .6, -.33},
            {face + .1, .84, -.34},
            {face + .06, .88, -.6},
            {face + .03, .88, -.9}},
        .009,
        6);
    b.tube(brass,
        {{face + .1, .36, -.82},
            {face + .1, .36, -.93},
            {face + .06, .6, -.96},
            {face + .04, .86, -.96}},
        .012,
        6);
    b.box({"paint_red"}, .04, .05, .05, {float(face + .12), .6f, -.33f}, .008);
    constexpr double panel = .55;
    b.box(grey, .11, .56, .74, {float(face + .055), .5f, float(panel)}, .012);
    b.box(grey, .012, .5, .68, {float(face + .114), .5f, float(panel)}, .004);
    b.add(dark,
        geometry_.plane(.26, .11),
        {float(face + .1215), .66f, float(panel - .1)},
        {0, float(pi / 2), 0});
    b.add({{}, false, false, {}, PropEmission{16757850, 2.4}},
        geometry_.plane(.15, .05),
        {float(face + .122), .665f, float(panel - .06)},
        {0, float(pi / 2), 0});
    b.add({{}, false, false, {}, PropEmission{5832570, 3}},
        geometry_.plane(.014, .014),
        {float(face + .122), .66f, float(panel - .2)},
        {0, float(pi / 2), 0});
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 2; ++j)
            b.box(dark,
                .008,
                .03,
                .03,
                {float(face + .122), float(.5 - j * .045), float(panel - .04 - i * .045)},
                .003);
    b.box({"paint_red"}, .03, .09, .03, {float(face + .13), .42f, float(panel + .22)}, .006);
    b.cylinder(steel, .012, .012, .1, {float(face + .124), .5f, float(panel + .325)}, 6);
    b.decal("hazard_voltage",
        .11,
        {float(face + .1215), .64f, float(panel + .2)},
        {0, float(pi / 2), 0});
    b.tube(rubber,
        {{face + .06, .78, panel + .2},
            {face + .06, .95, panel + .25},
            {face + .05, 1.4, panel + .5},
            {face + .05, 1.5, panel}},
        .012,
        5);
    b.tube(rubber,
        {{face + .06, .78, panel - .2}, {face + .06, .92, panel - .3}, {face + .05, .93, -.1}},
        .01,
        5);
    b.cylinder(steel, .022, .022, .04, {float(face + .06), .2f, float(panel + .2)}, 8);
    b.tube(rubber,
        {{face + .06, .2, panel + .2},
            {face + .08, .12, panel + .1},
            {face + .1, .16, panel - .15},
            {face + .1, .2, panel - .3},
            {face + .1, .13, panel - .36},
            {face + .09, .12, panel - .1},
            {face + .09, .14, panel + .05}},
        .016,
        6);
    b.box({"paint_blue"}, .07, .07, .12, {float(face + .09), .14f, float(panel + .1)}, .015);
    b.decal("grime_streak", .08, {.2512f, .5f, -1.105f}, {0, float(pi / 2), 0}, .8);
    if (!options.flip)
        b.pop();
    prop.colliders.push_back({{-.25f, 0, -1.15f}, {.25f, 2.3f, 1.15f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::signPost(const SourcePropOptions& options) const
{
    constexpr std::string_view signs[] = {
        "hazard_general", "no_entry", "hazard_voltage", "berth4", "arrow", "hazard_flammable"};
    constexpr std::string_view texts[] = {
        "仅限授权人员", "禁止行人通行", "请穿反光服并佩戴安全帽", "自动作业车辆", "请勿靠近"};
    const auto seed = options.seed;
    if (seed < 0)
        throw core::DiagnosticError("JIMAO-SIGN-NEGATIVE-SEED");
    std::string_view sign = signs[seed % std::size(signs)];
    for (const auto value : signs)
        if (options.sign == value)
            sign = value;
    if (!options.sign.empty() && options.sign != sign)
        throw core::DiagnosticError("JIMAO-SIGN-UNKNOWN-DECAL");
    const PropMaterialBinding steel{"steel_galv"}, aluminium{"aluminium"}, white{"paint_white"},
        yellow{"paint_yellow"};
    SourceProp prop{"sign_post", {.6f, 2.4f, .08f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    b.box({"concrete"}, .3, .07, .3, {0, .03f, 0}, .015);
    b.box(steel, .05, 2.38, .05, {0, 1.2f, 0}, .006);
    b.box(steel, .058, .012, .058, {0, 2.395f, 0}, .004);
    b.box(steel, .13, .012, .13, {0, .07f, 0}, .003);
    b.push({}, {0, 0, float(((seed % 5) - 2) * .006)});
    b.box(aluminium, .6, .6, .004, {0, 2.02f, .031f}, .0015);
    b.box(sign.starts_with("hazard") ? yellow : white, .58, .58, .002, {0, 2.02f, .034f}, .0008);
    b.decal(sign, .5, {0, 2.02f, .0362f}, {}, .5);
    b.box(aluminium, .6, .22, .004, {0, 1.56f, .031f}, .0015);
    b.box(white, .58, .2, .002, {0, 1.56f, .034f}, .0008);
    b.label(options.text.empty() ? texts[seed % std::size(texts)] : options.text,
        {LabelFont::Sans, LabelColor::Black, .15},
        .52,
        .07,
        {0, 1.56f, .0362f});
    for (const float y : {1.85f, 2.2f, 1.56f}) {
        b.box(steel, .5, .03, .012, {0, y, .024f}, 0);
        b.box(steel, .09, .04, .07, {0, y, -.002f}, .004);
    }
    for (const auto point : {ProfilePoint{-.26, 2.28},
             ProfilePoint{.26, 2.28},
             ProfilePoint{-.26, 1.76},
             ProfilePoint{.26, 1.76}})
        b.cylinder(steel,
            .008,
            .008,
            .004,
            {float(point[0]), float(point[1]), .0365f},
            6,
            false,
            {float(pi / 2), 0, 0});
    b.pop();
    prop.colliders = {{{-.03f, 0, -.03f}, {.03f, 2.4f, .03f}, "metal"},
        {{-.3f, 1.44f, .02f}, {.3f, 2.33f, .04f}, "metal", {}, false, true}};
    return prop;
}

SourceProp SourcePropFactory::gateArm(const SourcePropOptions& options) const
{
    if (!std::isfinite(options.openness))
        throw core::DiagnosticError("JIMAO-GATE-OPEN-NONFINITE");
    const double open = std::clamp(options.openness, 0., 1.);
    const PropMaterialBinding orange{"paint_orange", true}, white{"paint_white"}, red{"paint_red"},
        dark{"steel_dark"}, steel{"steel_galv"}, yellow{"paint_yellow"};
    SourceProp prop{"gate_arm", {5, 1.1f, .3f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    constexpr float pivot = -2.31f, height = .92f, post = 2.4f;
    b.box({"concrete"}, .5, .06, .46, {pivot, .03f, 0}, .015);
    b.paintedBox(orange, .36, 1, .3, {pivot, .56f, 0}, .02, [](double, double y, double) -> Color {
        const double c = .6 + .4 * smooth(.05, .5, y);
        return {c, c, c};
    });
    b.box(dark, .4, .04, .34, {pivot, 1.075f, 0}, .012);
    b.box(orange, .3, .6, .012, {pivot, .5f, .151f}, .004, {.9, .9, .9});
    b.cylinder(steel, .012, .012, .016, {pivot + .1f, .5f, .16f}, 6, false, {float(pi / 2), 0, 0});
    b.decal("hazard_general", .14, {pivot, .9f, .153f});
    b.decal("caution_stripes", .34, {pivot, .12f, .153f}, {}, .08);
    b.cylinder(dark, .03, .03, .05, {pivot, 1.12f, 0}, 8);
    b.cylinder({{}, false, false, {}, PropEmission{16734750, 2.2}},
        .026,
        .026,
        .045,
        {pivot, 1.165f, 0},
        8);
    b.push({pivot, height, 0}, {0, 0, float(open * 1.48)});
    b.cylinder(dark, .075, .075, .36, {}, 10, false, {float(pi / 2), 0, 0});
    for (const float side : {-1.f, 1.f})
        b.box(dark, .62, .11, .012, {.05f, 0, side * .175f}, .004);
    b.box(dark, .3, .16, .3, {-.33f, -.02f, 0}, .02);
    constexpr double length = 4.62, start = .12, segment = length / 9;
    for (unsigned i = 0; i < 9; ++i)
        b.box(i % 2 ? white : red,
            segment + .001,
            .1 - i * .003,
            .05,
            {float(start + segment * (i + .5)), 0, 0},
            .008);
    b.box(dark, .03, .11, .06, {float(start + length + .012), 0, 0}, .008);
    b.box({{}, false, false, {}, PropEmission{16722450, 1.5}},
        .05,
        .03,
        .054,
        {float(start + length - .5), .058f, 0},
        0);
    b.pop();
    b.box({"concrete"}, .3, .05, .3, {post, .025f, 0}, .012);
    b.cylinder(yellow, .04, .04, .8, {post, .45f, 0}, 8);
    b.box(yellow, .14, .02, .16, {post, .855f, 0}, .005);
    for (const float side : {-1.f, 1.f})
        b.box(yellow, .14, .14, .014, {post, .93f, side * .073f}, .004);
    b.cylinder(steel, .07, .07, .01, {post, .055f, 0}, 8);
    prop.colliders = {{{pivot - .2f, 0, -.17f}, {pivot + .2f, 1.1f, .17f}, "metal"},
        {{post - .07f, 0, -.08f}, {post + .07f, 1, .08f}, "metal"}};
    if (open < .5)
        prop.colliders.push_back(
            {{pivot, height - .07f, -.04f}, {post, height + .07f, .04f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::floodlightStand(const SourcePropOptions& options) const
{
    auto rng = propRandom(std::uint32_t(options.seed) + 3);
    const PropMaterialBinding yellow{"paint_yellow"}, dark{"steel_dark"}, aluminium{"aluminium"},
        rubber{"rubber"},
        emission{{}, false, false, {}, PropEmission{16773596, options.on ? 10. : .02}};
    SourceProp prop{"floodlight_stand", {1, 2.2f, 1}};
    PropBuilder b(prop, geometry_, maximumParts_);
    b.cylinder(aluminium, .021, .021, 1.1, {0, .75f, 0}, 8, true);
    b.cylinder(aluminium, .016, .016, .9, {0, 1.6f, 0}, 8, true);
    b.cylinder(dark, .03, .03, .06, {0, 1.3f, 0}, 8);
    b.bar(dark, {.03f, 1.3f, 0}, {.085f, 1.3f, 0}, .008, 6, true);
    b.box(dark, .02, .03, .05, {.09f, 1.3f, 0}, .005);
    b.cylinder(dark, .032, .032, .07, {0, .82f, 0}, 8);
    b.cylinder(dark, .03, .03, .05, {0, .36f, 0}, 8);
    for (unsigned i = 0; i < 3; ++i) {
        const double angle = i * pi * 2 / 3 + .5;
        const float x = float(std::cos(angle)), z = float(std::sin(angle));
        b.bar(aluminium, {x * .035f, .82f, z * .035f}, {x * .5f, .025f, z * .5f}, .013, 6);
        b.bar(aluminium, {x * .03f, .36f, z * .03f}, {x * .3f, .37f, z * .3f}, .008, 5);
        b.add(rubber, geometry_.sphere(.028, 8, 5), {x * .5f, .02f, z * .5f});
    }
    b.box(dark, .05, .04, .72, {0, 2.03f, 0}, .008);
    for (const float side : {-1.f, 1.f}) {
        b.push({.03f, 2.03f, side * .2f}, {0, side * -.12f, 0});
        b.push({}, {0, 0, -.22f});
        b.box(yellow, .075, .24, .32, {.06f, .02f, 0}, .012);
        b.add(emission, geometry_.plane(.28, .2), {.0985f, .02f, 0}, {0, float(pi / 2), 0});
        for (const float z : {-.157f, .157f})
            b.box(dark, .012, .25, .012, {.1f, .02f, z}, 0);
        for (const float y : {.143f, -.103f})
            b.box(dark, .012, .012, .33, {.1f, y, 0}, 0);
        for (int i = -3; i <= 3; ++i)
            b.box(dark, .035, .2, .006, {.008f, .02f, float(i * .043)}, 0);
        b.tube(yellow, {{.05, .14, -.1}, {.05, .2, -.06}, {.05, .2, .06}, {.05, .14, .1}}, .008, 5);
        b.pop();
        b.pop();
    }
    const double angle = rng.next() * pi * 2, x = std::cos(angle), z = std::sin(angle);
    b.tube(rubber,
        {{0, 2, .03},
            {-.03, 1.7, .04},
            {.035, 1.25, .02},
            {-.03, .9, .03},
            {.05, .5, .06},
            {.12, .08, .1},
            {.25, .012, .16},
            {.3 + x * .3, .012, .2 + z * .3},
            {.2 + x * .75 - z * .2, .012, .1 + z * .75 + x * .2},
            {x * 1.2, .012, z * 1.2}},
        .011,
        5);
    b.rotatedBox(yellow,
        .09,
        .05,
        .06,
        {float(x * 1.24), .026f, float(z * 1.24)},
        {0, float(-angle), 0},
        .01);
    prop.lamps.push_back({{.14f, 2.03f, 0}, {.976f, -.218f, 0}, 16773596});
    prop.colliders.push_back({{-.12f, 0, -.12f}, {.12f, 2.2f, .12f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::container(
    std::string_view name, const SourcePropOptions& options) const
{
    if (!std::isfinite(options.doors) || !std::isfinite(options.wear))
        throw core::DiagnosticError("JIMAO-CONTAINER-OPTIONS");
    const auto absolute =
                   std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed),
               seed = absolute % 6;
    const double doors = std::floor(std::clamp(options.doors, 0., 1.) * 10 + .5) / 10,
                 wear = std::floor(std::clamp(options.wear, 0., 1.) * 2 + .5) / 2;
    constexpr std::string_view palette[] = {
        "red", "blue", "green", "yellow", "orange", "white", "grey", "teal"};
    std::string_view color = options.color;
    if (color.empty())
        color = options.seedSpecified ? palette[(std::uint64_t(absolute) * 7 + 3) % 8]
            : name == "container20"   ? "red"
            : name == "container40"   ? "blue"
                                      : "green";
    bool valid = false;
    for (const auto item : palette)
        if (item == color)
            valid = true;
    if (!valid)
        throw core::DiagnosticError("JIMAO-CONTAINER-COLOR");
    const auto paint = cargoPaint(color, "red");
    const PropMaterialBinding body{paint.material, true}, steel{"steel_galv"}, wood{"wood_pallet"};
    const double length = name == "container20" ? 6.06 : 12.19,
                 height = name == "container40hc" ? 2.9 : 2.59, half = length / 2,
                 halfWidth = 2.438 / 2, side = halfWidth - .012, start = -half + .085,
                 end = half - .135, floor = .167, ceiling = height - .06;
    SourceProp prop{name, {float(length), float(height), 2.44f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    auto rng = propRandom(1000 + seed * 77 + unsigned(name.size()) * 13);
    core::pmr::Vector<ContainerDent> dents{&core::defaultCpuMemoryResource()};
    dents.reserve(12);
    const auto dentCount = unsigned(std::floor((1 + rng.next() * 2.4) * (.4 + wear) + .5));
    for (unsigned i = 0; i < dentCount; ++i) {
        const int side = rng.next() < .5 ? 1 : -1;
        double x = 0;
        unsigned attempts = 0;
        bool retry = false;
        do {
            x = (rng.next() * 2 - 1) * (half - .9);
            ++attempts;
            retry = false;
            if (attempts < 8)
                for (const auto interval :
                    {ProfilePoint{-half * .75, -half * .05}, ProfilePoint{half - 2.2, half}})
                    if (x > interval[0] - .4 && x < interval[1] + .4 && rng.next() < .9) {
                        retry = true;
                        break;
                    }
        } while (retry);
        const double y = .45 + rng.next() * 1.3, radius = .22 + rng.next() * .3,
                     depth = .025 + rng.next() * .04;
        dents.push_back({side, side * x, y, radius, depth});
    }

    struct Streak {
        int side;
        double x, width, strength;
    };

    core::pmr::Vector<Streak> streaks{&core::defaultCpuMemoryResource()};
    const auto streakCount =
        unsigned(std::floor((length / 2.2) * (.5 + wear) * (.6 + rng.next()) + .5));
    streaks.reserve(streakCount * 2);
    for (unsigned i = 0; i < streakCount * 2; ++i) {
        const double x = (rng.next() * 2 - 1) * (half - .3), width = .05 + rng.next() * .12,
                     strength = .4 + rng.next() * .6;
        streaks.push_back({i % 2 ? 1 : -1, x, width, strength});
    }
    const double phase = seed * 9.7;
    const auto bodyColor = [&](double x, double y, double z) -> Color {
        double shade = 1 + (noise(x * .9 + phase, y * 1.7 + z * .4) - .5) * .16 * (.5 + wear);
        shade *= .94 + .06 * noise(x * 6.1 + z * 3.3, y * 5 + phase);
        const double weight = std::min(
            1., smooth(.62, .02, y) * (.45 + .5 * wear) * (.75 + .5 * noise(x * 2.3 + z, phase)));
        return mix({shade, shade, shade}, {.5 * shade, .44 * shade, .38 * shade}, weight);
    };
    const auto dent = [&](double x, double y, int side) {
        double value = 0;
        for (const auto& d : dents)
            value += d.displacement(x, y, side);
        return value;
    };
    const auto addBox = [&](PropMaterialBinding material,
                            double w,
                            double h,
                            double d,
                            core::Vec3 p,
                            double bevel,
                            std::optional<Color> color = {},
                            core::Vec3 rotation = {}) {
        auto mesh = bevel == 0 ? geometry_.box(w, h, d) : geometry_.chamferBox(w, h, d, bevel);
        if (material.vertexColors && !color)
            b.add(material, std::move(mesh), p, rotation, {1, 1, 1}, bodyColor);
        else
            b.add(material, std::move(mesh), p, rotation, color ? *color : Color{1, 1, 1});
    };
    const auto plane = [&](double w, double h, core::Vec3 p, core::Vec3 r, Color color) {
        b.add(body, geometry_.plane(w, h), p, r, color);
    };
    constexpr Color black{.035, .035, .04};
    for (int x : {-1, 1})
        for (unsigned top : {0u, 1u})
            for (int z : {-1, 1}) {
                const double px = x * (half - .178 / 2), py = top ? height - .118 / 2 : .118 / 2,
                             pz = z * (halfWidth - .162 / 2);
                addBox(body, .178, .118, .162, {float(px), float(py), float(pz)}, .012);
                b.add(body,
                    geometry_.roundedPanel(.078, .052, 3),
                    {float(px), float(py), float(z * (halfWidth + .0012))},
                    {0, z > 0 ? 0.f : float(pi), 0},
                    black);
                b.add(body,
                    geometry_.roundedPanel(.064, .05, 3),
                    {float(x * (half + .0012)), float(py), float(pz)},
                    {0, float(x * pi / 2), 0},
                    black);
                if (top)
                    b.add(body,
                        geometry_.roundedPanel(.124, .064, 3),
                        {float(px), float(height + .0012), float(pz)},
                        {float(-pi / 2), 0, 0},
                        black);
            }
    for (int sign : {-1, 1}) {
        addBox(body,
            .085,
            height - 2 * .118 + .01,
            .15,
            {float(-half + .0465), float(height / 2), float(sign * (halfWidth - .079))},
            .014);
        addBox(body,
            .14,
            height - 2 * .118 + .01,
            .056,
            {float(half - .074), float(height / 2), float(sign * (halfWidth - .032))},
            .012);
        addBox(body,
            length - .2,
            .062,
            .062,
            {-.02f, float(height - .031), float(sign * (halfWidth - .035))},
            .008);
        addBox(
            body, length - .2, .158, .05, {-.02f, .091f, float(sign * (halfWidth - .029))}, .008);
    }
    addBox(body, .062, .062, 2.438 - .2, {float(-half + .035), float(height - .031), 0}, .008);
    addBox(body, .05, .158, 2.438 - .2, {float(-half + .029), .091f, 0}, .008);
    addBox(body, .13, .12, 2.438 - .12, {float(half - .072), float(height - .06), 0}, .01);
    addBox(body, .13, .158, 2.438 - .12, {float(half - .072), .091f, 0}, .01);
    addBox(body,
        .03,
        .012,
        2.438 - .4,
        {float(half - .012), float(height - .125), 0},
        .003,
        {},
        {0, 0, -.5f});
    if (name == "container20")
        for (int sign : {-1, 1})
            for (double x : {-1.025, 1.025}) {
                plane(.36,
                    .112,
                    {float(x), .075f, float(sign * (halfWidth - .0035))},
                    {0, sign > 0 ? 0.f : float(pi), 0},
                    black);
                addBox(body,
                    .46,
                    .018,
                    .012,
                    {float(x), .142f, float(sign * (halfWidth - .002))},
                    .003);
                for (int j : {-1, 1})
                    addBox(body,
                        .018,
                        .13,
                        .01,
                        {float(x + j * .19), .078f, float(sign * (halfWidth - .003))},
                        .003);
            }
    const auto wallProfile =
        geometry_.corrugatedProfile(start, end, .278, .036, .072, .068, start + .02);
    LoftOptions centered;
    centered.hasCenter = true;
    centered.center = {0, height / 2, 0};
    const double wallStations[] = {floor, .44, 1.25, height - .5, ceiling};
    for (int sign : {-1, 1}) {
        auto mesh = mappedLoft(
            geometry_,
            wallProfile,
            wallStations,
            [&](double x, double relief, double y) -> MappedPoint {
                return {x, y, sign * (side + relief - dent(x, y, sign))};
            },
            centered);
        SourceGeometryFactory::recomputeNormals(mesh);
        b.addRaw(body, std::move(mesh), [&](double x, double y, double z) -> Color {
            auto value = bodyColor(x, y, z);
            const double valley = smooth(.008, .034, side - std::abs(z));
            value = {value[0] * (1 - .17 * valley),
                value[1] * (1 - .18 * valley),
                value[2] * (1 - .18 * valley)};
            const double roof = smooth(height - .75, ceiling, y);
            if (roof > 0)
                for (const auto& streak : streaks)
                    if (streak.side == sign) {
                        const double t = std::abs(x - streak.x) / streak.width;
                        if (t < 1)
                            value = mix(value,
                                {value[0] * .62, value[1] * .38, value[2] * .24},
                                roof * roof * streak.strength * (1 - t * t) * (.45 + .55 * wear));
                    }
            const double deformation = dent(x, y, sign);
            if (deformation > .004)
                value = mix(value,
                    {value[0] * .66, value[1] * .46, value[2] * .36},
                    std::min(.8, deformation * 22));
            return value;
        });
    }
    for (int sign : {-1, 1})
        for (unsigned i = 0; i < (length > 7 ? 2u : 1u); ++i) {
            const int mirror = length > 7 ? (i == 0 ? -1 : 1) : 1;
            const double x = sign * mirror * (half - .62), y = height - .165;
            addBox(body, .24, .1, .03, {float(x), float(y), float(sign * (side - .004))}, .008);
            for (int row = -1; row <= 1; ++row)
                plane(.18,
                    .012,
                    {float(x), float(y + row * .026), float(sign * (side + .0116))},
                    {0, sign > 0 ? 0.f : float(pi), 0},
                    black);
        }
    {
        const auto profile = geometry_.corrugatedProfile(
            -halfWidth + .155, halfWidth - .155, .25, .042, .07, .06, -halfWidth + .185);
        const double stations[] = {floor, 1.25, ceiling};
        b.addRaw(body,
            mappedLoft(
                geometry_,
                profile,
                stations,
                [&](double z, double relief, double y) -> MappedPoint {
                    return {-(half - .014 + relief), y, z};
                },
                centered),
            [&](double x, double y, double z) -> Color {
                const auto value = bodyColor(x, y, z);
                const double t = smooth(.008, .038, x + (half - .014));
                return {
                    value[0] * (1 - .17 * t), value[1] * (1 - .18 * t), value[2] * (1 - .18 * t)};
            });
    }
    {
        const auto profile =
            geometry_.corrugatedProfile(-half + .07, half - .13, .209, .02, .09, .03, -half + .1);
        const std::array<double, 3> stations = {-(halfWidth - .066), 0, halfWidth - .066};
        const std::array<double, 2> longStations = {stations[0], stations[2]};
        const auto mapper = [&](double x, double relief, double z) -> MappedPoint {
            return {x, height - .008 + relief + (std::abs(z) < .01 ? .006 : 0), z};
        };
        auto mesh = length > 7 ? mappedLoft(geometry_, profile, longStations, mapper, centered)
                               : mappedLoft(geometry_, profile, stations, mapper, centered);
        b.addRaw(body, std::move(mesh), [&](double x, double y, double z) -> Color {
            const double shade = .78 + .3 * noise(x * .8 + phase, z * 1.1),
                         t = smooth(.004, .018, height - .008 - y);
            return {shade * (1 - .25 * t), shade * (1 - .3 * t) * .97, shade * (1 - .32 * t) * .94};
        });
    }
    constexpr double deck = .172;
    if (doors > .03) {
        const auto interiorColor = [&](double x, double y, double) -> Color {
            const double f = smooth(-half, half, x),
                         shade = (.16 + .62 * f * f) * (.8 + .2 * smooth(.2, 1.4, y));
            return {shade, shade, shade};
        };
        const double stations[] = {deck, ceiling - .02};
        auto inward = centered;
        inward.inward = true;
        for (int sign : {-1, 1})
            b.addRaw(body,
                mappedLoft(
                    geometry_,
                    wallProfile,
                    stations,
                    [&](double x, double relief, double y) -> MappedPoint {
                        return {x, y, sign * (side + relief - .004)};
                    },
                    inward),
                interiorColor);
        b.add(body,
            geometry_.plane(end - start, 2 * side),
            {float((start + end) / 2), float(ceiling - .03), 0},
            {float(pi / 2), 0, 0},
            {1, 1, 1},
            interiorColor);
        b.add(body,
            geometry_.plane(2 * side, ceiling - deck),
            {float(start + .03), float((deck + ceiling) / 2), 0},
            {0, float(pi / 2), 0},
            {1, 1, 1},
            interiorColor);
        auto mesh = geometry_.plane(end - start + .1, 2 * side - .02);
        for (auto& v : mesh.vertices) {
            v.uv[0] = float(double(v.uv[0]) * (end - start + .1));
            v.uv[1] = float(double(v.uv[1]) * (2 * side - .02));
        }
        b.add(wood,
            std::move(mesh),
            {float((start + end) / 2 + .05), float(deck), 0},
            {float(-pi / 2), 0, 0},
            {1, 1, 1},
            [&](double x, double, double) -> Color {
                const double t = smooth(-half, half, x), shade = .3 + .6 * t * t;
                return {shade, shade * .97, shade * .93};
            });
        addBox(steel, .05, .006, 2 * side - .1, {float(half - .11), float(deck + .001), 0}, .002);
    }
    constexpr std::string_view serials[] = {"SLTU 482915 7",
        "HBMU 307144 2",
        "NRDU 665201 9",
        "OKTU 119873 4",
        "VSLU 850362 1",
        "TQLU 274590 6"};
    constexpr std::string_view logos[] = {"logo_a", "logo_b", "logo_c", "logo_d"};
    const std::string_view type = name == "container20" ? "22G1"
        : name == "container40"                         ? "42G1"
                                                        : "45G1";
    const double lower = .175, upper = height - .124, doorHeight = upper - lower,
                 doorWidth = halfWidth - .062, hinge = half - .066;
    for (int sign : {1, -1}) {
        const double angle = doors * (sign > 0 ? 1 : .88) * (sign > 0 ? 112 : 100) * pi / 180,
                     edge = sign * (halfWidth - .058), middle = (lower + upper) / 2;
        b.push({float(hinge), 0, float(edge)}, {0, float(-sign * angle), 0});
        const auto z = [&](double value) {
            return float(-sign * value);
        };
        addBox(
            body, .034, doorHeight, doorWidth - .006, {0, float(middle), z(doorWidth / 2)}, .008);
        const unsigned ribs = name == "container40hc" ? 7 : 6;
        const double begin = lower + .085, finish = upper - .085, step = (finish - begin) / ribs;
        core::pmr::Vector<ProfilePoint> profile{&core::defaultCpuMemoryResource()};
        profile.reserve(ribs * 5 + 1);
        for (unsigned i = 0; i < ribs; ++i) {
            const double y = begin + i * step;
            for (auto p : {ProfilePoint{y, .019},
                     ProfilePoint{y + .022, .019},
                     ProfilePoint{y + .05, .031},
                     ProfilePoint{y + step - .05, .031},
                     ProfilePoint{y + step - .022, .019}})
                profile.push_back(p);
        }
        profile.push_back({finish, .019});
        const double stations[] = {.075, doorWidth - .085};
        LoftOptions center;
        center.hasCenter = true;
        center.center = {-1, middle, -sign * doorWidth / 2};
        b.addRaw(body,
            mappedLoft(
                geometry_,
                profile,
                stations,
                [&](double y, double relief, double distance) -> MappedPoint {
                    return {relief, y, -sign * distance};
                },
                center),
            bodyColor);
        constexpr Color rubber{.05, .05, .05};
        addBox(body,
            .022,
            doorHeight + .012,
            .018,
            {.004f, float(middle), z(doorWidth + .001)},
            0,
            rubber);
        addBox(
            body, .022, .016, doorWidth, {.004f, float(upper + .004), z(doorWidth / 2)}, 0, rubber);
        addBox(
            body, .022, .016, doorWidth, {.004f, float(lower - .004), z(doorWidth / 2)}, 0, rubber);
        const unsigned hinges = name == "container40hc" ? 5 : 4;
        for (unsigned i = 0; i < hinges; ++i) {
            const double y = lower + .16 + i * (doorHeight - .32) / (hinges - 1);
            addBox(body, .012, .062, .15, {.021f, float(y), z(.085)}, 0);
            b.cylinder(steel, .013, .013, .086, {.026f, float(y), z(-.002)}, 6, true);
        }
        for (double rod : {.31, .83}) {
            b.cylinder(
                steel, .0155, .0155, doorHeight + .2, {.052f, float(middle), z(rod)}, 7, true);
            for (int end : {-1, 1}) {
                b.add(steel,
                    geometry_.box(.03, .045, .085),
                    {.048f, float(middle + end * (doorHeight / 2 + .065)), z(rod)});
                addBox(body,
                    .03,
                    .05,
                    .075,
                    {.04f, float(middle + end * (doorHeight / 2 - .035)), z(rod)},
                    0);
            }
            for (double y : {lower + doorHeight * .3, lower + doorHeight * .72})
                addBox(body, .026, .04, .07, {.04f, float(y), z(rod)}, 0);
            const double y = 1.02 + (rod > .5 ? 0 : .13), direction = rod > .5 ? -1 : 1;
            addBox(steel, .02, .05, .05, {.06f, float(y), z(rod)}, 0);
            addBox(steel, .011, .032, .36, {.068f, float(y), z(rod + direction * .19)}, .004);
            addBox(body, .03, .07, .05, {.044f, float(y), z(rod + direction * .33)}, 0);
            addBox(steel, .012, .085, .012, {.064f, float(y + .005), z(rod + direction * .33)}, 0);
        }
        const auto row = [&](unsigned i) {
            return begin + (i + .5) * step;
        };
        const auto label = [&](std::string_view text,
                               SourceLabelOptions options,
                               double height,
                               double y,
                               double distance,
                               double maxWidth) {
            b.label(text,
                options,
                maxWidth,
                height,
                {.0335f, float(y), z(distance)},
                {0, float(pi / 2), 0});
        };
        const auto decal =
            [&](std::string_view name, double height, double y, double distance, double maxWidth) {
                b.decal(
                    name, maxWidth, {.0335f, float(y), z(distance)}, {0, float(pi / 2), 0}, height);
                prop.labels.back().explicitHeight = false;
            };
        if (sign < 0) {
            label(serials[seed],
                {LabelFont::Stencil, LabelColor::White, .3},
                .115,
                row(ribs - 1),
                doorWidth / 2,
                doorWidth - .24);
            label(type,
                {LabelFont::Stencil, LabelColor::White, .3},
                .1,
                row(ribs - 2),
                doorWidth / 2 + .2,
                .4);
            const SourceLabelOptions print{LabelFont::Sans, LabelColor::White, .2};
            label(name == "container20" ? "最大总重 30,480 千克" : "最大总重 32,500 千克",
                print,
                .052,
                row(ribs - 3) + .062,
                doorWidth / 2 - .01,
                .44);
            label(name == "container20"     ? "皮重 2,230 千克  净重 28,250 千克"
                    : name == "container40" ? "皮重 3,750 千克  净重 28,750 千克"
                                            : "皮重 3,940 千克  净重 28,560 千克",
                print,
                .045,
                row(ribs - 3),
                doorWidth / 2 - .01,
                .44);
            label(name == "container20"     ? "容积 33.2 立方米"
                    : name == "container40" ? "容积 67.7 立方米"
                                            : "容积 76.3 立方米",
                print,
                .045,
                row(ribs - 3) - .062,
                doorWidth / 2 - .01,
                .44);
        } else {
            decal(logos[seed % 4], .2, row(ribs - 1), doorWidth / 2, doorWidth - .36);
            decal("csc_plate", .17, row(1), doorWidth / 2 + .05, .36);
            if (name == "container40hc")
                decal("caution_stripes", .1, upper - .04, doorWidth / 2, doorWidth - .1);
        }
        b.pop();
        if (doors > .03)
            for (unsigned i = 0; i < 3; ++i) {
                const double a = doorWidth * i / 3, c = doorWidth * (i + 1) / 3,
                             x0 = hinge + std::sin(angle) * a,
                             z0 = edge - sign * std::cos(angle) * a,
                             x1 = hinge + std::sin(angle) * c,
                             z1 = edge - sign * std::cos(angle) * c;
                prop.colliders.push_back({{float(std::min(x0, x1) - .03),
                                              float(lower),
                                              float(std::min(z0, z1) - .03)},
                    {float(std::max(x0, x1) + .03), float(upper), float(std::max(z0, z1) + .03)},
                    "metal"});
            }
    }
    for (int sign : {1, -1})
        for (double rod : {.31, .83})
            for (int top : {-1, 1})
                b.add(body,
                    geometry_.box(.035, .05, .11),
                    {float(half - .03),
                        float(top > 0 ? height - .07 : .115),
                        float(sign * (halfWidth - .058) - sign * rod)},
                    {},
                    {1, 1, 1},
                    bodyColor);
    const auto project =
        [&](int sign, double centerX, double centerY, bool right, double aspectOverride = 0) {
            auto& label = prop.labels.back();
            label.container.emplace();
            auto& p = *label.container;
            p.start = start;
            p.end = end;
            p.centerX = centerX;
            p.centerY = centerY;
            p.sideOffset = side;
            p.phase = start + .02;
            p.orientationY = height / 2;
            p.side = sign;
            p.alignRight = right;
            p.aspectOverride = aspectOverride;
            p.dents = dents;
        };
    for (int sign : {-1, 1}) {
        b.decal(logos[seed % 4],
            name == "container20" ? 2.2 : 3.4,
            {},
            {},
            std::min(height * .4, 1.05));
        prop.labels.back().explicitHeight = false;
        project(sign, name == "container20" ? -.75 : -half * .42, height * .52, false);
        b.label(serials[seed], {LabelFont::Stencil, LabelColor::White, .3}, 1.9, .14, {});
        project(sign, half - .3, height - .32, true);
        b.label(type, {LabelFont::Stencil, LabelColor::White, .3}, .6, .11, {});
        project(sign, half - .3, height - .52, true);
        const auto count =
            unsigned(std::floor((1 + rng.next() * 2) * (.4 + wear) * (length > 7 ? 1.6 : 1) + .5));
        for (unsigned i = 0; i < count; ++i) {
            const std::string_view name = rng.next() < .6 ? "rust_run" : "grime_streak";
            const double h = .5 + rng.next() * .7, w = std::min(.5, std::max(.16, h * .5)),
                         x = (rng.next() * 2 - 1) * (half - .6);
            b.decal(name, w, {}, {}, h);
            prop.labels.back().explicitHeight = false;
            project(sign, x, ceiling - h / 2 - .005, false, w / h);
        }
    }
    if (doors > .03) {
        prop.colliders.push_back({{float(-half), 0, float(-halfWidth)},
            {float(half), float(deck), float(halfWidth)},
            "wood"});
        prop.colliders.push_back({{float(-half), float(height - .09), float(-halfWidth)},
            {float(half), float(height), float(halfWidth)},
            "metal"});
        prop.colliders.push_back({{float(-half), 0, float(-halfWidth)},
            {float(half), float(height), float(-halfWidth + .07)},
            "metal"});
        prop.colliders.push_back({{float(-half), 0, float(halfWidth - .07)},
            {float(half), float(height), float(halfWidth)},
            "metal"});
        prop.colliders.push_back({{float(-half), 0, float(-halfWidth)},
            {float(-half + .07), float(height), float(halfWidth)},
            "metal"});
    } else
        prop.colliders.push_back({{float(-half), 0, float(-halfWidth)},
            {float(half), float(height), float(halfWidth)},
            "metal"});
    return prop;
}

SourceProp SourcePropFactory::ibcTote(const SourcePropOptions& options) const
{
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    SourceProp prop{"ibc_tote", {1.2f, 1.16f, 1}};
    PropBuilder b(prop, geometry_, maximumParts_);
    SourceRandom rng((seed + 1u) * 7919u + 8u * 131u);
    const PropMaterialBinding steel{"steel_galv", true},
        plastic{"plastic_grey", true, false, 14278096u}, red{"plastic_red", true},
        black{"polymer_black", true};
    const auto grey = [](double x) -> Color {
        return {x, x, x};
    };
    const auto shade = [&]() {
        return grey(rng.range(.75, 1));
    };
    for (double z : {-.44, 0., .44})
        b.add(steel, geometry_.box(1.2, .028, .1), {0, .014f, float(z)}, {}, shade());
    for (double x : {-.54, 0., .54})
        for (double z : {-.44, 0., .44})
            b.cargoBox(steel,
                .12,
                .074,
                .1,
                {float(x), .065f, float(z)},
                .008,
                grey(rng.range(.75, 1) * .85));
    for (double z : {-.48, .48})
        b.cargoBox(steel, 1.2, .03, .04, {0, .115f, float(z)}, .006, shade());
    for (double x : {-.58, .58})
        b.cargoBox(steel, .04, .03, .92, {float(x), .115f, 0}, .006, shade());
    b.add(steel, geometry_.box(1.12, .012, .92), {0, .124f, 0}, {}, grey(.6));
    auto body = geometry_.segmentedRoundedBox(1.1, .95, .9, .07, 8, 6, 8);
    for (auto& vertex : body.vertices) {
        double x = vertex.position[0], y = vertex.position[1], z = vertex.position[2];
        const double nx = x / .55, ny = y / .475, nz = z / .45;
        const double a = std::cos(pi / 2 * ny) * std::cos(pi / 2 * nz),
                     c = std::cos(pi / 2 * nx) * std::cos(pi / 2 * nz),
                     d = std::cos(pi / 2 * nx) * std::cos(pi / 2 * ny);
        if (std::abs(nx) > .9)
            x += std::copysign(1., nx) * (.016 * a + .004 * std::abs(std::sin(y * pi / .22)) * a);
        if (std::abs(nz) > .9)
            z += std::copysign(1., nz) * (.016 * d + .004 * std::abs(std::sin(y * pi / .22)) * d);
        if (ny > .9)
            y += .012 * c - .01 * std::max(0., 1 - std::hypot(x, z) / .3);
        vertex.position[0] = float(x);
        vertex.position[1] = float(y);
        vertex.position[2] = float(z);
    }
    SourceGeometryFactory::weldCargoNormals(body);
    const double level = .13 + .95 * rng.range(.45, .8), offset = seed * 1.3;
    b.add(plastic,
        std::move(body),
        {0, .605f, 0},
        {},
        {1, 1, 1},
        [&](double x, double y, double z) -> Color {
            const double a = smooth(
                             level - .03, level + .03, y + .02 * cargoNoise(x * 3 + offset, z * 3)),
                         c = .9 + .1 * cargoNoise(x * 6, y * 6 + offset, z * 6);
            return {c * (.52 + .48 * a), c * (.6 + .4 * a), c * (.66 + .34 * a)};
        });
    b.cylinder(plastic, .12, .125, .03, {0, 1.085f, 0}, 14, false, {}, grey(.9));
    const ProfilePoint cap[] = {{.105, 0}, {.105, .042}, {.105, .042}, {.09, .05}, {0, .05}};
    b.add(red, geometry_.revolvedProfile(cap, 5, 14), {0, 1.095f, 0}, {}, grey(.9));
    for (unsigned i = 0; i < 8; ++i) {
        const double a = i * pi / 4;
        b.add(red,
            geometry_.box(.012, .04, .02),
            {float(std::cos(a) * .108), 1.116f, float(std::sin(a) * .108)},
            {0, float(-a), 0},
            grey(.8));
    }
    constexpr double x = .575, z = .475;
    for (double y : {.2, .42, .64, .86, 1.1})
        for (int sign : {1, -1}) {
            const double radius = y == 1.1 ? .014 : .011;
            b.bar(steel,
                {float(-x), float(y), float(sign * z)},
                {float(x), float(y), float(sign * z)},
                radius,
                5,
                false,
                shade());
            b.bar(steel,
                {float(sign * x), float(y), float(-z)},
                {float(sign * x), float(y), float(z)},
                radius,
                5,
                false,
                shade());
        }
    for (int sign : {1, -1}) {
        for (double u = -.46; u <= .461; u += .184)
            b.bar(steel,
                {float(u), .13f, float(sign * (z - .012))},
                {float(u), 1.1f, float(sign * (z - .012))},
                .011,
                5,
                false,
                shade());
        for (double u = -.36; u <= .361; u += .18)
            b.bar(steel,
                {float(sign * (x - .012)), .13f, float(u)},
                {float(sign * (x - .012)), 1.1f, float(u)},
                .011,
                5,
                false,
                shade());
        b.bar(steel,
            {sign * .28f, 1.11f, float(-z)},
            {sign * .28f, 1.11f, float(z)},
            .013,
            5,
            false,
            shade());
    }
    b.cargoBox({"aluminium", true}, .42, .3, .004, {-.1f, .72f, .489f}, .0015, grey(.85));
    b.label(
        "储液箱 1000 升", {LabelFont::Sans, LabelColor::Black, .2}, .36, .06, {-.1f, .8f, .4925f});
    b.decal(seed % 2 ? "hazard_general" : "hazard_flammable", .15, {-.19f, .67f, .4925f});
    b.decal("numbers_0_9", .2, {0, .66f, .4925f});
    b.decal("leak_stain", .3, {.579f, .3f, .02f}, {0, float(pi / 2), 0});
    b.bar(black, {.52f, .2f, 0}, {.575f, .2f, 0}, .05, 10, true);
    b.bar(red, {.575f, .2f, 0}, {.598f, .2f, 0}, .045, 10, true, grey(.9));
    b.cargoBox(red, .02, .022, .13, {.55f, .262f, .02f}, .005, grey(.9), {0, .4f, 0});
    b.cylinder(black, .012, .012, .03, {.55f, .245f, 0}, 6);
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-.6f, 0, -.5f}, {.6f, 1.16f, .5f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::cableReel(const SourcePropOptions& options) const
{
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    SourceProp prop{"cable_reel", {1.3f, 1.3f, .8f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    SourceRandom rng((seed + 1u) * 7919u + 10u * 131u);
    const PropMaterialBinding wood{"wood_dark", true}, dark{"steel_dark", true},
        black{"polymer_black", true}, steel{"steel_galv", true}, rubber{"rubber", true};
    const auto grey = [](double x) -> Color {
        return {x, x, x};
    };
    const auto paint = [&](double scale = 1) -> Color {
        const double x = rng.range(.7, 1) * scale, y = rng.range(.93, 1), z = rng.range(.85, .97);
        return {x, x * y, x * z};
    };
    const double tilt = rng.range(-.5, .5);
    b.push({0, .65f, 0}, {0, 0, float(tilt)});
    for (int sign : {1, -1}) {
        for (unsigned side = 0; side < 2; ++side) {
            // Z3 consumes all 18 UV random samples before per-board transforms/colors.
            std::array<ProfilePoint, 9> offsets;
            for (auto& offset : offsets) {
                offset[0] = rng.next() * 2;
                offset[1] = rng.next() * 2;
            }
            for (unsigned i = 0; i < 9; ++i) {
                const double z = sign * (side == 0 ? .4 + rng.range(0, .003) : .355);
                const core::Vec3 rotation = side == 0
                    ? core::Vec3{0, sign > 0 ? 0.f : float(pi), 0}
                    : core::Vec3{0, sign > 0 ? float(pi) : 0.f, float(pi / 2)};
                const auto color = paint(side == 0 ? 1 : .8);
                b.add(wood,
                    geometry_.circularBoard(.646, 9, i, offsets[i][0], offsets[i][1]),
                    {0, 0, float(z)},
                    rotation,
                    color);
            }
        }
        b.cylinder(wood,
            .65,
            .65,
            .045,
            {0, 0, sign * .3775f},
            24,
            true,
            {float(pi / 2), 0, 0},
            paint(.75));
        b.cylinder(dark,
            .105,
            .105,
            .008,
            {0, 0, sign * .406f},
            12,
            false,
            {float(pi / 2), 0, 0},
            grey(.9));
        b.cylinder(black,
            .04,
            .04,
            .004,
            {0, 0, sign * .4105f},
            10,
            false,
            {float(pi / 2), 0, 0},
            grey(.3));
        for (unsigned i = 0; i < 6; ++i) {
            const double a = i * pi / 3 + .3;
            b.cylinder(steel,
                .017,
                .017,
                .014,
                {float(std::cos(a) * .3), float(std::sin(a) * .3), sign * .406f},
                6,
                false,
                {float(pi / 2), 0, 0},
                grey(rng.range(.5, .9)));
        }
        b.label(sign > 0 ? "NYY-J 4x95 mm2  500 m" : "几猫港区",
            {LabelFont::Stencil, LabelColor::White, .45},
            .7,
            .085,
            {0, .4f, sign * .406f},
            {0, sign > 0 ? 0.f : float(pi), 0});
        if (sign > 0)
            b.decal("arrow", .2, {.36f, -.2f, .406f}, {0, 0, -1.2f});
    }
    std::array<ProfilePoint, 33> profile;
    for (unsigned i = 0; i <= 16; ++i) {
        profile[i * 2] = {.453, -.355 + i * (.71 / 16)};
        if (i < 16)
            profile[i * 2 + 1] = {.47, -.355 + (i + .5) * (.71 / 16)};
    }
    b.add(rubber,
        geometry_.revolvedProfile(profile.data(), profile.size(), 20),
        {},
        {float(pi / 2), 0, 0},
        {1, 1, 1},
        [&](double x, double y, double z) -> Color {
            return grey(.7 + .5 * cargoNoise(std::atan2(y, x) * 2 + seed * .7, z * 30));
        });
    b.pop();
    core::pmr::Vector<MappedPoint> path{&core::defaultCpuMemoryResource()};
    path.reserve(14);
    for (double a = 1.9; a >= -.25; a -= .36)
        path.push_back({std::cos(a) * .482, .65 + std::sin(a) * .482, .2 + (1.9 - a) * .02});
    for (auto p : {MappedPoint{.53, .3, .25},
             MappedPoint{.56, .08, .26},
             MappedPoint{.5, .024, .22},
             MappedPoint{.3, .022, .1},
             MappedPoint{.05, .022, .18},
             MappedPoint{-.2, .022, .26},
             MappedPoint{-.38, .022, .15}})
        path.push_back(p);
    b.add(rubber, geometry_.tube(path.data(), path.size(), .02, 6, false, .5), {}, {}, grey(.9));
    b.bar({"brass", true}, {-.38f, .022f, .15f}, {-.41f, .022f, .13f}, .014, 6, true, grey(.9));
    const ProfilePoint right[] = {{.14, 0}, {.37, 0}, {.37, .1}},
                       left[] = {{-.37, 0}, {-.14, 0}, {-.37, .1}};
    for (double z : {.3775, -.3775}) {
        b.add({"wood_pallet", true},
            geometry_.convexPolygonExtrusion(right, 3, .1),
            {0, 0, float(z)},
            {},
            paint(.8));
        b.add({"wood_pallet", true},
            geometry_.convexPolygonExtrusion(left, 3, .1),
            {0, 0, float(z)},
            {},
            paint(.8));
    }
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-.65f, 0, -.4f}, {.65f, 1.3f, .4f}, "wood"});
    return prop;
}

SourceProp SourcePropFactory::jerryCan(const SourcePropOptions& options) const
{
    const auto seed =
        std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed) % 2;
    SourceProp prop{"jerry_can", {.35f, .47f, .17f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    const auto paint = cargoPaint(options.color, "olive");
    const PropMaterialBinding material{paint.material, true};
    auto body =
        geometry_.segmentedRoundedBox(.336, .36, .156, .022, 3, 3, 3, GeometryAnchor::Bottom);
    for (auto& vertex : body.vertices) {
        double x = vertex.position[0], y = vertex.position[1], z = vertex.position[2];
        if (y > .3 && x > .04)
            y -= (x - .04) * .5;
        if (std::abs(z) > .07 && std::abs(x) < .14 && y > .04 && y < .3)
            z *= 1.02;
        vertex.position[1] = float(y);
        vertex.position[2] = float(z);
    }
    SourceGeometryFactory::recomputeNormals(body);
    b.add(material, std::move(body), {}, {}, paint.tint);
    const ProfilePoint center[] = {
        {-.172, 0}, {.172, 0}, {.172, .297}, {.045, .364}, {-.172, .364}};
    Color centerColor = paint.tint;
    for (auto& c : centerColor)
        c *= .8;
    b.add(material, geometry_.convexPolygonExtrusion(center, 5, .007), {}, {}, centerColor);
    for (int sign : {1, -1}) {
        const float z = sign * .079f;
        for (int side : {1, -1})
            b.cargoBox(
                material, .24, .016, .007, {-.025f, float(.165 + side * .1), z}, .003, paint.tint);
        for (int side : {1, -1})
            b.cargoBox(
                material, .016, .2, .007, {float(-.025 + side * .12), .165f, z}, .003, paint.tint);
        for (int side : {1, -1})
            b.cargoBox(material,
                std::hypot(.24, .2) - .02,
                .018,
                .008,
                {-.025f, .165f, z},
                .003,
                paint.tint,
                {0, 0, float(side * std::atan2(.2, .24))});
    }
    for (double z : {-.042, 0., .042}) {
        const MappedPoint path[] = {{-.135, .35, z},
            {-.125, .42, z},
            {-.09, .44, z},
            {-.02, .44, z},
            {.01, .42, z},
            {.02, .35, z}};
        b.add(material, geometry_.tube(path, 6, .0105, 5, false, .5), {}, {}, paint.tint);
    }
    const auto neck = [](double t) -> core::Vec3 {
        return {float(.1 + .42 * t), float(.33 + .9 * t), 0};
    };
    b.bar(material, neck(-.02), neck(.07), .03, 8, true, paint.tint);
    b.bar({"steel_dark", true}, neck(.07), neck(.1), .036, 8, true, {.9, .9, .9});
    b.cargoBox({"steel_galv", true}, .07, .008, .02, neck(.108), .002, {.8, .8, .8}, {0, 0, -.44f});
    b.decal("hazard_flammable", .055, {.125f, .25f, .0795f});
    b.decal("hazard_flammable", .055, {-.125f, .25f, -.0795f}, {0, float(pi), 0});
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-.175f, 0, -.085f}, {.175f, .47f, .085f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::gasCylinders(const SourcePropOptions& options) const
{
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    SourceProp prop{"gas_cylinders", {.9f, 1.6f, .5f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    SourceRandom rng((seed + 1u) * 7919u + 13u * 131u);
    const PropMaterialBinding dark{"steel_dark", true}, steel{"steel_galv", true};
    const auto grey = [](double x) -> Color {
        return {x, x, x};
    };
    const auto shade = [&]() {
        return grey(rng.range(.6, .9));
    };
    b.add({"diamond_plate", true},
        geometry_.chamferBox(.9, .016, .5, .004, GeometryAnchor::Bottom, ChamferProfile::Cargo),
        {},
        {},
        grey(.8));
    for (double x : {-.43, .43}) {
        b.cargoBox(dark, .04, 1.14, .04, {float(x), .585f, -.225f}, .005, shade());
        b.cargoBox(dark, .036, .036, .43, {float(x), 1.06f, -.01f}, .005, shade());
        b.cargoBox(dark, .036, .036, .43, {float(x), .3f, -.01f}, .005, shade());
        b.cargoBox(dark, .036, .32, .036, {float(x), .16f, .19f}, .005, shade());
        b.add(steel,
            geometry_.torus(.016, .004, 4, 8),
            {float(x), 1.06f, .215f},
            {0, float(pi / 2), 0},
            grey(.8));
    }
    for (double y : {.45, 1.06})
        b.cargoBox(dark, .9, .04, .036, {0, float(y), -.225f}, .005, shade());
    b.cargoBox({"paint_yellow", true}, .3, .2, .004, {0, .76f, -.245f}, .001, grey(.9));
    b.decal("hazard_flammable", .15, {0, .76f, -.2475f}, {0, float(pi), 0});
    constexpr std::string_view shoulder[] = {
        "paint_red", "paint_white", "paint_blue", "paint_yellow", "paint_grey"};
    constexpr std::string_view bodyMaterial[] = {
        "paint_grey", "paint_grey", "paint_red", "paint_blue"};
    constexpr Color bodyColor[] = {{.75, .75, .75}, {.55, .55, .55}, {.55, .4, .4}, {.8, .8, .8}};
    constexpr std::string_view names[] = {"乙炔", "氧气", "氩气", "丙烷"};
    const ProfilePoint body[] = {{0, .012},
        {.095, .012},
        {.095, .012},
        {.1, 0},
        {.111, 0},
        {.115, .008},
        {.115, .4},
        {.115, .8},
        {.115, 1.22}},
                       top[] = {{.115, 1.22},
                           {.111, 1.285},
                           {.098, 1.34},
                           {.075, 1.385},
                           {.052, 1.41},
                           {.04, 1.42}},
                       cap[] = {{.04, 1.42},
                           {.057, 1.42},
                           {.057, 1.42},
                           {.057, 1.448},
                           {.057, 1.448},
                           {.05, 1.452},
                           {.053, 1.53},
                           {.046, 1.565},
                           {.026, 1.585},
                           {0, 1.588}};
    for (unsigned i = 0; i < 3; ++i) {
        const double height = 1 - rng.range(0, .05), offset = i * 5.3 + seed, yaw = rng.next() * 6,
                     z = .015 + rng.range(-.01, .01);
        const auto color = bodyColor[(seed + i) % 4];
        b.push({float((int(i) - 1) * .272), .016f, float(z)},
            {0, float(yaw), 0},
            {1, float(height), 1});
        b.add({bodyMaterial[(seed + i) % 4], true},
            geometry_.revolvedProfile(body, 9, 12),
            {},
            {},
            {1, 1, 1},
            [&](double x, double y, double z) -> Color {
                const bool worn = cargoNoise(std::atan2(z, x) * 3 + offset, y * 5) > .7;
                return {color[0] * (worn ? .55 : 1),
                    color[1] * (worn ? .55 * .85 : 1),
                    color[2] * (worn ? .55 * .7 : 1)};
            });
        const auto shoulderIndex = (seed + i * 2) % 5;
        b.add({shoulder[shoulderIndex], true},
            geometry_.revolvedProfile(top, 6, 12),
            {},
            {},
            grey(shoulderIndex == 4 ? .5 : 1));
        b.add(dark, geometry_.revolvedProfile(cap, 10, 12), {}, {}, grey(.8));
        for (double a : {0., pi})
            b.cylinder({"polymer_black", true},
                .016,
                .016,
                .004,
                {float(std::cos(a) * .052), 1.5f, float(std::sin(a) * .052)},
                6,
                false,
                {0, float(-a), float(pi / 2)},
                grey(.2));
        if (i != 1) {
            const double rotation = rng.range(-.5, .5) - yaw;
            b.decal(i ? "hazard_general" : "hazard_flammable",
                .1,
                {0, 1.08f, 0},
                {0, float(rotation), 0},
                0,
                .1165);
        }
        const double rotation = rng.range(-.4, .4) - yaw;
        b.label(names[(seed + i) % 4],
            {LabelFont::Stencil, LabelColor::White, .4},
            .2,
            0,
            {0, .86f, 0},
            {0, float(rotation), 0});
        prop.labels.back().radius = .1165;
        b.pop();
    }
    const auto chainZ = [](double x) {
        double z = .215;
        for (int i = -1; i <= 1; ++i) {
            const double d = x - i * .272;
            if (std::abs(d) < .115)
                z = std::max(z, .015 + std::sqrt(.123 * .123 - d * d));
        }
        return std::max(z, .1);
    };
    for (unsigned i = 0; i < 19; ++i) {
        const double t = double(i) / 18, x = -.425 + .85 * t,
                     z = std::max({chainZ(x), chainZ(x - .03), chainZ(x + .03)}) + .004,
                     y = 1.05 - .035 * std::sin(pi * std::fmod(t * 3, 1)) - .01;
        b.add(steel,
            geometry_.torus(.017, .0045, 3, 6),
            {float(x), float(y), float(z)},
            {i % 2 ? float(pi / 2) : .15f, 0, 0},
            grey(rng.range(.6, .95)),
            {1.35f, 1, 1});
    }
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-.45f, 0, -.25f}, {.45f, 1.6f, .25f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::pipeStack(const SourcePropOptions& options) const
{
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    SourceProp prop{"pipe_stack", {6, .9f, 1.2f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    SourceRandom rng((seed + 1u) * 7919u + 10u * 131u);
    const auto grey = [](double x) -> Color {
        return {x, x, x};
    };
    const auto paint = [&](double scale = 1) -> Color {
        const double c = rng.range(.6, .95) * scale;
        return {c, c * .95, c * .86};
    };
    for (double x : {-2.2, 0., 2.2}) {
        const double px = x + rng.range(-.1, .1), yaw = rng.range(-.03, .03);
        const auto color = paint();
        b.cargoBox({"wood_dark", true},
            .11,
            .08,
            1.2,
            {float(px), .04f, 0},
            .008,
            color,
            {0, float(yaw), 0});
        for (int sign : {1, -1}) {
            const ProfilePoint right[] = {{0, 0}, {.158, 0}, {.158, .1}},
                               left[] = {{-.158, 0}, {0, 0}, {-.158, .1}};
            b.add({"wood_pallet", true},
                geometry_.convexPolygonExtrusion(sign > 0 ? right : left, 3, .1),
                {float(x), .08f, sign * .44f},
                {0, float(-pi / 2), 0},
                paint(.9));
        }
    }
    constexpr double radius = .1365, wall = .012;
    const double rise = 2 * radius * std::sin(pi / 3);
    for (unsigned row = 0; row < 3; ++row) {
        const unsigned count = 4 - row;
        for (unsigned i = 0; i < count; ++i) {
            const double z = (double(i) - (count - 1) / 2.) * 2 * radius,
                         y = .08 + radius + row * rise, length = rng.range(5.78, 5.92),
                         offset = rng.range(-3, 3 - length) * .999,
                         x = std::clamp(offset, -3., 3 - length) + length / 2;
            const std::string_view mat = rng.next() < .7 ? "steel_rust" : "steel_dark";
            const double phase = rng.next() * 50, shade = rng.range(.75, 1), roll = rng.next() * 6;
            const core::Vec3 position{float(x), float(y), float(z)},
                rotation{float(roll), 0, float(pi / 2)};
            b.add({mat, true},
                geometry_.cylinder(radius, radius, length, 14, true, GeometryAnchor::Center, 4),
                position,
                rotation,
                {1, 1, 1},
                [&](double x, double y, double z) -> Color {
                    return grey(shade * (.75 + .35 * cargoNoise(x * 1.3 + phase, z * 9, y * 9)));
                });
            auto inner = geometry_.cylinder(radius - wall, radius - wall, length - .002, 14, true);
            for (auto& v : inner.vertices)
                for (auto& n : v.normal)
                    n = -n;
            for (std::size_t j = 0; j < inner.indices.size(); j += 3)
                std::swap(inner.indices[j + 1], inner.indices[j + 2]);
            b.add({"steel_rust", true},
                std::move(inner),
                position,
                rotation,
                {1, 1, 1},
                [&](double p, double, double) -> Color {
                    return grey(.16
                        + .5
                            * smooth(length / 2 + std::abs(x) - .9,
                                length / 2 + std::abs(x) + .2,
                                std::abs(p - x) + std::abs(x)));
                });
            for (int sign : {1, -1}) {
                const ProfilePoint out[] = {{radius, 0}, {radius - wall, 0}},
                                   in[] = {{radius - wall, 0}, {radius, 0}};
                b.add({mat, true},
                    geometry_.revolvedProfile(sign > 0 ? out : in, 2, 14),
                    {float(x + sign * length / 2), float(y), float(z)},
                    {0, 0, float(-pi / 2)},
                    grey(shade * 1.1));
            }
        }
    }
    const double top = .08 + radius + 2 * rise + radius + .004, p = 2 * radius;
    for (double x : {-1.35, 1.5}) {
        const ProfilePoint profile[] = {{-(1.5 * p + radius + .004), .08 + radius},
            {-(.5 * p + radius * .5 + .004), .08 + radius + 2 * rise + radius * .87},
            {-.5 * p, top},
            {.5 * p, top},
            {.5 * p + radius * .5 + .004, .08 + radius + 2 * rise + radius * .87},
            {1.5 * p + radius + .004, .08 + radius},
            {1.5 * p, .076},
            {-1.5 * p, .076},
            {-(1.5 * p + radius + .004), .08 + radius}};
        std::array<MappedPoint, 9> path;
        for (unsigned i = 0; i < 9; ++i)
            path[i] = {x, profile[i][1], profile[i][0]};
        b.add({"steel_dark", true},
            geometry_.ribbon(path.data(), path.size(), {.016, 0, 0}),
            {},
            {},
            grey(.7));
        b.cargoBox({"steel_galv", true},
            .04,
            .012,
            .05,
            {float(x), float(top + .005), .03f},
            .003,
            grey(.8));
    }
    b.label("API 5L X52  273.1 x 12.5  HEAT 40719",
        {LabelFont::Stencil, LabelColor::White, .5},
        .2,
        1.6,
        {.9f, float(.08 + radius + 2 * rise), float(radius)},
        {float(-pi / 2 + .9), 0, float(pi / 2)});
    prop.labels.back().radius = radius + .002;
    prop.labels.back().explicitHeight = true;
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-3, 0, -.6f}, {3, .9f, .6f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::barrel(const SourcePropOptions& options) const
{
    const auto seed =
        std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed) % 4;
    SourceProp prop{
        "barrel", options.lying ? core::Vec3{.9f, .6f, .6f} : core::Vec3{.6f, .9f, .6f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    SourceRandom random((seed + 1u) * 7919u + 6u * 131u);
    const auto paint = cargoPaint(options.color, "blue");
    if (options.lying)
        b.push({-.45f, .297f, 0}, {0, 0, float(-pi / 2)});
    core::pmr::Vector<ProfilePoint> profile{&core::defaultCpuMemoryResource()};
    profile = {{0, .016},
        {.262, .016},
        {.262, .016},
        {.268, .002},
        {.288, 0},
        {.295, .008},
        {.295, .022},
        {.284, .034}};
    for (double y : {.305, .595})
        for (auto p : {ProfilePoint{.283, y - .03},
                 ProfilePoint{.291, y - .018},
                 ProfilePoint{.297, y},
                 ProfilePoint{.291, y + .018},
                 ProfilePoint{.283, y + .03}})
            profile.push_back(p);
    for (auto p : {ProfilePoint{.284, .866},
             ProfilePoint{.295, .878},
             ProfilePoint{.295, .892},
             ProfilePoint{.288, .9},
             ProfilePoint{.268, .898}})
        profile.push_back(p);
    if (options.open)
        for (auto p : {ProfilePoint{.268, .898},
                 ProfilePoint{.272, .888},
                 ProfilePoint{.272, .03},
                 ProfilePoint{.272, .03},
                 ProfilePoint{0, .03}})
            profile.push_back(p);
    else
        for (auto p : {ProfilePoint{.262, .884}, ProfilePoint{.262, .884}, ProfilePoint{0, .884}})
            profile.push_back(p);
    auto mesh = geometry_.revolvedProfile(profile.data(), profile.size(), 22);
    std::array<std::array<double, 4>, 3> dents{};
    for (unsigned i = 0; i < 2 + seed % 2; ++i) {
        dents[i][0] = random.next() * pi * 2;
        dents[i][1] = random.range(.12, .78);
        dents[i][2] = random.range(.07, .13);
        dents[i][3] = random.range(.006, .014);
    }
    for (auto& vertex : mesh.vertices) {
        double x = vertex.position[0], y = vertex.position[1], z = vertex.position[2];
        const double radius = std::hypot(x, z);
        if (radius < .27)
            continue;
        const double angle = std::atan2(z, x);
        for (unsigned i = 0; i < 2 + seed % 2; ++i) {
            const auto& dent = dents[i];
            double difference = std::fmod(std::abs(angle - dent[0]), pi * 2);
            if (difference > pi)
                difference = pi * 2 - difference;
            const double distance = std::hypot(difference * .285, y - dent[1]);
            if (distance < dent[2]) {
                const double factor =
                    1 - dent[3] * (.5 + .5 * std::cos(pi * distance / dent[2])) / radius;
                x *= factor;
                z *= factor;
            }
        }
        vertex.position[0] = float(x);
        vertex.position[2] = float(z);
    }
    SourceGeometryFactory::recomputeNormals(mesh);
    for (std::size_t row = 0; row < profile.size(); ++row) {
        auto& a = mesh.vertices[row * 23];
        auto& b = mesh.vertices[row * 23 + 22];
        const double x = double(a.normal[0]) + b.normal[0], y = double(a.normal[1]) + b.normal[1],
                     z = double(a.normal[2]) + b.normal[2], length = std::hypot(x, y, z);
        if (length != 0)
            for (unsigned axis = 0; axis < 3; ++axis)
                a.normal[axis] = b.normal[axis] = float((axis == 0          ? x
                                                                : axis == 1 ? y
                                                                            : z)
                    / length);
    }
    const double offset = seed * 2.37;
    b.add({paint.material, true},
        std::move(mesh),
        {},
        {},
        {1, 1, 1},
        [&](double x, double y, double z) -> Color {
            const double radius = std::hypot(x, z), angle = std::atan2(z, x);
            if (radius < .27) {
                const double f = y > .5 ? .62 + .3 * cargoNoise(x * 9 + offset, z * 9) : .6;
                return {f, f, f};
            }
            const double grime = std::pow(cargoNoise(angle * 2.6 + offset, 3.1), 2.2);
            const double band = y > .6 ? (.88 - y) / .28
                : y > .31              ? (.6 - y) / .29
                                       : (.31 - y) / .31;
            const double a = 1 - .55 * grime * (1 - .6 * std::clamp(band, 0., 1.));
            const double wear =
                (radius > .289 ? 1 : 0) * (.35 + .65 * cargoNoise(angle * 7 + offset, y * 20));
            return {a * (1 - .25 * wear) * paint.tint[0],
                a * (1 - .42 * wear) * paint.tint[1],
                a * (1 - .55 * wear) * paint.tint[2]};
        });
    if (!options.open) {
        b.add({"steel_galv", true},
            geometry_.cylinder(.036, .038, .016, 8),
            {.17f, .891f, .02f},
            {},
            {.8, .8, .8});
        b.add({"steel_galv", true},
            geometry_.cylinder(.017, .018, .014, 8),
            {-.16f, .89f, -.08f},
            {},
            {.8, .8, .8});
    }
    if (options.color != "rust" && seed % 3 != 2)
        b.decal("hazard_flammable", .15, {0, .455f, 0}, {0, float(.9 + seed), 0}, 0, .2855);
    if (seed % 2 == 0) {
        b.label("UN 1202",
            {LabelFont::Stencil,
                options.color == "rust" || options.color == "white" || options.color == "yellow"
                    ? LabelColor::Black
                    : LabelColor::White,
                .5},
            .2,
            0,
            {0, .74f, 0},
            {0, float(2.6 + seed), 0});
        prop.labels.back().radius = .2855;
    }
    if (options.lying)
        b.pop();
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-prop.size.x / 2, 0, -prop.size.z / 2},
        {prop.size.x / 2, prop.size.y, prop.size.z / 2},
        "metal"});
    return prop;
}

SourceProp SourcePropFactory::crate(const SourcePropOptions& options, bool stacked) const
{
    const auto seed = std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    const std::string_view name = stacked ? "crate_stack" : "crate_wood";
    SourceProp prop{name, stacked ? core::Vec3{1.2f, 1.9f, 1} : core::Vec3{1.1f, 1, .9f}};
    PropBuilder builder(prop, geometry_, maximumParts_);
    SourceRandom random((seed + 1u) * 7919u + unsigned(name.size()) * 131u);
    const PropMaterialBinding wood{"wood_pallet", true}, dark{"wood_dark", true},
        steel{"steel_galv", true};
    const auto paint = [&](double multiplier = 1) -> Color {
        const double value = random.range(.7, 1) * multiplier, g = random.range(.92, 1),
                     b = random.range(.82, .95);
        return {value, value * g, value * b};
    };
    const auto create = [&](double width,
                            double height,
                            double depth,
                            bool detail,
                            std::string_view label,
                            std::string_view code,
                            bool skids) {
        constexpr double thickness = .022, frame = .07;
        const double base = skids ? .07 : 0, sideHeight = height - base,
                     center = base + sideHeight / 2;
        const auto box = [&](double w, double h, double d) {
            return detail
                ? geometry_.chamferBox(w, h, d, .004, GeometryAnchor::Center, ChamferProfile::Cargo)
                : geometry_.box(w, h, d);
        };
        if (skids)
            for (double x : {-(width / 2 - .13), 0., width / 2 - .13}) {
                const auto color = paint(.6);
                builder.add(wood,
                    geometry_.chamferBox(.09,
                        base,
                        depth - .02,
                        .006,
                        GeometryAnchor::Center,
                        ChamferProfile::Cargo),
                    {float(x), float(base / 2), 0},
                    {},
                    color);
            }
        builder.add(dark,
            geometry_.box(width - 2 * thickness - .012,
                sideHeight - thickness - .012,
                depth - 2 * thickness - .012),
            {0, float(base + (sideHeight - thickness - .012) / 2 + .002), 0},
            {},
            {.25, .25, .25});
        const auto rows = unsigned(std::max(3., std::floor(sideHeight / .125 + .5)));
        const double rowHeight = sideHeight / rows;
        for (unsigned row = 0; row < rows; ++row) {
            const double y = base + rowHeight * (row + .5);
            for (unsigned face = 0; face < 4; ++face) {
                const bool longitudinal = face < 2;
                const double span = longitudinal ? width : depth;
                const double edge =
                    (longitudinal ? depth : width) / 2 - thickness - random.range(0, .004);
                const core::Vec3 p = face == 0 ? core::Vec3{0, float(y), float(edge)}
                    : face == 1                ? core::Vec3{0, float(y), float(-edge)}
                    : face == 2                ? core::Vec3{float(edge), float(y), 0}
                                               : core::Vec3{float(-edge), float(y), 0};
                const core::Vec3 r{0,
                    float(face == 0     ? 0
                            : face == 1 ? pi
                            : face == 2 ? pi / 2
                                        : -pi / 2),
                    0};
                const double u = random.next() * 3, v = random.next() * 3;
                auto mesh = geometry_.plane(span - .03, rowHeight - .005);
                for (auto& vertex : mesh.vertices) {
                    vertex.uv[0] = float(double(vertex.position[0]) + u);
                    vertex.uv[1] = float(double(vertex.position[1]) + v);
                }
                const auto color = paint();
                builder.add(wood, std::move(mesh), p, r, color);
            }
        }
        const auto boards = unsigned(std::max(3., std::floor(depth / .13 + .5)));
        const double boardDepth = (depth - .02) / boards;
        for (unsigned i = 0; i < boards; ++i) {
            const double u = random.next() * 3, v = random.next() * 3;
            auto mesh = geometry_.plane(width - .03, boardDepth - .005);
            for (auto& vertex : mesh.vertices) {
                vertex.uv[0] = float(double(vertex.position[0]) + u);
                vertex.uv[1] = float(double(vertex.position[1]) + v);
            }
            const double y = height - thickness - random.range(0, .003);
            const auto color = paint();
            builder.add(wood,
                std::move(mesh),
                {0, float(y), float(-depth / 2 + .01 + boardDepth * (i + .5))},
                {float(-pi / 2), 0, 0},
                color);
        }
        const double angle = std::atan2(sideHeight - 2 * frame, width - 2 * frame),
                     diagonal = std::hypot(width - 2 * frame, sideHeight - 2 * frame);
        for (double side : {1., -1.}) {
            const double z = side * (depth / 2 - thickness / 2);
            auto color = paint(.85);
            builder.add(wood,
                box(width, frame, thickness),
                {0, float(base + frame / 2), float(z)},
                {},
                color);
            color = paint(.85);
            builder.add(wood,
                box(width, frame, thickness),
                {0, float(height - frame / 2), float(z)},
                {},
                color);
            for (double x : {1., -1.}) {
                color = paint(.85);
                builder.add(wood,
                    box(frame, sideHeight - 2 * frame, thickness),
                    {float(x * (width / 2 - frame / 2)), float(center), float(z)},
                    {},
                    color);
            }
            if (detail) {
                color = paint(.8);
                builder.add(wood,
                    geometry_.chamferBox(diagonal,
                        frame * .85,
                        thickness * .8,
                        .004,
                        GeometryAnchor::Center,
                        ChamferProfile::Cargo),
                    {0, float(center), float(side * (depth / 2 - thickness * .6))},
                    {0, 0, float(side * angle)},
                    color);
            }
            const double x = side * (width / 2 - thickness / 2), span = depth - 2 * thickness;
            for (double end : {1., -1.}) {
                color = paint(.85);
                builder.add(wood,
                    box(thickness, sideHeight, frame),
                    {float(x), float(center), float(end * (span / 2 - frame / 2))},
                    {},
                    color);
            }
            color = paint(.85);
            builder.add(wood,
                box(thickness, frame, span - 2 * frame),
                {float(x), float(base + frame / 2), 0},
                {},
                color);
            color = paint(.85);
            builder.add(wood,
                box(thickness, frame, span - 2 * frame),
                {float(x), float(height - frame / 2), 0},
                {},
                color);
            color = paint(.85);
            builder.add(wood,
                box(width, thickness, frame),
                {0, float(height - thickness / 2), float(side * (depth / 2 - frame / 2))},
                {},
                color);
            color = paint(.85);
            builder.add(wood,
                box(frame, thickness, depth - 2 * frame),
                {float(side * (width / 2 - frame / 2)), float(height - thickness / 2), 0},
                {},
                color);
        }
        if (detail) {
            const auto color = paint(.85);
            builder.add(wood,
                geometry_.chamferBox(frame,
                    thickness,
                    depth - 2 * frame,
                    .004,
                    GeometryAnchor::Center,
                    ChamferProfile::Cargo),
                {0, float(height - thickness / 2), 0},
                {},
                color);
        }
        constexpr double plate = .085;
        const auto plateColor = [&]() -> Color {
            const double value = random.range(.55, .9);
            return {value, value * .9, value * .8};
        };
        for (double x : {1., -1.})
            for (double z : {1., -1.})
                for (unsigned level = 0; level < (detail ? 2u : 1u); ++level) {
                    const bool top = level == 0;
                    const double y = top ? height - plate / 2 : base + plate / 2;
                    const auto color = plateColor();
                    builder.add(steel,
                        geometry_.box(plate, plate, .003),
                        {float(x * (width / 2 - plate / 2)),
                            float(y),
                            float(z * (depth / 2 + .0015))},
                        {},
                        color);
                    builder.add(steel,
                        geometry_.box(.003, plate, plate),
                        {float(x * (width / 2 + .0015)),
                            float(y),
                            float(z * (depth / 2 - plate / 2))},
                        {},
                        color);
                    if (top)
                        builder.add(steel,
                            geometry_.box(plate, .003, plate),
                            {float(x * (width / 2 - plate / 2)),
                                float(height + .0015),
                                float(z * (depth / 2 - plate / 2))},
                            {},
                            color);
                }
        const double front = depth / 2 - thickness + .003,
                     fontHeight = std::min(.11, sideHeight * .15);
        if (!label.empty()) {
            const SourceLabelOptions o{LabelFont::Stencil, LabelColor::Black, .25};
            builder.label(label,
                o,
                width * .4,
                fontHeight,
                {float(-width * .2), float(height - frame - fontHeight * .95), float(front)});
            builder.label(label,
                o,
                width * .4,
                fontHeight,
                {float(width * .2), float(height - frame - fontHeight * .95), float(-front)},
                {0, float(pi), 0});
            builder.decal("arrow",
                std::min(.14, sideHeight * .2),
                {float(width * .27), float(base + frame + sideHeight * .16), float(front)},
                {0, 0, float(pi / 2)});
        }
        if (!code.empty())
            builder.label(code,
                {LabelFont::Stencil, LabelColor::Black, .3},
                depth * .5,
                fontHeight * .9,
                {float(width / 2 - thickness + .003), float(center + sideHeight * .12), 0},
                {0, float(pi / 2), 0});
        if (detail)
            builder.decal("logo_b",
                std::min(.2, sideHeight * .25),
                {float(-(width / 2 - thickness + .003)), float(center - sideHeight * .05), 0},
                {0, float(-pi / 2), 0});
    };
    if (!stacked) {
        constexpr std::string_view labels[] = {"易碎物品", "此面向上", "保持干燥", "机械零件"};
        constexpr std::string_view codes[] = {"B4-117", "B4-204", "B4-318"};
        const auto code = options.code && !options.code->empty() ? *options.code : codes[seed % 3];
        create(1.1, 1, .9, true, options.label.value_or(labels[seed % 4]), code, true);
    } else {
        create(1.2, .95, 1, true, "重物", seed % 2 ? "几猫041" : "几猫040", true);
        const double x = random.range(-.1, .02), z = random.range(-.05, .05);
        const double sign = random.next() < .5 ? -1 : 1, angle = sign * random.range(.1, .16);
        builder.push({float(x), .95f, float(z)}, {0, float(angle), 0});
        create(.86, .6, .72, false, "易碎物品", "B4-204", false);
        builder.pop();
        const double tx = x + random.range(-.05, .05), tz = z + random.range(-.04, .04),
                     yaw = random.range(-.12, .12);
        builder.push({float(tx), 1.55f, float(tz)}, {0, float(yaw), 0});
        create(.55, .35, .45, false, "", "", false);
        builder.pop();
        const auto sideZ =
            [](double at, double x, double z, double angle, double half, double sign) {
                const double local = (at - x - sign * half * std::sin(angle)) / std::cos(angle);
                return z - local * std::sin(angle) + sign * half * std::cos(angle);
            };
        for (double at : {-.2, .17}) {
            MappedPoint ribbon[8];
            for (unsigned side = 0; side < 2; ++side) {
                const double sign = side == 0 ? 1 : -1;
                const MappedPoint points[] = {{at, .09, sign * .506},
                    {at, .956, sign * .506},
                    {at, 1.556, sideZ(at, x, z, angle, .36, sign) + sign * .006},
                    {at, 1.906, sideZ(at, tx, tz, yaw, .225, sign) + sign * .006}};
                for (unsigned i = 0; i < 4; ++i)
                    ribbon[side * 4 + i] = points[side == 0 ? i : 3 - i];
            }
            builder.add({"paint_orange", true},
                geometry_.ribbon(ribbon, 8, {.02, 0, 0}),
                {},
                {},
                {1, .8, .5});
            builder.add({"steel_worn", true},
                geometry_.chamferBox(
                    .06, .09, .025, .006, GeometryAnchor::Center, ChamferProfile::Cargo),
                {float(at), .62f, .516f},
                {},
                {.8, .8, .8});
            builder.add({"steel_dark", true},
                geometry_.cylinder(.008, .008, .07, 6, false),
                {float(at), .66f, .53f},
                {0, 0, float(-pi / 2)},
                {.8, .8, .8});
        }
    }
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-prop.size.x / 2, 0, -prop.size.z / 2},
        {prop.size.x / 2, prop.size.y, prop.size.z / 2},
        "wood"});
    return prop;
}

SourceProp SourcePropFactory::pallet(const SourcePropOptions& options, bool stacked) const
{
    const auto absoluteSeed =
        std::uint32_t(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    const auto seed = stacked ? absoluteSeed : absoluteSeed % 4;
    const std::string_view name = stacked ? "pallet_stack" : "pallet";
    const unsigned count =
        stacked ? unsigned(std::clamp(options.count == 0 ? 8 : options.count, 1, 12)) : 1;
    SourceProp prop{name, {1.2f, float(count * .144), 1}};
    PropBuilder builder(prop, geometry_, maximumParts_);
    SourceRandom random((seed + 1u) * 7919u + unsigned(name.size()) * 131u);
    for (unsigned layer = 0; layer < count; ++layer) {
        const bool top = layer == count - 1;
        bool broken = options.broken;
        if (stacked) {
            const double x = layer ? random.range(-.028, .028) : 0;
            const double z = layer ? random.range(-.022, .022) : 0;
            double yaw = random.range(-.035, .035);
            yaw += random.next() < .3 ? pi : 0;
            yaw += top ? random.range(-.06, .06) : 0;
            builder.push({float(x), float(layer * .144), float(z)}, {0, float(yaw), 0});
            broken = !top && random.next() < .2;
        }
        builder.cargoPallet(random, !stacked || top, broken, !stacked || layer % 3 == 0);
        if (stacked)
            builder.pop();
    }
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-.6f, 0, -.5f}, {.6f, prop.size.y, .5f}, "wood"});
    return prop;
}

SourceProp SourcePropFactory::tireStack(const SourcePropOptions& options) const
{
    const auto seed =
        static_cast<std::uint32_t>(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    const unsigned count = unsigned(std::clamp(options.count == 0 ? 4 : options.count, 1, 5));
    SourceProp prop{"tire_stack", {.8f, float(count) * .25f, .8f}};
    PropBuilder builder(prop, geometry_, maximumParts_);
    SourceRandom random((seed + 1u) * 7919u + 10u * 131u);
    const unsigned segments = count > 4 ? 16 : 20;
    for (unsigned layer = 0; layer < count; ++layer) {
        auto mesh = geometry_.tire(.39, .25, .215, segments);
        const double x = layer ? random.range(-.022, .022) : 0,
                     y = layer * .25 - (layer ? .004 : 0),
                     z = layer ? random.range(-.022, .022) : 0;
        const float rotation = static_cast<float>(random.next() * 6);
        const double shade = random.range(.75, 1), offset = layer * 3.1;
        builder.add({"tire", true},
            std::move(mesh),
            {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)},
            {0, rotation, 0},
            {1, 1, 1},
            [&](double px, double, double pz) -> Color {
                const double radius = std::hypot(px - x, pz - z);
                const double value = shade
                    * (radius < .23
                            ? .5
                            : .8 + .2 * cargoNoise(std::atan2(pz, px) * 3 + offset, radius * 30));
                return {value, value, value};
            });
    }
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-.4f, 0, -.4f}, {.4f, float(count) * .25f, .4f}, "rubber"});
    return prop;
}

SourceProp SourcePropFactory::trafficCone(const SourcePropOptions& options) const
{
    const auto seed =
        static_cast<std::uint32_t>(options.seed < 0 ? -std::int64_t(options.seed) : options.seed)
        % 3;
    SourceRandom random((seed + 1) * 7919u + 12u * 131u);
    SourceProp prop{
        "traffic_cone", options.lying ? core::Vec3{.72f, .36f, .36f} : core::Vec3{.36f, .7f, .36f}};
    PropBuilder builder(prop, geometry_, maximumParts_);
    const double offset = seed * 4.1;
    const auto position = options.lying ? core::Vec3{-.34f, .18f, 0} : core::Vec3{};
    const auto rotation = options.lying
        ? core::Quat::fromAxisAngle({0, 1, 0}, static_cast<float>(random.next() * 6))
            * core::Quat::fromAxisAngle({0, 0, 1}, static_cast<float>(-pi / 2 + .16))
        : core::Quat{};
    const auto paint = [&](double x, double y, double z) -> double {
        const double d = cargoNoise(std::atan2(z, x) * 3 + offset, y * 14);
        return d > .68 ? .45 : .85 + .15 * d;
    };
    const auto add =
        [&](PropMaterialBinding binding, assets::MeshAsset mesh, double shade, bool rubber) {
            builder.addOriented(binding,
                std::move(mesh),
                position,
                rotation,
                {1, 1, 1},
                [&](double x, double y, double z) -> Color {
                    const double value = rubber ? .9 : shade * paint(x, y, z);
                    return {value, value, value};
                });
        };
    add({"rubber", true},
        geometry_.chamferBox(.36, .03, .36, .008, GeometryAnchor::Bottom, ChamferProfile::Cargo),
        1,
        true);
    const auto radius = [](double h) {
        return .128 + ((.031 - .128) * (h - .05)) / (.685 - .05);
    };
    const PropMaterialBinding red{"plastic_red", true, false, 12734234},
        white{"plastic_grey", true, false, 13224386};
    const ProfilePoint first[] = {{.165, .03},
        {.15, .04},
        {.136, .05},
        {radius(.05), .05},
        {radius(.36), .36}},
                       second[] = {{radius(.36), .36}, {radius(.5), .5}},
                       third[] = {{radius(.5), .5}, {radius(.56), .56}},
                       fourth[] = {{radius(.56), .56}, {radius(.61), .61}},
                       last[] = {{radius(.61), .61},
                           {radius(.685), .685},
                           {.028, .696},
                           {.018, .7},
                           {.018, .7},
                           {0, .7}};
    add(red, geometry_.revolvedProfile(first, std::size(first), 16), 1, false);
    add(white, geometry_.revolvedProfile(second, std::size(second), 16), .85, false);
    add(red, geometry_.revolvedProfile(third, std::size(third), 16), 1, false);
    add(white, geometry_.revolvedProfile(fourth, std::size(fourth), 16), .85, false);
    add(red, geometry_.revolvedProfile(last, std::size(last), 16), 1, false);
    cargoGrime(prop, seed);
    prop.colliders.push_back({core::scale(prop.size, -.5f), core::scale(prop.size, .5f), "rubber"});
    prop.colliders.back().minimum.y = 0;
    prop.colliders.back().maximum.y = prop.size.y;
    return prop;
}

SourceProp SourcePropFactory::sandbags(const SourcePropOptions& options) const
{
    const auto seed =
        static_cast<std::uint32_t>(options.seed < 0 ? -std::int64_t(options.seed) : options.seed);
    const int courses = std::clamp(options.courses == 0 ? 5 : options.courses, 1, 7);
    constexpr double courseHeight = .18;
    SourceRandom random((seed + 1u) * 7919u + 8u * 131u);
    SourceProp prop{"sandbags", {2, float(courses * courseHeight), .6f}};
    PropBuilder builder(prop, geometry_, maximumParts_);
    const PropMaterialBinding fabric{"glove_fabric", true, false, 9207134};
    const auto bag = [&](double width, double depth, MappedPoint placement, double yaw) {
        const double height = courseHeight * random.range(1.02, 1.12);
        const double shade = random.next() < .3 ? random.range(.55, .75) : random.range(.82, 1);
        const double colorOffset = random.next() * 30;
        const core::Vec3 position{float(placement[0] + random.range(-.012, .012)),
            float(placement[1] + height / 2 - .004),
            float(placement[2] + random.range(-.012, .012))};
        const core::Vec3 rotation{
            float(random.range(-.03, .03)), float(yaw + random.range(-.06, .06)), 0};
        auto mesh = geometry_.segmentedRoundedBox(width,
            height,
            depth,
            std::min(height * .46, .075),
            3,
            3,
            3,
            GeometryAnchor::Center,
            BoxFace::NegativeY);
        const double offset = random.next() * 9, lean = random.range(-.05, .05),
                     compression = random.range(.4, 1);
        for (auto& v : mesh.vertices) {
            double x = v.position[0], y = v.position[1], z = v.position[2];
            const double u = x / (width / 2), w = z / (depth / 2), h = y / (height / 2);
            z *= (1 - .22 * std::pow(std::abs(u), 2.5)) * (h < 0 ? 1.05 : 1);
            y = (y + height / 2) * (1 - .3 * std::pow(std::abs(u), 3)) - height / 2;
            if (h > 0)
                y += .016 * std::cos(pi / 2 * u) * std::cos(pi / 2 * w);
            y -= compression * .018 * std::abs(u) * std::abs(u) * (h > -.9 ? 1 : 0) + lean * x * .3;
            const double noise = cargoNoise(x * 9 + offset, y * 9, z * 9 + offset) - .5;
            x += noise * .014;
            z += noise * .016;
            if (h > -.9)
                y += noise * .014;
            v.position[0] = static_cast<float>(x);
            v.position[1] = static_cast<float>(y);
            v.position[2] = static_cast<float>(z);
        }
        SourceGeometryFactory::weldCargoNormals(mesh);
        builder.add(fabric,
            std::move(mesh),
            position,
            rotation,
            {1, 1, 1},
            [&](double x, double y, double z) -> Color {
                const double n = cargoNoise(x * 7 + colorOffset, y * 7, z * 7);
                return {shade * (.85 + .15 * n), shade * (.84 + .15 * n), shade * (.8 + .16 * n)};
            });
        for (int sign : {1, -1}) {
            const MappedPoint seam[] = {
                {sign * (width / 2 - .004), random.range(-.008, .008), -depth * .27},
                {sign * (width / 2 - .002), random.range(-.008, .008), depth * .27}};
            builder.add(fabric,
                geometry_.ribbon(seam, 2, {sign * .009, .001, 0}),
                position,
                rotation,
                {shade * .9, shade * .9, shade * .9});
        }
    };
    for (int course = 0; course < courses; ++course) {
        const double height = course * courseHeight;
        const bool top = course == courses - 1;
        if (course % 2 == 0) {
            for (int i = 0; i < 3; ++i)
                for (int side : {1, -1}) {
                    if (top && i == 2 && side == 1 && courses > 2)
                        continue;
                    bag(.655, .3, {(i - 1) * .655, height, side * .148}, 0);
                }
        } else {
            for (int i = 0; i < 5; ++i) {
                if (top && i == 0 && courses > 2)
                    continue;
                bag(.585, .385, {(i - 2) * .392, height, 0}, pi / 2);
            }
        }
    }
    cargoGrime(prop, seed);
    prop.colliders.push_back({{-1, 0, -.3f}, {1, prop.size.y, .3f}, "dirt"});
    return prop;
}

SourceProp SourcePropFactory::jerseyBarrier(std::int32_t seed, bool stripe) const
{
    SourceProp prop{"jersey_barrier", {3, .81f, .6f}};
    PropBuilder builder(prop, geometry_, maximumParts_);
    auto random = propRandom(std::uint32_t(seed) + 11u);
    const double offset = seed * 3.7;
    const PropMaterialBinding concrete{"concrete", true}, rust{"steel_rust"},
        hazard{"hazard_stripes"};
    const ProfilePoint profile[] = {{-.3, 0},
        {.3, 0},
        {.3, .076},
        {.127, .33},
        {.1, .57},
        {.077, .79},
        {.06, .81},
        {-.06, .81},
        {-.077, .79},
        {-.1, .57},
        {-.127, .33},
        {-.3, .076}};
    core::pmr::Vector<double> stations{&core::defaultCpuMemoryResource()};
    stations.reserve(15);
    stations.insert(stations.end(), {-1.5, -1.47});
    for (double x = -1.25; x <= 1.26; x += .25)
        stations.push_back(x);
    stations.insert(stations.end(), {1.47, 1.5});
    std::array<std::array<double, 4>, 7> chips{};
    for (auto& chip : chips)
        chip = {(random.next() * 2 - 1) * 1.5,
            random.next() * .8,
            .08 + random.next() * .14,
            random.next() < .5 ? 1.0 : -1.0};
    BarrierMapper mapper;
    auto body =
        geometry_.loft(profile, 12, stations.data(), stations.size(), mapper, {true, false, true});
    builder.addRaw(concrete, std::move(body), [&](double x, double y, double z) {
        const double v =
            .86 + .2 * noise(x * 1.3 + offset, y * 3 + z * 2) + .08 * noise(x * 7, y * 9 + offset);
        Color color{v, v * .99, v * .97};
        color = mix(color, {v * .5, v * .48, v * .44}, smooth(.3, 0, y) * .8);
        const double stain = smooth(.55, .8, noise(x * 4.5 + offset, 3.3)) * smooth(.25, .8, y);
        color = mix(color, {v * .62, v * .6, v * .56}, stain * .6);
        const double band = smooth(.6, .85, noise(x * 2.1 + offset * 2, z * 3)) * smooth(.2, .33, y)
            * smooth(.62, .4, y);
        color = mix(color, {.22, .22, .22}, band * .65);
        for (const auto& chip : chips) {
            const double sign = z < 0 ? -1 : 1;
            if (sign == chip[3]) {
                const double distance = std::hypot(x - chip[0], y - chip[1]) / chip[2];
                if (distance < 1)
                    color = mix(color, {1.12, 1.1, 1.05}, (1 - distance) * .7);
            }
        }
        if (std::abs(x) > 1.4)
            color = mix(color, {1.08, 1.06, 1.02}, .4 * noise(y * 9, z * 9 + offset));
        return color;
    });
    for (int sign : {-1, 1})
        for (float x : {-.85f, .85f}) {
            builder.add(concrete,
                geometry_.plane(.3, .058),
                {x, .03f, sign * .3008f},
                {0, sign > 0 ? 0.0f : float(pi), 0},
                {.05, .05, .05});
            builder.box(concrete, .34, .012, .012, {x, .064f, sign * .3f}, .003, {.7, .7, .68});
        }
    for (double x : {-.9, .9}) {
        const MappedPoint path[] = {
            {x - .05, .8, 0}, {x - .04, .85, 0}, {x + .04, .85, 0}, {x + .05, .8, 0}};
        builder.addRaw(rust, geometry_.tube(path, 4, .008, 5, false, .5));
    }
    if (stripe) {
        builder.add(
            hazard, geometry_.plane(2.9, .118, true), {0, .8125f, 0}, {-float(pi / 2), 0, 0});
        for (int sign : {-1, 1})
            builder.add(hazard,
                geometry_.plane(2.9, .2, true),
                {0, .68f, sign * .0905f},
                {sign > 0 ? -.108f : .108f, sign > 0 ? 0.0f : float(pi), 0});
    }
    prop.colliders.push_back({{-1.5f, 0, -.3f}, {1.5f, .33f, .3f}, "concrete"});
    prop.colliders.push_back({{-1.5f, .33f, -.13f}, {1.5f, .81f, .13f}, "concrete"});
    return prop;
}

SourceProp SourcePropFactory::bollardPost(std::int32_t seed) const
{
    SourceProp prop{"bollard_post", {.17f, 1, .17f}};
    PropBuilder builder(prop, geometry_, maximumParts_);
    const PropMaterialBinding paint{"paint_yellow", true}, steel{"steel_galv"};
    const double offset = seed * 1.7, radius = .083;
    const double levels[] = {.012, .3, .6, .6001, .69, .6901, .78, .7801, .87, .8701, .955};
    for (unsigned i = 0; i < 10; ++i) {
        const double a = levels[i], b = levels[i + 1];
        if (b - a < .001)
            continue;
        const double middle = (a + b) / 2;
        const bool black = (middle > .6 && middle < .69) || (middle > .78 && middle < .87);
        builder.cylinder(paint,
            radius,
            radius,
            b - a,
            {0, static_cast<float>(middle), 0},
            14,
            true,
            {},
            [&](double x, double y, double z) -> Color {
                if (black)
                    return {.05, .05, .05};
                const double shade = (.55 + .45 * smooth(0, .35, y))
                    * (.9 + .2 * noise(x * 30 + offset, y * 6 + z * 30));
                return {shade, shade * .97, shade * .9};
            });
    }
    builder.add(paint,
        geometry_.sphere(radius, 14, 5, pi * 2, 0, pi / 2),
        {0, .955f, 0},
        {},
        {.95, .93, .88},
        {1, .55f, 1});
    builder.cylinder(steel, .085, .085, .012, {0, .006f, 0}, 4, false, {0, float(pi / 4), 0});
    builder.box(steel, .17, .012, .17, {0, .006f, 0}, .004);
    for (int x : {-1, 1})
        for (int z : {-1, 1})
            builder.cylinder(steel, .011, .011, .012, {x * .066f, .017f, z * .066f}, 6);
    builder.cylinder(
        paint, radius + .006, radius + .006, .02, {0, .022f, 0}, 14, true, {}, {.5, .48, .42});
    prop.colliders.push_back({{-.085f, 0, -.085f}, {.085f, 1, .085f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::bollardMooring(std::int32_t seed) const
{
    SourceProp prop{"bollard_mooring", {.7f, .6f, .7f}};
    PropBuilder builder(prop, geometry_, maximumParts_);
    const PropMaterialBinding steel{"steel_dark", true}, rust{"steel_rust"};
    const double offset = seed * 2.1;
    const auto paint = [&](double x, double y, double z) -> Color {
        const double band = smooth(.3, .4, y) * smooth(.47, .4, y);
        const double shade = .75 + .4 * noise(x * 6 + offset, z * 6 + y * 4) + band * .9;
        return {shade, shade * .97, shade * .93};
    };
    builder.cylinder(steel, .34, .35, .045, {0, .0225f, 0}, 20, false, {}, paint);
    builder.cylinder(rust, .37, .37, .006, {0, .003f, 0}, 20);
    for (unsigned i = 0; i < 6; ++i) {
        const double angle = (i * pi) / 3 + .3;
        auto bolt = geometry_.cylinder(.026, .026, .03, 6);
        // PA: expand to a non-indexed stream and recompute flat face normals.
        auto flat = geometry_.flatShaded(std::move(bolt));
        builder.add(rust,
            std::move(flat),
            {float(std::cos(angle) * .285), .058f, float(std::sin(angle) * .285)});
        builder.cylinder(rust,
            .013,
            .013,
            .022,
            {float(std::cos(angle) * .285), .08f, float(std::sin(angle) * .285)},
            6);
    }
    const ProfilePoint profile[] = {{.25, .045},
        {.21, .08},
        {.165, .16},
        {.145, .27},
        {.15, .36},
        {.17, .43},
        {.19, .5},
        {.17, .57},
        {.1, .6},
        {0, .602}};
    builder.addRaw(steel, geometry_.lathe(profile, 10, 18), paint);
    builder.cylinder(steel, .105, .115, .5, {0, .485f, 0}, 14, true, {0, 0, float(pi / 2)}, paint);
    for (int sign : {-1, 1}) {
        builder.add(
            steel, geometry_.sphere(.108, 14, 8), {sign * .25f, .485f, 0}, {}, {.55f, 1, 1}, paint);
        builder.cylinder(steel,
            .125,
            .125,
            .03,
            {sign * .235f, .485f, 0},
            14,
            false,
            {0, 0, float(pi / 2)},
            paint);
    }
    prop.colliders.push_back({{-.3f, 0, -.22f}, {.3f, .6f, .22f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::catwalk(PropSides rails) const
{
    if (unsigned(rails) > unsigned(PropSides::None))
        throw core::DiagnosticError("JIMAO-PROP-SIDE-SELECTION");
    SourceProp prop{"catwalk", {3, 1.1f, 1.2f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    const PropMaterialBinding dark{"steel_dark"}, yellow{"paint_yellow"}, galv{"steel_galv"};
    constexpr double l = .05;
    for (double u = -.51; u <= .511; u += .034)
        b.add(galv, geometry_.box(2.98, .03, .004), {0, float(l - .015), float(u)});
    for (double u = -1.45; u <= 1.451; u += .1)
        b.add(galv, geometry_.box(.006, .006, 1.04), {float(u), float(l - .004), 0});
    for (int u : {-1, 1}) {
        b.add(galv, geometry_.box(2.99, .032, .005), {0, float(l - .016), float(u * .525)});
        b.add(galv, geometry_.box(.005, .032, 1.05), {float(u * 1.493), float(l - .016), 0});
    }
    for (int u : {-1, 1})
        b.box(dark, 3, .18, .06, {0, float(l - .09), float(u * .565)}, .008);
    for (double u : {-1.45, -.5, .5, 1.45})
        b.box(dark, .05, .1, 1.08, {float(u), float(l - .085), 0}, .006);
    prop.colliders.push_back({{-1.5f, float(l - .08), -.6f}, {1.5f, float(l), .6f}, "metal"});
    for (int u : {-1, 1}) {
        if (rails == PropSides::None || (rails == PropSides::Left && u != -1)
            || (rails == PropSides::Right && u != 1))
            continue;
        const float h = float(u * .565);
        b.box(dark, 3, .1, .008, {0, float(l + .05), float(u * .535)}, 0);
        for (double f : {-1.42, 0., 1.42}) {
            b.box(yellow, .045, 1.07, .045, {float(f), float(l + .52), h}, .006);
            b.box(dark, .09, .012, .09, {float(f), float(l + .006), h}, 0);
        }
        b.bar(yellow, {-1.5f, float(l + 1.05), h}, {1.5f, float(l + 1.05), h}, .021, 7, true);
        b.bar(yellow, {-1.5f, float(l + .55), h}, {1.5f, float(l + .55), h}, .016, 6, true);
        prop.colliders.push_back(
            {{-1.5f, float(l), h - .035f}, {1.5f, float(l + 1.05), h + .035f}, "metal"});
    }
    return prop;
}

SourceProp SourcePropFactory::fencePanel(const SourcePropOptions& options) const
{
    if (unsigned(options.posts) > unsigned(PropSides::None))
        throw core::DiagnosticError("JIMAO-PROP-SIDE-SELECTION");
    SourceProp prop{"fence_panel", {3, 2.4f, .08f}};
    PropBuilder b(prop, geometry_, maximumParts_);
    auto random = propRandom(std::uint32_t(options.seed) + 5u);
    const PropMaterialBinding galv{"steel_galv"}, concrete{"concrete", true},
        chain{"chainlink", false, true};
    const double lean = options.forwardLean ? 1 : -1;
    for (double p : {-1.5, 1.5}) {
        if (options.posts == PropSides::None || (options.posts == PropSides::Left && p > 0)
            || (options.posts == PropSides::Right && p < 0))
            continue;
        b.add(concrete,
            geometry_.chamferBox(.32, .09, .32, .02),
            {float(p), .035f, 0},
            {},
            {1, 1, 1},
            [](double, double y, double) -> Color {
                const auto g = .6 + .4 * smooth(0, .08, y);
                return {g, g, g};
            });
        b.cylinder(galv, .03, .03, 2.02, {float(p), 1.05f, 0}, 8, true);
        b.cylinder(galv, .05, .05, .012, {float(p), .086f, 0}, 8);
        b.bar(galv, {float(p), 2.02f, 0}, {float(p), 2.38f, float(lean * .36)}, .019, 6, true);
        b.cylinder(galv, .034, .034, .05, {float(p), 2.03f, 0}, 8);
        for (double d : {.2, 1.05, 1.9})
            b.cylinder(galv, .034, .034, .03, {float(p), float(d), 0}, 8, true);
    }
    b.bar(galv, {-1.5f, 2, .036f}, {1.5f, 2, .036f}, .021, 7);
    for (double p : {.09, 1.02})
        b.bar(galv, {-1.5f, float(p), .012f}, {1.5f, float(p), .012f}, .0035, 4);
    b.box(galv, .008, 1.9, .02, {-1.462f, 1.03f, .012f}, 0);
    b.box(galv, .008, 1.9, .02, {1.462f, 1.03f, .012f}, 0);
    auto panel = geometry_.plane(2.92, 1.93, false, 6, 3);
    for (auto& v : panel.vertices) {
        const double x = v.position[0], y = v.position[1];
        v.uv[0] = float(x + 1.5);
        v.uv[1] = float(y + 1);
        v.position[2] = float(
            .012 + .02 * (noise(x * 1.3 + options.seed, y * 1.5) - .5) * (1 - std::abs(x) / 1.46));
    }
    SourceGeometryFactory::recomputeNormals(panel);
    b.add(chain, std::move(panel), {0, 1.025f, 0});
    for (unsigned p = 0; p < 3; ++p) {
        const double d = .3 + p * .33, v = 2.02 + d * .36, g = lean * d * .36;
        b.bar(galv, {-1.5f, float(v), float(g)}, {1.5f, float(v), float(g)}, .0032, 4);
        for (double x = -1.42 + (p % 2) * .09; x < 1.45; x += .18) {
            const float rx = float(random.next() * 3), rz = float(.8 + random.next());
            b.rotatedBox(galv, .004, .032, .004, {float(x), float(v), float(g)}, {rx, 0, rz});
        }
    }
    for (unsigned p = 0; p < 5; ++p)
        b.add(galv, geometry_.box(.012, .012, .03), {float(-1.2 + p * .6), 2, .02f});
    prop.colliders.push_back({{-1.5f, 0, -.04f}, {1.5f, 2.4f, .04f}, "metal"});
    return prop;
}

SourceProp SourcePropFactory::stairsMetal() const
{
    SourceProp prop{"stairs_metal", {3, 2.6f, 1}};
    PropBuilder b(prop, geometry_, maximumParts_);
    const PropMaterialBinding diamond{"diamond_plate"}, dark{"steel_dark"}, yellow{"paint_yellow"},
        galv{"steel_galv"};
    constexpr double u = -1.5, l = .2, c = .2, f = u + 12 * c, d = 13 * l;
    for (unsigned g = 0; g < 12; ++g) {
        const double x = (g + 1) * l, y = u + g * c;
        b.box(diamond, .25, .03, .9, {float(y + .125), float(x - .015), 0}, .005);
        b.box(yellow, .035, .034, .9, {float(y + .016), float(x - .015), 0}, .006);
        for (int side : {-1, 1})
            b.box(dark, .2, .05, .01, {float(y + .13), float(x - .05), float(side * .452)}, 0);
        prop.colliders.push_back({{float(y), 0, -.5f}, {float(y + c), float(x), .5f}, "metal"});
    }
    for (int side : {-1, 1}) {
        b.beam(dark,
            {float(u + .07), .13f, float(side * .465)},
            {float(f + .04), 2.5f, float(side * .465)},
            .24,
            .014,
            .004);
        b.box(galv, .3, .012, .12, {float(u + .06), .006f, float(side * .465)}, 0);
        for (double x : {-.08, .1})
            b.cylinder(galv, .012, .012, .02, {float(u + .06 + x), .02f, float(side * .5)}, 6);
    }
    b.box(diamond, .64, .035, .96, {float(f + .3), float(d - .0175), 0}, .005);
    b.box(yellow, .035, .038, .96, {float(f + .016), float(d - .0175), 0}, .006);
    for (int side : {-1, 1})
        b.box(dark, .66, .16, .06, {float(f + .3), float(d - .115), float(side * .47)}, .008);
    b.box(dark, .06, .16, .96, {1.47f, float(d - .115), 0}, .008);
    b.box(dark, .06, .12, .9, {float(f + .02), float(d - .1), 0}, .008);
    for (int side : {-1, 1}) {
        b.box(dark, .08, d - .19, .08, {1.44f, float((d - .19) / 2), float(side * .45)}, .008);
        b.box(galv, .18, .012, .18, {1.44f, .006f, float(side * .45)}, 0);
        b.beam(dark,
            {1.44f, 1.5f, float(side * .45)},
            {float(f + .1), float(d - .2), float(side * .45)},
            .05,
            .05,
            .006);
    }
    b.beam(dark, {1.44f, .15f, -.42f}, {1.44f, 2.2f, .42f}, .045, .008, 0);
    b.beam(dark, {1.44f, .15f, .42f}, {1.44f, 2.2f, -.42f}, .045, .008, 0);
    b.box(dark, .06, .06, .82, {1.44f, 1.2f, 0}, .006);
    prop.colliders.push_back({{float(f), float(d - .2), -.5f}, {1.5f, float(d), .5f}, "metal"});
    for (int side : {-1, 1})
        prop.colliders.push_back({{1.4f, 0, float(side * .45 - .04)},
            {1.48f, float(d - .2), float(side * .45 + .04)},
            "metal"});
    const auto height = [](double x) {
        return ((x - u) / c) * l + l;
    };
    for (int side : {-1, 1}) {
        const float x = float(side * .485);
        const std::array<ProfilePoint, 5> posts{{{u + .1, height(u + .1)},
            {u + .9, height(u + .9) - .1},
            {u + 1.7, height(u + 1.7) - .1},
            {f + .03, d},
            {1.47, d}}};
        for (const auto& post : posts) {
            b.bar(yellow,
                {float(post[0]), float(post[1] - .12), x},
                {float(post[0]), float(post[1] + 1), x},
                .019,
                7);
            b.box(dark,
                .07,
                .1,
                .012,
                {float(post[0]), float(post[1] - .1), float(x - side * .012)},
                0);
        }
        for (double h : {1., .52}) {
            const double radius = h == 1 ? .021 : .016;
            b.bar(yellow,
                {float(posts[0][0]), float(posts[0][1] + h), x},
                {float(posts[3][0]), float(posts[3][1] + h), x},
                radius,
                7);
            b.bar(yellow,
                {float(posts[3][0]), float(posts[3][1] + h), x},
                {float(posts[4][0]), float(posts[4][1] + h), x},
                radius,
                7);
            for (unsigned index : {3u, 0u, 4u})
                b.add(yellow,
                    geometry_.sphere(radius * 1.05, 7, 5),
                    {float(posts[index][0]), float(posts[index][1] + h), x});
        }
        b.box(dark, .6, .1, .008, {float(f + .3), float(d + .05), float(side * .476)}, 0);
        prop.colliders.push_back({{float(f), float(d), float(x - .03)},
            {1.5f, float(d + 1.02), float(x + .03)},
            "metal"});
    }
    return prop;
}
} // namespace arp::jimao::native
