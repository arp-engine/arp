#include "source_rig.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
using Y = core::YamlContract;

void require(bool v, const char* d)
{
    if (!v)
        throw core::DiagnosticError(d);
}

bool finite(core::Vec3 p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

core::Vec3 vector(const Y::Node& n, const char* key)
{
    const auto a = Y::floatArray<3>(n, key);
    return {a[0], a[1], a[2]};
}

PropMaterialBinding material(std::string_view slot)
{
    PropMaterialBinding b;
    b.vertexColors = true;
    if (slot == "shell" || slot == "metal") {
        b.name = slot == "shell" ? "armor_white" : "gunmetal";
        b.triplanar = true;
    } else if (slot == "glow")
        b.emission = PropEmission{0xffffff, 1};
    else if (slot == "lens") {
        b.emission = PropEmission{16752704, 6};
        b.dynamicEmission = true;
    } else if (slot == "disc")
        b.unlit = PropUnlit{789775, 1, .42, true, false, false};
    else if (slot == "cone")
        b.unlit = PropUnlit{0xffffff, .085, 1, true, true, true};
    else
        throw core::DiagnosticError("JIMAO-RIG-MATERIAL-SLOT");
    return b;
}
} // namespace

SourceRigDefinition::SourceRigDefinition(
    std::string_view yaml, std::string_view model, SourceRigBudget budget)
    : budget_(budget)
{
    require(yaml.size() <= budget.yamlBytes && (model == "hound" || model == "gull"),
        "JIMAO-RIG-CATALOG-BUDGET");
    try {
        const auto document = Y::parseSingleDocument(yaml);
        Y::onlyKeys(document,
            {"type",
                "contractVersion",
                "sourceSha256",
                "runtimeGeneration",
                "containsGeneratedVertices",
                "containsGeneratedPixels",
                "models"});
        require(Y::text(document, "type") == "JimaoRigRecipes"
                && Y::uint32(document, "contractVersion") == 1
                && Y::text(document, "sourceSha256")
                    == "9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966"
                && Y::text(document, "runtimeGeneration") == "C++/Slang"
                && !Y::boolean(document, "containsGeneratedVertices")
                && !Y::boolean(document, "containsGeneratedPixels"),
            "JIMAO-RIG-CATALOG-CONTRACT");
        const auto& models = Y::required(document, "models");
        Y::onlyKeys(models, {"hound", "gull"});
        const auto& node = Y::required(models, model == "hound" ? "hound" : "gull");
        Y::onlyKeys(node, {"bones", "parts", "slots", "extra"});
        const auto& bones = Y::sequence(node, "bones");
        require(!bones.empty() && bones.size() <= budget.bones, "JIMAO-RIG-BONE-BUDGET");
        bones_.reserve(bones.size());
        prop_.articulations.reserve(bones.size());
        prop_.parts.reserve(budget.parts);
        prop_.name = model == "hound" ? "hound" : "gull";
        for (const auto& n : bones) {
            Y::onlyKeys(n, {"name", "parent", "local"});
            SourceRigBone b;
            b.name = Y::text(n, "name");
            b.parent = Y::int32(n, "parent");
            b.local = vector(n, "local");
            require(!b.name.empty() && b.parent >= -1
                    && (b.parent < 0 || std::size_t(b.parent) < bones_.size()),
                "JIMAO-RIG-HIERARCHY");
            for (const auto& prior : bones_)
                require(prior.name != b.name, "JIMAO-RIG-BONE-DUPLICATE");
            b.bindWorld = b.local + (b.parent < 0 ? core::Vec3{} : bones_[b.parent].bindWorld);
            require(finite(b.bindWorld), "JIMAO-RIG-BIND-RANGE");
            bones_.push_back(std::move(b));
            prop_.articulations.push_back({unsigned(bones_.size()), bones_.back().bindWorld, {}});
        }
        SourceGeometryRecipe geometry(budget.geometry);
        append(node, false, geometry);
        if (node.contains("extra")) {
            const auto& extra = Y::required(node, "extra");
            Y::onlyKeys(extra, {"bones", "parts", "slots"});
            const auto& eb = Y::sequence(extra, "bones");
            require(eb.size() == bones.size(), "JIMAO-RIG-EXTRA-BINDINGS");
            for (std::size_t i = 0; i < eb.size(); ++i)
                require(Y::text(eb[i], "name") == bones_[i].name
                        && Y::int32(eb[i], "parent") == bones_[i].parent
                        && core::length(vector(eb[i], "local") - bones_[i].local) == 0,
                    "JIMAO-RIG-EXTRA-BINDINGS");
            append(extra, true, geometry);
        }
    } catch (const core::YamlContractError&) {
        throw core::DiagnosticError("JIMAO-RIG-CATALOG-YAML");
    }
}

