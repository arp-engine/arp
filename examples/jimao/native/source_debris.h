#pragma once

#include "source_random.h"
#include "source_scene_builder.h"

namespace arp::jimao::native {
class SourceShellSink {
public:
    virtual ~SourceShellSink() = default;
    virtual void shellBounce(core::Vec3, std::string_view surface) = 0;
};

// $1/Z1 are visual transient trajectories, with collision floors and surface
// identity queried through the engine. They do not implement gameplay collision.
class SourceDebrisPool final {
public:
    SourceDebrisPool(SourceSceneBuilder&, GeometryBudget, unsigned capacity = 256);
    void clear();
    void add(core::Vec3 position,
        core::Vec3 velocity,
        core::Vec3 dimensions,
        core::Vec3 linearColor,
        double life,
        double floor,
        SourceRandom&);
    void update(double delta);

    unsigned live() const { return live_; }

private:
    struct Entry {
        float px, py, pz, vx, vy, vz, ax, ay, az, angle, spin, sx, sy, sz, age, life, floor;
        unsigned state = 0;
    };

    static assets::MeshAsset geometry(const SourceGeometryFactory&);
    SourceSceneBuilder& scene_;
    core::pmr::Vector<Entry> entries_{&core::defaultCpuMemoryResource()};
    unsigned instance_, next_ = 0, live_ = 0;
};

class SourceShellPool final {
public:
    SourceShellPool(SourceSceneBuilder&,
        EnginePhysics&,
        SourceShellSink&,
        GeometryBudget,
        unsigned capacity = 60);
    void clear();
    void add(core::Vec3, core::Vec3, SourceRandom&);
    void update(double delta, SourceRandom&);

private:
    struct Entry {
        float px = 0, py = 0, pz = 0, vx = 0, vy = 0, vz = 0, qx = 0, qy = 0, qz = 0, qw = 1,
              wx = 0, wy = 0, wz = 0, age = 0, rest = 0, floor = 0;
        unsigned state = 0, bounces = 0;
        core::pmr::String surface{&core::defaultCpuMemoryResource()};
    };

    void floor(Entry&);
    static assets::MeshAsset geometry(const SourceGeometryFactory&);
    SourceSceneBuilder& scene_;
    EnginePhysics& physics_;
    SourceShellSink& sink_;
    core::pmr::Vector<Entry> entries_{&core::defaultCpuMemoryResource()};
    unsigned instance_, next_ = 0;
    std::size_t surfaceCapacity_ = 0;
};
} // namespace arp::jimao::native
