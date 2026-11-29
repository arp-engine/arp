// GpuAnimationSurface/1. Writes the existing GpuSkinningPalette UBO bytes.
// Exactly one 64-thread workgroup per surface, dispatched as 1 x surfaceCount x 1.
// Every output row has one writer; no inter-group synchronization is required.
struct SurfaceRecord {
    uint jointCount;
    uint mapOffset;
    uint poseOffset;
    uint outputRowOffset;
    float4 worldTranslationAndScale;
    float4 worldRotation;
    float4x4 parentWorld;
    uint flags;
    uint uvOffset;
    uint uvCount;
    uint sourceJointCount;
};
struct SurfaceBatch {
    uint surfaceCount;
    uint outputRows;
    uint poseCount;
    uint mappedCount;
    uint uvCount;
    uint surfaceStrideRows;
    uint reserved1;
    uint reserved2;
};
struct AnimationPalette {
    float4x4 model;
    float4x4 skin;
};
[[vk::binding(0, 0)]] ConstantBuffer<SurfaceBatch> Batch;
[[vk::binding(1, 0)]] StructuredBuffer<SurfaceRecord> Surfaces;
[[vk::binding(2, 0)]] StructuredBuffer<AnimationPalette> Poses;
[[vk::binding(3, 0)]] StructuredBuffer<uint> SourceJoints;
[[vk::binding(4, 0)]] StructuredBuffer<float4x4> UvMatrices;
[[vk::binding(5, 0)]] RWStructuredBuffer<float4> SurfaceRows;

[shader("compute")]
[numthreads(64, 1, 1)]
void writeSurfacePaletteMain(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    if (group.x != 0u || group.z != 0u || group.y >= Batch.surfaceCount)
        return;
    SurfaceRecord surface = Surfaces[group.y];
    for (uint index = thread.x; index < 256u; index += 64u) {
        float4x4 matrix = float4x4(0.f, 0.f, 0.f, 0.f,
                                 0.f, 0.f, 0.f, 0.f,
                                 0.f, 0.f, 0.f, 0.f,
                                 0.f, 0.f, 0.f, 0.f);
        if (index < surface.jointCount) {
            uint joint = SourceJoints[surface.mapOffset + index];
            matrix = Poses[surface.poseOffset + joint].skin;
            if ((surface.flags & 1u) != 0u)
                matrix = mul(surface.parentWorld, matrix);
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
