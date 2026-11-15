#pragma once

#include "../../native/source_scene.h"

namespace arp::jimao::test_reference {
// Explicit historical regression fixture. Never linked by the native game.
class LegacySceneData final : public native::SourceScene {
public:
    void initialize();

    const native::SourceSceneData& data() const override { return data_; }

    void step() override;

private:
    void environment(bool interior);
    void snapshot();
    native::SourceSceneData data_;
    core::pmr::Vector<unsigned> materialPointers_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<unsigned> effectPointers_{&core::defaultCpuMemoryResource()};
    std::array<unsigned, 5> framePointers_{};
};
} // namespace arp::jimao::test_reference
