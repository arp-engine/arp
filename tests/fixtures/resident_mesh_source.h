#pragma once
#include "renderer/mesh/resident_mesh_resource.h"

namespace arp::tests {
// Deliberately different from MeshVertex: a prefix, Float32x3 at byte 8,
// and authored opaque tail bytes. Exercises explicit capture, not conversion.
struct ResidentEncodedVertex {
    std::uint32_t prefix[2] = {0x12345678u, 0x90abcdefu};
    float position[3]{};
    std::uint32_t tail = 0xfedcba09u;
};

static_assert(sizeof(ResidentEncodedVertex) == 24u);
static_assert(offsetof(ResidentEncodedVertex, position) == 8u);

inline auto residentEncodedVertices(const assets::MeshAsset& source)
{
    core::pmr::Vector<ResidentEncodedVertex> result{&core::defaultCpuMemoryResource()};
    result.resize(source.vertices.size());
    for (std::size_t i = 0; i < result.size(); ++i)
        std::memcpy(result[i].position, source.vertices[i].position, sizeof(result[i].position));
    return result;
}

inline renderer::ResidentMeshVertexStream residentEncodedStream(
    const core::pmr::Vector<ResidentEncodedVertex>& vertices)
{
    return {1u,
        {reinterpret_cast<const std::uint8_t*>(vertices.data()),
            vertices.size() * sizeof(ResidentEncodedVertex)},
        sizeof(ResidentEncodedVertex),
        offsetof(ResidentEncodedVertex, position)};
}

inline assets::MeshAsset residentMeshSource()
{
    assets::MeshAsset source{
        core::pmr::Vector<assets::MeshVertex>{&core::defaultCpuMemoryResource()},
        core::pmr::Vector<std::uint32_t>{&core::defaultCpuMemoryResource()},
        core::pmr::Vector<assets::Submesh>{&core::defaultCpuMemoryResource()}};
    source.vertices.resize(3u);
    source.vertices[0].position[0] = -0.75f;
    source.vertices[0].position[1] = -0.5f;
    source.vertices[1].position[0] = 0.625f;
    source.vertices[1].position[1] = -0.5f;
    source.vertices[2].position[1] = 0.75f;
    source.indices = {0u, 1u, 2u};
    source.submeshes = {{0u, 3u, 7u}};
    source.sourceRangesVersion = assets::kMeshSourceRangesVersion;
    source.sourceRanges.push_back(
        assets::buildMeshSourceRange(source, source.submeshes[0], 0u, 0u));
    return source;
}

inline renderer::ResidentMeshBudget residentMeshBudget()
{
    return {1u, 4096u, 4096u, 65536u, 65536u, 65536u, 16u, 1024u, 32u, 32u, 8u, 8u, true};
}

inline renderer::ResidentMeshResource::Creation residentMeshCreate(rhi::GpuDevice& device,
    const assets::MeshAsset& source,
    const renderer::ResidentMeshBudget& budget)
{
    return renderer::ResidentMeshResource::create(device,
        source,
        19u,
        budget,
        core::makeShared<core::CpuMemoryQuota>(budget.maxMetadataBytes),
        core::makeShared<core::CpuMemoryQuota>(budget.maxIndexContentBytes));
}
} // namespace arp::tests
