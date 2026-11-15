#pragma once

#include "rhi/frontend/model/cold_texture_initialization.h"

namespace arp::rhi {

namespace semantics {
class ColdTextureInitializationContract final {
public:
    enum class Mapping { ValidatorOnly, Native, Equivalent, DiagnosticFailure };

    struct Decision {
        Mapping mapping = Mapping::DiagnosticFailure;
        const char* diagnostic = "RHI-COLD-TEXTURE-BACKEND";
    };

    static constexpr Decision lowering(Backend backend, std::uint32_t version) noexcept
    {
        if (version != 1 && version != 2)
            return {Mapping::DiagnosticFailure, "RHI-COLD-TEXTURE-VERSION"};
        switch (backend) {
        case Backend::Null:
            return {Mapping::ValidatorOnly, nullptr};
        case Backend::WebGPU:
            return {Mapping::Equivalent, nullptr};
        case Backend::Vulkan:
        case Backend::Metal:
        case Backend::WebGL:
            break;
        }
        return {};
    }

    static const char* validate(
        const TextureDesc& texture, const ColdTextureInitialization& input) noexcept
    {
        if (input.contractVersion != 1 && input.contractVersion != 2)
            return "RHI-COLD-TEXTURE-VERSION";
        if (!texture.extent.width || !texture.extent.height || texture.extent.depth != 1
            || texture.mipLevelCount != 1 || !texture.arrayLayerCount
            || (input.contractVersion == 1 && texture.arrayLayerCount != 1)
            || texture.sampleCount != 1 || texture.cubeCompatible
            || (texture.format != TextureFormat::Rgba8Unorm
                && !(input.contractVersion == 2 && texture.format == TextureFormat::Rgba8UnormSrgb))
            || texture.memory != MemoryUsage::GpuOnly
            || texture.initialState != ResourceState::Undefined
            || texture.usage != (TextureUsage::Sampled | TextureUsage::CopyDst))
            return "RHI-COLD-TEXTURE-SHAPE";
        const auto rowBytes = std::uint64_t(texture.extent.width) * 4;
        const auto layerBytes = std::uint64_t(input.bytesPerRow) * texture.extent.height;
        if (layerBytes > UINT32_MAX / texture.arrayLayerCount)
            return "RHI-COLD-TEXTURE-SOURCE";
        const auto size = layerBytes * texture.arrayLayerCount;
        // One row-aligned representation is shared with the existing transfer
        // lowering. Neither padding nor missing source bytes is inferred.
        if (!input.pixels.data() || input.bytesPerRow < rowBytes || input.bytesPerRow % 256
            || !input.maxSourceBytes || size > input.maxSourceBytes || size > UINT32_MAX
            || input.pixels.size() != size)
            return "RHI-COLD-TEXTURE-SOURCE";
        return nullptr;
    }
};
} // namespace semantics
} // namespace arp::rhi
