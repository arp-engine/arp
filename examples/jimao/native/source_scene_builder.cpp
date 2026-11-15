#include "source_scene_builder.h"

#include "core/diagnostics/diagnostic_error.h"
#include "source_decals.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
class ContainerLabelMapper final : public LoftMapper {
public:
    explicit ContainerLabelMapper(const ContainerLabelProjection& projection)
        : projection_(projection)
    {}

    MappedPoint map(double x, double corrugation, double y, std::size_t) const override
    {
        double dent = 0;
        for (const auto& field : projection_.dents)
            dent += field.displacement(x, y, projection_.side);
        return {x, y, projection_.side * (projection_.sideOffset + corrugation + .003 - dent)};
    }

private:
    const ContainerLabelProjection& projection_;
};

void require(bool valid, const char* diagnostic)
{
    if (!valid)
        throw core::DiagnosticError(diagnostic);
}

bool finite(core::Vec3 p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}
} // namespace

SourceSceneBuilder::SourceSceneBuilder(unsigned resolution, SceneBuildBudget budget)
    : factory_(resolution), budget_(budget)
{
    data_.whiteTexture = pixels(1, 1, {255, 255, 255, 255}, false);
    flatNormal_ = pixels(1, 1, {128, 128, 255, 255}, false);
    // Original Oy: unsigned xorshift32; floor at the Uint8Array write.
    core::pmr::Vector<std::uint8_t> noise(256 * 256 * 4, &core::defaultCpuMemoryResource());
    std::uint32_t state = 2654435769u;
    for (std::size_t i = 0; i < noise.size(); i += 4) {
        for (unsigned channel = 0; channel < 3; ++channel) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            noise[i + channel] = std::uint8_t(state >> 24);
        }
        noise[i + 3] = 255;
    }
    data_.noiseTexture = pixels(256, 256, std::move(noise), true);
}

void SourceSceneBuilder::admitTexture(std::size_t bytes)
{
    require(data_.textures.size() < budget_.textures, "JIMAO-SCENE-TEXTURE-BUDGET");
    require(bytes <= budget_.textureBytes && textureBytes_ <= budget_.textureBytes - bytes,
        "JIMAO-SCENE-TEXTURE-BYTE-BUDGET");
    textureBytes_ += bytes;
}

unsigned SourceSceneBuilder::pixels(unsigned width,
    unsigned height,
    core::pmr::Vector<std::uint8_t> bytes,
    bool repeat,
    bool mipmaps,
    bool srgb,
    SourcePixelOrigin origin)
{
    require(width && height && std::uint64_t(width) * height * 4 == bytes.size(),
        "JIMAO-SCENE-PIXEL-EXTENT");
    if (origin == SourcePixelOrigin::CanvasTop) {
        const auto row = std::size_t(width) * 4;
        for (unsigned y = 0; y < height / 2; ++y)
            std::swap_ranges(bytes.begin() + y * row,
                bytes.begin() + (y + 1) * row,
                bytes.begin() + (height - 1 - y) * row);
    }
    admitTexture(bytes.size());
    pixels_.push_back(std::move(bytes));
    const auto id = unsigned(data_.textures.size());
    data_.textures.push_back({width,
        height,
        pixels_.back().data(),
        unsigned(pixels_.back().size()),
        srgb,
        repeat,
        false,
        mipmaps});
    return id;
}

std::array<unsigned, 3> SourceSceneBuilder::recipe(std::string_view key)
{
    const auto found = std::find(recipeKeys_.begin(), recipeKeys_.end(), key);
    if (found != recipeKeys_.end())
        return data_.recipes[std::size_t(found - recipeKeys_.begin())].textures;
    const auto source = factory_.recipe(key);
    SceneRecipe result{source.push, source.size, {}};
    const auto bytes = std::uint64_t(source.size) * source.size * 4;
    require(bytes <= std::numeric_limits<std::size_t>::max(), "JIMAO-SCENE-TEXTURE-BYTE-BUDGET");
    for (unsigned i = 0; i < 3; ++i) {
        admitTexture(std::size_t(bytes));
        result.textures[i] = unsigned(data_.textures.size());
        const auto& intent = source.textures[i];
        data_.textures.push_back({source.size,
            source.size,
            nullptr,
            0,
            intent.srgb,
            intent.repeat,
            true,
            intent.mipmaps});
    }
    recipeKeys_.push_back(key);
    data_.recipes.push_back(result);
    return result.textures;
}

