#pragma once
#include "rhi/frontend/model/presentation_types.h"

#include <string_view>

namespace arp::rhi {
// Borrowed L2 policy facts, never native/platform surface ownership.
struct SwapchainPolicyInput {
    static constexpr std::uint32_t currentVersion = 1u;
    std::uint32_t contractVersion = 0u;
    std::string_view surfaceName;
    Extent2D extent;
    TextureFormat format = TextureFormat::Unknown;
    std::uint32_t imageCount = 0u;
    PresentationMode presentationMode = PresentationMode::Auto;
    bool platformSurfacePresent = false;
};
} // namespace arp::rhi
