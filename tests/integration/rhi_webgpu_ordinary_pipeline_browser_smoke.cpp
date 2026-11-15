#include "../fixtures/original_descriptor_depth_artifacts_fixture.h"
#include "../fixtures/webgpu_ordinary_pipeline_fixture.h"

#include <cstdio>

namespace arp::test {
bool validateWebGpuDeviceContracts();
}

int main()
{
    bool pipelineOnly = false;
#if defined(__EMSCRIPTEN__)
    pipelineOnly = EM_ASM_INT({
        // clang-format off
        return new URLSearchParams(location.search).get('ordinaryPipelineOnly') === '1';
        // clang-format on
    });
#endif
    if (!pipelineOnly) {
        std::puts("ordinary device contract begin");
        if (!arp::test::validateWebGpuDeviceContracts()) {
            std::fputs("WEBGPU_ORDINARY_DEVICE_CONTRACTS_FAILED\n", stderr);
            return 1;
        }
#if defined(__EMSCRIPTEN__)
        if (EM_ASM_INT({
                // clang-format off
            return new URLSearchParams(location.search).has('ordinaryContractPart') ? 1 : 0;
                // clang-format on
            })) {
            std::puts("WEBGPU_ORDINARY_DEVICE_CONTRACTS_OK");
            return 0;
        }
#endif
    }
    std::puts("ordinary device contract complete; depth artifacts begin");
    arp::test::OriginalDescriptorDepthArtifactsFixture::verify(
        "/original-descriptor-depth-fixture/descriptor_depth_compute/descriptor_depth_compute.computeMain.entry.yaml",
        "/original-descriptor-depth-fixture/descriptor_depth/descriptor_depth.graphics.module.yaml");
    arp::test::WebGpuOrdinaryPipelineFixture::verifyContract();
    std::puts("ordinary pipeline actual begin");
    arp::test::WebGpuOrdinaryPipelineFixture::verifyActual();
    std::puts("WEBGPU_ORDINARY_DEVICE_CONTRACTS_OK");
    return 0;
}