unsigned SourceSceneBuilder::material(
    const PropMaterialBinding& binding, unsigned owner, unsigned group)
{
    if (binding.sceneMaterial) {
        require(*binding.sceneMaterial < data_.materials.size(), "JIMAO-SCENE-MATERIAL-BINDING");
        return *binding.sceneMaterial;
    }
    for (unsigned i = 0; i < materialKeys_.size(); ++i) {
        const auto& k = materialKeys_[i];
        if (k.name == binding.name && k.vertexColors == binding.vertexColors
            && k.doubleSide == binding.doubleSide && k.color == binding.color
            && k.emission == binding.emission && k.owner == owner && k.group == group
            && k.interior == binding.interior && k.triplanar == binding.triplanar
            && k.textureScale == binding.textureScale && k.unlit == binding.unlit
            && k.modelSurface == binding.modelSurface && k.effect == binding.effect)
            return k.id;
    }
    require(data_.materials.size() < budget_.materials, "JIMAO-SCENE-MATERIAL-BUDGET");
    MaterialOptions options;
    options.vertexColors = binding.vertexColors;
    options.doubleSide = binding.doubleSide;
    options.color = binding.color;
    options.interior = binding.interior;
    options.triplanar = binding.triplanar;
    options.scale = binding.textureScale;
    auto source = binding.emission
        ? SourceMaterialFactory::emissive(binding.emission->color, binding.emission->gain)
        : binding.unlit || binding.modelSurface || binding.effect
        ? SourceMaterialFactory::emissive()
        : factory_.build(binding.name, options);
    if (binding.modelSurface)
        source = SourceMaterialFactory::modelSurface(*binding.modelSurface);
    if (binding.unlit) {
        const auto& u = *binding.unlit;
        require(std::isfinite(u.opacity) && u.opacity >= 0 && u.opacity <= 1,
            "JIMAO-SCENE-UNLIT-OPACITY");
        source = SourceMaterialFactory::emissive(u.color, u.gain);
        source.payload[3] = float(u.opacity);
        source.transparent = u.opacity < 1 || u.additive || u.eyeCone;
        source.depthWrite = !source.transparent;
        source.pipelineState = (u.doubleSide ? 2u : 0u) | 4u | (source.depthWrite ? 8u : 0u)
            | (source.transparent ? 16u : 0u)
            | (source.transparent ? (u.additive ? (2u << 5) | (1u << 9) | (1u << 13) | (1u << 17)
                                                : (2u << 5) | (3u << 9) | (1u << 13) | (3u << 17))
                                  : (1u << 9) | (1u << 17));
        if (u.eyeCone)
            source.payload[20] = 13;
    }
    if (binding.effect) {
        const auto& e = *binding.effect;
        const auto mode = unsigned(e.profile);
        require(mode >= 7 && mode <= 13, "JIMAO-SCENE-EFFECT-PROFILE");
        source.payload[20] = float(mode);
        source.transparent = true;
        source.depthWrite = false;
        const bool particles = e.profile == SourceEffectProfile::LitParticles
            || e.profile == SourceEffectProfile::AddParticles;
        source.pipelineState = 2u | 4u | 16u | ((e.premultiplied ? 1u : 2u) << 5)
            | ((e.additive ? 1u : 3u) << 9) | ((particles ? 0u : 1u) << 13)
            | ((particles || e.additive ? 1u : 3u) << 17);
    }
    const auto textures =
        binding.emission || binding.unlit || binding.modelSurface || binding.effect
        ? std::array<unsigned, 3>{data_.whiteTexture, data_.whiteTexture, flatNormal_}
        : recipe(source.definition->set);
    SceneMaterial record;
    record.payload = source.payload;
    record.textures = {textures[0], textures[1], textures[2], data_.whiteTexture};
    record.pipelineState = source.pipelineState;
    record.transparent = source.transparent;
    record.depthWrite = source.depthWrite;
    if (binding.unlit) {
        const auto& u = *binding.unlit;
        record.additive = u.additive;
        record.effect = u.eyeCone;
        if (u.eyeCone) {
            record.effectUniforms[16] = 1;
            record.effectUniforms[17] = .9f;
            record.effectUniforms[18] = .74f;
            record.effectUniforms[28] = float(u.gain);
        }
    }
    if (binding.effect) {
        record.effect = true;
        record.effectUniforms = binding.effect->uniforms;
        record.additive = binding.effect->additive;
        if (binding.effect->texture) {
            require(*binding.effect->texture < data_.textures.size(), "JIMAO-SCENE-EFFECT-TEXTURE");
            record.textures[0] = *binding.effect->texture;
        }
    }

    const auto id = unsigned(data_.materials.size());
    materialKeys_.push_back({binding.name,
        binding.vertexColors,
        binding.doubleSide,
        binding.color,
        binding.emission,
        owner,
        group,
        id,
        binding.interior,
        binding.triplanar,
        binding.textureScale,
        binding.unlit,
        binding.modelSurface,
        binding.effect});
    data_.materials.push_back(record);
    return id;
}

unsigned SourceSceneBuilder::add(const SourceProp& prop, core::Vec3 position, float yaw)
{
    require(!frozen_, "JIMAO-SCENE-FROZEN");
    require(finite(position) && std::isfinite(yaw), "JIMAO-SCENE-PLACEMENT");
    const auto rotation = core::Quat::fromAxisAngle({0, 1, 0}, yaw);
    const bool tracked = !prop.articulations.empty()
        || std::any_of(prop.parts.begin(), prop.parts.end(), [](const auto& part) {
               return part.material.dynamicEmission;
           });
    const unsigned owner =
        tracked ? unsigned(instances_.size()) : std::numeric_limits<unsigned>::max();
    if (tracked) {
        require(instances_.size() < budget_.buckets, "JIMAO-SCENE-INSTANCE-BUDGET");
        Instance instance;
        instance.position = position;
        instance.rotation = rotation;
        instance.groups = prop.articulations;
        instance.rotations.resize(prop.articulations.size());
        instance.offsets.resize(prop.articulations.size());
        instance.scales.resize(prop.articulations.size(), {1, 1, 1});
        for (std::size_t i = 0; i < instance.groups.size(); ++i) {
            const auto& group = instance.groups[i];
            require(group.group != 0 && finite(group.pivot), "JIMAO-SCENE-GROUP-CONTRACT");
            for (std::size_t j = 0; j < i; ++j)
                require(instance.groups[j].group != group.group, "JIMAO-SCENE-GROUP-DUPLICATE");
        }
        instances_.push_back(std::move(instance));
    }
    const auto groupPosition = [&](unsigned group) {
        if (group == 0)
            return position;
        require(tracked, "JIMAO-SCENE-GROUP-UNDECLARED");
        for (const auto& definition : instances_[owner].groups)
            if (definition.group == group)
                return position + core::rotate(rotation, definition.pivot);
        throw core::DiagnosticError("JIMAO-SCENE-GROUP-UNDECLARED");
    };
    const auto track = [&](unsigned group, std::optional<core::Vec3> bindOrigin = std::nullopt) {
        if (group == 0)
            return;
        const auto& stream = streams_.back();
        const auto count = stream.size() / 24;
        require(
            count <= budget_.dynamicVertices && dynamicVertices_ <= budget_.dynamicVertices - count,
            "JIMAO-SCENE-DYNAMIC-VERTEX-BUDGET");
        DynamicStream binding;
        binding.owner = owner;
        binding.group = group;
        binding.stream = unsigned(streams_.size() - 1);
        binding.bucket = unsigned(data_.buckets.size() - 1);
        binding.base = stream;
        binding.skinBindOrigin = bindOrigin;
        binding.activeCount = unsigned(count);
        dynamicVertices_ += count;
        dynamic_.push_back(std::move(binding));
    };
    for (const auto& part : prop.parts) {
        const auto& mesh = part.mesh;
        require(part.colors.size() == mesh.vertices.size(), "JIMAO-SCENE-PART-ATTRIBUTES");
        require(!part.material.dynamicEmission || (tracked && part.material.emission.has_value()),
            "JIMAO-SCENE-EMISSION-CONTRACT");
        const unsigned id = material(part.material,
            (part.material.dynamicEmission || part.material.effect) ? owner + 1 : 0,
            (part.material.dynamicEmission || part.material.effect) ? part.group : 0);
        if (part.material.dynamicEmission) {
            auto& ids = instances_[owner].emissiveMaterials;
            if (std::find(ids.begin(), ids.end(), id) == ids.end())
                ids.push_back(id);
        }
        appendMesh(mesh,
            part.material.vertexColors ? &part.colors : nullptr,
            id,
            groupPosition(part.group),
            rotation,
            true,
            part.castShadow,
            part.receiveShadow);
        data_.buckets.back().view = part.view;
        data_.buckets.back().renderOrder = part.renderOrder;
        if (part.skinBindOrigin) {
            require(
                part.group != 0 && finite(*part.skinBindOrigin), "JIMAO-SCENE-SKIN-BIND-CONTRACT");
            auto& stream = streams_.back();
            for (std::size_t i = 0; i < stream.size(); i += 24) {
                stream[i + 12] += part.skinBindOrigin->x;
                stream[i + 13] += part.skinBindOrigin->y;
                stream[i + 14] += part.skinBindOrigin->z;
            }
        }
        track(part.group, part.skinBindOrigin);
        if (!part.effectTypes.empty()) {
            require(part.group != 0 && part.effectTypes.size() == part.mesh.vertices.size()
                    && data_.materials[id].effect,
                "JIMAO-SCENE-EFFECT-TYPE-BINDING");
            auto& types = dynamic_.back().effectTypes;
            types.reserve(
                part.mesh.indices.empty() ? part.mesh.vertices.size() : part.mesh.indices.size());
            if (part.mesh.indices.empty())
                types = part.effectTypes;
            else
                for (auto i : part.mesh.indices) {
                    require(i < part.effectTypes.size(), "JIMAO-SCENE-EFFECT-TYPE-INDEX");
                    types.push_back(part.effectTypes[i]);
                }
        }
        if (!part.effectAttributes.empty()) {
            require(part.group != 0 && part.effectAttributes.size() == mesh.vertices.size()
                    && part.effectTypes.empty() && !part.skinBindOrigin
                    && data_.materials[id].effect,
                "JIMAO-SCENE-EFFECT-ATTRIBUTE-BINDING");
            auto& attributes = dynamic_.back().effectAttributes;
            attributes.reserve(mesh.indices.empty() ? mesh.vertices.size() : mesh.indices.size());
            for (std::size_t j = 0;
                j < (mesh.indices.empty() ? mesh.vertices.size() : mesh.indices.size());
                ++j) {
                const auto index = mesh.indices.empty() ? j : mesh.indices[j];
                require(index < part.effectAttributes.size(), "JIMAO-SCENE-EFFECT-ATTRIBUTE-INDEX");
                const auto& a = part.effectAttributes[index];
                for (const auto& channel : {a.a, a.b, a.c, a.d})
                    for (float v : channel)
                        require(std::isfinite(v), "JIMAO-SCENE-EFFECT-NONFINITE");
                attributes.push_back(a);
            }
        }
    }
    for (const auto& label : prop.labels) {
        addLabel(label, groupPosition(label.group), rotation);
        track(label.group);
    }
    if (tracked)
        for (const auto& group : instances_[owner].groups)
            pose(owner, group.group, group.initialRotation);
    return owner;
}

