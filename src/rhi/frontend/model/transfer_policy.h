#pragma once
#include <cstdint>
#include <string_view>

// Stable RHI diagnostics retain their existing C++ identity; ownership stays
// in the RHI transfer model, independently of the page allocator.
namespace arp::core {
inline constexpr const char* kFrameRetiredPageSliceDiagnosticSizeZero = "ARP-RHI-STAGING-SIZE-ZERO";
inline constexpr const char* kFrameRetiredPageSliceDiagnosticNoCapacity =
    "ARP-RHI-STAGING-NO-CAPACITY";
inline constexpr const char* kFrameRetiredPageSliceDiagnosticRequestExceedsPage =
    "ARP-RHI-STAGING-REQUEST-EXCEEDS-PAGE";
inline constexpr const char* kFrameRetiredPageSliceDiagnosticAlignmentRange =
    "ARP-RHI-STAGING-ALIGNMENT-RANGE";
inline constexpr const char* kFrameRetiredPageSliceDiagnosticAlignmentInvalid =
    "ARP-RHI-STAGING-ALIGNMENT-INVALID";
inline constexpr const char* kFrameRetiredPageSliceDiagnosticPageCount =
    "ARP-RHI-STAGING-PAGE-COUNT-EXCEEDED";
inline constexpr const char* kFrameRetiredPageSliceDiagnosticPageCreate =
    "ARP-RHI-STAGING-PAGE-CREATE-FAILED";
inline constexpr const char* kFrameRetiredPageSliceDiagnosticOffsetInvalid =
    "ARP-RHI-STAGING-OFFSET-INVALID";
inline constexpr const char* kFrameRetiredPageSliceDiagnosticPageCapacity =
    "ARP-RHI-STAGING-PAGE-CAPACITY";
inline constexpr const char* kFrameRetiredPageSliceDiagnosticSliceCount =
    "ARP-RHI-STAGING-SLICE-COUNT-EXCEEDED";

} // namespace arp::core

namespace arp::rhi {
/// Explicit L2 staging row-pitch contract shared by Null, Vulkan, Metal and
/// WebGPU texture upload lowerings. Callers pack staging rows to this value;
/// backend-owned copies then consume the same declared layout.
inline constexpr std::uint32_t kTextureUploadRowPitchAlignment = 256u;

} // namespace arp::rhi

namespace arp::rhi::semantics {

inline constexpr std::uint32_t kUploadStagingReadinessVersion = 1u;
inline constexpr const char* kUploadStagingInFlightCapacityDiagnostic =
    "ARP-RHI-STAGING-IN-FLIGHT-CAPACITY";
inline constexpr const char* kUploadStagingReadinessUnavailableDiagnostic =
    "ARP-RHI-UPLOAD-STAGING-READINESS-UNAVAILABLE";

/// A backend-neutral completion observation for completion-gated upload work.
/// `completionEpoch` is deliberately not a submission serial: it is only a
/// monotonic credential that advances after the backend has observed work
/// retire. Consumers may compare epochs, but cannot derive native queue state,
/// allocation identity, or a timing policy from it.
enum class UploadStagingReadinessStatus : std::uint8_t {
    Available,
    Equivalent,
    DiagnosticFailure,
};

struct UploadStagingReadiness {
    UploadStagingReadinessStatus status = UploadStagingReadinessStatus::DiagnosticFailure;
    std::uint64_t completionEpoch = 0u;
    const char* diagnosticId = kUploadStagingReadinessUnavailableDiagnostic;

    bool available() const noexcept
    {
        return status == UploadStagingReadinessStatus::Available
            || status == UploadStagingReadinessStatus::Equivalent;
    }

    bool advancedSince(const UploadStagingReadiness& earlier) const noexcept
    {
        return available() && earlier.available() && completionEpoch > earlier.completionEpoch;
    }
};

inline UploadStagingReadiness uploadStagingReadinessUnavailable() noexcept
{
    return {};
}

enum class UploadStagingFailureDisposition {
    DiagnosticFailure,
    RetryAfterCompletion,
};

struct UploadStagingFailureDecision {
    UploadStagingFailureDisposition disposition =
        UploadStagingFailureDisposition::DiagnosticFailure;
    const char* diagnosticId = nullptr;

    bool retryAfterCompletion() const noexcept
    {
        return disposition == UploadStagingFailureDisposition::RetryAfterCompletion;
    }
};

inline UploadStagingFailureDecision classifyUploadStagingFailure(
    std::string_view diagnosticId) noexcept
{
    if (diagnosticId == core::kFrameRetiredPageSliceDiagnosticPageCount
        || diagnosticId == core::kFrameRetiredPageSliceDiagnosticSliceCount
        || diagnosticId == kUploadStagingInFlightCapacityDiagnostic) {
        return {
            UploadStagingFailureDisposition::RetryAfterCompletion,
            diagnosticId == core::kFrameRetiredPageSliceDiagnosticPageCount
                ? core::kFrameRetiredPageSliceDiagnosticPageCount
                : diagnosticId == core::kFrameRetiredPageSliceDiagnosticSliceCount
                ? core::kFrameRetiredPageSliceDiagnosticSliceCount
                : kUploadStagingInFlightCapacityDiagnostic,
        };
    }
    return {UploadStagingFailureDisposition::DiagnosticFailure, nullptr};
}

} // namespace arp::rhi::semantics
