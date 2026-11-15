#pragma once
#include "core/api.h"

namespace arp::ui {
struct UiPoint {
    float x = 0.0f;
    float y = 0.0f;
};

struct ARP_API LayoutRect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    static LayoutRect fromOriginSize(float x, float y, float width, float height);

    bool valid() const { return width >= 0.0f && height >= 0.0f; }

    bool contains(UiPoint point) const;

    friend bool operator==(LayoutRect lhs, LayoutRect rhs)
    {
        return lhs.x == rhs.x && lhs.y == rhs.y && lhs.width == rhs.width
            && lhs.height == rhs.height;
    }

    friend bool operator!=(LayoutRect lhs, LayoutRect rhs) { return !(lhs == rhs); }
};

using Rect = LayoutRect;

} // namespace arp::ui
