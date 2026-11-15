#include "renderer/scene_pbr_types.slang"

[[vk::binding(0,0)]] ConstantBuffer<ScenePbrFrameConstants> SceneFrame;
[[vk::binding(1,0)]] StructuredBuffer<ScenePbrVertex> SceneVertices;
[[vk::binding(2,0)]] ConstantBuffer<ScenePbrMaterialConstants> SceneMaterial;
[[vk::binding(3,0)]] Texture2D<float4> BaseColorTexture;
[[vk::binding(4,0)]] Texture2D<float4> NormalTexture;
[[vk::binding(5,0)]] Texture2D<float4> MetallicRoughnessTexture;
[[vk::binding(6,0)]] Texture2D<float4> OcclusionTexture;
[[vk::binding(7,0)]] Texture2D<float4> EmissiveTexture;
[[vk::binding(8,0)]] SamplerState MaterialSampler;

#include "renderer/scene_pbr_impl.slang"

[shader("vertex")]
ScenePbrVaryings vertexMain(uint id : SV_VertexID)
{
    return arpScenePbrVertex(id);
}
[shader("fragment")]
float4 fragmentMain(ScenePbrVaryings input, bool front : SV_IsFrontFace) : SV_Target0
{
    return arpScenePbrFragment(input, front);
}