void SourceSceneBuilder::pose(
    unsigned owner, unsigned group, core::Quat q, core::Vec3 offset, core::Vec3 scale)
{
    require(owner < instances_.size() && group != 0 && finite(offset) && finite(scale)
            && scale.x > 0 && scale.y > 0 && scale.z > 0,
        "JIMAO-SCENE-POSE-INSTANCE");
    const double norm =
        double(q.x) * q.x + double(q.y) * q.y + double(q.z) * q.z + double(q.w) * q.w;
    require(std::isfinite(norm) && norm > 0, "JIMAO-SCENE-POSE-ROTATION");
    q = core::normalize(q);
    auto& instance = instances_[owner];
    const PropArticulation* definition = nullptr;
    for (std::size_t j = 0; j < instance.groups.size(); ++j)
        if (instance.groups[j].group == group) {
            definition = &instance.groups[j];
            instance.rotations[j] = q;
            instance.offsets[j] = offset;
            instance.scales[j] = scale;
        }
    require(definition, "JIMAO-SCENE-GROUP-UNDECLARED");
    const auto rotation = instance.rotation * q;
    const auto position =
                   instance.position + core::rotate(instance.rotation, definition->pivot + offset),
               x = core::rotate(rotation, {1, 0, 0}), y = core::rotate(rotation, {0, 1, 0});
    for (const auto& binding : dynamic_)
        if (binding.owner == owner && binding.group == group) {
            require(binding.effectAttributes.empty()
                    || (instance.position.x == 0 && instance.position.y == 0
                        && instance.position.z == 0 && position.x == 0 && position.y == 0
                        && position.z == 0 && rotation.x == 0 && rotation.y == 0 && rotation.z == 0
                        && std::abs(rotation.w) == 1 && scale.x == 1 && scale.y == 1
                        && scale.z == 1),
                "JIMAO-SCENE-EFFECT-WORLD-PLACEMENT");
            auto& stream = streams_[binding.stream];
            const auto materialRotation = binding.skinBindOrigin ? instance.rotation : rotation;
            const auto materialX = core::rotate(materialRotation, {1, 0, 0}),
                       materialY = core::rotate(materialRotation, {0, 1, 0});
            for (std::size_t i = 0; i < stream.size(); i += 24) {
                const auto* base = binding.base.data() + i;
                core::Vec3 local{base[12], base[13], base[14]},
                    localNormal{base[15], base[16], base[17]};
                if (!binding.target.empty()) {
                    const auto* target = binding.target.data() + (i / 24) * 6;
                    local = {float(base[12] + (double(target[0]) - base[12]) * binding.morphWeight),
                        float(base[13] + (double(target[1]) - base[13]) * binding.morphWeight),
                        float(base[14] + (double(target[2]) - base[14]) * binding.morphWeight)};
                    localNormal = {
                        float(base[15] + (double(target[3]) - base[15]) * binding.morphWeight),
                        float(base[16] + (double(target[4]) - base[16]) * binding.morphWeight),
                        float(base[17] + (double(target[5]) - base[17]) * binding.morphWeight)};
                }
                const auto p = local - binding.skinBindOrigin.value_or(core::Vec3{});
                const auto point = position
                    + core::rotate(rotation, {p.x * scale.x, p.y * scale.y, p.z * scale.z}),
                           normal = core::normalize(core::rotate(rotation,
                               {localNormal.x / scale.x,
                                   localNormal.y / scale.y,
                                   localNormal.z / scale.z}));
                auto* output = stream.data() + i;
                output[0] = point.x;
                output[1] = point.y;
                output[2] = point.z;
                if (frozen_ && data_.materials[data_.buckets[binding.bucket].material].effect) {
                    if (binding.effectAttributes.empty()) {
                        output[4] = x.x;
                        output[5] = x.y;
                        output[6] = x.z;
                        output[8] = y.x;
                        output[9] = y.y;
                        output[10] = y.z;
                    }
                    output[20] = normal.x;
                    output[21] = normal.y;
                    output[22] = normal.z;
                } else {
                    output[3] = normal.x;
                    output[4] = normal.y;
                    output[5] = normal.z;
                    output[12] = local.x;
                    output[13] = local.y;
                    output[14] = local.z;
                    output[15] = localNormal.x;
                    output[16] = localNormal.y;
                    output[17] = localNormal.z;
                    output[18] = materialX.x;
                    output[19] = materialX.y;
                    output[20] = materialX.z;
                    output[21] = materialY.x;
                    output[22] = materialY.y;
                    output[23] = materialY.z;
                }
            }
            data_.buckets[binding.bucket].dirty = true;
        }
}

