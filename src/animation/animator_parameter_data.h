#pragma once

#include "animation/animator_controller.h"

#include <cmath>
#include <variant>

namespace animation {
// One value per declared parameter. Trigger is an event, never persistent state.
using AnimatorParameterData = std::variant<std::monostate, bool, std::int32_t, float>;

inline bool validParameterData(AnimatorParameterType type, const AnimatorParameterData& value)
{
    switch (type) {
    case AnimatorParameterType::Bool:
        return std::holds_alternative<bool>(value);
    case AnimatorParameterType::Int:
        return std::holds_alternative<std::int32_t>(value);
    case AnimatorParameterType::Float:
        return std::holds_alternative<float>(value) && std::isfinite(std::get<float>(value));
    case AnimatorParameterType::Trigger:
        return std::holds_alternative<std::monostate>(value);
    }
    return false;
}

inline AnimatorParameterData defaultParameterData(const AnimatorParameterDefinition& definition)
{
    switch (definition.type) {
    case AnimatorParameterType::Bool:
        return definition.defaultBool;
    case AnimatorParameterType::Int:
        return std::int32_t(definition.defaultInt);
    case AnimatorParameterType::Float:
        return definition.defaultFloat;
    case AnimatorParameterType::Trigger:
        return std::monostate{};
    }
    return std::monostate{};
}
} // namespace animation
