#pragma once

namespace arp::rhi {
enum class CommandRecordingState { Recording, PassActive, Finished, Failed };

// Both modes enforce execution safety. Full additionally rechecks immutable
// metadata and cross-checks prepared index summaries against their source.
enum class CommandValidationMode { Runtime, Full };
} // namespace arp::rhi

namespace arp::rhi::semantics {
// Pass termination closes the encoder-local lifecycle without consuming it.
struct PushConstantConsumptionState {
    bool pending = false;

    bool hasUnconsumedUpdate() const { return pending; }

    void onPush() { pending = true; }

    void onConsume() { pending = false; }

    void onPassEnd() { pending = false; }
};
} // namespace arp::rhi::semantics
