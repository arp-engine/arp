#include "source_materials.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
#include "material_catalog.generated.inl"

std::array<double, 3> sourceLinearColor(std::uint32_t hex)
{
    if (hex > 0xffffffu)
        throw core::DiagnosticError("JIMAO-MATERIAL-COLOR");
    std::array<double, 3> result{};
    for (unsigned channel = 0; channel < 3; ++channel) {
        const double value = ((hex >> ((2 - channel) * 8)) & 255u) / 255.0;
        // Exact source Color.setHex transfer profile (including its constants).
        // Do not replace with a float/approximate gamma curve: palette colors
        // and emissive colors cross this same boundary in the source.
        result[channel] =
            value < .04045 ? value * .0773993808 : std::pow(value * .9478672986 + .0521327014, 2.4);
    }
    return result;
}

void validateState(float wet, float fade)
{
    if (!std::isfinite(wet) || !std::isfinite(fade) || wet < 0 || wet > 1 || fade < 0 || fade > 1)
        throw core::DiagnosticError("JIMAO-MATERIAL-FRAME-STATE");
}
} // namespace

std::array<double, 3> SourceMaterialFactory::linearColor(std::uint32_t color)
{
    return sourceLinearColor(color);
}

SourceMaterialFactory::SourceMaterialFactory(unsigned requested) : requestedTextureSize_(requested)
{
    if (requested == 0)
        throw core::DiagnosticError("JIMAO-MATERIAL-TEXTURE-RESOLUTION");
}

core::ArrayView<const TextureSetDefinition> SourceMaterialFactory::textureSets()
{
    return {sourceTextureSets, std::size(sourceTextureSets)};
}

core::ArrayView<const MaterialDefinition> SourceMaterialFactory::materials()
{
    return {sourceMaterials, std::size(sourceMaterials)};
}

const TextureSetDefinition& SourceMaterialFactory::textureSet(std::string_view name)
{
    for (const auto& entry : textureSets())
        if (entry.name == name)
            return entry;
    throw core::DiagnosticError("JIMAO-MATERIAL-UNKNOWN-TEXTURE-SET");
}

const MaterialDefinition& SourceMaterialFactory::definition(std::string_view name)
{
    for (const auto& entry : materials())
        if (entry.name == name)
            return entry;
    throw core::DiagnosticError("JIMAO-MATERIAL-UNKNOWN-DEFINITION");
}

GeneratedTextureRecipe SourceMaterialFactory::recipe(std::string_view name) const
{
    const auto& d = textureSet(name);
    const unsigned size = d.hero && requestedTextureSize_ >= 2048
        ? 2048
        : std::max(32u,
              static_cast<unsigned>(
                  std::floor(std::min(requestedTextureSize_, 1024u) * d.size + .5)));
    GeneratedTextureRecipe result{&d,
        size,
        {},
        {{{GeneratedTextureSemantic::AlbedoSrgb, true, true, true, false},
            {GeneratedTextureSemantic::OrmLinear, false, true, true, false},
            {GeneratedTextureSemantic::NormalLinear, false, true, true, false}}}};
    for (unsigned i = 0; i < 4; ++i)
        result.push[i] = static_cast<float>(d.parameters[i]);
    result.push[4] = static_cast<float>(d.seed);
    result.push[5] = static_cast<float>(1.0 / size);
    result.push[6] = static_cast<float>(d.generator);
    result.push[8] = static_cast<float>(d.bump * .001 * size / d.tile[0]);
    result.push[9] = static_cast<float>(d.bump * .001 * size / d.tile[1]);
    return result;
}

SourceMaterial SourceMaterialFactory::build(std::string_view name, MaterialOptions options) const
{
    if (!std::isfinite(options.scale) || options.scale <= 0)
        throw core::DiagnosticError("JIMAO-MATERIAL-TRIPLANAR-SCALE");
    const auto& d = definition(name);
    const auto generated = recipe(d.set);
    SourceMaterial result;
    result.definition = &d;
    result.options = options;
    const auto color = sourceLinearColor(options.color.value_or(d.color));
    auto& p = result.payload;
    std::copy(color.begin(), color.end(), p.begin());
    p[3] = p[7] = 1;
    p[4] = static_cast<float>(d.roughness);
    p[5] = static_cast<float>(d.metalness);
    p[6] = d.alphaCut ? .5f : 0;
    p[8] = static_cast<float>(1 / generated.definition->tile[0]);
    p[9] = static_cast<float>(1 / generated.definition->tile[1]);
    for (unsigned i = 0; i < 4; ++i) {
        p[12 + i] = static_cast<float>(d.wet[i]);
        p[16 + i] = static_cast<float>(d.macro[i]);
    }
    p[21] =
        options.triplanar ? static_cast<float>(options.scale / generated.definition->tile[0]) : 0;
    p[22] = static_cast<float>(d.tint);
    result.fx = !d.transparent && !d.alphaCut;
    p[23] = result.fx ? 1 : 0;
    p[24] = 1;
    p[25] = options.interior ? .12f : 1;
    p[26] = static_cast<float>(d.normalScale);
    p[31] = (options.interior ? -1.f : 1.f) * (d.transparent ? 1.4f : 1.f);
    result.transparent = d.transparent;
    result.depthWrite = !d.transparent;
    result.doubleSide = options.doubleSide || d.doubleSide;
    result.alphaCut = d.alphaCut;
    result.textureAlphaCut = d.alphaCut && !options.triplanar;
    // Normal blending = srcAlpha/oneMinusSrcAlpha; alpha = one/oneMinusSrcAlpha.
    // Opaque descriptors explicitly retain the source's unused default factors.
    const unsigned blend =
        d.transparent ? (2u << 5) | (3u << 9) | (1u << 13) | (3u << 17) : (1u << 9) | (1u << 17);
    result.pipelineState = (result.doubleSide ? 2u : 0u) | 4u | (result.depthWrite ? 8u : 0u)
        | (d.transparent ? 16u : 0u) | blend;
    return result;
}

