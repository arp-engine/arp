"""Translate the original SALTLINE post passes to one Slang module with an explicit pass ABI."""
import re,json
from pathlib import Path
from translate_procedural import translate
ROOT=Path(__file__).resolve().parents[3]

def clean(s):
 s=re.sub(r'precision [^;]+;|uniform [^;]+;|varying [^;]+;','',s)
 s=translate(s).replace('ivec2','int2').replace('mat3','float3x3').replace('mat2','float2x2').replace('atan(', 'atan2(')
 # Every GLSL matrix constructor is column-first. Slang matrices remain logical row-first.
 pattern=r'float3x3\((float3\([^)]*\),\s*float3\([^)]*\),\s*float3\([^)]*\))\)'
 s=re.sub(pattern,r'transpose(float3x3(\1))',s)
 s=s.replace('inset * (SL_SRGB_TO_REC2020 * color)','mul(inset,mul(SL_SRGB_TO_REC2020,color))')
 s=s.replace('outset * color','mul(outset,color)').replace('SL_REC2020_TO_SRGB * color','mul(SL_REC2020_TO_SRGB,color)')
 s=s.replace('outM * slRRTODT(inM * (c * 1.3))','mul(outM,slRRTODT(mul(inM,c*1.3)))')
 s=s.replace('uShadowMatrix * float4(p, 1.0)','mul(uShadowMatrix,float4(p,1))')
 s=s.replace('normalize(float3x3(uCamWorld) * vd)','normalize(mul((float3x3)uCamWorld,vd))')
 s=s.replace('uInvViewProj * float4(vUv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0)','mul(uInvViewProj,float4(vUv*2-1,d*2-1,1))').replace('uPrevViewProj * wp','mul(uPrevViewProj,wp)')
 s=s.replace('float2x2(1.6, 1.2, -1.2, 1.6) * p','mul(float2x2(1.6,-1.2,1.2,1.6),p)')
 return s

