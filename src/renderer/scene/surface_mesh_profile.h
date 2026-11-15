#pragma once
#include <cstdint>

namespace arp::renderer {
enum class BasicWorldMeshIndexPolicy { Uint16Exact, RequireUint32 };

struct BasicWorldMeshProfile {
    std::uint32_t contractVersion = 0;
    bool worldSpaceStatic = false;
    BasicWorldMeshIndexPolicy indexPolicy = BasicWorldMeshIndexPolicy::Uint16Exact;
    std::uint32_t maxVertices = 0, maxIndices = 0, maxSections = 0, materialCount = 0;
    std::uint32_t instanceCount = 0;
    std::uint64_t maxVertexBytes = 0, maxIndexBytes = 0;
};

} // namespace arp::renderer
