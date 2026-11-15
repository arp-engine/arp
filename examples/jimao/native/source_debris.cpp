#include "source_debris.h"

#include "core/diagnostics/diagnostic_error.h"
#include "source_geometry_recipe.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
void require(bool value, const char* id)
{
    if (!value)
        throw core::DiagnosticError(id);
}

bool finite(core::Vec3 p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

unsigned assemble(SourceSceneBuilder& scene,
    const assets::MeshAsset& mesh,
    PropMaterialBinding material,
    unsigned count)
{
    require(count > 0, "JIMAO-VISUAL-BODY-CAPACITY");
    SourceProp prop;
    prop.parts.reserve(count);
    prop.articulations.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        prop.articulations.push_back({i + 1, {}, {}});
        PropPart part;
        part.mesh = mesh;
        part.material = material;
        part.group = i + 1;
        part.castShadow = false;
        part.colors.assign(mesh.vertices.size(), {1, 1, 1});
        prop.parts.push_back(std::move(part));
    }
    const auto id = scene.add(prop);
    for (unsigned i = 0; i < count; ++i)
        scene.visible(id, i + 1, false);
    return id;
}
} // namespace

assets::MeshAsset SourceDebrisPool::geometry(const SourceGeometryFactory& factory)
{
    auto mesh = factory.segmentedRoundedBox(1, 1, 1, 0, 2, 1, 2);
    double state = 1234.5;
    const auto random = [&]() {
        state = std::sin(state * 12.9898 + 78.233) * 43758.5453;
        state -= std::floor(state);
        return state;
    };

    struct Corner {
        std::array<float, 3> key;
        MappedPoint value;
    };

    core::pmr::Vector<Corner> corners{&core::defaultCpuMemoryResource()};
    corners.reserve(mesh.vertices.size());
    for (auto& v : mesh.vertices) {
        const std::array<float, 3> key{v.position[0], v.position[1], v.position[2]};
        const auto found = std::find_if(corners.begin(), corners.end(), [&](const auto& p) {
            return p.key == key;
        });
        MappedPoint p{};
        if (found != corners.end())
            p = found->value;
        else {
            double x = key[0], y = key[1], z = key[2];
            const double f = std::abs(x) > .49 && std::abs(z) > .49 ? .72 + random() * .2 : 1;
            x = x * f + (random() - .5) * .14;
            z = z * f + (random() - .5) * .14;
            y = y * (.8 + random() * .3) + (random() - .5) * .1;
            p = {x, y, z};
            corners.push_back({key, p});
        }
        for (unsigned axis = 0; axis < 3; ++axis)
            v.position[axis] = float(p[axis]);
    }
    return factory.flatShaded(std::move(mesh));
}

SourceDebrisPool::SourceDebrisPool(
    SourceSceneBuilder& scene, GeometryBudget budget, unsigned capacity)
    : scene_(scene)
{
    entries_.resize(capacity);
    PropMaterialBinding material;
    material.vertexColors = true;
    material.modelSurface = SourceModelSurface{{1, 1, 1}, .82, .05, -1};
    instance_ = assemble(scene, geometry(SourceGeometryFactory(budget)), material, capacity);
}

void SourceDebrisPool::clear()
{
    for (unsigned i = 0; i < entries_.size(); ++i) {
        entries_[i].state = 0;
        scene_.visible(instance_, i + 1, false);
    }
    live_ = 0;
}

void SourceDebrisPool::add(core::Vec3 pos,
    core::Vec3 velocity,
    core::Vec3 size,
    core::Vec3 color,
    double life,
    double floor,
    SourceRandom& rng)
{
    require(finite(pos) && finite(velocity) && finite(size) && size.x > 0 && size.y > 0
            && size.z > 0 && std::isfinite(life) && life > 0 && std::isfinite(floor),
        "JIMAO-DEBRIS-EMIT-CONTRACT");
    const auto index = next_;
    next_ = (next_ + 1) % unsigned(entries_.size());
    auto& p = entries_[index];
    p.px = pos.x;
    p.py = pos.y;
    p.pz = pos.z;
    p.vx = velocity.x;
    p.vy = velocity.y;
    p.vz = velocity.z;
    const double x = rng.next() - .5, y = rng.next() - .5, z = rng.next() - .5,
                 n = std::hypot(x, y, z), inv = n == 0 ? 1 : 1 / n;
    p.ax = float(x * inv);
    p.ay = float(y * inv);
    p.az = float(z * inv);
    p.angle = float(rng.next() * 6.28);
    p.spin = float((rng.next() - .5) * 50);
    p.sx = size.x;
    p.sy = size.y;
    p.sz = size.z;
    p.age = 0;
    p.life = float(life);
    p.floor = float(floor);
    p.state = 1;
    scene_.vertexColor(instance_, index + 1, color);
}

