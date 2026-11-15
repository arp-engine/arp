#pragma once
#include "rhi/backends/webgpu/webgpu_device.h"

namespace arp::test {
// Preserve the original browser contract order while bounding compiler memory.
class WebGpuOrdinaryDeviceContractsFixture final {
public:
    static void verifyOriginalStreamGeometry(const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc);
    static void verifyRecordingAndTransfers(
        const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice);
    static void verifyLifetimeAndRegistration(
        const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice);
    static void verifyComputeArtifactCustody(
        const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice);
    static void verifyGraphicsArtifactCustody(
        const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice);
    static void verifyDescriptorAndResourceState(
        const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice);
    static void verifyReadbackAndQueue(
        const arp::rhi_webgpu::WebGpuRhiDeviceDesc& desc, arp::rhi::GpuDevice& originalDevice);
};
} // namespace arp::test
