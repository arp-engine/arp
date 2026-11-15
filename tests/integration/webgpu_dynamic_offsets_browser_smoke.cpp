#include "rhi/backends/webgpu/webgpu_native_dynamic_offsets.h"

#include <emscripten.h>
#include <webgpu/webgpu.h>

EM_JS(uintptr_t, importFixturePass, (int bundle), {
    // clang-format off
    return bundle ? WebGPU.importJsRenderBundleEncoder(Module.fixturePass)
                  : WebGPU.importJsRenderPassEncoder(Module.fixturePass);
    // clang-format on
});
EM_JS(uintptr_t, importFixtureGroup, (), {
    // clang-format off
 return WebGPU.importJsBindGroup(Module.fixtureGroup);
    // clang-format on
});

extern "C" EMSCRIPTEN_KEEPALIVE int fixtureBind(unsigned offset, int bundle)
{
    auto pass = reinterpret_cast<void*>(importFixturePass(bundle));
    auto group = reinterpret_cast<WGPUBindGroup>(importFixtureGroup());
    const bool accepted = arp::rhi_webgpu::setWebGpuBindGroupFixed(pass, 0, group, 1, &offset);
    const bool rejected = !arp::rhi_webgpu::setWebGpuBindGroupFixed(pass, 0, group, 1, nullptr);
    wgpuBindGroupRelease(group);
    if (bundle)
        wgpuRenderBundleEncoderRelease(static_cast<WGPURenderBundleEncoder>(pass));
    else
        wgpuRenderPassEncoderRelease(static_cast<WGPURenderPassEncoder>(pass));
    return accepted && rejected;
}
