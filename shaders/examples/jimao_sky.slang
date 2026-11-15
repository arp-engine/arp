struct JimaoSkyPushConstants
{
    float4 right;
    float4 up;
    float4 forward;
};
[[vk::push_constant]] JimaoSkyPushConstants gSky;
struct VertexInput { float2 corner : TEXCOORD0; };
struct VertexOutput { float4 position : SV_Position; float3 ray : TEXCOORD0; float time : TEXCOORD1; };
[shader("vertex")]
VertexOutput vertexMain(VertexInput i)
{
    VertexOutput o;
    float2 ndc=i.corner*2-1;
    o.position=float4(ndc,1,1);
    o.ray=gSky.forward.xyz+gSky.right.xyz*ndc.x+gSky.up.xyz*ndc.y;
    o.time=gSky.forward.w;
    return o;
}
float hash(float2 p) {return frac(sin(dot(p,float2(127.1,311.7)))*43758.5453);}
float noise(float2 p) {float2 a=floor(p),f=frac(p);f=f*f*(3-2*f);return lerp(lerp(hash(a),hash(a+float2(1,0)),f.x),lerp(hash(a+float2(0,1)),hash(a+1),f.x),f.y);}
[shader("fragment")]
float4 fragmentMain(VertexOutput i) : SV_Target
{
    float3 d=normalize(i.ray),sun=normalize(float3(.916,.225,.331));
    float mu=max(dot(d,sun),0),h=max(d.y,0);
    float3 horizon=lerp(float3(.39,.45,.49),float3(.98,.55,.23),pow(max(dot(normalize(d.xz),normalize(sun.xz)),0),7));
    float3 c=lerp(horizon,float3(.085,.15,.22),saturate(h*1.8));
    float2 p=d.xz/(h+.17)*2+float2(i.time*.008,0);
    float cloud=noise(p)*.55+noise(p*2.03)*.28+noise(p*4.1)*.17;
    float cover=smoothstep(.42,.67,cloud)*smoothstep(.10,.40,h);
    c=lerp(c,lerp(float3(.12,.16,.20),float3(.43,.37,.30),cloud),cover);
    c+=float3(1,.65,.26)*(pow(mu,40)*.22+pow(mu,600)*.8+pow(mu,5000)*3);
    return float4(saturate(c),1);
}