void SourceSceneBuilder::relocate(unsigned owner, core::Vec3 p, core::Quat q)
{
    require(owner < instances_.size() && finite(p), "JIMAO-SCENE-RELOCATE-INSTANCE");
    const double length =
        double(q.x) * q.x + double(q.y) * q.y + double(q.z) * q.z + double(q.w) * q.w;
    require(std::isfinite(length) && length > 0, "JIMAO-SCENE-RELOCATE-ROTATION");
    auto& instance = instances_[owner];
    instance.position = p;
    instance.rotation = core::normalize(q);
    for (std::size_t i = 0; i < instance.groups.size(); ++i)
        pose(owner,
            instance.groups[i].group,
            instance.rotations[i],
            instance.offsets[i],
            instance.scales[i]);
}

void SourceSceneBuilder::visible(unsigned owner, bool value)
{
    require(owner < instances_.size(), "JIMAO-SCENE-VISIBILITY-INSTANCE");
    instances_[owner].visible = value;
    for (const auto& stream : dynamic_)
        if (stream.owner == owner) {
            auto& b = data_.buckets[stream.bucket];
            b.count = value && stream.visible ? stream.activeCount : 0;
            b.dirty = true;
        }
}

void SourceSceneBuilder::visible(unsigned owner, unsigned group, bool value)
{
    require(owner < instances_.size(), "JIMAO-SCENE-VISIBILITY-INSTANCE");
    bool found = false;
    for (auto& stream : dynamic_)
        if (stream.owner == owner && stream.group == group) {
            found = true;
            stream.visible = value;
            auto& b = data_.buckets[stream.bucket];
            b.count = value && instances_[owner].visible ? stream.activeCount : 0;
            b.dirty = true;
        }
    require(found, "JIMAO-SCENE-GROUP-UNDECLARED");
}

void SourceSceneBuilder::morphTarget(unsigned owner, unsigned group, const assets::MeshAsset& mesh)
{
    require(!frozen_, "JIMAO-SCENE-FROZEN");
    DynamicStream* binding = nullptr;
    for (auto& stream : dynamic_)
        if (stream.owner == owner && stream.group == group) {
            require(!binding, "JIMAO-SCENE-MORPH-SINGLE-STREAM");
            binding = &stream;
        }
    require(binding && binding->target.empty() && !binding->skinBindOrigin,
        "JIMAO-SCENE-MORPH-BINDING");
    const auto count = mesh.indices.empty() ? mesh.vertices.size() : mesh.indices.size();
    require(count == binding->base.size() / 24, "JIMAO-SCENE-MORPH-TOPOLOGY");
    binding->target.reserve(count * 6);
    for (std::size_t i = 0; i < count; ++i) {
        const auto j = mesh.indices.empty() ? i : mesh.indices[i];
        require(j < mesh.vertices.size(), "JIMAO-SCENE-MORPH-INDEX");
        const auto& v = mesh.vertices[j];
        for (float x : v.position) {
            require(std::isfinite(x), "JIMAO-SCENE-MORPH-NONFINITE");
            binding->target.push_back(x);
        }
        for (float x : v.normal) {
            require(std::isfinite(x), "JIMAO-SCENE-MORPH-NONFINITE");
            binding->target.push_back(x);
        }
    }
}

void SourceSceneBuilder::morph(unsigned owner, unsigned group, double weight)
{
    require(owner < instances_.size() && std::isfinite(weight) && weight >= 0 && weight <= 1,
        "JIMAO-SCENE-MORPH-WEIGHT");
    bool found = false;
    for (auto& stream : dynamic_)
        if (stream.owner == owner && stream.group == group) {
            require(!stream.target.empty(), "JIMAO-SCENE-MORPH-BINDING");
            stream.morphWeight = weight;
            found = true;
        }
    require(found, "JIMAO-SCENE-GROUP-UNDECLARED");
    const auto& instance = instances_[owner];
    for (std::size_t i = 0; i < instance.groups.size(); ++i)
        if (instance.groups[i].group == group) {
            pose(owner, group, instance.rotations[i], instance.offsets[i], instance.scales[i]);
            return;
        }
}

void SourceSceneBuilder::effect(unsigned owner, unsigned group, const PropEffect& effect)
{
    require(owner < instances_.size(), "JIMAO-SCENE-EFFECT-INSTANCE");
    bool found = false;
    for (const auto& stream : dynamic_)
        if (stream.owner == owner && stream.group == group) {
            auto& m = data_.materials[data_.buckets[stream.bucket].material];
            require(m.effect && m.payload[20] == float(unsigned(effect.profile))
                    && m.additive == effect.additive,
                "JIMAO-SCENE-EFFECT-BINDING");
            for (float v : effect.uniforms)
                require(std::isfinite(v), "JIMAO-SCENE-EFFECT-NONFINITE");
            m.effectUniforms = effect.uniforms;
            found = true;
        }
    require(found, "JIMAO-SCENE-GROUP-UNDECLARED");
}

void SourceSceneBuilder::color(unsigned owner, unsigned group, core::Vec3 color)
{
    require(
        owner < instances_.size() && finite(color) && color.x >= 0 && color.y >= 0 && color.z >= 0,
        "JIMAO-SCENE-COLOR-CONTRACT");
    bool found = false;
    const auto& materials = instances_[owner].emissiveMaterials;
    for (const auto& stream : dynamic_)
        if (stream.owner == owner && stream.group == group) {
            const auto id = data_.buckets[stream.bucket].material;
            if (std::find(materials.begin(), materials.end(), id) == materials.end())
                continue;
            auto& m = data_.materials[id];
            require(m.payload[20] == 1, "JIMAO-SCENE-COLOR-PROFILE");
            m.payload[0] = color.x;
            m.payload[1] = color.y;
            m.payload[2] = color.z;
            found = true;
        }
    require(found, "JIMAO-SCENE-COLOR-BINDING");
}

