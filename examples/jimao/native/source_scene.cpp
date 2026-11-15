#include "source_scene.h"

#include "core/diagnostics/diagnostic_error.h"

#include <cmath>

namespace arp::jimao::native {
namespace {
void require(bool condition, const char* diagnostic)
{
    if (!condition)
        throw core::DiagnosticError(diagnostic);
}

template <class T> void finite(const T& values)
{
    for (auto v : values)
        require(std::isfinite(v), "JIMAO-SCENE-NONFINITE");
}
} // namespace

void SourceSceneData::validate() const
{
    require(!textures.empty() && !materials.empty() && !buckets.empty(), "JIMAO-SCENE-EMPTY");
    require(noiseTexture < textures.size() && whiteTexture < textures.size(),
        "JIMAO-SCENE-UTILITY-TEXTURES");
    require(shadowSize > 0 && reflectionExtent[0] > 0 && reflectionExtent[1] > 0,
        "JIMAO-SCENE-EXTENTS");
    for (const auto& t : textures) {
        require(t.width > 0 && t.height > 0, "JIMAO-SCENE-TEXTURE-SIZE");
        require(t.generated
                ? (t.pixels == nullptr && t.byteCount == 0)
                : (t.pixels && std::uint64_t(t.byteCount) == std::uint64_t(t.width) * t.height * 4),
            "JIMAO-SCENE-TEXTURE-PAYLOAD");
    }
    core::pmr::Vector<unsigned> producers(textures.size(), 0, &core::defaultCpuMemoryResource());
    for (const auto& r : recipes) {
        finite(r.push);
        require(
            r.size >= 32 && r.push[6] >= 0 && r.push[6] < 27 && std::floor(r.push[6]) == r.push[6],
            "JIMAO-SCENE-RECIPE");
        for (unsigned i = 0; i < 3; ++i) {
            const auto id = r.textures[i];
            require(id < textures.size(), "JIMAO-SCENE-RECIPE-BINDING");
            const auto& t = textures[id];
            require(t.generated && t.width == r.size && t.height == r.size && t.srgb == (i == 0)
                    && t.repeat,
                "JIMAO-SCENE-RECIPE-SEMANTIC");
            require(++producers[id] == 1, "JIMAO-SCENE-DUPLICATE-PRODUCER");
        }
    }
    for (std::size_t i = 0; i < textures.size(); ++i)
        require(!textures[i].generated || producers[i] == 1, "JIMAO-SCENE-MISSING-PRODUCER");
    for (const auto& m : materials) {
        finite(m.payload);
        finite(m.effectUniforms);
        for (auto id : m.textures)
            require(id < textures.size(), "JIMAO-SCENE-MATERIAL-BINDING");
    }
    bool view = false;
    for (const auto& b : buckets) {
        require(b.material < materials.size() && b.capacity > 0 && b.count <= b.capacity
                && b.count % 3 == 0,
            "JIMAO-SCENE-BUCKET");
        require(!b.count || b.vertices, "JIMAO-SCENE-VERTEX-PAYLOAD");
        require(!view || b.view, "JIMAO-SCENE-VIEW-ORDER");
        view |= b.view;
    }
    const auto environment =
        [&](const SceneEnvironment& env, unsigned width, unsigned height, bool interior) {
            require(!env.geometry.empty() && env.passes.size() == 2 * (env.geometry.size() - 1),
                "JIMAO-SCENE-ENVIRONMENT-PLAN");
            require(env.cameras.size() == (interior ? 6u : 0u), "JIMAO-SCENE-ENVIRONMENT-CAMERAS");
            for (const auto& geometry : env.geometry)
                finite(geometry.vertices);
            for (const auto& p : env.passes) {
                require(p.geometry < env.geometry.size() && p.target < 2 && p.viewport[2] > 0
                        && p.viewport[3] > 0
                        && std::uint64_t(p.viewport[0]) + p.viewport[2] <= width
                        && std::uint64_t(p.viewport[1]) + p.viewport[3] <= height,
                    "JIMAO-SCENE-ENVIRONMENT-PASS");
                finite(p.constants);
            }
            for (const auto& c : env.cameras) {
                finite(c.constants);
                require(c.viewport[2] > 0 && c.viewport[3] > 0
                        && std::uint64_t(c.viewport[0]) + c.viewport[2] <= width
                        && std::uint64_t(c.viewport[1]) + c.viewport[3] <= height,
                    "JIMAO-SCENE-ENVIRONMENT-CAMERA");
            }
        };
    environment(exterior, 768, 1024, false);
    environment(interior, 384, 512, true);
    finite(camera);
    finite(post);
    finite(shadow);
    finite(lighting);
    finite(reflection);
    require(reflection[55] == 0 || reflection[55] == 1, "JIMAO-SCENE-REFLECTION-ACTIVE");
    if (reflection[55] == 1)
        require(reflection[56] == reflectionExtent[0] && reflection[57] == reflectionExtent[1],
            "JIMAO-SCENE-REFLECTION-EXTENT");
    require(
        camera[36] > 0 && camera[36] < 180 && camera[37] > 0 && camera[37] < 180 && camera[38] > 0,
        "JIMAO-SCENE-CAMERA");
}
} // namespace arp::jimao::native
