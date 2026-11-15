#pragma once

#include "renderer/scene/render_scene.h"
#include "renderer/ui/ui_draw_resource.h"

#include <algorithm>

namespace arp::renderer::ui {

struct UiSceneDrawBlock {
    RenderObjectId id;
    std::uint64_t sortKey = 0;
    core::SharedPtr<const UiDrawResource> draws;
};

struct UiSceneDrawInputDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxProxies = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
};

// Cheap copies pin immutable final draw blocks. There is no borrowed source
// pointer in a workload or graph callback and no scene lookup during recording.
class UiSceneDrawInput final {
    struct Storage {
        core::pmr::Vector<UiSceneDrawBlock> blocks{&core::defaultCpuMemoryResource()};
        std::uint64_t revision = 0;
        bool debugOnly = true;
    };

public:
    bool valid() const noexcept { return bool(storage_); }

    bool debugOnly() const noexcept { return storage_ && storage_->debugOnly; }

    std::uint64_t revision() const noexcept { return storage_ ? storage_->revision : 0; }

    core::ArrayView<UiSceneDrawBlock> blocks() const noexcept
    {
        return storage_ ? core::ArrayView<UiSceneDrawBlock>(storage_->blocks)
                        : core::ArrayView<UiSceneDrawBlock>();
    }

    static const char* build(const RenderDrawPacket& packet,
        const RenderResourceRegistry& resources,
        const UiSceneDrawInputDesc& desc,
        UiSceneDrawInput& output,
        RenderResourceValidation validation = RenderResourceValidation::Published)
    try {
        if (!resources.onOwnerThread())
            return "UI-SCENE-DRAW-WRONG-THREAD";
        if (desc.contractVersion != 1)
            return "UI-SCENE-DRAW-VERSION";
        if (!desc.maxProxies || !desc.maxCpuBytes || !desc.quota
            || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "UI-SCENE-DRAW-BUDGET";
        std::size_t count = 0;
        for (const auto& proxy : packet.proxies) {
            const auto* ui = std::get_if<UiDrawProxy>(&proxy.payload);
            if (!ui)
                continue;
            if (++count > desc.maxProxies)
                return "UI-SCENE-DRAW-CAPACITY";
            if (!proxy.properties.id.valid() || !proxy.properties.screenSpace)
                return "UI-SCENE-DRAW-PROXY";
            const auto identity = core::Mat4::identity();
            for (std::size_t i = 0; i < 16; ++i)
                if (proxy.properties.worldTransform.m[i] != identity.m[i])
                    return "UI-SCENE-DRAW-TRANSFORM";
            if (!resources.validates(ui->draws, RenderResourceKind::UiDraws, validation)
                || !dynamic_cast<const UiDrawResource*>(ui->draws.data.get()))
                return "UI-SCENE-DRAW-RESOURCE";
        }
        if (sizeof(Storage) > desc.maxCpuBytes
            || count > (desc.maxCpuBytes - sizeof(Storage)) / sizeof(UiSceneDrawBlock))
            return "UI-SCENE-DRAW-BUDGET";
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next = core::makeShared<Storage>();
        next->blocks.reserve(count);
        next->revision = packet.revision;
        for (const auto& proxy : packet.proxies) {
            const auto* ui = std::get_if<UiDrawProxy>(&proxy.payload);
            if (!ui)
                continue;
            auto draws = std::dynamic_pointer_cast<const UiDrawResource>(ui->draws.data);
            next->debugOnly &= draws->commands() == nullptr;
            next->blocks.push_back(
                {proxy.properties.id, proxy.properties.sortKey, std::move(draws)});
        }
        std::sort(next->blocks.begin(), next->blocks.end(), [](const auto& a, const auto& b) {
            return a.id.slot < b.id.slot;
        });
        for (std::size_t i = 1; i < next->blocks.size(); ++i)
            if (next->blocks[i - 1].id.slot == next->blocks[i].id.slot)
                return "UI-SCENE-DRAW-DUPLICATE";
        std::sort(next->blocks.begin(), next->blocks.end(), [](const auto& a, const auto& b) {
            return a.sortKey != b.sortKey ? a.sortKey < b.sortKey : a.id.slot < b.id.slot;
        });
        output.storage_ = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "UI-SCENE-DRAW-CPU-BUDGET";
    }

private:
    core::SharedPtr<const Storage> storage_;
};

} // namespace arp::renderer::ui
