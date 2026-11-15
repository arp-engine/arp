#pragma once

#include "animation/animator_playback.h"
#include "renderer/mesh/gpu_skinning_contract.h"
#include "renderer/scene/skin_pose_resource.h"
#include "renderer/world/animation/animation_rig_capture.h"

#include <thread>

namespace arp::renderer {

// Local presentation-to-render adapter. The temporary animation views never
// escape; the result owns canonical row-major matrices under an explicit quota.
class AnimationPoseCapture final {
public:
    explicit AnimationPoseCapture(renderer::SkinPoseCaptureDesc desc) : desc_(std::move(desc))
    {
        if (desc_.contractVersion != 1 || !desc_.maxJoints || !desc_.maxCpuBytes || !desc_.quota
            || desc_.quota->limitBytes() != desc_.maxCpuBytes)
            throw core::DiagnosticError("SKIN-POSE-DESCRIPTOR");
        if (!desc_.rig || desc_.rig->joints().size() > desc_.maxJoints)
            throw core::DiagnosticError("SKIN-POSE-RIG");
        matrices_.reserve(desc_.maxJoints);
    }

    const char* capture(const animation::AnimatorPlayback& playback,
        core::SharedPtr<const renderer::SkinPoseResource>& output)
    {
        if (owner_ != std::this_thread::get_id())
            return "SKIN-POSE-WRONG-THREAD";
        if (!playback.hasPose() || !playback.player())
            return "SKIN-POSE-NOT-EVALUATED";
        return capture(*playback.player(), output);
    }

    const char* capture(const animation::SkinnedMeshPlayer& player,
        core::SharedPtr<const renderer::SkinPoseResource>& output)
    {
        if (owner_ != std::this_thread::get_id())
            return "SKIN-POSE-WRONG-THREAD";
        const auto& source = player.skinMatrices();
        if (source.size() > desc_.maxJoints)
            return "SKIN-POSE-JOINT-CAPACITY";
        if (!AnimationRigCapture::matches(player.asset().skeleton, *desc_.rig))
            return "SKIN-POSE-RIG";
        matrices_.resize(source.size());
        for (std::size_t i = 0; i < source.size(); ++i)
            renderer::packColumnMajorMatrixForShader(matrices_[i].m, source[i].m);
        return renderer::SkinPoseResource::capture(matrices_, desc_, output);
    }

private:
    renderer::SkinPoseCaptureDesc desc_;
    core::pmr::Vector<core::Mat4> matrices_{&core::defaultCpuMemoryResource()};
    std::thread::id owner_ = std::this_thread::get_id();
};
} // namespace arp::renderer
