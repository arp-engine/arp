#pragma once

#include "core/api.h"
#include "rhi/gpu_result.h"

#include <cstdint>

namespace arp::rhi {

// Internal invariants cannot be recovered through an operation result.
[[noreturn]] ARP_API void fatalInvariant(const char* diagnosticId) noexcept;

enum class DiagnosticOperation {
    ResourceCreation,
    PipelineCreation,
    Recording,
    Submission,
    Query,
    Retirement,
    Transfer,
    Preparation
};

struct DiagnosticEvent final {
    Status status;
    std::uint64_t deviceGeneration;
    DiagnosticOperation operation;
};

// DeviceDiagnostics/1. Implementations own their callback context and provide
// nonblocking, nonthrowing, thread-safe observation without reentering RHI.
class DiagnosticSink {
public:
    virtual ~DiagnosticSink() = default;
    virtual void observe(const DiagnosticEvent&) const noexcept = 0;
};

} // namespace arp::rhi
