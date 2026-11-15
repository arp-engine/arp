#pragma once

#include "animation/animator_playback_asset.h"
#include "core/container/array_view.h"

namespace arp::renderer {
struct AnimationParameterStateDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxParameters = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
};

class AnimationParameterState final {
public:
    static const char* capture(core::SharedPtr<const animation::AnimatorPlaybackAsset> asset,
        core::ArrayView<const animation::AnimatorParameterData> values,
        const AnimationParameterStateDesc& desc,
        core::SharedPtr<const AnimationParameterState>& output)
    try {
        if (desc.contractVersion != 1 || !desc.maxParameters || !desc.maxCpuBytes || !desc.quota
            || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "ANIMATION-PARAMETERS-DESCRIPTOR";
        if (!asset || values.size() != asset->controller().parameters.size()
            || values.size() > desc.maxParameters)
            return "ANIMATION-PARAMETERS-SHAPE";
        for (std::size_t i = 0; i < values.size(); ++i)
            if (!animation::validParameterData(asset->controller().parameters[i].type, values[i]))
                return "ANIMATION-PARAMETERS-TYPE";
        core::CpuMemoryQuotaScope scope(desc.quota);
        output =
            core::makeShared<AnimationParameterState>(ConstructionKey{}, std::move(asset), values);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "ANIMATION-PARAMETERS-CPU-BUDGET";
    }

    const auto& asset() const noexcept { return asset_; }

    core::ArrayView<const animation::AnimatorParameterData> values() const noexcept
    {
        return {values_.data(), values_.size()};
    }

    class ConstructionKey {
        friend class AnimationParameterState;
        ConstructionKey() = default;
    };

    AnimationParameterState(ConstructionKey,
        core::SharedPtr<const animation::AnimatorPlaybackAsset> asset,
        core::ArrayView<const animation::AnimatorParameterData> values)
        : asset_(std::move(asset))
    {
        if (!values.empty())
            values_.assign(values.begin(), values.end());
    }

private:
    core::SharedPtr<const animation::AnimatorPlaybackAsset> asset_;
    core::pmr::Vector<animation::AnimatorParameterData> values_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::renderer
