#pragma once

#include "renderer/pipeline/custom_render_frame_workload.h"

#include <cassert>

namespace arp::test {

template <renderer::CustomWorkloadPayloadKind Kind, class Tag, std::uint32_t Version = 1>
struct RenderPayloadToken {
    int value = 0;
};

template <class T> renderer::OwnedRenderPayload captureRenderPayload(const T& value)
{
    constexpr std::size_t bytes = 65536;
    renderer::OwnedRenderPayload output;
    const auto* diagnostic = renderer::captureCustomWorkloadPayload(
        value, {1, bytes, core::makeShared<core::CpuMemoryQuota>(bytes)}, output);
    assert(!diagnostic);
    return output;
}

} // namespace arp::test

namespace arp::renderer {
template <CustomWorkloadPayloadKind Kind, class Tag, std::uint32_t Version>
struct RenderPayloadTraits<test::RenderPayloadToken<Kind, Tag, Version>> {
    static constexpr bool registered = true;
    static constexpr auto kind = Kind;
    static constexpr auto name = Tag::name;
    static constexpr auto version = Version;

    static const char* validate(const test::RenderPayloadToken<Kind, Tag, Version>&) noexcept
    {
        return nullptr;
    }
};
} // namespace arp::renderer
