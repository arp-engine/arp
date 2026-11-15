#pragma once
#include "core/api.h"
#include "core/memory/cpu_allocator.h"
#include "ui/layout_geometry.h"

#include <cstdint>

namespace arp::gui {
using Rect = arp::ui::Rect;

struct Color {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

enum class NodeType {
    Panel,
    Label,
    Button,
    Slider,
    Checkbox,
    TextInput,
    NumericInput,
    ScrollView,
    Dropdown,
    Tabs,
    TreeView,
    ColorPicker,
    Image
};

enum class VisualState { Normal, Hovered, Active, Focused, Disabled };

struct DebugDrawQuad {
    uint64_t nodeId = 0;
    NodeType type = NodeType::Panel;
    Rect rect;
    VisualState visualState = VisualState::Normal;
    Color color;
    bool customColor = false;
    core::pmr::String textureResourceId{&core::defaultCpuMemoryResource()};
    Rect textureUvRect;
    bool textured = false;
};

struct DebugDrawTextQuad {
    uint64_t nodeId = 0;
    Rect rect;
    Color color;
};

struct ARP_API DebugDrawData {
    core::pmr::Vector<DebugDrawQuad> quads{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<DebugDrawTextQuad> textQuads{&core::defaultCpuMemoryResource()};
    const DebugDrawQuad* quadFor(uint64_t nodeId) const;
};

} // namespace arp::gui
