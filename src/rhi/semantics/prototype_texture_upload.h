#pragma once
#include "rhi/semantics/texture_region_upload.h"

#include <string_view>

namespace arp::rhi::semantics {
class PrototypeTextureUploadContract final {
public:
    using Input = TextureRegionUploadContract::Input;

    static const char* inspect(const TextureDesc& texture, const Input& input) noexcept
    {
        const auto* id = TextureRegionUploadContract::inspect(texture, input);
        if (!id)
            return nullptr;
        return std::string_view(id) == "RHI-TEXTURE-REGION-UPLOAD-DOMAIN"
            ? "RHI-PROTOTYPE-TEXTURE-UPLOAD-DOMAIN"
            : "RHI-PROTOTYPE-TEXTURE-UPLOAD-LAYOUT";
    }
};
} // namespace arp::rhi::semantics
