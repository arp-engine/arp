// Same copy and eight-neighbour normal algorithm as original Gg.
struct JimaoGeneratePostPushConstants
{
    float4 settings;
};
[[vk::push_constant]] JimaoGeneratePostPushConstants gPost;
[[vk::binding(0,0)]] Texture2D<float4> sourceTexture;
[[vk::binding(1,0)]] SamplerState repeatLinear;
struct VertexInput {float2 corner:TEXCOORD0;};
struct VertexOutput {float4 position:SV_Position;float2 uv:TEXCOORD0;};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){VertexOutput o;o.position=float4(i.corner*2-1,0,1);o.uv=float2(i.corner.x,1-i.corner.y);return o;}
float H(float2 uv){float4 t=sourceTexture.SampleLevel(repeatLinear,uv,0);return t.r+t.g/255;}
[shader("fragment")] float4 fragmentMain(VertexOutput i):SV_Target {
if(gPost.settings.w<.5){float4 t=sourceTexture.SampleLevel(repeatLinear,i.uv,0);return float4(t.rgb*t.rgb,t.a);}
float2 e=float2(gPost.settings.x,0);float2 uv=i.uv;
float l=H(uv-e.xy),r=H(uv+e.xy),d=H(uv-e.yx),u=H(uv+e.yx);
float ld=H(uv-e.xx),rd=H(uv+float2(e.x,-e.x)),lu=H(uv+float2(-e.x,e.x)),ru=H(uv+e.xx);
float gx=(r-l)*.5+(ru+rd-lu-ld)*.25,gy=(u-d)*.5+(ru+lu-rd-ld)*.25;
return float4(normalize(float3(-gx*gPost.settings.y,-gy*gPost.settings.z,1))*.5+.5,1);}
