#pragma once

#include "core/container/array_view.h"
#include "core/math/math.h"
#include "core/memory/cpu_allocator.h"

#include <cmath>

namespace arp::renderer {

struct SkinRigJointView {
    std::string_view name;
    std::int32_t parent = -1;
    core::Mat4 inverseBind = core::Mat4::identity();
};

struct SkinRigCaptureDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxJoints = 0, maxTextBytes = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
};

// One immutable rig version shared by bind geometry and its pose versions.
// Equal counts, names or byte hashes alone do not establish binding identity.
// A recaptured rig is a new version, even when its contents compare equal.
class SkinRigResource final {
public:
    struct Joint {
        core::pmr::String name;
        std::int32_t parent = -1;
        core::Mat4 inverseBind = core::Mat4::identity();
    };

    SkinRigResource(const SkinRigResource&) = delete;
    SkinRigResource& operator=(const SkinRigResource&) = delete;

    core::ArrayView<Joint> joints() const noexcept { return joints_; }

    std::size_t ownedBytes() const noexcept
    {
        auto size = sizeof(*this) + joints_.capacity() * sizeof(Joint);
        for (const auto& joint : joints_)
            size += joint.name.capacity() + 1;
        return size;
    }

    static const char* capture(core::ArrayView<SkinRigJointView> source,
        const SkinRigCaptureDesc& desc,
        core::SharedPtr<const SkinRigResource>& output)
    try {
        if (desc.contractVersion != 1 || !desc.maxJoints || !desc.maxTextBytes || !desc.maxCpuBytes
            || !desc.quota || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "SKIN-RIG-DESCRIPTOR";
        if (source.empty() || !source.data() || source.size() > desc.maxJoints)
            return "SKIN-RIG-JOINT-CAPACITY";
        if (desc.maxCpuBytes < sizeof(SkinRigResource)
            || source.size() > (desc.maxCpuBytes - sizeof(SkinRigResource)) / sizeof(Joint))
            return "SKIN-RIG-CPU-BUDGET";
        std::size_t text = 0;
        for (std::size_t index = 0; index < source.size(); ++index) {
            const auto& joint = source[index];
            if (joint.parent < -1 || (joint.parent >= 0 && std::size_t(joint.parent) >= index))
                return "SKIN-RIG-HIERARCHY";
            if (joint.name.size() >= desc.maxTextBytes - text)
                return "SKIN-RIG-TEXT-BUDGET";
            text += joint.name.size() + 1;
            for (const auto value : joint.inverseBind.m)
                if (!std::isfinite(value))
                    return "SKIN-RIG-NONFINITE-MATRIX";
            const auto& m = joint.inverseBind.m;
            if (m[12] != 0 || m[13] != 0 || m[14] != 0 || m[15] != 1)
                return "SKIN-RIG-AFFINE-REQUIRED";
        }
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next = core::makeShared<SkinRigResource>(ConstructionKey{}, source);
        if (next->ownedBytes() > desc.maxCpuBytes)
            return "SKIN-RIG-CPU-BUDGET";
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "SKIN-RIG-CPU-BUDGET";
    }

    class ConstructionKey {
        friend class SkinRigResource;
        ConstructionKey() = default;
    };

    SkinRigResource(ConstructionKey, core::ArrayView<SkinRigJointView> source)
    {
        joints_.reserve(source.size());
        for (const auto& joint : source)
            joints_.push_back({core::pmr::String(joint.name, &core::defaultCpuMemoryResource()),
                joint.parent,
                joint.inverseBind});
    }

private:
    core::pmr::Vector<Joint> joints_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::renderer
