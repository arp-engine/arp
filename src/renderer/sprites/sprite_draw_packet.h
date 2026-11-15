#pragma once

#include "assets/image_decoder.h"
#include "core/diagnostics/diagnostic_error.h"
#include "core/math/math.h"
#include "renderer/scene/render_resource_registry.h"

#include <cmath>
#include <string_view>

namespace arp::renderer {

// A sealed atlas generation. The resource producer transfers decoded pixels
// once; packets and GPU cache entries retain this exact immutable version.
class SpriteAtlasImage final : public RenderResourceData {
public:
    SpriteAtlasImage(std::string_view label, assets::DecodedImage&& image)
        : label_(label, &core::defaultCpuMemoryResource()), image_(std::move(image))
    {
        if (!image_.width || !image_.height || image_.width > UINT32_MAX / 4
            || std::uint64_t(image_.width) * image_.height > SIZE_MAX / 4
            || image_.rgba8.size() != std::size_t(image_.width) * image_.height * 4)
            throw core::DiagnosticError("ARP-2D-ATLAS-IMAGE-CONTRACT");
    }

    SpriteAtlasImage(const SpriteAtlasImage&) = delete;
    SpriteAtlasImage& operator=(const SpriteAtlasImage&) = delete;

    RenderResourceKind kind() const noexcept override { return RenderResourceKind::Texture; }

    std::size_t ownedBytes() const noexcept override
    {
        return sizeof(*this) + label_.capacity() + image_.rgba8.capacity();
    }

    const auto& image() const noexcept { return image_; }

    const auto& label() const noexcept { return label_; }

private:
    core::pmr::String label_;
    assets::DecodedImage image_;
};

using SpriteAtlasLease = core::SharedPtr<const SpriteAtlasImage>;

// Six float4 fields, identical layout in Slang. No matrix crosses this boundary.
struct SpriteInstance {
    core::Vec4 origin, axisX, axisY, uv, color, parameters;
};

static_assert(sizeof(SpriteInstance) == 96);

inline const char* validateSpriteInstance(const SpriteInstance& instance) noexcept
{
    for (const auto value : {instance.origin,
             instance.axisX,
             instance.axisY,
             instance.uv,
             instance.color,
             instance.parameters})
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)
            || !std::isfinite(value.w))
            return "ARP-2D-PACKET-NONFINITE";
    if (instance.color.w < 0 || instance.color.w > 1)
        return "ARP-2D-PACKET-ALPHA";
    return nullptr;
}

struct SpriteDrawBatch {
    SpriteAtlasLease atlas;
    std::uint32_t first = 0, count = 0;
};

// Render input owns all dynamic data and pins immutable atlas generations.
// It contains no resource-manager handle, transform hierarchy or game identity.
class SpriteDrawPacket final {
public:
    explicit SpriteDrawPacket(std::uint32_t capacity) : capacity_(capacity)
    {
        if (!capacity)
            throw core::DiagnosticError("ARP-2D-PACKET-BUDGET");
        instances.reserve(capacity);
        batches.reserve(capacity);
    }

    SpriteDrawPacket(const SpriteDrawPacket& source) : SpriteDrawPacket(source.capacity_)
    {
        *this = source;
    }

    SpriteDrawPacket& operator=(const SpriteDrawPacket&) = default;
    SpriteDrawPacket(SpriteDrawPacket&&) noexcept = default;
    SpriteDrawPacket& operator=(SpriteDrawPacket&&) noexcept = default;

    const char* validate() const noexcept
    {
        if (instances.size() > capacity_ || batches.size() > capacity_)
            return "ARP-2D-PACKET-CAPACITY";
        std::size_t next = 0;
        for (const auto& batch : batches) {
            if (!batch.atlas)
                return "ARP-2D-PACKET-ATLAS";
            if (batch.first != next || !batch.count || batch.count > instances.size() - next)
                return "ARP-2D-PACKET-BATCH-COVERAGE";
            next += batch.count;
        }
        if (next != instances.size())
            return "ARP-2D-PACKET-BATCH-COVERAGE";
        for (const auto& instance : instances)
            if (const auto* diagnostic = validateSpriteInstance(instance))
                return diagnostic;
        return nullptr;
    }

    std::uint32_t capacity() const noexcept { return capacity_; }

    core::pmr::Vector<SpriteInstance> instances{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<SpriteDrawBatch> batches{&core::defaultCpuMemoryResource()};

private:
    std::uint32_t capacity_;
};
} // namespace arp::renderer
