#include "assets/mesh/primitive_mesh_builder.h"

#include <cassert>
#include <cmath>

int main()
{
    using arp::assets::PrimitiveMeshBuilder;
    arp::assets::MeshAsset mesh;
    PrimitiveMeshBuilder::appendBox(mesh, 2.0f, 4.0f, 3.0f);
    assert(mesh.vertices.size() == 8u && mesh.indices.size() == 36u);
    for (const auto& vertex : mesh.vertices) {
        assert(std::fabs(vertex.position[0]) == 1.0f);
        assert(std::fabs(vertex.position[2]) == 2.0f);
        assert(vertex.position[1] == 0.0f || vertex.position[1] == 3.0f);
    }
    const auto firstIndex = mesh.indices.size();
    const auto firstVertex = mesh.vertices.size();
    PrimitiveMeshBuilder::appendTruncatedCone(mesh, 0.5f, 0.25f, 1.0f, 12u);
    assert(mesh.vertices.size() == firstVertex + 24u);
    for (auto i = firstIndex; i < mesh.indices.size(); ++i)
        assert(mesh.indices[i] >= firstVertex && mesh.indices[i] < mesh.vertices.size());
    const auto sphereStart = mesh.vertices.size();
    const auto sphereIndexStart = mesh.indices.size();
    PrimitiveMeshBuilder::appendSphere(mesh, 0.5f, 12u, 8u);
    assert(mesh.vertices.size() == sphereStart + 13u * 9u);
    for (auto i = sphereStart; i < mesh.vertices.size(); ++i) {
        const auto& p = mesh.vertices[i].position;
        const auto centerY = p[1] - 0.5f;
        assert(std::fabs(p[0] * p[0] + centerY * centerY + p[2] * p[2] - 0.25f) < 0.000001f);
    }
    for (auto i = sphereIndexStart; i < mesh.indices.size(); ++i)
        assert(mesh.indices[i] >= sphereStart && mesh.indices[i] < mesh.vertices.size());
    const auto vertexCount = mesh.vertices.size();
    const auto indexCount = mesh.indices.size();
    PrimitiveMeshBuilder::appendTruncatedCone(mesh, 1.0f, 1.0f, 1.0f, 2u);
    assert(mesh.vertices.size() == vertexCount && mesh.indices.size() == indexCount);
}
