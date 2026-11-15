#pragma once

#include "source_ground.h"
#include "source_materials.h"
#include "source_props.h"
#include "source_scene.h"

namespace arp::jimao::native {
struct SceneBuildBudget {
    std::size_t textures, materials, buckets, vertices, textureBytes;
    CanvasBudget raster{};
    SourceLabelBudget labels{};
    std::size_t dynamicVertices = 0;
    bool mergeStaticMeshes = false;
};

struct SourceLabelMaterial {
    unsigned material;
    double aspect;
};
enum class SourcePixelOrigin { TextureV0, CanvasTop };

// Owns the CPU allocations behind SourceSceneData/1. Structural mutation is
// rejected after freeze; frame payloads remain the scene owner's responsibility.
class SourceSceneBuilder final {
public:
    SourceSceneBuilder(unsigned textureResolution, SceneBuildBudget);
    SourceSceneBuilder(const SourceSceneBuilder&) = delete;
    SourceSceneBuilder& operator=(const SourceSceneBuilder&) = delete;
    SourceSceneBuilder(SourceSceneBuilder&&) = delete;
    SourceSceneBuilder& operator=(SourceSceneBuilder&&) = delete;
    unsigned add(const SourceProp&, core::Vec3 position = {}, float yawRadians = 0);
    void pose(unsigned instance,
        unsigned group,
        core::Quat rotation,
        core::Vec3 offset = {},
        core::Vec3 scale = {1, 1, 1});
    void emission(unsigned instance, PropEmission);
    void relocate(unsigned instance, core::Vec3 position, core::Quat rotation);
    void visible(unsigned instance, bool);
    void visible(unsigned instance, unsigned group, bool);
    void morphTarget(unsigned instance, unsigned group, const assets::MeshAsset&);
    void morph(unsigned instance, unsigned group, double weight);
    void effect(unsigned instance, unsigned group, const PropEffect&);
    void color(unsigned instance, unsigned group, core::Vec3 linearColor);
    void vertexColor(unsigned instance, unsigned group, core::Vec3 linearColor);
    void deform(unsigned instance,
        unsigned group,
        std::span<const assets::MeshVertex>,
        std::span<const core::Vec3> colors = {},
        std::span<const float> opacity = {});
    void effectQuads(unsigned instance, unsigned group, std::span<const SourceEffectAttributes>);
    unsigned imageTexture(CanvasExtent,
        core::pmr::Vector<std::uint8_t>,
        bool repeat,
        bool mipmaps,
        bool srgb,
        SourcePixelOrigin = SourcePixelOrigin::TextureV0);
    unsigned surfaceMaterial(const SourceMaterial&, std::array<unsigned, 4> textures);
    unsigned imageMaterial(CanvasExtent, core::pmr::Vector<std::uint8_t>, const SourceMaterial&);
    SourceLabelMaterial labelMaterial(const PropLabel&);
    void addSea(const SourceGeometryFactory&, GroundDetail);
    unsigned addApron(
        const SourceGeometryFactory&, GroundImage mask, GroundImage marks, GroundDetail);
    void addQuaySkirt(const SourceGeometryFactory&);
    void compactStatic();
    void freeze();

    SourceSceneData& data() { return data_; }

    const SourceSceneData& data() const { return data_; }

private:
    struct MaterialKey {
        std::string_view name;
        bool vertexColors, doubleSide;
        std::optional<std::uint32_t> color;
        std::optional<PropEmission> emission;
        unsigned owner;
        unsigned group;
        unsigned id;
        bool interior, triplanar;
        double textureScale;
        std::optional<PropUnlit> unlit;
        std::optional<SourceModelSurface> modelSurface;
        std::optional<PropEffect> effect;
    };

    struct LabelKey {
        core::pmr::String key{&core::defaultCpuMemoryResource()};
        unsigned material;
        double aspect;
    };

    struct Instance {
        core::Vec3 position;
        core::Quat rotation;
        bool visible = true;
        core::pmr::Vector<PropArticulation> groups{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<core::Quat> rotations{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<core::Vec3> offsets{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<core::Vec3> scales{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<unsigned> emissiveMaterials{&core::defaultCpuMemoryResource()};
    };

    struct DynamicStream {
        unsigned owner, group, stream, bucket;
        core::pmr::Vector<float> base{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<float> target{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<float> effectTypes{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<SourceEffectAttributes> effectAttributes{
            &core::defaultCpuMemoryResource()};
        unsigned activeCount = 0;
        std::optional<core::Vec3> skinBindOrigin;
        double morphWeight = 0;
        bool visible = true;
    };

    unsigned material(const PropMaterialBinding&, unsigned owner = 0, unsigned group = 0);
    std::array<unsigned, 3> recipe(std::string_view);
    unsigned pixels(unsigned,
        unsigned,
        core::pmr::Vector<std::uint8_t>,
        bool repeat,
        bool mipmaps = false,
        bool srgb = false,
        SourcePixelOrigin = SourcePixelOrigin::TextureV0);
    void addLabel(const PropLabel&, core::Vec3 position, core::Quat rotation);
    unsigned groundPixels(GroundImage, GroundImageSemantic, bool repeat);
    std::array<unsigned, 2> detailTextures(GroundDetail);
    void addSurface(const assets::MeshAsset&,
        const SourceMaterial&,
        std::array<unsigned, 4>,
        bool planar = false);
    void appendMesh(const assets::MeshAsset&,
        const core::pmr::Vector<core::Vec3>*,
        unsigned material,
        core::Vec3 position,
        core::Quat rotation,
        bool planar,
        bool castShadow,
        bool receiveShadow);
    void admitTexture(std::size_t bytes);
    void mergeStatic();
    void encodeEffectStreams();
    SourceMaterialFactory factory_;
    SceneBuildBudget budget_;
    SourceSceneData data_;
    core::pmr::Vector<MaterialKey> materialKeys_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<LabelKey> labelKeys_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::string_view> recipeKeys_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::pmr::Vector<float>> streams_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::pmr::Vector<std::uint8_t>> pixels_{&core::defaultCpuMemoryResource()};
    std::size_t textureBytes_ = 0, vertices_ = 0;
    unsigned flatNormal_ = 0;
    core::pmr::Vector<Instance> instances_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<DynamicStream> dynamic_{&core::defaultCpuMemoryResource()};
    std::size_t dynamicVertices_ = 0;
    bool frozen_ = false;
};
} // namespace arp::jimao::native
