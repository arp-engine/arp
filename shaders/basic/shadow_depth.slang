// Opaque static meshes. The same world-to-light matrix is bound to the receiver.
struct BasicShadowDepthPushConstants
{
    float4x4 lightViewProjection;
};
[[vk::push_constant]] BasicShadowDepthPushConstants ShadowDepth;

[shader("vertex")]
float4 vertexMain(float3 position : POSITION) : SV_Position
{
    return mul(ShadowDepth.lightViewProjection, float4(position, 1.0));
}

[shader("fragment")]
void fragmentMain()
{
}
