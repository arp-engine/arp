// JimaoSoftDepth/1: exact Float32 bit storage in a linear RGBA8 attachment.
struct JimaoDepthCopyPushConstants
{
    float4 extent;
};
[[vk::push_constant]] JimaoDepthCopyPushConstants gCopy;
[[vk::binding(0,0)]] DepthTexture2D opaqueDepth;
struct DepthCopyVertexOutput
{
    float4 position : SV_Position;
};
[shader("vertex")]
DepthCopyVertexOutput vertexMain(float2 position : TEXCOORD0)
{
    DepthCopyVertexOutput o;
    o.position = float4(position, 0, 1);
    return o;
}
[shader("fragment")]
float4 fragmentMain(DepthCopyVertexOutput input) : SV_Target
{
    uint2 pixel = uint2(input.position.xy);
    if (any(pixel >= uint2(gCopy.extent.xy))) discard;
    uint bits = asuint(opaqueDepth.Load(int3(pixel, 0)));
    return float4(bits & 255, (bits >> 8) & 255, (bits >> 16) & 255, bits >> 24) / 255.0;
}
