#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/gpu_result.h"
#include "rhi/semantics/cold_texture_initialization.h"

namespace arp::rhi {
class GpuDevice;
class GpuTexture;

class ColdTextureInitializationFactory final {
public:
    static Result<core::UniquePtr<GpuTexture>> create(
        GpuDevice&, const TextureDesc&, const ColdTextureInitialization&);

private:
    static Result<core::UniquePtr<GpuTexture>> createImpl(
        GpuDevice&, const TextureDesc&, const ColdTextureInitialization&);
};

// Backend execution interface. Initialization can only be invoked by the
// factory while it exclusively owns the original unpublished texture.
class ColdTextureInitializationBackend {
    friend class ColdTextureInitializationFactory;
    virtual Result<core::UniquePtr<GpuTexture>> createPrivateColdTexture(
        const TextureDesc&, const ColdTextureInitialization&) = 0;

protected:
    virtual ~ColdTextureInitializationBackend() = default;
};
} // namespace arp::rhi
