// RuntimeMipAtlas/1 Prototype: bilinear box reduction; explicit clamp/repeat gutters.
struct JimaoReflectionPushConstants
{
    float4 settings;
};
[[vk::push_constant]] JimaoReflectionPushConstants gReflection;
[[vk::binding(0,0)]] Texture2D<float4> sourceTexture;
[[vk::binding(1,0)]] SamplerState clampLinear;
struct VertexInput {float2 corner:TEXCOORD0;};
struct VertexOutput {float4 position:SV_Position;float2 uv:TEXCOORD0;};
[shader("vertex")] VertexOutput vertexMain(VertexInput i)
{
    VertexOutput o;o.position=float4(i.corner*2-1,0,1);o.uv=float2(i.corner.x,1-i.corner.y);return o;
}
[shader("fragment")] float4 fragmentMain(VertexOutput i):SV_Target
{
    float2 uv=i.uv;
    if(gReflection.settings.z>0){uv=(uv*(gReflection.settings.xy+2)-1)/gReflection.settings.xy;if(gReflection.settings.w<.5)uv=clamp(uv,0,1);}
    return sourceTexture.SampleLevel(clampLinear,uv,0);
}
