#include "animation/animator_controller.h"
#include "animation/blend_tree.h"
#include "animation/skinned_mesh_player.h"
#include "character_limits.h"
#include "core/encoding/json_document.h"
#include "core/io/filesystem_path.h"
#include "resource/mesh_asset_resources.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <string_view>

namespace {
using namespace arp;

int inspect(const assets::AnimatedMeshAsset& asset, std::uint32_t scene)
{
    using Allocator = core::json::CoreJsonAllocator;
    using Buffer = rapidjson::GenericStringBuffer<rapidjson::UTF8<>, Allocator>;
    Buffer buffer(&core::json::jsonAllocator());
    rapidjson::Writer<Buffer, rapidjson::UTF8<>, rapidjson::UTF8<>, Allocator> out(
        buffer, &core::json::jsonAllocator());
    out.StartObject();
    out.Key("type");
    out.String("arp.rig/1");
    out.Key("scene");
    out.Uint(scene);
    out.Key("vertices");
    out.Uint64(asset.skinnedVertices.size());
    out.Key("joints");
    out.Uint64(asset.skeleton.jointCount());
    out.Key("jointNames");
    out.StartArray();
    for (const auto& joint : asset.skeleton.joints)
        out.String(joint.name.data(), static_cast<rapidjson::SizeType>(joint.name.size()));
    out.EndArray();
    // Keep the imported joint order, including generated skin joints.
    if (asset.bindPose.size() != asset.skeleton.jointCount()) {
        std::fputs("ARP-RIG-BINDINGS\n", stderr);
        return 1;
    }
    out.Key("bindings");
    out.StartArray();
    for (std::size_t i = 0; i < asset.bindPose.size(); ++i) {
        const auto& joint = asset.skeleton.joints[i];
        const auto& pose = asset.bindPose[i];
        out.StartObject();
        out.Key("parent");
        out.Int(joint.parentIndex);
        out.Key("localTRS");
        out.StartArray();
        for (const auto value : {pose.translation.x,
                 pose.translation.y,
                 pose.translation.z,
                 pose.rotation.x,
                 pose.rotation.y,
                 pose.rotation.z,
                 pose.rotation.w,
                 pose.scale.x,
                 pose.scale.y,
                 pose.scale.z}) {
            if (!out.Double(value)) {
                std::fputs("ARP-RIG-BINDINGS\n", stderr);
                return 1;
            }
        }
        out.EndArray();
        out.Key("inverseBind");
        out.StartArray();
        for (const auto value : joint.inverseBindMatrix.m) {
            if (!out.Double(value)) {
                std::fputs("ARP-RIG-BINDINGS\n", stderr);
                return 1;
            }
        }
        out.EndArray();
        out.EndObject();
    }
    out.EndArray();
    out.Key("sections");
    out.Uint64(asset.mesh.submeshes.size());
    out.Key("materials");
    out.Uint64(asset.materials.size());
    out.Key("clips");
    out.StartArray();
    for (const auto& clip : asset.clips) {
        out.StartObject();
        out.Key("name");
        out.String(clip.name.data(), static_cast<rapidjson::SizeType>(clip.name.size()));
        out.Key("seconds");
        if (!out.Double(clip.durationSeconds)) {
            std::fputs("ARP-RIG-DURATION\n", stderr);
            return 1;
        }
        out.Key("channels");
        out.Uint64(clip.channels.size());
        out.EndObject();
    }
    out.EndArray();
    out.EndObject();
    return std::puts(buffer.GetString()) < 0 ? 1 : 0;
}

struct RigSample {
    std::size_t vertices = 0, joints = 0, clips = 0;
    float y = 0;

