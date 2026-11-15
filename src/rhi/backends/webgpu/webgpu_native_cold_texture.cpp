#include "rhi/backends/webgpu/webgpu_native_cold_texture.h"

#include "rhi/backends/webgpu/webgpu_native_cooperative_transaction.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/backends/webgpu/webgpu_native_texture_upload.h"

namespace arp::rhi_webgpu {
const char* createAndInitializeWebGpuColdTexture(
    const rhi::ColdTextureInitialization& input, void* context, WebGpuColdTextureCreation create)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    if (!context || !create)
        return "RHI-COLD-TEXTURE-NATIVE-UNAVAILABLE";

    struct Issuance {
        const rhi::ColdTextureInitialization& input;
        void* context;
        WebGpuColdTextureCreation create;
        WebGpuNativeTexturePayload* texture = nullptr;
        const char* diagnostic = nullptr;
    } issuance{input, context, create};

    const auto result = runWebGpuCooperativeTransaction(
        &issuance, +[](void* opaque, std::uintptr_t device, std::uintptr_t queue) noexcept {
            auto& i = *static_cast<Issuance*>(opaque);
            i.diagnostic = i.create(i.context, i.texture);
            if (!i.diagnostic
                && (!i.texture || !i.texture->texture
                    || reinterpret_cast<std::uintptr_t>(i.texture->ownerDevice) != device))
                i.diagnostic = "RHI-COLD-TEXTURE-ORIGINAL-RESOURCE";
            if (i.diagnostic)
                return true;
            return writeWebGpuTextureFixed(queue,
                       reinterpret_cast<std::uintptr_t>(i.texture->texture),
                       reinterpret_cast<std::uintptr_t>(i.input.pixels.data()),
                       static_cast<std::uint32_t>(i.input.pixels.size()),
                       0,
                       0,
                       0,
                       0,
                       static_cast<std::uint32_t>(WGPUTextureAspect_All),
                       i.input.bytesPerRow,
                       i.texture->extent.height,
                       i.texture->extent.width,
                       i.texture->extent.height,
                       i.texture->arrayLayerCount)
                != 0;
        });
    switch (result) {
    case WebGpuCooperativeResult::Success:
        break;
    case WebGpuCooperativeResult::Unavailable:
        return "RHI-COLD-TEXTURE-NATIVE-UNAVAILABLE";
    case WebGpuCooperativeResult::Queue:
        return "RHI-COLD-TEXTURE-QUEUE";
    case WebGpuCooperativeResult::ScopeBusy:
        return "RHI-COLD-TEXTURE-SCOPE-BUSY";
    case WebGpuCooperativeResult::LossRegistration:
        return "RHI-COLD-TEXTURE-LOSS-REGISTRATION";
    case WebGpuCooperativeResult::CallbackCapacity:
        return "RHI-COLD-TEXTURE-CALLBACK-CAPACITY";
    case WebGpuCooperativeResult::DeviceLost:
        return "RHI-COLD-TEXTURE-DEVICE-LOST";
    case WebGpuCooperativeResult::Validation:
        return "RHI-COLD-TEXTURE-NATIVE-VALIDATION";
    }
    return issuance.diagnostic ? issuance.diagnostic
                               : issuance.texture->recordState(rhi::ResourceState::ShaderRead);
#else
    (void)input;
    (void)context;
    (void)create;
    return "RHI-COLD-TEXTURE-NATIVE-UNAVAILABLE";
#endif
}

} // namespace arp::rhi_webgpu
