struct JimaoShadowPushConstants
{
    float4x4 lightViewProjection;
};
[[vk::push_constant]] JimaoShadowPushConstants gShadow;
struct VertexInput { float3 position : POSITION0; float3 normal : NORMAL0; float4 color : COLOR0; };
struct VertexOutput { float4 position : SV_Position; float depth : TEXCOORD0; };
[shader("vertex")]
VertexOutput vertexMain(VertexInput i)
{
    VertexOutput o;
    o.position=mul(gShadow.lightViewProjection,float4(i.position,1));
    o.depth=o.position.z/o.position.w;
    return o;
}
[shader("fragment")]
float4 fragmentMain(VertexOutput i):SV_Target
{
    // RG stores UNORM16 depth explicitly; BA are reserved, never depth-texture aliases.
    float d=floor(saturate(i.depth)*65535+.5);
    return float4(floor(d/256)/255,fmod(d,256)/255,0,1);
}