void SourceSceneBuilder::vertexColor(unsigned owner, unsigned group, core::Vec3 color)
{
    require(
        owner < instances_.size() && finite(color) && color.x >= 0 && color.y >= 0 && color.z >= 0,
        "JIMAO-SCENE-VERTEX-COLOR");
    bool found = false;
    for (auto& s : dynamic_)
        if (s.owner == owner && s.group == group) {
            auto& bucket = data_.buckets[s.bucket];
            require(!data_.materials[bucket.material].effect, "JIMAO-SCENE-VERTEX-COLOR-PROFILE");
            auto& output = streams_[s.stream];
            for (std::size_t i = 0; i < s.base.size(); i += 24) {
                s.base[i + 8] = output[i + 8] = color.x;
                s.base[i + 9] = output[i + 9] = color.y;
                s.base[i + 10] = output[i + 10] = color.z;
            }
            bucket.dirty = true;
            found = true;
        }
    require(found, "JIMAO-SCENE-GROUP-UNDECLARED");
}

void SourceSceneBuilder::deform(unsigned owner,
    unsigned group,
    std::span<const assets::MeshVertex> vertices,
    std::span<const core::Vec3> colors,
    std::span<const float> opacity)
{
    require(owner < instances_.size() && (colors.empty() || colors.size() == vertices.size())
            && (opacity.empty() || opacity.size() == vertices.size()),
        "JIMAO-SCENE-DEFORM-BINDING");
    DynamicStream* binding = nullptr;
    for (auto& s : dynamic_)
        if (s.owner == owner && s.group == group) {
            require(!binding, "JIMAO-SCENE-DEFORM-SINGLE-STREAM");
            binding = &s;
        }
    require(binding && binding->target.empty() && !binding->skinBindOrigin
            && binding->effectAttributes.empty() && binding->base.size() / 24 == vertices.size(),
        "JIMAO-SCENE-DEFORM-TOPOLOGY");
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const auto& v = vertices[i];
        auto* base = binding->base.data() + 24 * i;
        for (unsigned axis = 0; axis < 3; ++axis) {
            require(std::isfinite(v.position[axis]) && std::isfinite(v.normal[axis]),
                "JIMAO-SCENE-DEFORM-NONFINITE");
            base[12 + axis] = v.position[axis];
            base[15 + axis] = v.normal[axis];
        }
        auto* output = streams_[binding->stream].data() + i * 24;
        for (unsigned axis = 0; axis < 2; ++axis) {
            require(std::isfinite(v.uv[axis]), "JIMAO-SCENE-DEFORM-UV");
            base[6 + axis] = output[6 + axis] = v.uv[axis];
        }
        if (!opacity.empty()) {
            require(std::isfinite(opacity[i]) && opacity[i] >= 0 && opacity[i] <= 1,
                "JIMAO-SCENE-DEFORM-OPACITY");
            base[11] = output[11] = opacity[i];
        }
        if (!colors.empty()) {
            require(finite(colors[i]), "JIMAO-SCENE-DEFORM-COLOR");
            base[8] = colors[i].x;
            base[9] = colors[i].y;
            base[10] = colors[i].z;
            output[8] = base[8];
            output[9] = base[9];
            output[10] = base[10];
        }
    }
    const auto& instance = instances_[owner];
    for (std::size_t i = 0; i < instance.groups.size(); ++i)
        if (instance.groups[i].group == group) {
            pose(owner, group, instance.rotations[i], instance.offsets[i], instance.scales[i]);
            return;
        }
    throw core::DiagnosticError("JIMAO-SCENE-DEFORM-GROUP");
}

unsigned SourceSceneBuilder::imageMaterial(
    CanvasExtent extent, core::pmr::Vector<std::uint8_t> bytes, const SourceMaterial& source)
{
    require(!frozen_ && data_.materials.size() < budget_.materials && extent.width && extent.height
            && std::uint64_t(extent.width) * extent.height * 4 == bytes.size(),
        "JIMAO-SCENE-IMAGE-MATERIAL-CONTRACT");
    const auto texture = pixels(extent.width,
        extent.height,
        std::move(bytes),
        false,
        true,
        true,
        SourcePixelOrigin::CanvasTop);
    SceneMaterial m;
    m.payload = source.payload;
    m.pipelineState = source.pipelineState;
    m.transparent = source.transparent;
    m.depthWrite = source.depthWrite;
    m.textures = {texture, data_.whiteTexture, flatNormal_, data_.whiteTexture};
    const auto id = unsigned(data_.materials.size());
    data_.materials.push_back(m);
    return id;
}

unsigned SourceSceneBuilder::imageTexture(CanvasExtent extent,
    core::pmr::Vector<std::uint8_t> bytes,
    bool repeat,
    bool mipmaps,
    bool srgb,
    SourcePixelOrigin origin)
{
    require(!frozen_ && extent.width && extent.height
            && std::uint64_t(extent.width) * extent.height * 4 == bytes.size(),
        "JIMAO-SCENE-IMAGE-TEXTURE-CONTRACT");
    return pixels(extent.width, extent.height, std::move(bytes), repeat, mipmaps, srgb, origin);
}

unsigned SourceSceneBuilder::surfaceMaterial(
    const SourceMaterial& source, std::array<unsigned, 4> textures)
{
    require(!frozen_ && data_.materials.size() < budget_.materials, "JIMAO-SCENE-MATERIAL-BUDGET");
    for (auto id : textures)
        require(id < data_.textures.size(), "JIMAO-SCENE-MATERIAL-BINDING");
    SceneMaterial m;
    m.payload = source.payload;
    m.pipelineState = source.pipelineState;
    m.transparent = source.transparent;
    m.depthWrite = source.depthWrite;
    m.textures = textures;
    const auto id = unsigned(data_.materials.size());
    data_.materials.push_back(m);
    return id;
}

