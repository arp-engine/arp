// GpuLocalSkinning/1: canonical local endpoints -> existing skinning UBO.
// One workgroup per visible surface; selected joints evaluate only their own
// ancestor chain. All models share one immutable skeleton/map inventory.
#include "animation_local.slang"
#include "animation_tracks.slang"
struct AnimationSample {
    uint clip;
    float time, weight, duration;
};

struct AnimationJoint {
    AnimationLocal bind;
    float4x4 inverseBind;
    int parent;
    uint reserved0, reserved1, reserved2;
};
struct LocalSurface {
    uint jointCount, mapOffset, poseOffset, outputRowOffset;
    float4 worldTranslationAndScale;
    float4 worldRotation;
    float4x4 parentWorld;
    uint flags, uvOffset, uvCount, sourceJointCount;
    uint skeletonOffset, previousOffset, currentOffset;
    float alpha;
    uint previousCount, currentCount, reserved0, reserved1;
    AnimationSample previousSteps[64];
    AnimationSample currentSteps[64];
};
struct LocalBatch {
    uint count, outputRows, endpointCount, uvCount;
};
[[vk::binding(0, 0)]] ConstantBuffer<LocalBatch> Batch;
[[vk::binding(1, 0)]] StructuredBuffer<LocalSurface> Surfaces;
[[vk::binding(2, 0)]] StructuredBuffer<AnimationJoint> Joints;
[[vk::binding(3, 0)]] StructuredBuffer<AnimationLocal> Endpoints;
[[vk::binding(4, 0)]] StructuredBuffer<uint> SourceJoints;
[[vk::binding(5, 0)]] StructuredBuffer<float4x4> UvMatrices;
[[vk::binding(6, 0)]] RWStructuredBuffer<float4> SurfaceRows;

[[vk::binding(7, 0)]] StructuredBuffer<AnimationTracks> Tracks;
[[vk::binding(8, 0)]] StructuredBuffer<AnimationKey> Keys;

// 12 KiB fits the WebGPU minimum workgroup storage. Larger source skeletons
// remain exact: uncached ancestors are sampled on demand, never truncated.
groupshared AnimationLocal CachedLocals[256];

AnimationLocal recipeLocal(uint surfaceIndex, uint joint, bool previous)
{
    uint count = previous ? Surfaces[surfaceIndex].previousCount : Surfaces[surfaceIndex].currentCount;
    AnimationLocal bind = Joints[Surfaces[surfaceIndex].skeletonOffset + joint].bind;
    AnimationLocal result = bind;
    for (uint i = 0; i < count; ++i) {
        AnimationSample step = previous ? Surfaces[surfaceIndex].previousSteps[i] : Surfaces[surfaceIndex].currentSteps[i];
        AnimationTracks track = Tracks[step.clip + joint];
        float time = step.duration <= 0.f ? 0.f : clamp(step.time, 0.f, step.duration);
        AnimationLocal local;
        local.translation = sampleTrack(Keys, track.translation, 0u, time, bind.translation);
        local.rotation = sampleTrack(Keys, track.rotation, 1u, time, bind.rotation);
        local.scale = sampleTrack(Keys, track.scale, 2u, time, bind.scale);
        result = i == 0u ? local : blendLocal(result, local, step.weight);
    }
    return result;
}

AnimationLocal displayLocal(uint surfaceIndex, uint joint)
{
    LocalSurface surface = Surfaces[surfaceIndex];
    bool recipe = (surface.flags & 1u) != 0u;
    if (surface.alpha == 0.f)
        return recipe ? recipeLocal(surfaceIndex, joint, true) : Endpoints[surface.previousOffset + joint];
    AnimationLocal current = recipe ? recipeLocal(surfaceIndex, joint, false) : Endpoints[surface.currentOffset + joint];
    if (surface.alpha == 1.f)
        return current;
    AnimationLocal previous = recipe ? recipeLocal(surfaceIndex, joint, true) : Endpoints[surface.previousOffset + joint];
    return surface.alpha == 0.f ? previous : blendLocal(previous, current, surface.alpha);
}

AnimationLocal cachedLocal(uint surfaceIndex, uint joint)
{
    return joint < 256u ? CachedLocals[joint] : displayLocal(surfaceIndex, joint);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void localSkinningMain(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    if (group.x != 0u || group.z != 0u || group.y >= Batch.count)
        return;
    LocalSurface surface = Surfaces[group.y];
    for (uint joint = thread.x; joint < min(surface.sourceJointCount, 256u); joint += 64u)
        CachedLocals[joint] = displayLocal(group.y, joint);
    GroupMemoryBarrierWithGroupSync();
    for (uint index = thread.x; index < 256u; index += 64u) {
        float4x4 matrix = float4x4(0.f, 0.f, 0.f, 0.f,
                                 0.f, 0.f, 0.f, 0.f,
                                 0.f, 0.f, 0.f, 0.f,
                                 0.f, 0.f, 0.f, 0.f);
        if (index < surface.jointCount) {
            uint joint = SourceJoints[surface.mapOffset + index];
            float4x4 model = localMatrix(cachedLocal(group.y, joint));
            int parent = Joints[surface.skeletonOffset + joint].parent;
            while (parent >= 0) {
                model = mul(localMatrix(cachedLocal(group.y, uint(parent))), model);
                parent = Joints[surface.skeletonOffset + uint(parent)].parent;
            }
            matrix = mul(model, Joints[surface.skeletonOffset + joint].inverseBind);
        } else if (index - surface.jointCount < surface.uvCount) {
            matrix = UvMatrices[surface.uvOffset + index - surface.jointCount];
        }
        uint output = surface.outputRowOffset + index * 4u;
        SurfaceRows[output] = matrix[0];
        SurfaceRows[output + 1u] = matrix[1];
        SurfaceRows[output + 2u] = matrix[2];
        SurfaceRows[output + 3u] = matrix[3];
    }
    uint header = surface.outputRowOffset + 1024u;
    if (thread.x == 0u)
        SurfaceRows[header] = surface.worldTranslationAndScale;
    if (thread.x == 1u)
        SurfaceRows[header + 1u] = surface.worldRotation;
    if (thread.x == 2u)
        SurfaceRows[header + 2u] = asfloat(uint4(surface.jointCount, 0u, 0u, 0u));
}
