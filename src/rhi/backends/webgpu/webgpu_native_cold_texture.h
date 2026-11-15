#pragma once
#include "rhi/frontend/model/cold_texture_initialization.h"

namespace arp::rhi_webgpu {
struct WebGpuNativeTexturePayload;
// The callback creates the private original only after the scope claim and all
// receipts exist. Its caller retains that original until this function returns.
using WebGpuColdTextureCreation = const char* (*)(void*, WebGpuNativeTexturePayload*&) noexcept;
const char* createAndInitializeWebGpuColdTexture(
    const rhi::ColdTextureInitialization&, void*, WebGpuColdTextureCreation);
} // namespace arp::rhi_webgpu
