#include "rhi/gpu_diagnostics.h"

#include <cstdio>
#include <cstdlib>

namespace arp::rhi {

[[noreturn]] void fatalInvariant(const char* diagnosticId) noexcept
{
    std::fprintf(stderr, "[RHI fatal] %s\n", diagnosticId);
    std::abort();
}

} // namespace arp::rhi
