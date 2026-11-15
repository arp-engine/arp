#pragma once

#include "source_debris.h"
#include "source_effect_atlas.h"
#include "source_impact_decals.h"
#include "source_particles.h"
#include "source_recipe_vector.h"

namespace arp::jimao::native {
class SourceEffectServices {
public:
    virtual ~SourceEffectServices() = default;
    virtual void flash(
        core::Vec3, std::uint32_t color, double intensity, double range, double life) = 0;
    virtual void explosion(core::Vec3, double size) = 0;
    virtual std::optional<unsigned> acquireFireLight(
        core::Vec3, std::uint32_t color, double range) = 0;
    virtual void fireLight(unsigned, double intensity) = 0;
    virtual void releaseFireLight(unsigned) = 0;
};
enum class SourceEmitterKind { Steam, Smolder, Embers, Fire, Drip };

struct SourceEmitterHandle {
    unsigned index, generation;
};

struct SourceSmokeOptions {
    double size = 1, life = 2.5, rise = .6, alpha = .4;
    unsigned count = 3;
    core::Vec3 color{.32f, .32f, .33f}, velocity{};
};

struct SourceEffectsBudget {
    unsigned lit, additive, tracers, debris, shells, decals, emitters;
    std::size_t atlasPixels;
    GeometryBudget geometry;
    CanvasBudget canvas;
};

struct SourceEffectsStats {
    unsigned lit, additive, tracers, debris, droppedLit, droppedAdditive, droppedEmitters;
};

// Cf/1 owns the source's distinct lit/additive, tracer, debris, shell, decal and
// persistent-emitter lifetimes. Services are mandatory typed bindings.
class SourceEffects final {
public:
    SourceEffects(SourceSceneBuilder&,
        EnginePhysics&,
        const SourceGroundSampler&,
        SourceEffectServices&,
        SourceShellSink&,
        SourceRandom,
        SourceEffectsBudget);
    void update(double delta, core::Vec3 eye, double fov, unsigned height);
    void clear();
    void sparks(core::Vec3, core::Vec3 normal = {0, 1, 0}, unsigned count = 12);
    void smoke(core::Vec3, const SourceSmokeOptions& options = {});
    double dust(core::Vec3,
        core::Vec3 normal = {0, 1, 0},
        double scale = 1,
        core::Vec3 color = {.5f, .48f, .45f});
    void splash(core::Vec3, double scale = 1);
    void debris(core::Vec3,
        core::Vec3 normal = {0, 1, 0},
        unsigned count = 6,
        double size = .06,
        double speed = 5,
        core::Vec3 color = {.4f, .39f, .37f},
        double spread = 1);
    void impact(core::Vec3,
        core::Vec3 normal,
        std::string_view surface,
        core::Vec3 direction,
        bool enemy = false);
    void tracer(core::Vec3,
        core::Vec3,
        core::Vec3 color = {1, .8f, .46f},
        double intensity = 16,
        double speed = 260,
        double width = .024,
        bool trail = true);
    void muzzleFlash(
        core::Vec3, core::Vec3 direction, double scale = 1, core::Vec3 color = {1, .68f, .32f});
    void shell(core::Vec3, core::Vec3);
    void explosion(core::Vec3, double scale = 1);
    void decal(core::Vec3, core::Vec3, SourceImpactDecal, std::optional<double> size = {});
    void step(core::Vec3, std::string_view surface, bool sprint);
    void land(core::Vec3, std::string_view surface, double speed);
    std::optional<SourceEmitterHandle> addEmitter(
        core::Vec3, SourceEmitterKind, double scale = 1, std::optional<double> ttl = {});
    void moveEmitter(SourceEmitterHandle, core::Vec3);
    void stopEmitter(SourceEmitterHandle);
    SourceEffectsStats stats() const;

private:
    using V = RecipeVector3;

    struct Emitter {
        bool active = false;
        SourceEmitterKind kind = SourceEmitterKind::Steam;
        V position;
        double acc = 0, acc2 = 0, ttl = 0, scale = 1, shade = 1, time = 0, drop = -1;
        std::optional<unsigned> light;
        unsigned generation = 0;
    };

    static PropEffect effect(SourceSceneBuilder&, SourceEffectProfile, SourceEffectsBudget);

    double random() { return random_.next(); }

    double range(double a, double b) { return a + (b - a) * random(); }

    V direction(V, double spread);
    double shade(V, std::optional<V> normal = {});
    double floor(V);
    SourceParticle* lit(V,
        V,
        double life,
        double start,
        double end,
        V color,
        double alpha,
        double shade,
        double drag,
        double rise,
        double wind,
        int frame);
    SourceParticle* spark(V, V, double life, double size, V color, unsigned flags);
    SourceParticle* glow(V, double life, double start, double end, V color, unsigned frame);
    SourceParticle* ring(V, double life, double start, double end, V color);
    void sparkBurst(V,
        V,
        unsigned,
        double minSpeed,
        double maxSpeed,
        double spread,
        double minLife,
        double maxLife,
        V color,
        unsigned flags);
    void debrisBurst(V,
        V,
        unsigned,
        double minSpeed,
        double maxSpeed,
        V minSize,
        V maxSize,
        V color,
        double spread,
        double floor);
    std::optional<SourceEmitterHandle> emitter(
        V, SourceEmitterKind, double ttl, double scale, std::optional<double> shade = {});
    void updateEmitters(double);
    Emitter& resolve(SourceEmitterHandle);
    SourceSceneBuilder& scene_;
    EnginePhysics& physics_;
    const SourceGroundSampler& ground_;
    SourceEffectServices& services_;
    SourceRandom random_;
    PropEffect litEffect_, addEffect_;
    SourceEffectStream litStream_, addStream_;
    SourceParticlePool lit_, add_;
    SourceTracerPool tracers_;
    SourceDebrisPool debris_;
    SourceShellPool shells_;
    SourceImpactDecals decals_;
    std::array<Emitter, 24> emitters_{};
    core::Vec3 eye_{};
    double time_ = 0, lastImpactFlash_ = -1, lastTrail_ = -1;
    unsigned droppedEmitters_ = 0;
};
} // namespace arp::jimao::native
