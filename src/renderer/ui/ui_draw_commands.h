#pragma once
#include "core/memory/cpu_allocator.h"
#include "ui/layout_geometry.h"
#include "ui/widget_id.h"

#include <cstdint>

namespace arp::renderer::ui {
enum class UiDrawCommandKind {
    Box,
    Text,
    Image,
    GlyphQuad,
};

enum class UiTextureSource {
    Atlas,
    External,
};

struct UiDrawCommand {
    UiDrawCommandKind kind = UiDrawCommandKind::Box;
    arp::ui::WidgetId widgetId;
    arp::ui::LayoutRect rect;
    arp::ui::LayoutRect clipRect;
    arp::ui::LayoutRect textureSourceRect;
    bool hasTextureSourceRect = false;
    float color[4]{0.28f, 0.28f, 0.28f, 0.88f};
    arp::core::pmr::String text{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String textureResourceId{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String styleId{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String fontToken{&arp::core::defaultCpuMemoryResource()};
    std::uint32_t atlasPageIndex = 0u;
    bool hasAtlasPageIndex = false;
    /// True when this GlyphQuad samples an SDF (Signed Distance Field) atlas
    /// entry. The fragment shader uses this to reconstruct sharp edges via
    /// smoothstep on the sampled distance value. Propagated to flags[1] in
    /// the push constants for the overlay shader.
    bool sdfMode = false;
    std::uint64_t sortKey = 0;
    UiTextureSource textureSource = UiTextureSource::Atlas;
    // Zero uses the font token's authored size; otherwise rasterize/render at
    // this physical pixel size. Does not scale an already rasterized bitmap.
    std::uint32_t fontSizePx = 0u;
};

} // namespace arp::renderer::ui
