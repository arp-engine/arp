#pragma once

#include "animation/animator_playback.h"

namespace animation {

struct AnimatorPlaybackAssetDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxVertices = 0, maxIndices = 0, maxJoints = 0, maxClips = 0, maxStates = 0;
    // Aggregate nested entries (submeshes, channels, keys, events, parameters,
    // transitions, conditions) and aggregate text bytes, including terminators.
    std::size_t maxNestedEntries = 0, maxTextBytes = 0, maxCpuBytes = 0;
    arp::core::SharedPtr<arp::core::CpuMemoryQuota> quota;
};

// Cold immutable playback inputs. Explicit deep capture severs mutable source
// aliases and allocator lifetimes. Imported material/texture/image metadata and
// mesh source-range metadata are not playback inputs; render resource capture
// owns those separately. This class confers no native draw authority.
class AnimatorPlaybackAsset final {
public:
    AnimatorPlaybackAsset(const AnimatorPlaybackAsset&) = delete;
    AnimatorPlaybackAsset& operator=(const AnimatorPlaybackAsset&) = delete;

    const arp::assets::AnimatedMeshAsset& mesh() const noexcept { return mesh_; }

    const AnimatorControllerAsset& controller() const noexcept { return controller_; }

    static const char* capture(const arp::assets::AnimatedMeshAsset& mesh,
        const AnimatorControllerAsset& controller,
        const AnimatorPlaybackAssetDesc& desc,
        arp::core::SharedPtr<const AnimatorPlaybackAsset>& output)
    try {
        if (desc.contractVersion != 1 || !desc.maxVertices || !desc.maxIndices || !desc.maxJoints
            || !desc.maxClips || !desc.maxStates || !desc.maxNestedEntries || !desc.maxTextBytes
            || !desc.maxCpuBytes || !desc.quota || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "ANIMATOR-ASSET-DESCRIPTOR";
        if (mesh.mesh.vertices.size() > desc.maxVertices
            || mesh.mesh.indices.size() > desc.maxIndices
            || mesh.skeleton.jointCount() > desc.maxJoints || mesh.clips.size() > desc.maxClips
            || controller.states.size() > desc.maxStates)
            return "ANIMATOR-ASSET-CAPACITY";
        if (!mesh.mesh.validForIndexedDraw() || !mesh.skeleton.valid()
            || mesh.bindPose.size() != mesh.skeleton.jointCount()
            || mesh.skinnedVertices.size() != mesh.mesh.vertices.size() || mesh.clips.empty()
            || controller.states.empty())
            return "ANIMATOR-ASSET-SHAPE";
        std::size_t entries = 0, text = 0;
        const auto addEntries = [&](std::size_t count) {
            if (count > desc.maxNestedEntries - entries)
                return false;
            entries += count;
            return true;
        };
        const auto addText = [&](const auto& value) {
            if (value.size() >= desc.maxTextBytes - text)
                return false;
            text += value.size() + 1;
            return true;
        };
        if (!addEntries(mesh.mesh.submeshes.size()) || !addEntries(controller.parameters.size())
            || !addEntries(controller.transitions.size()) || !addText(controller.name)
            || !addText(controller.defaultStateName))
            return "ANIMATOR-ASSET-NESTED-BUDGET";
        for (const auto& joint : mesh.skeleton.joints)
            if (!addText(joint.name))
                return "ANIMATOR-ASSET-NESTED-BUDGET";
        for (const auto& clip : mesh.clips) {
            if (!addText(clip.name) || !addEntries(clip.channels.size())
                || !addEntries(clip.events.size()))
                return "ANIMATOR-ASSET-NESTED-BUDGET";
            if (const auto* issue = validateClipSampling(clip))
                return issue;
            for (const auto& channel : clip.channels) {
                if (!addText(channel.targetPath) || !addText(channel.jointName)
                    || !addEntries(channel.keyframes.size()))
                    return "ANIMATOR-ASSET-NESTED-BUDGET";
                if (channel.jointIndex >= mesh.skeleton.jointCount())
                    return "ANIMATOR-ASSET-JOINT-INDEX";
            }
            for (const auto& event : clip.events)
                if (!addText(event.name))
                    return "ANIMATOR-ASSET-NESTED-BUDGET";
        }
        for (std::size_t i = 0; i < controller.parameters.size(); ++i) {
            const auto& parameter = controller.parameters[i];
            if (!addText(parameter.name))
                return "ANIMATOR-ASSET-NESTED-BUDGET";
            if (parameter.name.empty()
                || !validParameterData(parameter.type, defaultParameterData(parameter)))
                return "ANIMATOR-ASSET-PARAMETER-SCHEMA";
            for (std::size_t j = 0; j < i; ++j)
                if (controller.parameters[j].name == parameter.name)
                    return "ANIMATOR-ASSET-PARAMETER-SCHEMA";
        }
        for (const auto& state : controller.states)
            if (!addText(state.name) || !addText(state.clipName))
                return "ANIMATOR-ASSET-NESTED-BUDGET";
        for (const auto& transition : controller.transitions) {
            if (!addText(transition.sourceState) || !addText(transition.destinationState)
                || !addEntries(transition.conditions.size()))
                return "ANIMATOR-ASSET-NESTED-BUDGET";
            for (const auto& condition : transition.conditions)
                if (!addText(condition.parameter))
                    return "ANIMATOR-ASSET-NESTED-BUDGET";
        }
        arp::core::CpuMemoryQuotaScope scope(desc.quota);
        auto next =
            arp::core::makeShared<AnimatorPlaybackAsset>(ConstructionKey{}, mesh, controller);
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "ANIMATOR-ASSET-CPU-BUDGET";
    }

    class ConstructionKey {
        friend class AnimatorPlaybackAsset;
        ConstructionKey() = default;
    };

    AnimatorPlaybackAsset(ConstructionKey,
        const arp::assets::AnimatedMeshAsset& mesh,
        const AnimatorControllerAsset& controller)
    {
        auto* resource = &arp::core::defaultCpuMemoryResource();
        const auto text = [resource](const auto& value) {
            return arp::core::pmr::String(value, resource);
        };
        mesh_.mesh.vertices.assign(mesh.mesh.vertices.begin(), mesh.mesh.vertices.end());
        mesh_.mesh.indices.assign(mesh.mesh.indices.begin(), mesh.mesh.indices.end());
        mesh_.mesh.submeshes.assign(mesh.mesh.submeshes.begin(), mesh.mesh.submeshes.end());
        mesh_.mesh.bounds = mesh.mesh.bounds;
        mesh_.skinnedVertices.assign(mesh.skinnedVertices.begin(), mesh.skinnedVertices.end());
        mesh_.bindPose.assign(mesh.bindPose.begin(), mesh.bindPose.end());
        mesh_.skeleton.joints.reserve(mesh.skeleton.joints.size());
        for (const auto& joint : mesh.skeleton.joints)
            mesh_.skeleton.joints.push_back(
                {text(joint.name), joint.parentIndex, joint.inverseBindMatrix});
        mesh_.clips.reserve(mesh.clips.size());
        for (const auto& clip : mesh.clips) {
            AnimationClip copy{text(clip.name),
                clip.durationSeconds,
                arp::core::pmr::Vector<AnimationChannel>{resource},
                arp::core::pmr::Vector<AnimationEvent>{resource}};
            copy.channels.reserve(clip.channels.size());
            for (const auto& channel : clip.channels) {
                AnimationChannel target{channel.jointIndex,
                    arp::core::pmr::Vector<JointKeyframe>{resource},
                    text(channel.targetPath),
                    text(channel.jointName),
                    channel.interpolation};
                target.keyframes.assign(channel.keyframes.begin(), channel.keyframes.end());
                copy.channels.push_back(std::move(target));
            }
            copy.events.reserve(clip.events.size());
            for (const auto& event : clip.events)
                copy.events.push_back({text(event.name), event.timeSeconds});
            mesh_.clips.push_back(std::move(copy));
        }
        controller_.name = controller.name;
        controller_.defaultStateName = controller.defaultStateName;
        controller_.parameters.reserve(controller.parameters.size());
        for (const auto& parameter : controller.parameters)
            controller_.parameters.push_back({text(parameter.name),
                parameter.type,
                parameter.defaultFloat,
                parameter.defaultInt,
                parameter.defaultBool});
        controller_.states.reserve(controller.states.size());
        for (const auto& state : controller.states)
            controller_.states.push_back(
                {text(state.name), text(state.clipName), state.clipDurationSeconds, state.speed});
        controller_.transitions.reserve(controller.transitions.size());
        for (const auto& transition : controller.transitions) {
            AnimatorTransition copy{text(transition.sourceState),
                text(transition.destinationState),
                transition.durationSeconds,
                transition.hasExitTime,
                transition.exitTime,
                arp::core::pmr::Vector<AnimatorCondition>{resource}};
            copy.conditions.reserve(transition.conditions.size());
            for (const auto& condition : transition.conditions)
                copy.conditions.push_back(
                    {text(condition.parameter), condition.mode, condition.threshold});
            controller_.transitions.push_back(std::move(copy));
        }
    }

private:
    arp::assets::AnimatedMeshAsset mesh_{
        arp::assets::MeshAsset{
            arp::core::pmr::Vector<arp::assets::MeshVertex>{&arp::core::defaultCpuMemoryResource()},
            arp::core::pmr::Vector<std::uint32_t>{&arp::core::defaultCpuMemoryResource()},
            arp::core::pmr::Vector<arp::assets::Submesh>{&arp::core::defaultCpuMemoryResource()}},
        arp::core::pmr::Vector<arp::assets::SkinnedVertex>{&arp::core::defaultCpuMemoryResource()},
        Skeleton{arp::core::pmr::Vector<Joint>{&arp::core::defaultCpuMemoryResource()}},
        arp::core::pmr::Vector<LocalTransform>{&arp::core::defaultCpuMemoryResource()},
        arp::core::pmr::Vector<AnimationClip>{&arp::core::defaultCpuMemoryResource()},
        arp::core::pmr::Vector<arp::assets::ImportedMaterialAsset>{
            &arp::core::defaultCpuMemoryResource()},
        arp::core::pmr::Vector<arp::assets::ImportedTextureAsset>{
            &arp::core::defaultCpuMemoryResource()},
        arp::core::pmr::Vector<arp::assets::ImportedImageAsset>{
            &arp::core::defaultCpuMemoryResource()}};
    AnimatorControllerAsset controller_{
        arp::core::pmr::String{&arp::core::defaultCpuMemoryResource()},
        arp::core::pmr::String{&arp::core::defaultCpuMemoryResource()},
        arp::core::pmr::Vector<AnimatorParameterDefinition>{&arp::core::defaultCpuMemoryResource()},
        arp::core::pmr::Vector<AnimatorState>{&arp::core::defaultCpuMemoryResource()},
        arp::core::pmr::Vector<AnimatorTransition>{&arp::core::defaultCpuMemoryResource()}};
};
} // namespace animation
