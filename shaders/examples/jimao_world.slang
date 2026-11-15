struct JimaoPushConstants
{
    float4x4 viewProjection;
    float4x4 lightViewProjection;
    float4 eyeTime;
    float4 settings;
};
[[vk::push_constant]] JimaoPushConstants gScene;
[[vk::binding(0, 0)]] Texture2D<float4> shadowDepthRG16;
[[vk::binding(1, 0)]] SamplerState shadowNearest;
struct VertexInput { float3 position : POSITION0; float3 normal : NORMAL0; float4 color : COLOR0; };
struct VertexOutput
{
    float4 position : SV_Position;
    float3 world : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float4 color : TEXCOORD2;
    float4 lightPosition : TEXCOORD3;
    float4 eyeTime : TEXCOORD4;
    float4 settings : TEXCOORD5;
};
[shader("vertex")]
VertexOutput vertexMain(VertexInput v)
{
    VertexOutput o;
    o.position=mul(gScene.viewProjection,float4(v.position,1));
    o.lightPosition=mul(gScene.lightViewProjection,float4(v.position,1));
    o.world=v.position;o.normal=v.normal;o.color=v.color;o.eyeTime=gScene.eyeTime;o.settings=gScene.settings;
    return o;
}
float hash(float2 p){return frac(sin(dot(p,float2(127.1,311.7)))*43758.5453);}
float noise(float2 p){float2 a=floor(p),f=frac(p);f=f*f*(3-2*f);return lerp(lerp(hash(a),hash(a+float2(1,0)),f.x),lerp(hash(a+float2(0,1)),hash(a+1),f.x),f.y);}
float puddle(float2 p,float4 ellipse)
{
    float2 q=(p-ellipse.xy)/ellipse.zw;
    return 1-smoothstep(.64,1,dot(q,q)+noise(p*3)*.18);
}
float3 skyReflection(float3 d)
{
    float3 sun=normalize(float3(.916,.225,.331));float mu=max(dot(d,sun),0);
    float3 horizon=lerp(float3(.22,.29,.32),float3(.72,.37,.15),pow(saturate(dot(normalize(d.xz),normalize(sun.xz))),7));
    return lerp(horizon,float3(.10,.19,.27),saturate(d.y*2))+float3(1,.55,.2)*pow(mu,180)*2;
}
float shadowVisibility(VertexOutput i,float ndotl)
{
    if(i.settings.z<.5)return 1;
    float3 p=i.lightPosition.xyz/i.lightPosition.w;float2 uv=p.xy*.5+.5;
    uv.y=lerp(uv.y,1-uv.y,i.settings.w);
    if(any(uv<0)||any(uv>1)||p.z<0||p.z>1)return 1;
    float result=0;float bias=i.settings.y*(1.2+2*(1-ndotl));
    for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){
        float2 value=shadowDepthRG16.Sample(shadowNearest,uv+float2(x,y)*i.settings.x).rg;
        float depth=(value.r*65280+value.g*255)/65535;
        result+=p.z-bias<=depth?1:0;
    }
    return result/9;
}
[shader("fragment")]
float4 fragmentMain(VertexOutput i):SV_Target
{
    float3 n=normalize(i.normal),v=normalize(i.eyeTime.xyz-i.world);
    if(dot(n,v)<0)n=-n;
    float3 l=normalize(float3(.916,.225,.331));
    float ground=step(1.5,i.color.a)*(1-step(2.5,i.color.a));
    float water=step(3.5,i.color.a),emission=step(2.5,i.color.a)*(1-step(3.5,i.color.a));
    float wet=0;
    if(ground>.5&&n.y>.5){
        float2 p=i.world.xz;
        wet=max(max(puddle(p,float4(-30.5,6.6,2.6,1.7)),puddle(p,float4(-19.5,5.2,7.5,1.5))),max(puddle(p,float4(-11.5,7,5,1.2)),puddle(p,float4(5.6,4.7,3.3,1.35))));
        wet=max(wet,max(max(puddle(p,float4(-13,-1.3,4.6,1.5)),puddle(p,float4(1,-1.6,3.4,1.4))),max(puddle(p,float4(23.5,6.9,3.2,2)),puddle(p,float4(23.2,-7.6,3.4,1.8)))));
        wet=max(wet,max(puddle(p,float4(23.5,22.5,3,2)),puddle(p,float4(-3.5,-8.2,4.4,1.6))));
    }
    wet=max(wet,water);
    float grain=noise(i.world.xz*90+i.world.yy*11),broad=noise(i.world.xz*.7+i.world.yy*.5);
    float3 albedo=i.color.rgb*(.72+.22*grain+.16*broad);
    if(ground>.5){float2 seams=abs(frac(i.world.xz/4)-.5);float seam=1-smoothstep(.001,.006,min(seams.x,seams.y));albedo*=1-seam*.35;}
    albedo*=1-wet*.30;
    float t=i.eyeTime.w;float ripple=sin(i.world.x*4+t*2)*sin(i.world.z*3-t*1.4);
    if(wet>.3)n=normalize(n+float3(ripple*.018,0,cos(i.world.z*5+t*2)*.018)*wet);
    float ndotl=saturate(dot(n,l)),visibility=shadowVisibility(i,ndotl),hemi=saturate(n.y*.5+.5);
    float3 ambient=lerp(float3(.075,.10,.12),float3(.24,.30,.32),hemi);
    float3 color=albedo*(ambient+float3(1.75,.94,.40)*ndotl*visibility);
    float3 h=normalize(v+l);float rough=lerp(.45,.10,wet);
    float exponent=2/(rough*rough)-2;
    float spec=pow(saturate(dot(n,h)),exponent)*lerp(.10,.7,wet)*visibility;
    float fresnel=.035+.965*pow(1-saturate(dot(n,v)),5);
    color+=float3(1.6,.87,.36)*spec;
    color=lerp(color,skyReflection(reflect(-v,n))*(.7+.3*visibility),wet*saturate(fresnel*.85+.08));
    if(water>.5)color=lerp(float3(.025,.075,.09),skyReflection(reflect(-v,n)),saturate(fresnel+.25))+spec*float3(1.4,.75,.25);
    color+=albedo*emission*3.5;
    float distance=length(i.eyeTime.xyz-i.world),fog=(1-exp(-distance*.010))*i.settings.z;
    color=lerp(color,float3(.32,.36,.37),fog);
    // Fitted filmic curve, applied once to the linear lighting result.
    color=saturate((color*(2.51*color+.03))/(color*(2.43*color+.59)+.14));
    return float4(pow(color,float3(.454545)),1);
}