void SourceSceneBuilder::effectQuads(
    unsigned owner, unsigned group, std::span<const SourceEffectAttributes> quads)
{
    require(frozen_ && owner < instances_.size(), "JIMAO-SCENE-EFFECT-QUADS-STATE");
    DynamicStream* binding = nullptr;
    for (auto& s : dynamic_)
        if (s.owner == owner && s.group == group) {
            require(!binding, "JIMAO-SCENE-EFFECT-QUADS-SINGLE-STREAM");
            binding = &s;
        }
    require(binding && !binding->effectAttributes.empty(), "JIMAO-SCENE-EFFECT-QUADS-BINDING");
    auto& bucket = data_.buckets[binding->bucket];
    require(bucket.capacity % 6 == 0 && quads.size() <= bucket.capacity / 6,
        "JIMAO-SCENE-EFFECT-QUADS-BUDGET");
    // Preflight before mutating GPU-facing bytes. No allocation or topology change.
    for (const auto& a : quads)
        for (const auto& channel : {a.a, a.b, a.c, a.d})
            for (float x : channel)
                require(std::isfinite(x), "JIMAO-SCENE-EFFECT-NONFINITE");
    auto& stream = streams_[binding->stream];
    for (std::size_t i = 0; i < quads.size(); ++i)
        for (unsigned v = 0; v < 6; ++v) {
            auto* out = stream.data() + (i * 6 + v) * 24 + 4;
            const auto& a = quads[i];
            for (const auto& channel : {a.a, a.b, a.c, a.d}) {
                std::copy(channel.begin(), channel.end(), out);
                out += 4;
            }
        }
    binding->activeCount = unsigned(quads.size() * 6);
    bucket.count = instances_[owner].visible && binding->visible ? binding->activeCount : 0;
    bucket.dirty = true;
}

void SourceSceneBuilder::encodeEffectStreams()
{
    for (const auto& bucket : data_.buckets)
        if (data_.materials[bucket.material].effect) {
            auto* stream = const_cast<float*>(bucket.vertices);
            for (std::size_t i = 0; i < bucket.capacity; ++i) {
                auto* v = stream + i * 24;
                std::array<float, 24> b;
                std::copy_n(v, 24, b.begin());
                const float packed[] = {b[0],
                    b[1],
                    b[2],
                    b[6],
                    b[18],
                    b[19],
                    b[20],
                    0,
                    b[21],
                    b[22],
                    b[23],
                    0,
                    b[8],
                    b[9],
                    b[10],
                    b[11],
                    0,
                    0,
                    0,
                    0,
                    b[3],
                    b[4],
                    b[5],
                    b[7]};
                std::copy_n(packed, 24, v);
            }
        }
    for (const auto& binding : dynamic_)
        if (!binding.effectTypes.empty()) {
            auto& stream = streams_[binding.stream];
            for (std::size_t i = 0; i < binding.effectTypes.size(); ++i)
                stream[i * 24 + 16] = binding.effectTypes[i];
        }
    for (const auto& binding : dynamic_)
        if (!binding.effectAttributes.empty()) {
            auto& stream = streams_[binding.stream];
            for (std::size_t i = 0; i < binding.effectAttributes.size(); ++i) {
                auto* out = stream.data() + i * 24 + 4;
                const auto& a = binding.effectAttributes[i];
                for (const auto& channel : {a.a, a.b, a.c, a.d}) {
                    std::copy(channel.begin(), channel.end(), out);
                    out += 4;
                }
            }
        }
}

void SourceSceneBuilder::emission(unsigned owner, PropEmission value)
{
    require(owner < instances_.size() && !instances_[owner].emissiveMaterials.empty(),
        "JIMAO-SCENE-EMISSION-INSTANCE");
    const auto material = SourceMaterialFactory::emissive(value.color, value.gain);
    for (const auto id : instances_[owner].emissiveMaterials)
        data_.materials[id].payload = material.payload;
}

SourceLabelMaterial SourceSceneBuilder::labelMaterial(const PropLabel& label)
{
    require(!frozen_, "JIMAO-SCENE-FROZEN");
    std::optional<SourceLabelPlan> plan;
    core::pmr::String key{&core::defaultCpuMemoryResource()};
    if (label.decal.empty()) {
        BrowserSourceCanvas metrics(CanvasExtent{4, 4}, budget_.raster);
        plan.emplace(metrics, label.text, label.options, budget_.labels);
        key = plan->key();
    } else {
        key = "d:";
        key += label.decal;
    }
    unsigned id = unsigned(data_.materials.size());
    double aspect = 0;
    for (const auto& cached : labelKeys_)
        if (cached.key == key) {
            id = cached.material;
            aspect = cached.aspect;
            break;
        }
    if (id == data_.materials.size()) {
        require(data_.materials.size() < budget_.materials, "JIMAO-SCENE-MATERIAL-BUDGET");
        SourceDecalImage image;
        if (plan) {
            BrowserSourceCanvas target(plan->extent(), budget_.raster),
                letters(plan->glyphExtent(), budget_.raster);
            plan->paint(target, letters);
            image.extent = plan->extent();
            image.roughness = .65;
            image.pixels = target.pixels();
        } else
            image = SourceDecalFactory(budget_.raster).build(label.decal);
        aspect = double(image.extent.width) / image.extent.height;
        const auto texture = pixels(image.extent.width,
            image.extent.height,
            std::move(image.pixels),
            false,
            true,
            true,
            SourcePixelOrigin::CanvasTop);
        const auto material = SourceMaterialFactory::decal(image.roughness, image.metalness);
        SceneMaterial record;
        record.payload = material.payload;
        record.textures = {texture, data_.whiteTexture, flatNormal_, data_.whiteTexture};
        record.pipelineState = material.pipelineState;
        record.transparent = true;
        record.depthWrite = false;
        data_.materials.push_back(record);
        LabelKey cache;
        cache.key = key;
        cache.material = id;
        cache.aspect = aspect;
        labelKeys_.push_back(std::move(cache));
    }
    return {id, aspect};
}

