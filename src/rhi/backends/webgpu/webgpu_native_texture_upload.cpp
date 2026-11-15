#include "rhi/backends/webgpu/webgpu_native_texture_upload.h"
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

namespace arp::rhi_webgpu {
namespace {
#if defined(__EMSCRIPTEN__)
// emdawnwebgpu currently rejects a view backed directly by the resizable
// Emscripten heap. Copy the upload into a fixed ArrayBuffer before calling
// the browser queue API; the WebGPU handles remain backend-local.
EM_JS(int,
    arpWebGpuQueueWriteTextureFixed,
    (uintptr_t queuePtr,
        uintptr_t texturePtr,
        uintptr_t dataPtr,
        uint32_t dataSize,
        uint32_t mipLevel,
        uint32_t originX,
        uint32_t originY,
        uint32_t originZ,
        uint32_t aspect,
        uint32_t bytesPerRow,
        uint32_t rowsPerImage,
        uint32_t width,
        uint32_t height,
        uint32_t depth),
    {
        // clang-format off
        try {
        const queue = WebGPU.getJsObject(queuePtr);
        const texture = WebGPU.getJsObject(texturePtr);
        const sourceOffset = dataPtr >>> 0;
        const source = HEAPU8.subarray(sourceOffset, sourceOffset + dataSize);
        const fixedData = new Uint8Array(dataSize);
        fixedData.set(source);
        const aspectName = aspect === 2 ? 'stencil-only' : aspect === 3 ? 'depth-only' : 'all';
        queue.writeTexture({
            texture,
            mipLevel,
            origin : {x : originX, y : originY, z : originZ},
            aspect : aspectName,
        },
                           fixedData, {bytesPerRow, rowsPerImage}, {width, height, depthOrArrayLayers:depth});
        return 1;
        } catch (_) { return 0; }
        // clang-format on
    });
#endif
} // namespace

bool writeWebGpuTextureFixed(std::uintptr_t queuePtr,
    std::uintptr_t texturePtr,
    std::uintptr_t dataPtr,
    std::uint32_t dataSize,
    std::uint32_t mipLevel,
    std::uint32_t originX,
    std::uint32_t originY,
    std::uint32_t originZ,
    std::uint32_t aspect,
    std::uint32_t bytesPerRow,
    std::uint32_t rowsPerImage,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t depth) noexcept
{
#if defined(__EMSCRIPTEN__)
    return arpWebGpuQueueWriteTextureFixed(queuePtr,
               texturePtr,
               dataPtr,
               dataSize,
               mipLevel,
               originX,
               originY,
               originZ,
               aspect,
               bytesPerRow,
               rowsPerImage,
               width,
               height,
               depth)
        != 0;
#else
    (void)queuePtr;
    (void)texturePtr;
    (void)dataPtr;
    (void)dataSize;
    (void)mipLevel;
    (void)originX;
    (void)originY;
    (void)originZ;
    (void)aspect;
    (void)bytesPerRow;
    (void)rowsPerImage;
    (void)width;
    (void)height;
    (void)depth;
    return false;
#endif
}
} // namespace arp::rhi_webgpu
