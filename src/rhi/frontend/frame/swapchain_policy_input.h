#pragma once
#include "rhi/frontend/model/swapchain_policy_input.h"
#include "rhi/gpu_swapchain.h"

namespace arp::rhi {
inline SwapchainPolicyInput buildSwapchainPolicyInput(const SwapchainDesc& desc) noexcept
{
    return {SwapchainPolicyInput::currentVersion,
        std::string_view(desc.surfaceName.data(), desc.surfaceName.size()),
        desc.extent,
        desc.format,
        desc.imageCount,
        desc.presentationMode,
        bool(desc.platformSurface)};
}
} // namespace arp::rhi
