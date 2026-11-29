#include "core/memory/cpu_allocator.h"
#include "rhi/backends/metal/metal_native_descriptors.h"

namespace arp::rhi_metal {

void finalizeMetalRhiNativeDescriptorGroupPayload(MetalRhiNativeDescriptorGroupPayload& payload)
{
    payload.nativeRuntimeDiagnosticOnly = true;
    payload.diagnostics = "Metal RHI descriptor argument bindings are diagnostic-only outside "
                          "Apple Objective-C++ builds";
}

std::shared_ptr<MetalRhiNativeDescriptorTablePayload> createMetalRhiNativeDescriptorTablePayload(
    const rhi::DescriptorTableDesc& desc,
    const std::pmr::vector<MetalRhiNativeDescriptorTableEntry>& entries)
{
    auto payload = arp::core::makeShared<MetalRhiNativeDescriptorTablePayload>();
    payload->desc = desc;
    payload->entries = entries;
    payload->diagnostics = "Metal RHI descriptor-table argument buffers are diagnostic-only "
                           "outside Apple Objective-C++ builds";
    return payload;
}

bool metalRhiNativeArgumentBuffersAvailable()
{
    return false;
}

} // namespace arp::rhi_metal
