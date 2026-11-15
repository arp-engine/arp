#pragma once

#include "ui/detail/ui_resource_fingerprint.h"
#include "ui/ui.h"

namespace arp::ui::detail {

// Authoring-specific fields extend the shared resource content encoding.
class UiContentFingerprint final : public UiResourceFingerprint {
public:
    explicit UiContentFingerprint(core::StableHash64& hash) noexcept : UiResourceFingerprint(hash)
    {}

    void color(const UiControlColorValue& value) noexcept
    {
        scalar(value.r);
        scalar(value.g);
        scalar(value.b);
        scalar(value.a);
    }

    void draw(const DrawRecord& value) noexcept
    {
        number(static_cast<std::uint64_t>(value.kind));
        number(value.widgetId.value());
        rect(value.rect);
        rect(value.clipRect);
        text(value.text);
        text(value.textureResourceId);
        rect(value.textureSourceRect);
        number(value.hasTextureSourceRect);
        scalar(value.sliceLeft);
        scalar(value.sliceTop);
        scalar(value.sliceRight);
        scalar(value.sliceBottom);
        number(value.hasNineSlice);
        text(value.styleId);
        text(value.fontToken);
        number(value.sortKey);
        number(value.zOrder);
        // Material/texture runtime handles are assigned by consumers and are
        // deliberately excluded from authoring content identity.
    }
};

} // namespace arp::ui::detail
