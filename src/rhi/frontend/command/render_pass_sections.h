#pragma once

#include "rhi/gpu_commands.h"

namespace arp::rhi {

struct RenderPassSectionBudget {
    static constexpr std::uint32_t maxSections = 4u;

    std::uint32_t count = 0;
    std::uint32_t ownersPerSection = 0;
    std::uint32_t indexObservationsPerSection = 0;
    std::uint32_t commandsPerSection = 0;
};

// Explicit RenderPassSections/1 prototype. The command encoder advertises
// this interface for a supported ordinary native or validator recording domain.
class RenderPassSectionEncoding {
public:
    static constexpr std::string_view extension = "RenderPassSections/1";
    virtual Result<core::UniquePtr<RenderPassEncoder>> beginRenderPassSections(
        const RenderPassDesc&, const RenderPassSectionBudget&) = 0;

protected:
    ~RenderPassSectionEncoding() = default;
};

class RenderPassSections {
public:
    static constexpr std::string_view extension = "RenderPassSections.Recorder/1";
    using Record = void (*)(RenderPassEncoder&, void*);

    // Each slot has a single producer. The owner must join all callers before
    // executing the complete, ordered batch or abandoning the primary.
    virtual Status recordSection(std::uint32_t index, Record, void*) = 0;
    virtual Status executeSections() = 0;

protected:
    ~RenderPassSections() = default;
};

} // namespace arp::rhi