def main():
 data=json.loads((ROOT/'build/jimao-replica-assessment/procedural-source.json').read_text());post=data['post']
 header='''// Original SALTLINE_POST algorithms. PostPassABI/1, UVs retain the source bottom-left convention.
struct JimaoSourcePostPushConstants
{
    float4 settings;
    float4 dimensions;
    float4 direction;
    float4 options;
};
struct JimaoPostFrame
{
    float4x4 shadow;
    float4x4 cameraWorld;
    float4 parameters[16];
    float4x4 inverseViewProjection;
    float4x4 previousViewProjection;
};
[[vk::push_constant]] JimaoSourcePostPushConstants gPost;
[[vk::binding(0,0)]] Texture2D<float4> t0;
[[vk::binding(1,0)]] Texture2D<float4> t1;
[[vk::binding(2,0)]] DepthTexture2D t2;
[[vk::binding(3,0)]] Texture2D<float4> t3;
[[vk::binding(4,0)]] Texture2D<float4> t4;
[[vk::binding(5,0)]] Texture2D<float4> t5;
[[vk::binding(6,0)]] Texture2D<float4> t6;
[[vk::binding(7,0)]] Texture2D<float4> t7;
[[vk::binding(8,0)]] SamplerState clampLinear;
[[vk::binding(9,0)]] ConstantBuffer<JimaoPostFrame> gFrame;
float4 texture2D(Texture2D<float4> t,float2 uv){return t.SampleLevel(clampLinear,float2(uv.x,1-uv.y),0);}
float4 texture2D(DepthTexture2D t,float2 uv){uint w,h;t.GetDimensions(w,h);int2 p=clamp(int2(uv*float2(w,h)),int2(0),int2(w-1,h-1));return float4(t.Load(int3(p.x,int(h)-1-p.y,0)));}
int2 textureSize(DepthTexture2D t,int lod){uint w,h;t.GetDimensions(w,h);return int2(w,h);}
float4 texelFetch(DepthTexture2D t,int2 p,int lod){uint w,h;t.GetDimensions(w,h);return float4(t.Load(int3(p.x,int(h)-1-p.y,0)));}
#define tSrc t0
#define tColor t0
#define tScene t0
#define tLow t0
#define tHigh t1
#define tPrev t0
#define tLum t1
#define tDepth t2
#define tDepthHalf t3
#define tAO t4
#define tVol t5
#define tBloom t1
#define tBlur t3
#define tStreak t4
#define tDirt t5
#define tAdapt t6
#define tNoise t7
#define tShadow t7
#define uTexel gPost.dimensions.xy
#define uHalfRes gPost.dimensions.zw
#define uDir gPost.direction.xy
#define uHasShadow gPost.direction.z
#define uShutter gFrame.parameters[14].x
#define uRes gFrame.parameters[14].yz
#define uInvViewProj gFrame.inverseViewProjection
#define uPrevViewProj gFrame.previousViewProjection
#define uFirst gPost.settings.y
#define BLUR_TOL gPost.settings.z
#define uMix gPost.settings.w
#define uRadius gPost.options.x
#define uIntensity gPost.options.y
#define uAoStrength gPost.options.z
#define uThreshold gPost.options.w
#define uNear gFrame.parameters[1].z
#define uFar gFrame.parameters[1].w
#define uTanHalf gFrame.parameters[1].xy
#define uExposure gFrame.parameters[2].x
#define uKey gFrame.parameters[2].y
#define uMinE gFrame.parameters[2].z
#define uMaxE gFrame.parameters[2].w
#define uAuto gFrame.parameters[3].x
#define uRate gFrame.parameters[3].y
#define uVisRate gFrame.parameters[3].z
#define uAspect gFrame.parameters[3].w
#define uSunUv gFrame.parameters[4].xy
#define uSunOn gFrame.parameters[4].z
#define uFlash gFrame.parameters[4].w
#define uSunRad gFrame.parameters[5].xyz
#define uThunder gFrame.parameters[5].w
#define uAmb gFrame.parameters[6].xyz
#define uFade gFrame.parameters[6].w
#define uBoxMin gFrame.parameters[7].xyz
#define uBoxDust gFrame.parameters[7].w
#define uBoxMax gFrame.parameters[8].xyz
#define uDamage gFrame.parameters[9].x
#define uLowHealth gFrame.parameters[9].y
#define uAds gFrame.parameters[9].z
#define uSaturation gFrame.parameters[9].w
#define uBloom gFrame.parameters[10].x
#define uDirt gFrame.parameters[10].y
#define uStreak gFrame.parameters[10].z
#define uFlare gFrame.parameters[10].w
#define uCA gFrame.parameters[11].x
#define uVignette gFrame.parameters[11].y
#define uGrain gFrame.parameters[11].z
#define uSharpen gFrame.parameters[11].w
#define uAgxMix gFrame.parameters[12].x
#define uAoOn gFrame.parameters[12].y
#define uVolOn gFrame.parameters[12].z
#define uFxaa gFrame.parameters[12].w
#define uTime gFrame.parameters[0].w
#define uCamPos gFrame.parameters[0].xyz
#define uCamWorld gFrame.cameraWorld
#define uShadowMatrix gFrame.shadow
#define AO_TAPS int(gFrame.parameters[13].y)
#define VOL_STEPS int(gFrame.parameters[13].x)
#define LOOK_POWER 1.18
#define LOOK_SAT 1.22
static const float uMaxDist=170,uSigma=.0034,uFarZ=900,uFarHaze=.42,uFlicker=0;
'''
 for key in ('uSunDir','uSunCol','uZen','uHor','uHorAway'):
  u=data['sky']['uniforms'][key];fields=('r','g','b') if 'r'in u else ('x','y','z');header+='static const float3 '+key+'=float3('+','.join(str(u[k]) for k in fields)+');\n'
 header+='struct PostAlgorithm{float2 vUv;float4 gl_FragCoord,gl_FragColor;\n'+clean(post['common'])+'\n'+clean(post['exposure'])+'\n'
 kinds=['depth','ao','volume','blur','composite','down','up','streak','adapt','dirt','grade','final','motion']
 for kind in kinds:
  s=post[kind];s=s.replace(post['common'],'').replace(post['exposure'],'')
  if kind=='volume':
   # source Ng redeclares the sky constants as uniforms; clean removes those declarations.
   s=s.replace('float d = dot(texture2D(tShadow, sc.xy), vec4(0.99609375, 0.99609375 / 256.0, 0.99609375 / 65536.0, 1.0 / 16777216.0));','vec2 packed = texture2D(tShadow, sc.xy).rg; float d=(packed.x*65280.0+packed.y*255.0)/65535.0;')
  s=clean(s).replace('void main()',f'[mutating] void run_{kind}()')
  # Source shadow matrix is texture-space; the adapter supplies precisely that mapping.
  header+=s+'\n'
 header+='''};
struct VertexInput{float2 corner:TEXCOORD0;};
struct VertexOutput{float4 position:SV_Position;float2 uv:TEXCOORD0;};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){VertexOutput o;o.position=float4(i.corner*2-1,0,1);o.uv=i.corner;return o;}
[shader("fragment")] float4 fragmentMain(VertexOutput i):SV_Target{PostAlgorithm a=(PostAlgorithm)0;a.vUv=i.uv;a.gl_FragCoord=float4(i.position.x,1.0/gPost.dimensions.y-i.position.y,i.position.zw);int kind=int(gPost.settings.x);
'''
 for i,kind in enumerate(kinds):header+=('if' if i==0 else 'else if')+f'(kind=={i})a.run_{kind}();\n'
 header+='return a.gl_FragColor;}\n'
 (ROOT/'shaders/examples/jimao_source_post.slang').write_text(header,encoding='utf-8')
if __name__=='__main__':main()