void SourceSceneBuilder::addLabel(const PropLabel& label, core::Vec3 position, core::Quat rotation)
{
    auto [id, aspect] = labelMaterial(label);
    require(std::isfinite(label.width) && (label.heightSized ? label.height > 0 : label.width > 0)
            && std::isfinite(label.height) && label.height >= 0 && std::isfinite(label.radius)
            && label.radius >= 0,
        "JIMAO-SCENE-LABEL-SIZE");
    if (label.container && label.container->aspectOverride > 0)
        aspect = label.container->aspectOverride;
    const double width = label.heightSized          ? label.height * aspect
        : label.height == 0 || label.explicitHeight ? label.width
                                                    : std::min(label.width, label.height * aspect);
    const double height = label.explicitHeight ? label.height : width / aspect;
    const SourceGeometryFactory geometry({budget_.vertices, budget_.vertices});
    auto mesh = [&]() {
        if (!label.container)
            return label.radius == 0 ? geometry.plane(width, height)
                                     : geometry.curvedDecal(label.radius, width, height);
        const auto& projection = *label.container;
        const double center = projection.centerX - (projection.alignRight ? width / 2 : 0),
                     left = center - width / 2, right = center + width / 2,
                     begin = projection.side > 0 ? left : -right,
                     end = projection.side > 0 ? right : -left,
                     bottom = projection.centerY - height / 2,
                     top = projection.centerY + height / 2;
        const auto profile = geometry.corrugatedProfile(std::max(projection.start, begin),
            std::min(projection.end, end),
            .278,
            .036,
            .072,
            .068,
            projection.phase);
        const double stations[] = {bottom, top};
        const ContainerLabelMapper mapper(projection);
        LoftOptions options;
        options.hasCenter = true;
        options.center = {0, projection.orientationY, 0};
        auto mesh = geometry.loft(profile.data(), profile.size(), stations, 2, mapper, options);
        for (auto& vertex : mesh.vertices) {
            const double u = (vertex.position[0] - begin) / (end - begin);
            vertex.uv[0] = float(projection.side > 0 ? u : 1 - u);
            vertex.uv[1] = float((vertex.position[1] - bottom) / height);
        }
        return mesh;
    }();
    for (auto& vertex : mesh.vertices) {
        const auto p = core::transformPoint(
            label.transform, {vertex.position[0], vertex.position[1], vertex.position[2]});
        const auto n = core::normalize(core::transformVector(
            label.normalTransform, {vertex.normal[0], vertex.normal[1], vertex.normal[2]}));
        vertex.position[0] = p.x;
        vertex.position[1] = p.y;
        vertex.position[2] = p.z;
        vertex.normal[0] = n.x;
        vertex.normal[1] = n.y;
        vertex.normal[2] = n.z;
    }
    appendMesh(mesh, nullptr, id, position, rotation, true, false, true);
}

void SourceSceneBuilder::appendMesh(const assets::MeshAsset& mesh,
    const core::pmr::Vector<core::Vec3>* colors,
    unsigned id,
    core::Vec3 position,
    core::Quat rotation,
    bool planar,
    bool castShadow,
    bool receiveShadow)
{
    const auto count = mesh.indices.empty() ? mesh.vertices.size() : mesh.indices.size();
    require(count && count % 3 == 0, "JIMAO-SCENE-PART-TOPOLOGY");
    require(count <= budget_.vertices && vertices_ <= budget_.vertices - count,
        "JIMAO-SCENE-VERTEX-BUDGET");
    require(data_.buckets.size() < budget_.buckets, "JIMAO-SCENE-BUCKET-BUDGET");
    require(count <= std::numeric_limits<unsigned>::max(), "JIMAO-SCENE-VERTEX-BUDGET");
    streams_.emplace_back();
    auto& stream = streams_.back();
    stream.reserve(count * 24);
    const auto axisX = core::rotate(rotation, {1, 0, 0});
    const auto axisY = core::rotate(rotation, {0, 1, 0});
    for (std::size_t i = 0; i < count; ++i) {
        const auto index = mesh.indices.empty() ? i : mesh.indices[i];
        require(index < mesh.vertices.size(), "JIMAO-SCENE-PART-INDEX");
        const auto& v = mesh.vertices[index];
        const auto world =
            position + core::rotate(rotation, {v.position[0], v.position[1], v.position[2]});
        const auto normal =
            core::normalize(core::rotate(rotation, {v.normal[0], v.normal[1], v.normal[2]}));
        const auto color = colors ? (*colors)[index] : core::Vec3{1, 1, 1};
        // jn/Kn bake each primitive transform before merging source meshes.
        // Local coordinates belong to that assembled prop mesh; only the
        // scene placement belongs to matrixWorld and the triplanar axes.
        const core::Vec3 local{v.position[0], v.position[1], v.position[2]},
            localNormal{v.normal[0], v.normal[1], v.normal[2]};
        const float vertex[] = {world.x,
            world.y,
            world.z,
            normal.x,
            normal.y,
            normal.z,
            v.uv[0],
            v.uv[1],
            color.x,
            color.y,
            color.z,
            1,
            local.x,
            local.y,
            local.z,
            localNormal.x,
            localNormal.y,
            localNormal.z,
            axisX.x,
            axisX.y,
            axisX.z,
            axisY.x,
            axisY.y,
            axisY.z};
        for (float value : vertex) {
            require(std::isfinite(value), "JIMAO-SCENE-NONFINITE");
            stream.push_back(value);
        }
    }
    vertices_ += count;
    data_.buckets.push_back({id,
        unsigned(count),
        false,
        planar,
        castShadow,
        receiveShadow,
        stream.data(),
        unsigned(count),
        true});
}

unsigned SourceSceneBuilder::groundPixels(
    GroundImage image, GroundImageSemantic semantic, bool repeat)
{
    require(image.semantic == semantic && image.resolution >= 2 && image.repeat == repeat
            && std::uint64_t(image.resolution) * image.resolution * 4 == image.pixels.size(),
        "JIMAO-SCENE-GROUND-IMAGE");
    return pixels(image.resolution,
        image.resolution,
        std::move(image.pixels),
        repeat,
        true,
        false,
        semantic == GroundImageSemantic::RoadMarks ? SourcePixelOrigin::CanvasTop
                                                   : SourcePixelOrigin::TextureV0);
}

std::array<unsigned, 2> SourceSceneBuilder::detailTextures(GroundDetail detail)
{
    const auto valid = [](const GroundImage& image, GroundImageSemantic semantic) {
        return image.semantic == semantic && image.resolution >= 2 && image.repeat
            && std::uint64_t(image.resolution) * image.resolution * 4 == image.pixels.size();
    };
    require(valid(detail.detail, GroundImageSemantic::Detail)
            && valid(detail.normal, GroundImageSemantic::DetailNormal)
            && detail.detail.resolution == detail.normal.resolution,
        "JIMAO-SCENE-GROUND-DETAIL");
    const auto d = groundPixels(std::move(detail.detail), GroundImageSemantic::Detail, true);
    const auto n = groundPixels(std::move(detail.normal), GroundImageSemantic::DetailNormal, true);
    return {d, n};
}