SourceMaterial SourceMaterialFactory::emissive(std::uint32_t color, double gain)
{
    if (!std::isfinite(gain) || gain < 0)
        throw core::DiagnosticError("JIMAO-MATERIAL-EMISSIVE-GAIN");
    SourceMaterial result;
    const auto linear = sourceLinearColor(color);
    for (unsigned i = 0; i < 3; ++i) {
        const double value = double(linear[i]) * gain;
        if (!std::isfinite(static_cast<float>(value)))
            throw core::DiagnosticError("JIMAO-MATERIAL-EMISSIVE-RANGE");
        result.payload[i] = static_cast<float>(value);
    }
    result.payload[3] = result.payload[4] = result.payload[7] = 1;
    result.payload[8] = result.payload[9] = 1;
    result.payload[13] = result.payload[18] = 1;
    result.payload[20] = 1;
    result.payload[22] = 3;
    result.payload[24] = result.payload[25] = result.payload[26] = result.payload[31] = 1;
    result.pipelineState = 4u | 8u | (1u << 9) | (1u << 17);
    return result;
}

SourceMaterial SourceMaterialFactory::sea()
{
    SourceMaterial result;
    result.payload = {1,
        1,
        1,
        1,
        .1f,
        0,
        0,
        1,
        1,
        1,
        0,
        0,
        0,
        1,
        0,
        0,
        0,
        0,
        1,
        0,
        3,
        0,
        3,
        0,
        1,
        1,
        1,
        0,
        0,
        0,
        0,
        1};
    result.pipelineState = 4u | 8u | (1u << 9) | (1u << 17);
    return result;
}

SourceMaterial SourceMaterialFactory::apron(unsigned maskResolution, unsigned markResolution)
{
    if (maskResolution < 2 || markResolution < 2)
        throw core::DiagnosticError("JIMAO-MATERIAL-GROUND-RESOLUTION");
    auto result = sea();
    auto& p = result.payload;
    p[4] = 1;
    p[8] = -44;
    p[9] = -40;
    p[10] = 1.f / 80;
    p[11] = float(markResolution);
    p[16] = -40;
    p[17] = -30;
    p[18] = 1.f / 70;
    p[19] = 1.f / 60;
    p[20] = 2;
    p[25] = .6f;
    p[26] = float(maskResolution);
    return result;
}

SourceMaterial SourceMaterialFactory::quaySkirt()
{
    auto result = sea();
    const auto color = sourceLinearColor(724238);
    for (unsigned i = 0; i < 3; ++i)
        result.payload[i] = static_cast<float>(color[i]);
    result.payload[4] = .55f;
    result.payload[20] = 0;
    return result;
}

SourceMaterial SourceMaterialFactory::decal(double roughness, double metalness)
{
    if (!std::isfinite(roughness) || roughness < 0 || roughness > 1 || !std::isfinite(metalness)
        || metalness < 0 || metalness > 1)
        throw core::DiagnosticError("JIMAO-MATERIAL-DECAL-ROUGHNESS");
    SourceMaterial result;
    result.payload = {1,
        1,
        1,
        1,
        float(roughness),
        0,
        0,
        1,
        1,
        1,
        0,
        0,
        0,
        1,
        0,
        0,
        0,
        0,
        1,
        0,
        0,
        0,
        3,
        0,
        1,
        1,
        1,
        0,
        0,
        0,
        0,
        1};
    result.payload[5] = float(metalness);
    result.transparent = true;
    result.depthWrite = false;
    // Bit 21 is SourceSceneData's authored polygonOffset(-2,-2) intent.
    result.pipelineState = 4u | 16u | (2u << 5) | (3u << 9) | (1u << 13) | (3u << 17) | (1u << 21);
    return result;
}

SourceMaterial SourceMaterialFactory::modelSurface(const SourceModelSurface& surface)
{
    if (surface.weaponKind < -1 || surface.weaponKind > 2 || !std::isfinite(surface.roughness)
        || !std::isfinite(surface.metalness) || surface.roughness < 0 || surface.roughness > 1
        || surface.metalness < 0 || surface.metalness > 1)
        throw core::DiagnosticError("JIMAO-MATERIAL-MODEL-SURFACE");
    SourceMaterial result;
    for (unsigned i = 0; i < 3; ++i) {
        const auto c = surface.color[i];
        if (!std::isfinite(c) || c < 0 || !std::isfinite(float(c)))
            throw core::DiagnosticError("JIMAO-MATERIAL-MODEL-COLOR");
        result.payload[i] = float(c);
    }
    result.payload[3] = result.payload[7] = 1;
    result.payload[4] = float(surface.roughness);
    result.payload[5] = float(surface.metalness);
    result.payload[8] = result.payload[9] = 1;
    result.payload[13] = result.payload[18] = 1;
    result.payload[20] = surface.weaponKind < 0 ? 0 : float(4 + surface.weaponKind);
    result.payload[22] = 3;
    result.payload[24] = result.payload[25] = result.payload[31] = 1;
    result.pipelineState = 4u | 8u | (1u << 9) | (1u << 17);
    return result;
}

void SourceMaterial::update(float wet, float fade)
{
    validateState(wet, fade);
    payload[24] = wet;
    payload[27] = fade;
}
} // namespace arp::jimao::native