    bool evaluate(const resource::AnimatedMeshSourceResource& rig,
        const core::pmr::String& clip,
        float seconds)
    {
        if (!rig.asset())
            return false;
        const auto& asset = *rig.asset();
        animation::SkinnedMeshPlayer player(asset);
        if (!player.valid() || !player.update(clip, seconds) || asset.skinnedVertices.empty())
            return false;
        const auto joint = asset.skinnedVertices.front().joints[0];
        if (joint >= player.skinMatrices().size())
            return false;
        vertices = asset.skinnedVertices.size();
        joints = player.jointCount();
        clips = asset.clips.size();
        y = animation::transformPoint(player.skinMatrices()[joint], {0, 0, 0}).y;
        return std::isfinite(y);
    }
};

const char* blendMotion(const assets::AnimatedMeshAsset& asset,
    const core::pmr::String& first,
    const core::pmr::String& second,
    float amount,
    float seconds)
{
    using namespace animation;
    const auto uniqueClip = [&](const core::pmr::String& name) -> const AnimationClip* {
        const AnimationClip* found = nullptr;
        for (const auto& clip : asset.clips) {
            if (clip.name != name)
                continue;
            if (found)
                return nullptr;
            found = &clip;
        }
        return found;
    };
    const auto* a = uniqueClip(first);
    const auto* b = uniqueClip(second);
    if (!a || !b || a == b)
        return "ARP-RIG-BLEND-CLIP";
    BlendTree1D tree;
    tree.parameter = "Amount";
    tree.nodes = {{a, 0}, {b, 1}};
    if (!tree.valid())
        return "ANIMATION-BLEND-TREE";

    AnimatorControllerAsset definition;
    definition.defaultStateName = "Rest";
    definition.parameters.push_back({"Start", AnimatorParameterType::Trigger});
    definition.parameters.push_back({tree.parameter, AnimatorParameterType::Float});
    definition.states.push_back({"Rest", first, a->durationSeconds, 0});
    definition.states.push_back({"Motion", first, a->durationSeconds});
    definition.transitions.push_back(
        {"Rest", "Motion", 0, false, 0, {{"Start", AnimatorConditionMode::If}}});
    AnimatorControllerRuntime controller(definition);
    if (controller.currentStateName() != "Rest" || !controller.setFloat(tree.parameter, amount)
        || !controller.fireTrigger("Start"))
        return "ARP-RIG-CONTROLLER";
    controller.advance(0);
    if (controller.currentStateName() != "Motion" || controller.triggerArmed("Start"))
        return "ARP-RIG-TRANSITION";
    controller.advance(seconds);
    SkinnedMeshPlayer player(asset);
    if (const char* error = player.updateBlendTree(tree, controller))
        return error;
    const auto joint = asset.skinnedVertices.front().joints[0];
    if (joint >= player.skinMatrices().size())
        return "ARP-RIG-SAMPLE";
    const auto y = animation::transformPoint(player.skinMatrices()[joint], {0, 0, 0}).y;
    if (!std::isfinite(y))
        return "ARP-RIG-SAMPLE";
    std::printf("{\"state\":\"%s\",\"phase\":%.9g,\"amount\":%.9g,\"sampleY\":%.9g}\n",
        controller.currentStateName().c_str(),
        controller.normalizedTime(),
        controller.findFloat(tree.parameter),
        y);
    return nullptr;
}

// The owner invokes the gate both before loading and at the final commit point.
// Reject a well-formed replacement that cannot play the active clip.
struct ClipRequirement {
    const resource::AnimatedMeshSourceResource& candidate;
    const core::pmr::String& clip;
    float seconds;

    static bool allow(void* data) noexcept
    {
        const auto& request = *static_cast<const ClipRequirement*>(data);
        if (!request.candidate.asset())
            return true;
        try {
            return RigSample{}.evaluate(request.candidate, request.clip, request.seconds);
        } catch (const std::exception&) {
            return false;
        }
    }
};
} // namespace

