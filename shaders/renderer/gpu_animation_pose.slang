// GpuAnimationPose/1: original finite legacy keys, exact simulation clocks.
// Dispatch sampleLocalMain, then a ShaderWrite -> ShaderRead compute barrier,
// then buildPaletteMain. Output palettes require a compute -> vertex barrier.
// No history mutation: rejected candidates cannot corrupt committed endpoints.
#include "animation_local.slang"
#include "animation_tracks.slang"
struct AnimationJoint {
    AnimationLocal bind;
    float4x4 inverseBind;
    int parent;
    uint reserved0;
    uint reserved1;
    uint reserved2;
};
struct AnimationJob {
    float time;
    float duration;
    float transitionWeight;
    float displayAlpha;
    uint jointCount;
    uint outputOffset;
    uint historyOffset;
    uint flags;
};
struct AnimationBatch {
    uint jobCount;
    uint totalJoints;
    uint reserved0;
    uint reserved1;
};
struct AnimationPalette {
    float4x4 model;
    float4x4 skin;
};
[[vk::binding(0, 0)]] ConstantBuffer<AnimationBatch> Batch;
[[vk::binding(1, 0)]] StructuredBuffer<AnimationJoint> Joints;
[[vk::binding(2, 0)]] StructuredBuffer<AnimationTracks> Tracks;
[[vk::binding(3, 0)]] StructuredBuffer<AnimationKey> Keys;
[[vk::binding(4, 0)]] StructuredBuffer<AnimationJob> Jobs;
[[vk::binding(5, 0)]] StructuredBuffer<AnimationLocal> History;
[[vk::binding(6, 0)]] RWStructuredBuffer<AnimationLocal> Locals;
[[vk::binding(7, 0)]] RWStructuredBuffer<AnimationPalette> Palettes;

[shader("compute")]
[numthreads(64, 1, 1)]
void sampleLocalMain(uint3 id : SV_DispatchThreadID)
{
    if (id.y >= Batch.jobCount)
        return;
    AnimationJob job = Jobs[id.y];
    if (id.x >= job.jointCount)
        return;
    AnimationJoint joint = Joints[id.x];
    AnimationTracks track = Tracks[id.x];
    float time = job.duration <= 0.f ? 0.f : clamp(job.time, 0.f, job.duration);
    AnimationLocal endpoint;
    endpoint.translation = sampleTrack(Keys, track.translation, 0u, time, joint.bind.translation);
    endpoint.rotation = sampleTrack(Keys, track.rotation, 1u, time, joint.bind.rotation);
    endpoint.scale = sampleTrack(Keys, track.scale, 2u, time, joint.bind.scale);
    if ((job.flags & 1u) != 0u)
        endpoint = blendLocal(History[job.historyOffset + job.jointCount + id.x], endpoint, job.transitionWeight);
    uint output = job.outputOffset + id.x;
    Locals[output] = endpoint;
    AnimationLocal display = endpoint;
    if ((job.flags & 2u) != 0u) {
        AnimationLocal previous = History[job.historyOffset + id.x];
        // Endpoint copies must retain raw quaternion bytes, as on the CPU.
        display = job.displayAlpha == 0.f ? previous
            : job.displayAlpha == 1.f ? endpoint : blendLocal(previous, endpoint, job.displayAlpha);
    }
    Locals[Batch.totalJoints + output] = display;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void buildPaletteMain(uint3 id : SV_DispatchThreadID)
{
    if (id.y >= Batch.jobCount)
        return;
    AnimationJob job = Jobs[id.y];
    if (id.x >= job.jointCount)
        return;
    uint base = Batch.totalJoints + job.outputOffset;
    float4x4 model = localMatrix(Locals[base + id.x]);
    int parent = Joints[id.x].parent;
    while (parent >= 0) {
        model = mul(localMatrix(Locals[base + uint(parent)]), model);
        parent = Joints[uint(parent)].parent;
    }
    AnimationPalette result;
    result.model = model;
    result.skin = mul(model, Joints[id.x].inverseBind);
    Palettes[job.outputOffset + id.x] = result;
}
