#pragma once

#include "rhi/gpu_common.h"

#include <cstddef>
#include <cstdint>
#include <limits>

namespace arp::rhi::semantics {

// Ordinary pool metadata is independent of GPU capacity and cold Prototype
// authorization. Zero capacity admits no ordinary slice allocation.
struct UploadStagingMetadataBudget {
    std::uint32_t maxLiveSlicesPerPage = 0u;
    std::uint64_t maxCpuMetadataBytes = 0u;
};

inline constexpr const char* validateUploadStagingMetadataBudget(
    const UploadStagingMetadataBudget& budget, std::uint32_t maxPageCount) noexcept
{
    if (!maxPageCount || !budget.maxLiveSlicesPerPage
        || budget.maxLiveSlicesPerPage > std::numeric_limits<std::uint32_t>::max() / maxPageCount)
        return "RHI-STAGING-METADATA-SLICE-CAPACITY";
    if (!budget.maxCpuMetadataBytes
        || budget.maxCpuMetadataBytes > std::numeric_limits<std::size_t>::max())
        return "RHI-STAGING-METADATA-CPU-CAPACITY";
    return nullptr;
}

// Upload staging metadata lowering / 1. Immediate copies retain no ordinary
// page slices; accepting their ceiling does not authorize upload execution.
enum class UploadStagingMetadataStorage { ValidationOnly, RetainedPageSlices, ImmediateCopy };

struct UploadStagingMetadataLowering {
    UploadStagingMetadataStorage storage = UploadStagingMetadataStorage::ValidationOnly;
    const char* diagnostic = nullptr;
};

inline constexpr UploadStagingMetadataLowering lowerUploadStagingMetadata(Backend backend,
    const UploadStagingMetadataBudget& budget,
    std::uint32_t maxPageCount = 1u) noexcept
{
    using Storage = UploadStagingMetadataStorage;
    switch (backend) {
    case Backend::Vulkan:
    case Backend::Metal:
        return {
            Storage::RetainedPageSlices, validateUploadStagingMetadataBudget(budget, maxPageCount)};
    case Backend::Null:
    case Backend::WebGPU:
        return {backend == Backend::Null ? Storage::ValidationOnly : Storage::ImmediateCopy,
            budget.maxLiveSlicesPerPage || budget.maxCpuMetadataBytes
                ? validateUploadStagingMetadataBudget(budget, 1u)
                : nullptr};
    case Backend::WebGL:
        return {Storage::ValidationOnly,
            budget.maxLiveSlicesPerPage || budget.maxCpuMetadataBytes
                ? "RHI-UPLOAD-STAGING-METADATA-WEBGL-UNSUPPORTED"
                : nullptr};
    }
    return {Storage::ValidationOnly, "RHI-STAGING-METADATA-BACKEND"};
}

class MemoryAdmissionLowering final {
public:
    template <class Disposition>
    static constexpr Disposition heapPlacement(Backend backend) noexcept
    {
        switch (backend) {
        case Backend::Null:
            return Disposition::ValidatorOnly;
        case Backend::Vulkan:
        case Backend::Metal:
            return Disposition::Native;
        case Backend::WebGPU:
        case Backend::WebGL:
            return Disposition::DiagnosticFailure;
        }
        return Disposition::DiagnosticFailure;
    }

    static constexpr const char* allocatorBackingDiagnostic(Backend backend) noexcept
    {
        switch (backend) {
        case Backend::Null:
            return "RHI-ALLOCATOR-BACKING-NULL-VALIDATOR";
        case Backend::Vulkan:
            return "RHI-ALLOCATOR-BACKING-VULKAN-UNINSTRUMENTED";
        case Backend::Metal:
            return "RHI-ALLOCATOR-BACKING-METAL-UNINSTRUMENTED";
        case Backend::WebGPU:
            return "RHI-ALLOCATOR-BACKING-WEBGPU-UNAVAILABLE";
        case Backend::WebGL:
            return "RHI-ALLOCATOR-BACKING-WEBGL-UNAVAILABLE";
        }
        return nullptr;
    }

    static constexpr bool knownBackend(Backend backend) noexcept
    {
        switch (backend) {
        case Backend::Null:
        case Backend::Vulkan:
        case Backend::Metal:
        case Backend::WebGPU:
        case Backend::WebGL:
            return true;
        }
        return false;
    }

    template <class Decision, class Disposition>
    static constexpr Decision stagingColdStorage(Backend backend) noexcept
    {
        switch (backend) {
        case Backend::Null:
            return {Disposition::ValidatorOnly,
                false,
                false,
                "RHI-STAGING-COLD-STORAGE-NULL-VALIDATOR"};
        case Backend::Vulkan:
            return {Disposition::Prototype, true, false, nullptr};
        case Backend::Metal:
            return {Disposition::DiagnosticFailure,
                false,
                false,
                "RHI-STAGING-COLD-STORAGE-METAL-PAYLOAD-MISSING"};
        case Backend::WebGPU:
            return {Disposition::DiagnosticFailure,
                false,
                false,
                "RHI-STAGING-COLD-STORAGE-WEBGPU-PAYLOAD-MISSING"};
        case Backend::WebGL:
            return {Disposition::DiagnosticFailure,
                false,
                false,
                "RHI-STAGING-COLD-STORAGE-WEBGL-UNSUPPORTED"};
        }
        return {};
    }
};
} // namespace arp::rhi::semantics
