#include "rhi/backends/webgpu/webgpu_native_dynamic_offsets.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

namespace arp::rhi_webgpu {
namespace {
#if defined(__EMSCRIPTEN__)
EM_JS(int,
    arpWebGpuSetBindGroupFixed,
    (uintptr_t passPtr, uint32_t groupIndex, uintptr_t groupPtr, uint32_t count, uintptr_t offsets),
    {
        // clang-format off
        try {
            const pass = WebGPU.getJsObject(passPtr);
            const group = WebGPU.getJsObject(groupPtr);
            if (!count) {
                pass.setBindGroup(groupIndex, group);
            } else {
                const start = offsets >>> 2;
                if (!offsets || offsets % 4 || start + count > HEAPU32.length) return 0;
                const fixed = new Uint32Array(count);
                fixed.set(HEAPU32.subarray(start, start + count));
                pass.setBindGroup(groupIndex, group, fixed, 0, count);
            }
            return 1;
        } catch (_) { return 0; }
        // clang-format on
    });
#endif
} // namespace

bool setWebGpuBindGroupFixed(void* pass,
    std::uint32_t groupIndex,
    void* group,
    std::uint32_t count,
    const std::uint32_t* offsets) noexcept
{
#if defined(__EMSCRIPTEN__)
    return arpWebGpuSetBindGroupFixed(reinterpret_cast<std::uintptr_t>(pass),
               groupIndex,
               reinterpret_cast<std::uintptr_t>(group),
               count,
               reinterpret_cast<std::uintptr_t>(offsets))
        != 0;
#else
    (void)pass;
    (void)groupIndex;
    (void)group;
    (void)count;
    (void)offsets;
    return false;
#endif
}
} // namespace arp::rhi_webgpu
