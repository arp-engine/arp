#pragma once

#include "../../native/source_frame.h"
#include "../../native/source_reflection.h"
#if defined(__EMSCRIPTEN__)
#include "../../native/source_road_marks.h"
#endif
#include "../../native/source_scene_builder.h"

namespace arp::jimao::test {
// Migrated recipes in an explicit inspection layout. This is a renderer
// contract fixture, never the original level or a distributable game entry.
class NativeSceneFixture final : public native::SourceScene {
public:
    NativeSceneFixture()
        : builder_(256, {128, 64, 512, 2000000, 128 * 1024 * 1024}),
          frame_({-41, -.2f, -33}, {37, 32, 31}, {-41, -3, -64}, {72, 36, 34})
    {
        native::SourcePropFactory props({200000, 1000000}, 256);
        builder_.add(props.build("catwalk"), {0, 0, 0});
        builder_.add(props.build("jersey_barrier", 13, true), {-3, 0, 1});
        builder_.add(props.build("bollard_post", 7), {3, 0, 1});
        builder_.add(props.build("bollard_mooring", 9), {1.5f, 0, 2.5f});
        builder_.add(props.build("fence_panel", 11), {0, 0, -3});
        builder_.add(props.build("stairs_metal"), {-3, 0, -2});
        builder_.add(props.build("tire_stack", 17), {3, 0, -2});
        builder_.add(props.build("traffic_cone", 7), {0, 0, 3});
        native::SourcePropOptions cone;
        cone.seed = 9;
        cone.lying = true;
        builder_.add(props.build("traffic_cone", cone), {-1.5f, 0, 3});
        builder_.add(props.build("sandbags", 7), {3, 0, -4});
        const native::SourceGroundFactory ground({512 * 512, 4 * 1024 * 1024});
        const native::SourceGeometryFactory geometry({200000, 1000000});
        builder_.addSea(geometry, ground.detail(512));
        builder_.addQuaySkirt(geometry);
#if defined(__EMSCRIPTEN__)
        native::BrowserSourceCanvas canvas(1024, {1024 * 1024, 20000, 100000});
        native::SourceRoadMarks::paint(canvas);
        native::GroundImage marks{
            native::GroundImageSemantic::RoadMarks, 1024, false, canvas.pixels()};
        builder_.addApron(geometry, ground.mask(512), std::move(marks), ground.detail(512));
#endif
        auto& scene = builder_.data();
        const native::EnvironmentBudget budget{11 * sizeof(native::EnvironmentLod), 20};
        const native::SourceEnvironmentPlan exterior(256, budget),
            interior(128, budget, core::Vec3{-2, 2.4f, 3});
        const auto copy = [](native::SceneEnvironment& to,
                              const native::SourceEnvironmentPlan& from) {
            to.geometry.assign(from.geometries().begin(), from.geometries().end());
            to.passes.assign(from.passes().begin(), from.passes().end());
            to.cameras.assign(from.cameras().begin(), from.cameras().end());
        };
        copy(scene.exterior, exterior);
        copy(scene.interior, interior);
        scene.reflectionExtent = {640, 360};
        input_.eye = {18, 8, 21};
        input_.focus = {9, 0, 0};
        frame_.update(scene, input_);
        reflection_.update(scene, input_);
        builder_.freeze();
    }

    const native::SourceSceneData& data() const override { return builder_.data(); }

    void step() override
    {
        input_.time += input_.dt;
        frame_.update(builder_.data(), input_);
        reflection_.update(builder_.data(), input_);
    }

private:
    native::SourceSceneBuilder builder_;
    native::SourceFrameBuilder frame_;
    native::SourceFrameInput input_;
    native::SourceReflectionPlan reflection_{1280, 720, .5, {640 * 360}};
};
} // namespace arp::jimao::test
