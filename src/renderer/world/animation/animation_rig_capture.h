#pragma once

#include "animation/skeleton.h"
#include "renderer/mesh/gpu_skinning_contract.h"
#include "renderer/scene/skin_rig_resource.h"

namespace arp::renderer {

// Cold adapter; temporary name views are consumed before returning. Retain the
// result for this exact immutable asset version and share it with mesh/poses.
class AnimationRigCapture final {
public:
    static bool matches(
        const animation::Skeleton& skeleton, const renderer::SkinRigResource& binding) noexcept
    {
        const auto rig = binding.joints();
        if (rig.size() != skeleton.joints.size())
            return false;
        for (std::size_t i = 0; i < rig.size(); ++i) {
            const auto& joint = skeleton.joints[i];
            if (rig[i].name != joint.name || rig[i].parent != joint.parentIndex)
                return false;
            core::Mat4 inverse;
            renderer::packColumnMajorMatrixForShader(inverse.m, joint.inverseBindMatrix.m);
            for (std::size_t lane = 0; lane < 16; ++lane)
                if (rig[i].inverseBind.m[lane] != inverse.m[lane])
                    return false;
        }
        return true;
    }

    static const char* capture(const animation::Skeleton& skeleton,
        const renderer::SkinRigCaptureDesc& desc,
        core::SharedPtr<const renderer::SkinRigResource>& output)
    try {
        if (desc.contractVersion != 1 || !desc.maxJoints || !desc.maxTextBytes || !desc.maxCpuBytes
            || !desc.quota || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "SKIN-RIG-DESCRIPTOR";
        if (skeleton.jointCount() > desc.maxJoints || !skeleton.valid())
            return "SKIN-RIG-JOINT-CAPACITY";
        core::CpuMemoryQuotaScope scope(desc.quota);
        core::pmr::Vector<renderer::SkinRigJointView> views{&core::defaultCpuMemoryResource()};
        views.resize(skeleton.jointCount());
        for (std::size_t i = 0; i < views.size(); ++i) {
            views[i].name = skeleton.joints[i].name;
            views[i].parent = skeleton.joints[i].parentIndex;
            renderer::packColumnMajorMatrixForShader(
                views[i].inverseBind.m, skeleton.joints[i].inverseBindMatrix.m);
        }
        return renderer::SkinRigResource::capture(views, desc, output);
    } catch (const std::bad_alloc&) {
        return "SKIN-RIG-CPU-BUDGET";
    }
};
} // namespace arp::renderer
