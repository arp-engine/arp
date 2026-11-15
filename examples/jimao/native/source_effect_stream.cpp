#include "source_effect_stream.h"

#include "core/diagnostics/diagnostic_error.h"

#include <limits>

namespace arp::jimao::native {
SourceEffectStream::SourceEffectStream(SourceSceneBuilder& scene,
    PropEffect effect,
    unsigned capacity,
    int order,
    SourceEffectQuadShape shape,
    std::span<const SourceEffectAttributes> initial)
    : scene_(scene), capacity_(capacity)
{
    if (!capacity || capacity > std::numeric_limits<unsigned>::max() / 6
        || (!initial.empty() && initial.size() != capacity))
        throw core::DiagnosticError("JIMAO-EFFECT-STREAM-CAPACITY");
    const bool rain = effect.profile == SourceEffectProfile::Rain
        || effect.profile == SourceEffectProfile::Splash;
    const bool particles = effect.profile == SourceEffectProfile::LitParticles
        || effect.profile == SourceEffectProfile::AddParticles;
    if ((!rain && !particles) || (rain != (shape == SourceEffectQuadShape::RainStrip)))
        throw core::DiagnosticError("JIMAO-EFFECT-STREAM-PROFILE");
    pending_.reserve(capacity);
    SourceProp prop;
    prop.articulations.push_back({1, {}, {}});
    PropPart part;
    part.group = 1;
    part.material.effect = effect;
    part.castShadow = part.receiveShadow = false;
    part.renderOrder = order;
    part.mesh.vertices.reserve(std::size_t(capacity) * 4);
    part.mesh.indices.reserve(std::size_t(capacity) * 6);
    part.colors.reserve(std::size_t(capacity) * 4);
    part.effectAttributes.reserve(std::size_t(capacity) * 4);
    const float bottom = shape == SourceEffectQuadShape::RainStrip ? 0.f : -.5f, top = bottom + 1;
    const std::array<std::array<float, 2>, 4> corners{
        {{-.5f, bottom}, {.5f, bottom}, {.5f, top}, {-.5f, top}}};
    for (unsigned i = 0; i < capacity; ++i) {
        const auto base = unsigned(part.mesh.vertices.size());
        for (const auto& c : corners) {
            assets::MeshVertex v{{c[0], c[1], 0}, {0, 0, 1}, {c[0] + .5f, c[1] - bottom}};
            part.mesh.vertices.push_back(v);
            part.colors.push_back({1, 1, 1});
            part.effectAttributes.push_back(
                initial.empty() ? SourceEffectAttributes{} : initial[i]);
        }
        for (unsigned index : {0u, 1u, 2u, 0u, 2u, 3u})
            part.mesh.indices.push_back(base + index);
    }
    part.mesh.bounds = {{-.5f, bottom, 0}, {.5f, top, 0}, true};
    prop.parts.push_back(std::move(part));
    instance_ = scene_.add(prop);
    if (initial.empty())
        scene_.visible(instance_, false);
}

void SourceEffectStream::begin()
{
    pending_.clear();
}

bool SourceEffectStream::push(const SourceEffectAttributes& a)
{
    if (pending_.size() == capacity_)
        return false;
    pending_.push_back(a);
    return true;
}

void SourceEffectStream::end()
{
    scene_.effectQuads(instance_, 1, pending_);
    scene_.visible(instance_, !pending_.empty());
}

void SourceEffectStream::uniforms(const PropEffect& e)
{
    scene_.effect(instance_, 1, e);
}

void SourceEffectStream::visible(bool value)
{
    scene_.visible(instance_, value);
}
} // namespace arp::jimao::native