void SourceDebrisPool::update(double dt)
{
    require(std::isfinite(dt) && dt >= 0, "JIMAO-DEBRIS-DELTA");
    live_ = 0;
    for (unsigned i = 0; i < entries_.size(); ++i) {
        auto& p = entries_[i];
        if (!p.state)
            continue;
        p.age = float(p.age + dt);
        const double left = double(p.life) - p.age;
        if (left <= 0) {
            p.state = 0;
            scene_.visible(instance_, i + 1, false);
            continue;
        }
        ++live_;
        if (p.state == 2 && left > .5)
            continue;
        if (p.state == 1) {
            p.vy = float(p.vy - 9.81 * dt);
            p.px = float(p.px + p.vx * dt);
            p.py = float(p.py + p.vy * dt);
            p.pz = float(p.pz + p.vz * dt);
            p.angle = float(p.angle + p.spin * dt);
            const double floor = double(p.floor) + std::min({p.sx, p.sy, p.sz}) * .5;
            if (p.py < floor && p.vy < 0) {
                p.py = float(floor);
                if (p.vy > -1.2) {
                    p.state = 2;
                    p.vx = p.vy = p.vz = 0;
                } else {
                    p.vy = float(-p.vy * .32);
                    p.vx = float(p.vx * .55);
                    p.vz = float(p.vz * .55);
                    p.spin = float(p.spin * .5);
                }
            }
        }
        const float fade = float(left < .5 ? left / .5 : 1);
        scene_.pose(instance_,
            i + 1,
            core::Quat::fromAxisAngle({p.ax, p.ay, p.az}, p.angle),
            {p.px, p.py, p.pz},
            {p.sx * fade, p.sy * fade, p.sz * fade});
        scene_.visible(instance_, i + 1, true);
    }
}

assets::MeshAsset SourceShellPool::geometry(const SourceGeometryFactory& factory)
{
    constexpr ProfilePoint source[] = {{0, 0},
        {.006076, 0},
        {.0062, .0012},
        {.005083999999999999, .0022},
        {.005083999999999999, .0034},
        {.006013999999999999, .0046},
        {.005889999999999999, .036399999999999995},
        {.004092, .0416},
        {.003968, .052},
        {.003224, .052},
        {.0031, .044719999999999996}};
    std::array<ProfilePoint, std::size(source)> points{};
    for (unsigned i = 0; i < points.size(); ++i)
        points[i] = {source[i][0], source[i][1] - .052 / 2};
    auto mesh = factory.lathe(points.data(), points.size(), 10);
    SourceGeometryFactory::recomputeNormals(mesh);
    return mesh;
}

SourceShellPool::SourceShellPool(SourceSceneBuilder& scene,
    EnginePhysics& physics,
    SourceShellSink& sink,
    GeometryBudget budget,
    unsigned capacity)
    : scene_(scene), physics_(physics), sink_(sink)
{
    require(capacity > 0, "JIMAO-SHELL-CAPACITY");
    surfaceCapacity_ = std::string_view("concrete").size();
    for (const auto& c : physics.colliders())
        surfaceCapacity_ = std::max(surfaceCapacity_, c.surface.size());
    entries_.resize(capacity);
    for (auto& entry : entries_)
        entry.surface.reserve(surfaceCapacity_);
    PropMaterialBinding material;
    material.name = "brass";
    instance_ = assemble(scene, geometry(SourceGeometryFactory(budget)), material, capacity);
}

void SourceShellPool::clear()
{
    for (unsigned i = 0; i < entries_.size(); ++i) {
        entries_[i].state = 0;
        scene_.visible(instance_, i + 1, false);
    }
}

void SourceShellPool::floor(Entry& p)
{
    const auto hit = physics_.raycast({p.px, p.py + .25f, p.pz}, {0, -1, 0}, 6);
    p.floor = hit ? hit->position.y : -50;
    const auto surface = hit ? hit->surface : std::string_view("concrete");
    require(surface.size() <= surfaceCapacity_, "JIMAO-SHELL-SURFACE-ADMISSION");
    p.surface = surface;
}

