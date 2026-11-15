#pragma once

#include "core/container/array_view.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace arp::jimao::native {
// JimaoSourceMaterial/1. Catalog values are source constants, not cooked assets.
// Resolution, generator pushes and instance payloads are computed at runtime.
struct TextureSetDefinition {
    std::string_view name;
    unsigned generator;
    double size;
    std::array<double, 2> tile;
    double bump;
    std::array<double, 4> parameters;
    double seed;
    bool hero;
};

struct MaterialDefinition {
    std::string_view name;
    std::string_view set;
    std::uint32_t color;
    double roughness, metalness, normalScale;
    unsigned tint;
    std::array<double, 4> wet, macro;
    bool transparent, alphaCut, doubleSide;
};

enum class GeneratedTextureSemantic { AlbedoSrgb, OrmLinear, NormalLinear };

struct MaterialTextureIntent {
    GeneratedTextureSemantic semantic;
    bool srgb;
    bool repeat;
    bool mipmaps;
    bool flipY;
};

struct GeneratedTextureRecipe {
    const TextureSetDefinition* definition;
    unsigned size;
    std::array<float, 12> push;
    std::array<MaterialTextureIntent, 3> textures;
};

struct MaterialOptions {
    bool vertexColors = false;
    bool triplanar = false;
    double scale = 1;
    bool doubleSide = false;
    bool interior = false;
    std::optional<std::uint32_t> color;
};

struct SourceMaterial {
    const MaterialDefinition* definition = nullptr;
    MaterialOptions options;
    std::array<float, 32> payload{};
    bool transparent = false, depthWrite = true, doubleSide = false;
    bool alphaCut = false, textureAlphaCut = false, fx = false;
    // The existing Jimao renderer's explicit cull/depth/blend-state contract.
    std::uint32_t pipelineState = 0;
    void update(float wet, float fade);
};

struct SourceModelSurface {
    std::array<double, 3> color;
    double roughness, metalness;
    // -1 is plain standard material; 0/1/2 select Bf anodised/phosphate/polymer.
    int weaponKind = -1;
    bool operator==(const SourceModelSurface&) const = default;
};

class SourceMaterialFactory final {
public:
    explicit SourceMaterialFactory(unsigned requestedTextureSize);
    static core::ArrayView<const TextureSetDefinition> textureSets();
    static core::ArrayView<const MaterialDefinition> materials();
    static const TextureSetDefinition& textureSet(std::string_view);
    static const MaterialDefinition& definition(std::string_view);
    static std::array<double, 3> linearColor(std::uint32_t);
    GeneratedTextureRecipe recipe(std::string_view) const;
    SourceMaterial build(std::string_view, MaterialOptions = {}) const;
    static SourceMaterial emissive(std::uint32_t color = 0xffffff, double gain = 4);
    static SourceMaterial sea();
    static SourceMaterial apron(unsigned maskResolution, unsigned markResolution);
    static SourceMaterial quaySkirt();
    static SourceMaterial decal(double roughness = .65, double metalness = 0);
    static SourceMaterial modelSurface(const SourceModelSurface&);

private:
    unsigned requestedTextureSize_;
};
} // namespace arp::jimao::native
