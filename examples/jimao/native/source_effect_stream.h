#pragma once

#include "source_scene_builder.h"

namespace arp::jimao::native {
enum class SourceEffectQuadShape { Centered, RainStrip };

// A bounded source instanced-quad stream lowered to the existing 24-float ABI.
// Storage is reserved before freeze; begin/push/end never allocate.
class SourceEffectStream final {
public:
    SourceEffectStream(SourceSceneBuilder&,
        PropEffect,
        unsigned capacity,
        int renderOrder,
        SourceEffectQuadShape,
        std::span<const SourceEffectAttributes> initial = {});
    void begin();
    bool push(const SourceEffectAttributes&);
    void end();
    void uniforms(const PropEffect&);
    void visible(bool);

    unsigned capacity() const { return capacity_; }

    unsigned size() const { return unsigned(pending_.size()); }

    unsigned instance() const { return instance_; }

private:
    SourceSceneBuilder& scene_;
    unsigned instance_, capacity_;
    core::pmr::Vector<SourceEffectAttributes> pending_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::jimao::native
