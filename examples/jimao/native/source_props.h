#pragma once

#include "engine_physics.h"
#include "source_geometry.h"
#include "source_label.h"
#include "source_materials.h"
#include "source_relay.h"

namespace arp::jimao::native {
struct PropEmission {
    std::uint32_t color = 0xffffff;
    double gain = 1;
    bool operator==(const PropEmission&) const = default;
};

// MeshBasicMaterial and the original gull eye-cone profile. These use the
// existing source renderer ABI, with explicit blend/depth/vertex-layout intent.
struct PropUnlit {
    std::uint32_t color = 0xffffff;
    double gain = 1, opacity = 1;
    bool doubleSide = false, additive = false, eyeCone = false;
    bool operator==(const PropUnlit&) const = default;
};
enum class SourceEffectProfile : unsigned {
    Sight = 7,
    Muzzle = 8,
    Rain = 9,
    Splash = 10,
    LitParticles = 11,
    AddParticles = 12,
    Eye = 13
};

struct PropEffect {
    SourceEffectProfile profile = SourceEffectProfile::Sight;
    std::array<float, 176> uniforms{};
    bool additive = false, premultiplied = false;
    std::optional<unsigned> texture;
    bool operator==(const PropEffect&) const = default;
};

// Exact aSeed/aPos, aAxis, aCol, aMisc channels of the source effect ABI.
// These are independent of material sampling coordinates and skinning axes.
struct SourceEffectAttributes {
    std::array<float, 4> a{}, b{}, c{1, 1, 1, 1}, d{};
};

struct PropMaterialBinding {
    std::string_view name;
    bool vertexColors = false;
    bool doubleSide = false;
    std::optional<std::uint32_t> color;
    std::optional<PropEmission> emission;
    bool dynamicEmission = false;
    bool interior = false;
    bool triplanar = false;
    double textureScale = 1;
    std::optional<PropUnlit> unlit;
    std::optional<SourceModelSurface> modelSurface;
    std::optional<PropEffect> effect;
    std::optional<unsigned> sceneMaterial;
};

enum class PropSides { Both, Left, Right, None };

struct SourcePropOptions {
    std::int32_t seed = 0;
    bool stripe = false;
    PropSides rails = PropSides::Both;
    PropSides posts = PropSides::Both;
    bool forwardLean = false;
    int count = 0;
    bool lying = false;
    int courses = 0;
    bool broken = false;
    std::optional<std::string_view> label, code;
    std::string_view color;
    bool open = false;
    // Distinguishes an omitted container seed from explicitly authored zero.
    bool seedSpecified = true;
    double doors = 0, wear = .5;
    std::string_view sign, text;
    bool on = true;
    double openness = 0;
    bool flip = false;
    double forksUp = 0;
    std::string_view number;
    std::string_view id;
    RelayState relayState = RelayState::Live;
};

struct ContainerDent {
    int side;
    double x, y, radius, depth;
    double displacement(double x, double y, int side) const;
};

struct ContainerLabelProjection {
    double start = 0, end = 0, centerX = 0, centerY = 0, sideOffset = 0, phase = 0,
           orientationY = 0;
    double aspectOverride = 0;
    int side = 1;
    bool alignRight = false;
    core::pmr::Vector<ContainerDent> dents{&core::defaultCpuMemoryResource()};
};

struct PropLabel {
    std::string_view decal;
    core::pmr::String text{&core::defaultCpuMemoryResource()};
    SourceLabelOptions options;
    // A zero height means source Kn.decal: width / generated aspect.
    double width = 0, height = 0;
    double radius = 0;
    bool explicitHeight = false;
    core::Mat4 transform = core::Mat4::identity();
    core::Mat4 normalTransform = core::Mat4::identity();
    std::optional<ContainerLabelProjection> container;
    unsigned group = 0;
    bool heightSized = false;
};

struct PropPart {
    PropMaterialBinding material;
    assets::MeshAsset mesh;
    core::pmr::Vector<core::Vec3> colors{&core::defaultCpuMemoryResource()};
    bool castShadow = true, receiveShadow = true;
    unsigned group = 0;
    bool view = false;
    // Single-weight skinning retains unskinned position/normal for source
    // material sampling, independently of the animated vertex position.
    std::optional<core::Vec3> skinBindOrigin;
    core::pmr::Vector<float> effectTypes{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<SourceEffectAttributes> effectAttributes{&core::defaultCpuMemoryResource()};
    int renderOrder = 0;
};

struct PropLamp {
    core::Vec3 position, direction;
    std::uint32_t color;
};

struct PropArticulation {
    unsigned group;
    core::Vec3 pivot;
    core::Quat initialRotation;
};

struct SourceProp {
    std::string_view name;
    core::Vec3 size;
    core::pmr::Vector<PropPart> parts{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<ColliderDefinition> colliders{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<PropLabel> labels{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<PropLamp> lamps{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<PropArticulation> articulations{&core::defaultCpuMemoryResource()};

    // Source collider metadata is lowered into the existing engine world.
    // A failed placement rolls back bodies created by this call.
    core::pmr::Vector<physics::PhysicsBodyHandle> createPhysics(
        EnginePhysics&, core::Vec3 translation = {}, float yawRadians = 0) const;
};

// Only fully migrated recipes are admitted. Unported names fail; the old
// original factory's generic box fallback is deliberately not a production path.
class SourcePropFactory final {
public:
    SourcePropFactory(GeometryBudget, std::size_t maximumParts);
    SourceProp build(std::string_view name) const;
    SourceProp build(std::string_view name, std::int32_t seed, bool stripe = false) const;
    SourceProp build(std::string_view name, const SourcePropOptions&) const;

private:
    SourceProp jerseyBarrier(std::int32_t seed, bool stripe) const;
    SourceProp bollardPost(std::int32_t seed) const;
    SourceProp bollardMooring(std::int32_t seed) const;
    SourceProp catwalk(PropSides rails) const;
    SourceProp fencePanel(const SourcePropOptions&) const;
    SourceProp stairsMetal() const;
    SourceProp tireStack(const SourcePropOptions&) const;
    SourceProp trafficCone(const SourcePropOptions&) const;
    SourceProp sandbags(const SourcePropOptions&) const;
    SourceProp pallet(const SourcePropOptions&, bool stack) const;
    SourceProp crate(const SourcePropOptions&, bool stack) const;
    SourceProp barrel(const SourcePropOptions&) const;
    SourceProp ibcTote(const SourcePropOptions&) const;
    SourceProp cableReel(const SourcePropOptions&) const;
    SourceProp jerryCan(const SourcePropOptions&) const;
    SourceProp gasCylinders(const SourcePropOptions&) const;
    SourceProp pipeStack(const SourcePropOptions&) const;
    SourceProp container(std::string_view, const SourcePropOptions&) const;
    SourceProp signPost(const SourcePropOptions&) const;
    SourceProp gateArm(const SourcePropOptions&) const;
    SourceProp floodlightStand(const SourcePropOptions&) const;
    SourceProp lightMast(const SourcePropOptions&) const;
    SourceProp guardBooth(const SourcePropOptions&) const;
    SourceProp reeferUnit(const SourcePropOptions&) const;
    SourceProp shelfRack(const SourcePropOptions&) const;
    SourceProp generator(const SourcePropOptions&) const;
    SourceProp toolboxCart(const SourcePropOptions&) const;
    SourceProp dumpster(const SourcePropOptions&) const;
    SourceProp cardboardBoxes(const SourcePropOptions&) const;
    SourceProp tarpCargo(const SourcePropOptions&) const;
    SourceProp forklift(const SourcePropOptions&) const;
    SourceProp relayNode(const SourcePropOptions&) const;
    SourceGeometryFactory geometry_;
    std::size_t maximumParts_;
};
} // namespace arp::jimao::native