void SourceSceneBuilder::addSurface(const assets::MeshAsset& mesh,
    const SourceMaterial& source,
    std::array<unsigned, 4> textures,
    bool planar)
{
    require(data_.materials.size() < budget_.materials, "JIMAO-SCENE-MATERIAL-BUDGET");
    SceneMaterial material;
    material.payload = source.payload;
    material.pipelineState = source.pipelineState;
    material.textures = textures;
    const auto id = unsigned(data_.materials.size());
    data_.materials.push_back(material);
    appendMesh(mesh, nullptr, id, {}, core::Quat{}, planar, false, true);
}

void SourceSceneBuilder::addSea(const SourceGeometryFactory& geometry, GroundDetail detail)
{
    require(!frozen_, "JIMAO-SCENE-FROZEN");
    const auto mesh = geometry.seaSurface();
    const auto textures = detailTextures(std::move(detail));
    addSurface(mesh,
        SourceMaterialFactory::sea(),
        {data_.whiteTexture, data_.whiteTexture, textures[0], textures[1]});
}

unsigned SourceSceneBuilder::addApron(
    const SourceGeometryFactory& geometry, GroundImage mask, GroundImage marks, GroundDetail detail)
{
    require(!frozen_, "JIMAO-SCENE-FROZEN");
    const auto source = SourceMaterialFactory::apron(mask.resolution, marks.resolution);
    const auto mesh = geometry.apron();
    const auto m = groundPixels(std::move(mask), GroundImageSemantic::Mask, false);
    const auto p = groundPixels(std::move(marks), GroundImageSemantic::RoadMarks, false);
    const auto textures = detailTextures(std::move(detail));
    addSurface(mesh, source, {m, p, textures[0], textures[1]});
    return m;
}

void SourceSceneBuilder::addQuaySkirt(const SourceGeometryFactory& geometry)
{
    require(!frozen_, "JIMAO-SCENE-FROZEN");
    addSurface(geometry.quaySkirt(),
        SourceMaterialFactory::quaySkirt(),
        {data_.whiteTexture, data_.whiteTexture, flatNormal_, data_.whiteTexture},
        true);
}

void SourceSceneBuilder::compactStatic()
{
    require(!frozen_ && budget_.mergeStaticMeshes, "JIMAO-SCENE-COMPACTION-STATE");
    mergeStatic();
}

void SourceSceneBuilder::freeze()
{
    require(!frozen_, "JIMAO-SCENE-FROZEN");
    if (budget_.mergeStaticMeshes)
        mergeStatic();
    core::pmr::Vector<SceneBucket> ordered{&core::defaultCpuMemoryResource()};
    ordered.reserve(data_.buckets.size());
    for (bool view : {false, true})
        for (bool transparent : {false, true})
            for (const auto& bucket : data_.buckets)
                if (bucket.view == view
                    && data_.materials[bucket.material].transparent == transparent)
                    ordered.push_back(bucket);
    data_.buckets = std::move(ordered);
    core::pmr::Vector<unsigned> order{&core::defaultCpuMemoryResource()};
    order.reserve(data_.buckets.size());
    for (unsigned i = 0; i < data_.buckets.size(); ++i)
        order.push_back(i);
    std::sort(order.begin(), order.end(), [&](unsigned ai, unsigned bi) {
        const auto& a = data_.buckets[ai];
        const auto& b = data_.buckets[bi];
        if (a.view != b.view)
            return a.view < b.view;
        const bool at = data_.materials[a.material].transparent,
                   bt = data_.materials[b.material].transparent;
        if (at != bt)
            return at < bt;
        if (a.renderOrder != b.renderOrder)
            return a.renderOrder < b.renderOrder;
        return ai < bi;
    });
    ordered.clear();
    for (auto i : order)
        ordered.push_back(data_.buckets[i]);
    data_.buckets = std::move(ordered);
    for (auto& binding : dynamic_) {
        bool found = false;
        for (unsigned i = 0; i < data_.buckets.size(); ++i)
            if (data_.buckets[i].vertices == streams_[binding.stream].data()) {
                binding.bucket = i;
                found = true;
                break;
            }
        require(found, "JIMAO-SCENE-DYNAMIC-BINDING");
    }
    encodeEffectStreams();
    data_.validate();
    frozen_ = true;
}

void SourceSceneBuilder::mergeStatic()
{
    core::pmr::Vector<SceneBucket> buckets{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::pmr::Vector<float>> streams{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<unsigned> remap(streams_.size(), 0, &core::defaultCpuMemoryResource());
    core::pmr::Vector<bool> moving(&core::defaultCpuMemoryResource());
    buckets.reserve(data_.buckets.size());
    streams.reserve(streams_.size());
    moving.reserve(streams_.size());
    require(data_.buckets.size() == streams_.size(), "JIMAO-SCENE-MERGE-STREAM-CONTRACT");
    for (unsigned i = 0; i < data_.buckets.size(); ++i) {
        const auto& b = data_.buckets[i];
        const bool animated = std::any_of(dynamic_.begin(), dynamic_.end(), [&](const auto& d) {
            return d.stream == i;
        });
        unsigned found = unsigned(buckets.size());
        // Transparent ordering is retained. Only opaque, immutable payloads
        // with identical material/pass intent can share the source merge.
        if (!animated && !data_.materials[b.material].transparent)
            for (unsigned j = 0; j < buckets.size(); ++j) {
                const auto& c = buckets[j];
                if (!moving[j] && b.material == c.material && b.view == c.view
                    && b.planar == c.planar && b.castShadow == c.castShadow
                    && b.receiveShadow == c.receiveShadow && b.renderOrder == c.renderOrder) {
                    found = j;
                    break;
                }
            }
        remap[i] = found;
        if (found == buckets.size()) {
            buckets.push_back(b);
            streams.push_back(std::move(streams_[i]));
            moving.push_back(animated);
        } else {
            auto& target = streams[found];
            const auto& source = streams_[i];
            require(target.size() / 24 + source.size() / 24 <= budget_.vertices,
                "JIMAO-SCENE-MERGE-BUDGET");
            target.insert(target.end(), source.begin(), source.end());
            buckets[found].count += b.count;
            buckets[found].capacity += b.capacity;
        }
    }
    for (unsigned i = 0; i < buckets.size(); ++i)
        buckets[i].vertices = streams[i].data();
    for (auto& d : dynamic_) {
        d.stream = remap[d.stream];
        d.bucket = d.stream;
    }
    streams_ = std::move(streams);
    data_.buckets = std::move(buckets);
}
} // namespace arp::jimao::native
