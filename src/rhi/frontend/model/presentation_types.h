#pragma once
#include "rhi/gpu_common.h"

namespace arp::rhi {
// Presentation policy requested by the client. Backends must report a clear
// fallback when the requested mode is unavailable on the active surface.
enum class PresentationMode : std::uint8_t {
    Auto,       // Prefer low-latency mailbox, then immediate, then FIFO.
    VSync,      // Tear-free FIFO pacing.
    LowLatency, // Mailbox when available, otherwise immediate.
    Immediate,  // Request unsynchronised presentation.
};

enum class AcquireStatus {
    Unknown,
    Acquired,
    Suboptimal,
    OutOfDate,
    SurfaceLost,
    Failed,
    NotReady
};

enum class PresentStatus { Unknown, Presented, Suboptimal, OutOfDate, SurfaceLost, Failed };

inline bool acquireStatusIsRecoverable(const AcquireStatus status)
{
    return status == AcquireStatus::Suboptimal || status == AcquireStatus::OutOfDate
        || status == AcquireStatus::SurfaceLost || status == AcquireStatus::NotReady;
}

inline bool presentStatusIsRecoverable(const PresentStatus status)
{
    return status == PresentStatus::Suboptimal || status == PresentStatus::OutOfDate
        || status == PresentStatus::SurfaceLost;
}

inline bool acquireStatusRequiresSwapchainRebuild(const AcquireStatus status)
{
    return status != AcquireStatus::NotReady && acquireStatusIsRecoverable(status);
}

inline bool presentStatusRequiresSwapchainRebuild(const PresentStatus status)
{
    return presentStatusIsRecoverable(status);
}

} // namespace arp::rhi
