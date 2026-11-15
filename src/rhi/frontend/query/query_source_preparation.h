#pragma once
#include "rhi/frontend/query/query_pool_arguments.h"
#include "rhi/semantics/original_query_source_lowering.h"

namespace arp::rhi {
// Retention/identity belongs to frontend; semantics sees scalar declaration facts.
class OriginalQuerySourcePreparation final {
public:
    class Decision final {
        friend class OriginalQuerySourcePreparation;

        Decision(std::optional<QueryPoolOriginalInputArguments> input,
            semantics::OriginalQuerySourceLowering::Decision lowering) noexcept
            : input_(std::move(input)), lowering_(lowering)
        {}

    public:
        CapabilityMode mode() const noexcept { return lowering_.capabilityMode; }

        bool validatorOnly() const noexcept { return lowering_.validator; }

        bool nativeSourceSupported() const noexcept { return false; }

        const char* diagnostic() const noexcept { return lowering_.diagnosticId; }

        const auto& originalInput() const noexcept { return input_; }

        bool matchesOriginal(const QueryPoolOriginalInputArguments& input) const noexcept
        {
            return input_ && input_->matches(input);
        }

    private:
        const std::optional<QueryPoolOriginalInputArguments> input_;
        const semantics::OriginalQuerySourceLowering::Decision lowering_;
    };

    static Decision decide(Backend backend,
        std::uint32_t version,
        bool prototypeOptIn,
        const std::optional<QueryPoolOriginalInputArguments>& input,
        const semantics::WebGpuTimestampCommandPointFacts& facts = {}) noexcept
    {
        semantics::OriginalQuerySourceLowering::InputFacts values;
        values.present = bool(input);
        // Preserve admission diagnostic order; never dereference absent custody.
        if (version == 1u && prototypeOptIn && input) {
            values.declarationDiagnostic = input->validateDeclaration();
            if (!values.declarationDiagnostic)
                values.type = input->originalInput()->scalarFields().type();
        }
        return {input,
            semantics::OriginalQuerySourceLowering::decide(
                backend, version, prototypeOptIn, values, facts)};
    }
};
} // namespace arp::rhi
