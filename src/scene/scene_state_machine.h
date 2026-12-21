#pragma once

#include "scene/component.h"

#include <array>
#include <type_traits>

namespace arp::scene {

// A component owns its state and transition table. Scene routes events to
// components; each component decides which events belong to this machine.
template <class State, std::size_t Count> class SceneStateMachine final {
    static_assert(std::is_enum_v<State> && Count > 0);

public:
    struct Transition {
        State from;
        core::pmr::String event;
        State to;
    };

    SceneStateMachine(State initial, std::array<Transition, Count> transitions)
        : state_(initial), transitions_(std::move(transitions))
    {
        bool initialKnown = false;
        for (std::size_t i = 0; i < Count; ++i) {
            const auto& rule = transitions_[i];
            if (rule.event.empty()) {
                diagnostic_ = "ARP-STATE-EMPTY-EVENT";
                return;
            }
            initialKnown |= rule.from == initial || rule.to == initial;
            for (std::size_t j = 0; j < i; ++j)
                if (rule.from == transitions_[j].from && rule.event == transitions_[j].event) {
                    diagnostic_ = "ARP-STATE-DUPLICATE-TRANSITION";
                    return;
                }
        }
        if (!initialKnown)
            diagnostic_ = "ARP-STATE-UNKNOWN-INITIAL";
    }

    State state() const noexcept { return state_; }

    const char* configurationError() const noexcept { return diagnostic_; }

    // A null return means exactly one transition was committed.
    const char* apply(const SceneEvent& event) noexcept
    {
        if (diagnostic_)
            return diagnostic_;
        for (const auto& rule : transitions_)
            if (state_ == rule.from && event.name == rule.event) {
                state_ = rule.to;
                return nullptr;
            }
        return "ARP-STATE-TRANSITION-REJECTED";
    }

private:
    State state_;
    std::array<Transition, Count> transitions_;
    const char* diagnostic_ = nullptr;
};

} // namespace arp::scene
