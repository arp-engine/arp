#pragma once

#include "gui/draw_data.h"
#include "renderer/scene/render_resource_registry.h"
#include "renderer/ui/ui_draw_plan.h"

#include <cmath>
#include <optional>

namespace arp::renderer::ui {

// Final presentation values only. Source interpretation and GPU atlas ownership
// belong to their respective UI and renderer preparation stages.
class UiDrawResource final : public RenderResourceData {
    class CaptureToken {
        CaptureToken() = default;
        friend class UiDrawResourceCapture;
    };
    friend class UiDrawResourceCapture;

public:
    UiDrawResource(CaptureToken,
        const core::pmr::Vector<UiDrawCommand>* commands,
        const gui::DebugDrawData* debug)
    {
        if (commands) {
            commands_.emplace(&core::defaultCpuMemoryResource());
            commands_->assign(commands->begin(), commands->end());
        }
        if (debug) {
            debug_.emplace();
            debug_->quads.assign(debug->quads.begin(), debug->quads.end());
            debug_->textQuads.assign(debug->textQuads.begin(), debug->textQuads.end());
        }
    }

    UiDrawResource(const UiDrawResource&) = delete;
    UiDrawResource& operator=(const UiDrawResource&) = delete;

    RenderResourceKind kind() const noexcept override { return RenderResourceKind::UiDraws; }

    std::size_t ownedBytes() const noexcept override
    {
        std::size_t bytes = sizeof(*this);
        if (commands_) {
            bytes += commands_->capacity() * sizeof(UiDrawCommand);
            for (const auto& command : *commands_)
                bytes += command.text.capacity() + command.textureResourceId.capacity()
                    + command.styleId.capacity() + command.fontToken.capacity() + 4;
        }
        if (debug_) {
            bytes += debug_->quads.capacity() * sizeof(gui::DebugDrawQuad)
                + debug_->textQuads.capacity() * sizeof(gui::DebugDrawTextQuad);
            for (const auto& quad : debug_->quads)
                bytes += quad.textureResourceId.capacity() + 1;
        }
        return bytes;
    }

    const core::pmr::Vector<UiDrawCommand>* commands() const noexcept
    {
        return commands_ ? &*commands_ : nullptr;
    }

    const gui::DebugDrawData* debugDraws() const noexcept { return debug_ ? &*debug_ : nullptr; }

private:
    std::optional<core::pmr::Vector<UiDrawCommand>> commands_;
    std::optional<gui::DebugDrawData> debug_;
};

struct UiDrawResourceCaptureDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxCommands = 0, maxQuads = 0, maxTextQuads = 0;
    std::size_t maxStringBytes = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
};

class UiDrawResourceCapture final {
public:
    static const char* capture(const UiDrawPlanLowerResult* plan,
        const gui::DebugDrawData* debug,
        const UiDrawResourceCaptureDesc& desc,
        core::SharedPtr<const UiDrawResource>& output)
    {
        if (plan && !plan->ok())
            return "UI-DRAW-RESOURCE-SOURCE";
        return captureValues(plan ? &plan->commands() : nullptr, debug, desc, output);
    }

    // Final commands from an owning UI layout/atlas candidate. The reference is
    // used only during capture and never retained by the immutable resource.
    static const char* captureCommands(const core::pmr::Vector<UiDrawCommand>& commands,
        const UiDrawResourceCaptureDesc& desc,
        core::SharedPtr<const UiDrawResource>& output)
    {
        return captureValues(&commands, nullptr, desc, output);
    }

private:
    static const char* captureValues(const core::pmr::Vector<UiDrawCommand>* commands,
        const gui::DebugDrawData* debug,
        const UiDrawResourceCaptureDesc& desc,
        core::SharedPtr<const UiDrawResource>& output)
    try {
        if (desc.contractVersion != 1)
            return "UI-DRAW-RESOURCE-VERSION";
        if (!desc.maxCommands || !desc.maxQuads || !desc.maxTextQuads || !desc.maxStringBytes
            || !desc.maxCpuBytes || !desc.quota || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "UI-DRAW-RESOURCE-BUDGET";
        if (!commands && !debug)
            return "UI-DRAW-RESOURCE-SOURCE";
        if ((commands && commands->size() > desc.maxCommands)
            || (debug
                && (debug->quads.size() > desc.maxQuads
                    || debug->textQuads.size() > desc.maxTextQuads)))
            return "UI-DRAW-RESOURCE-CAPACITY";
        std::size_t remainingStrings = desc.maxStringBytes;
        const auto stringFits = [&](const core::pmr::String& text) {
            if (text.size() >= remainingStrings)
                return false;
            remainingStrings -= text.size() + 1;
            return true;
        };
        if (commands)
            for (const auto& command : *commands) {
                if (!finiteRect(command.rect) || !finiteRect(command.clipRect)
                    || (command.hasTextureSourceRect && !finiteRect(command.textureSourceRect)))
                    return "UI-DRAW-RESOURCE-GEOMETRY";
                for (float color : command.color)
                    if (!std::isfinite(color))
                        return "UI-DRAW-RESOURCE-COLOR";
                if (!stringFits(command.text) || !stringFits(command.textureResourceId)
                    || !stringFits(command.styleId) || !stringFits(command.fontToken))
                    return "UI-DRAW-RESOURCE-STRINGS";
            }
        if (debug) {
            for (const auto& quad : debug->quads) {
                if (!finiteRect(quad.rect) || (quad.textured && !finiteRect(quad.textureUvRect)))
                    return "UI-DRAW-RESOURCE-GEOMETRY";
                if (!finiteColor(quad.color))
                    return "UI-DRAW-RESOURCE-COLOR";
                if (!stringFits(quad.textureResourceId))
                    return "UI-DRAW-RESOURCE-STRINGS";
            }
            for (const auto& text : debug->textQuads)
                if (!finiteRect(text.rect) || !finiteColor(text.color))
                    return "UI-DRAW-RESOURCE-GEOMETRY";
        }
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next =
            core::makeShared<UiDrawResource>(UiDrawResource::CaptureToken{}, commands, debug);
        if (next->ownedBytes() > desc.maxCpuBytes)
            return "UI-DRAW-RESOURCE-BUDGET";
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "UI-DRAW-RESOURCE-CPU-BUDGET";
    }

private:
    static bool finiteRect(const arp::ui::LayoutRect& rect) noexcept
    {
        return std::isfinite(rect.x) && std::isfinite(rect.y) && std::isfinite(rect.width)
            && std::isfinite(rect.height) && rect.valid();
    }

    static bool finiteColor(gui::Color color) noexcept
    {
        return std::isfinite(color.r) && std::isfinite(color.g) && std::isfinite(color.b)
            && std::isfinite(color.a);
    }
};

} // namespace arp::renderer::ui
