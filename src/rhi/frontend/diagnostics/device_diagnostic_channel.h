#pragma once

#include "rhi/gpu_diagnostics.h"

#include <memory>
#include <utility>

namespace arp::rhi {

// Retained by the runtime and callback contexts. Neither the facade nor mutable
// native userdata is borrowed by this immutable, generation-bound channel.
class DeviceDiagnosticChannel final {
public:
    DeviceDiagnosticChannel(std::uint64_t generation, std::shared_ptr<const DiagnosticSink> sink)
        : generation_(generation), sink_(std::move(sink))
    {}

    void report(const Status& status, DiagnosticOperation operation) const noexcept
    {
        if (sink_ && !status.ok())
            sink_->observe({status, generation_, operation});
    }

private:
    const std::uint64_t generation_;
    const std::shared_ptr<const DiagnosticSink> sink_;
};

} // namespace arp::rhi