int wmain(int argc, wchar_t** argv)
{
    using namespace arp;
    const bool input = argc >= 3 && std::wstring_view(argv[1]) == L"--input";
    const int next = input ? 3 : 1;
    const bool catalog = argc == next + 2 && std::wstring_view(argv[next]) == L"--inspect";
    const bool reload = argc == next + 5 && std::wstring_view(argv[next]) == L"--reload";
    const bool blend = argc == next + 6 && std::wstring_view(argv[next]) == L"--blend";
    if (argc != next + 3 && !reload && !blend && !catalog) {
        std::fputs(
            "ARP-RIG-ARGS [--input model.glb] --inspect sceneIndex\n"
            "ARP-RIG-ARGS [--input model.glb] [--reload replacement.glb | --blend second amount] sceneIndex clip seconds\n",
            stderr);
        return 2;
    }
    const auto root = std::filesystem::absolute(argv[0]).parent_path();
    const auto source = input ? std::filesystem::absolute(argv[2]) : root / "assets" / "rig.glb";
    const auto index = core::FilePath::utf8(argv[catalog ? next + 1 : argc - 3]);
    std::uint32_t selected = 0;
    const auto sceneResult = std::from_chars(index.data(), index.data() + index.size(), selected);
    if (sceneResult.ec != std::errc{} || sceneResult.ptr != index.data() + index.size()) {
        std::fputs("ARP-RIG-ARGS\n", stderr);
        return 2;
    }
    core::pmr::String clip{&core::defaultCpuMemoryResource()};
    float seconds = 0;
    if (!catalog) {
        clip = core::FilePath::utf8(argv[argc - 2]);
        const auto time = core::FilePath::utf8(argv[argc - 1]);
        const auto timeResult = std::from_chars(time.data(), time.data() + time.size(), seconds);
        if (timeResult.ec != std::errc{} || timeResult.ptr != time.data() + time.size()
            || !std::isfinite(seconds) || seconds < 0 || clip.empty()) {
            std::fputs("ARP-RIG-ARGS\n", stderr);
            return 2;
        }
    }
    constexpr auto id = "0ebbbdaf-d0b0-48f6-8498-5ee8fff38a0f";
    resource::ResourceManager resources;
    const auto limits = project_assets::characterLimits(selected);
    resource::ResourceLoadContext context;
    context.maxDecodedBytes = limits.maxDecodedBytes;
    const auto load = resources.load<resource::AnimatedMeshSourceResource>(
        context, id, core::FilePath::utf8(source), limits);
    const auto rig = resources.find<resource::AnimatedMeshSourceResource>(id);
    if (!load.success || !rig.ready() || !rig.get()->asset()) {
        std::fprintf(stderr, "ARP-RIG-IMPORT %s\n", load.diagnostics.c_str());
        return 1;
    }
    if (catalog)
        return inspect(*rig.get()->asset(), selected);
    if (blend) {
        const auto value = core::FilePath::utf8(argv[next + 2]);
        const auto end = value.data() + value.size();
        float amount;
        const auto parsed = std::from_chars(value.data(), end, amount);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(amount)) {
            std::fputs("ARP-RIG-BLEND-AMOUNT\n", stderr);
            return 2;
        }
        if (const char* error = blendMotion(
                *rig.get()->asset(), clip, core::FilePath::utf8(argv[next + 1]), amount, seconds)) {
            std::fprintf(stderr, "%s\n", error);
            return 1;
        }
        return 0;
    }
    RigSample sample;
    if (!sample.evaluate(*rig.get(), clip, seconds)) {
        std::fputs("ARP-RIG-SAMPLE\n", stderr);
        return 1;
    }
    const auto previous = resources.generationOf(id);
    const auto initialY = sample.y;
    const char* outcome = "initial";
    bool rejected = false;
    if (reload) {
        auto candidate = core::makeUnique<resource::AnimatedMeshSourceResource>(
            id, core::FilePath::utf8(std::filesystem::absolute(argv[next + 1])), limits);
        ClipRequirement required{*candidate, clip, seconds};
        auto transaction = context;
        transaction.commitGate = {ClipRequirement::allow, &required};
        const auto result = resources.reloadResource(std::move(candidate), transaction);
        const bool committed = result.success && !result.unchangedContent;
        const auto active = resources.find<resource::AnimatedMeshSourceResource>(id);
        if (!active.ready() || !sample.evaluate(*active.get(), clip, seconds)
            || result.telemetry.committed != committed
            || resources.generationOf(id) != previous + (committed ? 1 : 0)
            || rig.ready() == committed || (!committed && sample.y != initialY)) {
            std::fputs("ARP-RIG-RELOAD-INVARIANT\n", stderr);
            return 1;
        }
        rejected = !result.success;
        outcome = rejected ? "rejected" : committed ? "committed" : "unchanged";
        if (rejected)
            std::fprintf(stderr, "ARP-RIG-RELOAD %s\n", result.diagnostics.c_str());
        // No player, renderer or other consumer still borrows the old asset.
        resources.releaseRetiredResources();
    }
    std::printf(
        "{\"vertices\":%zu,\"joints\":%zu,\"clips\":%zu,\"sampleY\":%.9g,\"decodedBytes\":%zu,"
        "\"reload\":\"%s\",\"initialY\":%.9g,\"previousGeneration\":%llu,\"generation\":%llu}\n",
        sample.vertices,
        sample.joints,
        sample.clips,
        sample.y,
        resources.find<resource::AnimatedMeshSourceResource>(id).get()->processedByteCount(),
        outcome,
        initialY,
        static_cast<unsigned long long>(previous),
        static_cast<unsigned long long>(resources.generationOf(id)));
    return rejected ? 1 : 0;
}
