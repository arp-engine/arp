#pragma once

#include "core/math/unsigned_range.h"
#include "rhi/frontend/model/pipeline_state.h"

#include <algorithm>
#include <optional>

namespace arp::rhi {
struct VertexInputStreamInspection {
    std::uint32_t slot, strideBytes;
    VertexInputRate rate;
    std::size_t firstAttribute, attributeCount;
    std::uint64_t fetchBytes;
};

class VertexInputValidation final {
public:
    static constexpr std::uint32_t bindingCapacity(
        std::optional<std::uint32_t> requested, std::uint32_t backendCapacity) noexcept
    {
        return std::min(requested.value_or(backendCapacity), backendCapacity);
    }

    static constexpr std::uint64_t formatBytes(VertexFormat format) noexcept
    {
        constexpr auto scalarBytes = 32u / 8u;
        switch (format) {
        case VertexFormat::Float32x1:
            return scalarBytes;
        case VertexFormat::Float32x2:
            return 2u * scalarBytes;
        case VertexFormat::Float32x3:
            return 3u * scalarBytes;
        case VertexFormat::Float32x4:
            return 4u * scalarBytes;
        }
        return 0u;
    }

    template <class Stream>
    static const char* inspectStream(const VertexBufferLayoutDesc& input, Stream& output) noexcept
    {
        if (!input.strideBytes || input.attributes.empty())
            return "RHI-VERTEX-INPUT-LAYOUT-INVALID";
        if (input.inputRate != VertexInputRate::Vertex
            && input.inputRate != VertexInputRate::Instance)
            return "RHI-VERTEX-INPUT-RATE-UNKNOWN";
        std::uint64_t footprint = 0u;
        for (const auto& attribute : input.attributes) {
            const auto bytes = formatBytes(attribute.format);
            if (!bytes)
                return "RHI-VERTEX-INPUT-FORMAT-UNKNOWN";
            footprint = std::max(footprint, std::uint64_t{attribute.offsetBytes} + bytes);
        }
        output = {
            input.slot, input.strideBytes, input.inputRate, 0u, input.attributes.size(), footprint};
        return nullptr;
    }

    static const char* validateStreamRange(const VertexInputStreamInspection& stream,
        std::uint64_t bufferBytes,
        std::uint64_t bindingOffset,
        std::uint64_t vertexCount,
        std::uint64_t firstVertex,
        std::uint64_t instanceCount,
        std::uint64_t firstInstance) noexcept
    {
        if (!stream.strideBytes || !stream.fetchBytes
            || (stream.rate != VertexInputRate::Vertex && stream.rate != VertexInputRate::Instance))
            return "RHI-VERTEX-INPUT-LAYOUT-INVALID";
        if (!vertexCount || !instanceCount)
            return "RHI-VERTEX-INPUT-DRAW-EMPTY";
        if (!core::containsUnsignedRange(
                std::uint64_t{0u}, bufferBytes, bindingOffset, stream.fetchBytes))
            return "RHI-VERTEX-INPUT-BUFFER-RANGE";
        const auto elements =
            (bufferBytes - bindingOffset - stream.fetchBytes) / stream.strideBytes + 1u;
        const auto first = stream.rate == VertexInputRate::Vertex ? firstVertex : firstInstance;
        const auto count = stream.rate == VertexInputRate::Vertex ? vertexCount : instanceCount;
        return core::containsUnsignedRange(std::uint64_t{0u}, elements, first, count)
            ? nullptr
            : "RHI-VERTEX-INPUT-FETCH-RANGE";
    }
};
} // namespace arp::rhi
