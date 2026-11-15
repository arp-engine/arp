#pragma once
#include "rhi/semantics/transfer_validation.h"

namespace arp::rhi::semantics {
class TextureRegionUploadContract final {
public:
    struct Input {
        Extent3D extent;
        Extent3D destinationOffset{0u, 0u, 0u};
        TextureFormat format = TextureFormat::Unknown;
        TextureSubresourceRange subresources;
        std::uint32_t bytesPerRow = 0u;
        std::uint32_t rowsPerImage = 0u;
        std::uint32_t mipLevel = 0u;
        std::uint32_t arrayLayer = 0u;
        std::uint32_t pixelDataSize = 0u;
        StagingIntent stagingIntent = StagingIntent::Upload;
        bool backendOwnedStaging = true;
        bool hasPixelData = false;
        bool hasMipLayouts = false;
    };

    static const char* inspect(const TextureDesc& texture, const Input& d) noexcept
    {
        if ((texture.usage & TextureUsage::CopyDst) == TextureUsage::None
            || texture.extent.depth != 1u || texture.cubeCompatible || texture.sampleCount != 1u
            || texture.mipLevelCount != 1u || texture.arrayLayerCount != 1u
            || (texture.format != TextureFormat::Rgba8Unorm
                && texture.format != TextureFormat::Rgba8UnormSrgb)
            || d.format != texture.format || d.subresources.aspect != TextureAspect::Color
            || d.subresources.baseMipLevel || d.subresources.mipLevelCount != 1u
            || d.subresources.baseArrayLayer || d.subresources.arrayLayerCount != 1u || d.mipLevel
            || d.arrayLayer || d.hasMipLayouts || !d.backendOwnedStaging
            || d.stagingIntent != StagingIntent::Upload)
            return "RHI-TEXTURE-REGION-UPLOAD-DOMAIN";
        if (!d.hasPixelData || !d.pixelDataSize || d.pixelDataSize % 4u
            || d.bytesPerRow % kTextureUploadRowPitchAlignment
            || !TextureTransferValidation::textureUploadRegionValid(
                texture, d.subresources, d.extent, d.destinationOffset)
            || !TextureTransferValidation::copyLayoutValid(texture,
                d.subresources,
                d.extent,
                d.bytesPerRow,
                d.rowsPerImage,
                0u,
                d.pixelDataSize))
            return "RHI-TEXTURE-REGION-UPLOAD-LAYOUT";
        return nullptr;
    }
};
} // namespace arp::rhi::semantics