void SourceShellPool::add(core::Vec3 pos, core::Vec3 velocity, SourceRandom& rng)
{
    require(finite(pos) && finite(velocity), "JIMAO-SHELL-EMIT-CONTRACT");
    auto& p = entries_[next_];
    next_ = (next_ + 1) % unsigned(entries_.size());
    p.px = pos.x;
    p.py = pos.y;
    p.pz = pos.z;
    p.vx = velocity.x;
    p.vy = velocity.y;
    p.vz = velocity.z;
    const auto q = SourceGeometryRecipe::rotation(
        {float(rng.next() * 6.28), float(rng.next() * 6.28), float(rng.next() * 6.28)});
    p.qx = q.x;
    p.qy = q.y;
    p.qz = q.z;
    p.qw = q.w;
    p.wx = float((rng.next() - .5) * 40);
    p.wy = float((rng.next() - .5) * 20);
    p.wz = float((rng.next() - .5) * 40);
    p.age = p.rest = 0;
    p.state = 1;
    p.bounces = 0;
    floor(p);
}

void SourceShellPool::update(double dt, SourceRandom& rng)
{
    require(std::isfinite(dt) && dt >= 0, "JIMAO-SHELL-DELTA");
    for (unsigned i = 0; i < entries_.size(); ++i) {
        auto& p = entries_[i];
        if (!p.state)
            continue;
        p.age = float(p.age + dt);
        double scale = 1;
        if (p.state == 1) {
            p.vy = float(p.vy - 9.81 * dt);
            p.px = float(p.px + p.vx * dt);
            p.py = float(p.py + p.vy * dt);
            p.pz = float(p.pz + p.vz * dt);
            const double wx = p.wx, wy = p.wy, wz = p.wz, x = p.qx, y = p.qy, z = p.qz, w = p.qw,
                         t = .5 * dt, nx = x + t * (wx * w + wy * z - wz * y),
                         ny = y + t * (wy * w + wz * x - wx * z),
                         nz = z + t * (wz * w + wx * y - wy * x),
                         nw = w - t * (wx * x + wy * y + wz * z),
                         length = std::hypot(std::hypot(nx, ny), std::hypot(nz, nw)),
                         inv = length == 0 ? 1 : 1 / length;
            p.qx = float(nx * inv);
            p.qy = float(ny * inv);
            p.qz = float(nz * inv);
            p.qw = float(nw * inv);
            const double contact = p.floor + .0065;
            if (p.py < contact && p.vy < 0) {
                p.py = float(contact);
                const auto bounces = p.bounces++;
                if (bounces < 2)
                    sink_.shellBounce({p.px, p.py, p.pz}, p.surface);
                if (p.vy > -.9 || bounces >= 4) {
                    p.state = 2;
                    p.vx = p.vy = p.vz = 0;
                    const auto q = core::Quat::fromAxisAngle({0, 0, 1}, float(rng.next() * 6.28))
                        * core::Quat::fromAxisAngle({1, 0, 0}, float(3.14159265358979323846 / 2));
                    p.qx = q.x;
                    p.qy = q.y;
                    p.qz = q.z;
                    p.qw = q.w;
                } else {
                    p.vy = float(-p.vy * (.32 + rng.next() * .16));
                    p.vx = float(p.vx * .6 + (rng.next() - .5) * .6);
                    p.vz = float(p.vz * .6 + (rng.next() - .5) * .6);
                    p.wx = float((rng.next() - .5) * 50);
                    p.wy = float((rng.next() - .5) * 30);
                    p.wz = float((rng.next() - .5) * 50);
                    if (!bounces)
                        floor(p);
                }
            }
            if (p.age > 8)
                p.state = 2;
        } else {
            p.rest = float(p.rest + dt);
            if (p.rest < 4 && p.rest > dt * 1.5)
                continue;
            if (p.rest >= 4.7) {
                p.state = 0;
                scene_.visible(instance_, i + 1, false);
                continue;
            }
            if (p.rest >= 4)
                scale = 1 - (p.rest - 4) / .7;
        }
        scene_.pose(instance_,
            i + 1,
            {p.qx, p.qy, p.qz, p.qw},
            {p.px, p.py, p.pz},
            {float(scale), float(scale), float(scale)});
        scene_.visible(instance_, i + 1, true);
    }
}
} // namespace arp::jimao::native
