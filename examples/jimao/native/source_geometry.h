#pragma once

#include "assets/asset_pipeline.h"

#include <array>
#include <cstddef>
#include <optional>
#include <span>

namespace arp::jimao::native {
using ProfilePoint = std::array<double, 2>;
using MappedPoint = std::array<double, 3>;

enum class GeometryAnchor { Center, Bottom };
enum class ChamferProfile { Structural, Cargo };
enum class BoxFace { PositiveX, NegativeX, PositiveY, NegativeY, PositiveZ, NegativeZ };

struct GeometryBudget {
    std::size_t vertices;
    std::size_t indices;
};

struct SourceCurveSample {
    MappedPoint point, tangent;
    double length;
};

struct LoftOptions {
    bool closed = false;
    bool inward = false;
    bool caps = false;
    bool hasCenter = false;
    MappedPoint center{};
};

class LoftMapper {
public:
    virtual ~LoftMapper() = default;
    virtual MappedPoint map(double u, double v, double station, std::size_t stationIndex) const = 0;
};

// JimaoSourceGeometry/1: game-specific topology/UV profile, not a replacement
// for PCG's existing vegetation primitives. Double recipe arithmetic is rounded
// at the original Float32 attribute writes. No source JS executes at runtime.
// Returned mesh containers always use the engine CPU allocator. Empty indices
// explicitly mean the original non-indexed triangle stream.
class SourceGeometryFactory final {
public:
    explicit SourceGeometryFactory(GeometryBudget);
    assets::MeshAsset box(
        double width, double height, double depth, GeometryAnchor = GeometryAnchor::Center) const;
    assets::MeshAsset roundedBox(double width,
        double height,
        double depth,
        double radius = .02,
        GeometryAnchor = GeometryAnchor::Center) const;
    assets::MeshAsset segmentedRoundedBox(double width,
        double height,
        double depth,
        double radius = .03,
        unsigned widthSegments = 3,
        unsigned heightSegments = 3,
        unsigned depthSegments = 3,
        GeometryAnchor = GeometryAnchor::Center,
        std::optional<BoxFace> removedFace = {}) const;
    assets::MeshAsset ribbon(const MappedPoint*,
        std::size_t count,
        MappedPoint halfWidth,
        bool doubleSurface = true) const;
    assets::MeshAsset openPolygonExtrusion(
        const ProfilePoint*, std::size_t count, double depth, double softness = 0) const;
    // Source Mo caps for the strictly convex CCW cargo profile contract.
    assets::MeshAsset convexPolygonExtrusion(
        const ProfilePoint*, std::size_t count, double depth, double softness = 0) const;
    // Mo's single simple CCW contour, no holes or automatic repair.
    assets::MeshAsset polygonExtrusion(
        const ProfilePoint*, std::size_t count, double depth, double softness = 0) const;
    // ExtrudeGeometry's flat, non-bevelled simple contour profile. A single
    // fully contained circular aperture is explicitly admitted for the gable.
    assets::MeshAsset shapeExtrusion(std::span<const ProfilePoint>,
        double depth,
        std::optional<MappedPoint> circularHole = {},
        unsigned curveSegments = 20) const;
    assets::MeshAsset beveledShape(std::span<const core::pmr::Vector<ProfilePoint>> contours,
        double depth,
        double bevel) const;
    assets::MeshAsset indexedSurface(std::span<const MappedPoint>,
        std::span<const ProfilePoint>,
        std::span<const std::uint32_t>) const;
    assets::MeshAsset tire(double outer, double height, double inner, unsigned segments = 20) const;
    assets::MeshAsset circularBoard(
        double radius, unsigned boards, unsigned board, double uvOffsetU, double uvOffsetV) const;
    assets::MeshAsset torus(double radius,
        double tube,
        unsigned radialSegments = 6,
        unsigned tubularSegments = 12,
        double arc = 6.2831853071795864769) const;
    assets::MeshAsset curvedDecal(
        double radius, double width, double height, unsigned segments = 4) const;
    assets::MeshAsset seaSurface() const;
    assets::MeshAsset apron() const;
    assets::MeshAsset quaySkirt() const;
    assets::MeshAsset chamferBox(double width,
        double height,
        double depth,
        double bevel = .01,
        GeometryAnchor = GeometryAnchor::Center,
        ChamferProfile = ChamferProfile::Structural) const;
    assets::MeshAsset cylinder(double topRadius,
        double bottomRadius,
        double height,
        unsigned segments = 16,
        bool open = false,
        GeometryAnchor = GeometryAnchor::Center,
        unsigned heightSegments = 1) const;
    assets::MeshAsset plane(double width,
        double height,
        bool worldUv = false,
        unsigned widthSegments = 1,
        unsigned heightSegments = 1) const;
    assets::MeshAsset sphere(double radius,
        unsigned widthSegments = 10,
        unsigned heightSegments = 6,
        double phiLength = 6.2831853071795864769,
        double thetaStart = 0,
        double thetaLength = 3.14159265358979323846) const;
    assets::MeshAsset lathe(const ProfilePoint*, std::size_t count, unsigned segments = 16) const;
    assets::MeshAsset revolvedProfile(
        const ProfilePoint*, std::size_t count, unsigned segments = 16) const;
    assets::MeshAsset tube(const MappedPoint*,
        std::size_t count,
        double radius = .03,
        unsigned radialSegments = 8,
        bool closed = false,
        double tension = 0) const;
    SourceCurveSample sampleCentripetal(std::span<const MappedPoint>, double arcFraction) const;
    assets::MeshAsset centripetalTube(std::span<const MappedPoint>,
        double radius,
        unsigned tubularSegments,
        unsigned radialSegments,
        ProfilePoint uvScale) const;
    assets::MeshAsset roundedPanel(double width, double height, unsigned segments = 5) const;
    assets::MeshAsset flatShaded(assets::MeshAsset) const;
    static void refreshBounds(assets::MeshAsset&);
    static void recomputeNormals(assets::MeshAsset&);
    static void weldCargoNormals(assets::MeshAsset&);
    assets::MeshAsset loft(const ProfilePoint*,
        std::size_t count,
        const double* stations,
        std::size_t stationCount,
        const LoftMapper&,
        LoftOptions = {}) const;
    core::pmr::Vector<ProfilePoint> corrugatedProfile(double start,
        double end,
        double pitch,
        double depth,
        double flat,
        double ramp,
        double origin) const;

private:
    assets::MeshAsset buildTube(const MappedPoint*,
        std::size_t,
        double,
        unsigned,
        bool,
        double,
        bool centripetal,
        std::optional<unsigned> tubularSegments,
        std::optional<ProfilePoint> uvScale) const;
    assets::MeshAsset allocate(std::size_t vertices, std::size_t indices) const;
    assets::MeshAsset boxGrid(double width,
        double height,
        double depth,
        unsigned widthSegments,
        unsigned heightSegments,
        unsigned depthSegments) const;
    GeometryBudget budget_;
};
} // namespace arp::jimao::native