void SourceRigDefinition::append(const Y::Node& node, bool extra, SourceGeometryRecipe& geometry)
{
    const auto& parts = Y::sequence(node, "parts");
    require(parts.size() <= budget_.parts, "JIMAO-RIG-PART-BUDGET");
    const auto& slots = Y::sequence(node, "slots");
    for (const auto& n : parts) {
        Y::onlyKeys(n, {"slot", "bone", "geometry", "color", "normalTint"});
        const auto slot = Y::text(n, "slot");
        require(std::any_of(slots.begin(),
                    slots.end(),
                    [&](const auto& s) {
                        return Y::text(s) == slot;
                    }),
            "JIMAO-RIG-SLOT-BINDING");
        const auto index = Y::uint32(n, "bone");
        require(index < bones_.size(), "JIMAO-RIG-BONE-BINDING");
        auto mesh = geometry.build(Y::required(n, "geometry"));
        const auto count = mesh.indices.empty() ? mesh.vertices.size() : mesh.indices.size();
        require(
            count % 3 == 0 && count <= budget_.vertices && vertices_ <= budget_.vertices - count,
            "JIMAO-RIG-VERTEX-BUDGET");
        vertices_ += count;
        const auto color = vector(n, "color");
        require(color.x >= 0 && color.y >= 0 && color.z >= 0, "JIMAO-RIG-COLOR");
        const bool tint = Y::boolean(n, "normalTint");
        auto binding = material(slot);
        auto found = std::find_if(prop_.parts.begin(), prop_.parts.end(), [&](const auto& p) {
            return p.group == index + 1 && p.material.name == binding.name
                && p.material.emission == binding.emission && p.material.unlit == binding.unlit;
        });
        if (found == prop_.parts.end()) {
            require(prop_.parts.size() < budget_.parts, "JIMAO-RIG-PART-BUDGET");
            PropPart p;
            p.group = index + 1;
            p.material = binding;
            p.castShadow = !extra;
            p.receiveShadow = !extra;
            p.skinBindOrigin = bones_[index].bindWorld;
            prop_.parts.push_back(std::move(p));
            found = prop_.parts.end() - 1;
        }
        auto& p = *found;
        p.mesh.vertices.reserve(p.mesh.vertices.size() + count);
        p.colors.reserve(p.colors.size() + count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto j = mesh.indices.empty() ? i : mesh.indices[i];
            require(j < mesh.vertices.size(), "JIMAO-RIG-GEOMETRY-INDEX");
            const auto& v = mesh.vertices[j];
            p.mesh.vertices.push_back(v);
            p.colors.push_back(
                core::scale(color, tint ? float(.74 + .26 * (v.normal[1] * .5 + .5)) : 1));
        }
        SourceGeometryFactory::refreshBounds(p.mesh);
    }
}

unsigned SourceRigDefinition::bone(std::string_view name) const
{
    for (unsigned i = 0; i < bones_.size(); ++i)
        if (bones_[i].name == name)
            return i;
    throw core::DiagnosticError("JIMAO-RIG-UNKNOWN-BONE");
}

SourceRigInstance::SourceRigInstance(const SourceRigDefinition& definition,
    SourceSceneBuilder& scene,
    std::span<const PropLabel> labels)
    : definition_(definition), scene_(scene), instance_([&]() {
          if (labels.empty())
              return scene.add(definition.prop());
          auto prop = definition.prop();
          for (const auto& label : labels)
              prop.labels.push_back(label);
          return scene.add(prop);
      }())
{
    const auto count = definition.bones().size();
    offsets_.resize(count);
    worldPositions_.resize(count);
    rotations_.resize(count);
    worldRotations_.resize(count);
    scales_.resize(count, 1);
    worldScales_.resize(count, 1);
    reset();
}

void SourceRigInstance::reset()
{
    std::fill(offsets_.begin(), offsets_.end(), core::Vec3{});
    std::fill(rotations_.begin(), rotations_.end(), core::Quat{});
    std::fill(scales_.begin(), scales_.end(), 1);
    apply();
}

void SourceRigInstance::rotation(unsigned bone, core::Quat q)
{
    require(bone < rotations_.size(), "JIMAO-RIG-POSE-BONE");
    const double n = double(q.x) * q.x + double(q.y) * q.y + double(q.z) * q.z + double(q.w) * q.w;
    require(std::isfinite(n) && n > 0, "JIMAO-RIG-POSE-ROTATION");
    rotations_[bone] = core::normalize(q);
}

void SourceRigInstance::translation(unsigned bone, core::Vec3 p)
{
    require(bone < offsets_.size() && finite(p), "JIMAO-RIG-POSE-OFFSET");
    offsets_[bone] = p;
}

void SourceRigInstance::scale(unsigned bone, float scale)
{
    require(bone < scales_.size() && std::isfinite(scale) && scale > 0, "JIMAO-RIG-POSE-SCALE");
    scales_[bone] = scale;
}

void SourceRigInstance::color(unsigned bone, core::Vec3 color)
{
    scene_.color(instance_, bone + 1, color);
}

void SourceRigInstance::place(core::Vec3 p, core::Quat q)
{
    require(finite(p), "JIMAO-RIG-PLACEMENT");
    position_ = p;
    rotation_ = q;
    scene_.relocate(instance_, p, q);
}

void SourceRigInstance::visible(bool value)
{
    scene_.visible(instance_, value);
}

void SourceRigInstance::apply()
{
    for (unsigned i = 0; i < definition_.bones().size(); ++i) {
        const auto& b = definition_.bones()[i];
        worldRotations_[i] =
            b.parent < 0 ? rotations_[i] : worldRotations_[b.parent] * rotations_[i];
        worldScales_[i] = scales_[i] * (b.parent < 0 ? 1 : worldScales_[b.parent]);
        worldPositions_[i] = b.parent < 0 ? b.local + offsets_[i]
                                          : worldPositions_[b.parent]
                + core::rotate(worldRotations_[b.parent],
                    core::scale(b.local + offsets_[i], worldScales_[b.parent]));
        scene_.pose(instance_,
            i + 1,
            worldRotations_[i],
            worldPositions_[i] - b.bindWorld,
            {worldScales_[i], worldScales_[i], worldScales_[i]});
    }
}

core::Vec3 SourceRigInstance::bonePosition(unsigned bone) const
{
    require(bone < worldPositions_.size(), "JIMAO-RIG-POSE-BONE");
    return position_ + core::rotate(rotation_, worldPositions_[bone]);
}
} // namespace arp::jimao::native
