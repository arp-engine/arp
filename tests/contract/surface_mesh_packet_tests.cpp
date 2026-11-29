#include "tests/fixtures/scene_pbr_fixture.h"

#include <cassert>
#include <cstring>
#include <iostream>
#include <limits>

using namespace arp;
using namespace arp::renderer;

static_assert(!std::is_copy_assignable_v<SurfaceMeshResource>);
static_assert(!std::is_copy_assignable_v<SurfaceMaterialSetResource>);

namespace {
void expect(const char* actual, const char* expected)
{
    if (!actual || std::strcmp(actual, expected)) {
        std::cerr << "expected " << expected << ", got " << (actual ? actual : "success") << '\n';
        std::abort();
    }
}

void captureBudgets()
{
    tests::SceneOpaqueFixture source;
    SurfaceResourceCaptureDesc desc{1, 1, 65536, core::makeShared<core::CpuMemoryQuota>(65536)};
    SurfaceResourceVersions versions;
    const auto capture = [&](auto profile, auto kind, const auto& budget) {
        return SurfaceMeshResourceCapture::capture(
            *source.mesh, profile, source.materials, kind, budget, versions);
    };
    assert(!capture(source.profile, RenderResourceKind::Mesh, desc));
    auto original = versions;
    assert(desc.quota->liveBytes() > 0);
    const auto live = desc.quota->liveBytes();
    auto invalidProfile = source.profile;
    invalidProfile.maxVertices = 2;
    expect(capture(invalidProfile, RenderResourceKind::Mesh, desc),
        "SURFACE-RESOURCE-CAPTURE-CAPACITY");
    expect(
        capture(source.profile, RenderResourceKind::Custom, desc), "SURFACE-RESOURCE-CAPTURE-KIND");
    auto invalid = desc;
    invalid.contractVersion = 0;
    expect(capture(source.profile, RenderResourceKind::Mesh, invalid),
        "SURFACE-RESOURCE-CAPTURE-VERSION");
    invalid = {1, 1, 1, core::makeShared<core::CpuMemoryQuota>(1)};
    expect(capture(source.profile, RenderResourceKind::Mesh, invalid),
        "SURFACE-RESOURCE-CAPTURE-CPU-BUDGET");
    assert(!invalid.quota->liveBytes());
    assert(versions.mesh == original.mesh && versions.material == original.material);
    assert(desc.quota->liveBytes() == live);
    versions = {};
    original = {};
    assert(!desc.quota->liveBytes());
}

void ownedAffineGeometry()
{
    RenderDrawPacket captured(2);
    resource::ShaderPackageResource shader;
    ScenePbrGeometryBudget budget;
    std::weak_ptr<assets::MeshAsset> sourceMesh;
    std::weak_ptr<resource::MaterialResource> sourceMaterial;
    {
        tests::ScenePbrFixture authored;
        auto& vertex = authored.opaque.mesh->vertices[0];
        const float position[]{1, 2, 3}, normal[]{1, 1, 0}, tangent[]{1, -1, 0, 1};
        std::copy_n(position, 3, vertex.position);
        std::copy_n(normal, 3, vertex.normal);
        std::copy_n(tangent, 4, vertex.tangent);
        captured = authored.opaque.packet();
        // Shear is the final result of hierarchy solving, not a TRS hint.
        auto& matrix = captured.proxies[0].properties.worldTransform.m;
        matrix = {2, 1, 0, 10, 0, 1, 0, 0, 0, 0, 3, 0, 0, 0, 0, 1};
        shader = authored.opaque.shader;
        budget = authored.budget;
        sourceMesh = authored.opaque.mesh;
        sourceMaterial = authored.opaque.material;
        vertex.position[0] = 1000;
        authored.opaque.mesh->indices.clear();
        authored.opaque.material->roughnessFactor = .125f;
    }
    assert(sourceMesh.expired() && sourceMaterial.expired());

    RenderResourceRegistry resources({4, 8, 65536, 0});
    auto& surface = std::get<MeshProxy>(captured.proxies[0].payload);
    const auto mesh = resources.publish(surface.mesh.id, surface.mesh.data);
    const auto material = resources.publish(surface.material.id, surface.material.data);
    assert(mesh.status == RenderResourceStatus::Success
        && material.status == RenderResourceStatus::Success);
    surface.mesh = mesh.lease;
    surface.material = material.lease;
    RenderScene scene(2, &resources);
    RenderSceneUpdateBatch batch(2);
    batch.revision = 1;
    batch.upserts.assign(captured.proxies.begin(), captured.proxies.end());
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    RenderView view;
    view.cull = false;
    RenderDrawPacket packet(2);
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(packet.proxies.size() == 1 && packet.revision == 1);
    batch.revision = 2;
    std::get<MeshProxy>(batch.upserts[0].payload).baseColorTint.x =
        std::numeric_limits<float>::quiet_NaN();
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    assert(scene.revision() == 1);
    std::shared_ptr<const ScenePbrGeometry> geometry;
    assert(!ScenePbrGeometry::create(
        packet, shader, tests::SceneOpaqueFixture::shaderId, budget, geometry));
    const auto& vertex = geometry->vertices()[0];
    assert(vertex.position.x == 14 && vertex.position.y == 2 && vertex.position.z == 9);
    const float diagonal = 1.f / std::sqrt(2.f);
    assert(std::abs(vertex.normal.x - diagonal) < 1.e-6f
        && std::abs(vertex.normal.y - diagonal) < 1.e-6f);
    assert(std::abs(vertex.tangent.x - diagonal) < 1.e-6f
        && std::abs(vertex.tangent.y + diagonal) < 1.e-6f);
    assert(vertex.tangent.w == 1);
    assert(geometry->sections()[0].material->roughnessFactor == 1.f);

    // Registry retirement/removal revokes lookup, not already retained versions.
    batch.upserts.clear();
    batch.removals.push_back(packet.proxies[0].properties.id);
    batch.revision = 2;
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(resources.retire(surface.mesh.id) == RenderResourceStatus::Success);
    assert(resources.retire(surface.material.id) == RenderResourceStatus::Success);
    resources.collect();
    assert(resources.liveBytes() > 0);
    assert(!geometry->validateCurrent(packet));

    const auto fail = [&](const RenderDrawPacket& input, const char* diagnostic) {
        auto output = geometry;
        const auto live = budget.quota->liveBytes();
        expect(ScenePbrGeometry::create(
                   input, shader, tests::SceneOpaqueFixture::shaderId, budget, output),
            diagnostic);
        assert(output == geometry && budget.quota->liveBytes() == live);
    };
    auto invalid = packet;
    invalid.proxies[0].properties.worldTransform.m[12] = .5f;
    fail(invalid, "SCENE-OPAQUE-TRANSFORM-PROJECTIVE");
    invalid = packet;
    invalid.proxies[0].properties.worldTransform.m[4] = 2;
    invalid.proxies[0].properties.worldTransform.m[5] = 1;
    fail(invalid, "SCENE-OPAQUE-TRANSFORM-SINGULAR");
    invalid = packet;
    std::get<MeshProxy>(invalid.proxies[0].payload).mesh.id.generation = 0;
    fail(invalid, "SCENE-OPAQUE-ITEM-IDENTITY");

    for (float scale : {1.e-30f, 1.e30f, -1.e30f}) {
        auto scaled = packet;
        scaled.proxies[0].properties.worldTransform = core::Mat4::scale({scale, scale, scale});
        std::shared_ptr<const ScenePbrGeometry> transformed;
        assert(!ScenePbrGeometry::create(
            scaled, shader, tests::SceneOpaqueFixture::shaderId, budget, transformed));
        const auto& v = transformed->vertices()[0];
        assert(std::isfinite(v.position.x) && std::abs(v.normal.x) > .7f);
        assert(v.tangent.w == (scale < 0 ? -1.f : 1.f));
    }
}
} // namespace

int main()
{
    captureBudgets();
    ownedAffineGeometry();
    std::cout
        << "Owned surface packet, source destruction, registry retirement and affine geometry passed\n";
}
