#pragma once

#include <cstdint>

namespace arp::rhi {
enum class IndexFormat { Uint16, Uint32 };

struct IndexDrawRange {
    std::uint64_t firstIndex = 0, indexCount = 0, firstVertex = 0, vertexCount = 0;
    std::int32_t baseVertex = 0;
};
}
