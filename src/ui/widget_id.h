#pragma once
#include <cstdint>

namespace arp::ui {
class WidgetId {
public:
    WidgetId() = default;

    static WidgetId invalid() { return WidgetId(); }

    static WidgetId fromValue(uint64_t value) { return WidgetId(value); }

    bool valid() const { return value_ != 0; }

    uint64_t value() const { return value_; }

    friend bool operator==(WidgetId lhs, WidgetId rhs) { return lhs.value_ == rhs.value_; }

    friend bool operator!=(WidgetId lhs, WidgetId rhs) { return !(lhs == rhs); }

private:
    explicit WidgetId(uint64_t value) : value_(value) {}

    uint64_t value_ = 0;
};

} // namespace arp::ui
