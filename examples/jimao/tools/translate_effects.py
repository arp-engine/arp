"""Translate original effect source strings captured from the unchanged CPU factories.
The input contains code and uniform metadata only, never generated meshes or pixels.
"""
import json,re
from pathlib import Path
from translate_procedural import translate
ROOT=Path(__file__).resolve().parents[3]

def clean(s):
 s=re.sub(r'uniform\s+[^;]+;|varying\s+[^;]+;|attribute\s+[^;]+;','',s)
 s=re.sub(r'^\s*#include <(?:tonemapping_fragment|colorspace_fragment)>\s*$','',s,flags=re.M)
 return translate(s).replace('atan(', 'atan2(').replace('fwidth(', 'sourceWidth(')

def method(s,name):
 return clean(s).replace('void main()',f'[mutating] void {name}()')

def main():
 effects=json.loads((ROOT/'build/jimao-replica-assessment/effects-source.json').read_text())
 head=(ROOT/'shaders/examples/jimao_source.slang').read_text(encoding='utf-8').split('struct VertexInput')[0]
 # Keep the exact 256-byte matrix and descriptor ABI shared with source geometry.
 head=head[:head.index('#define map')]
 head+='''struct SourceEffectUniforms
{
    float4x4 view;
    float4 values[40];
};
[[vk::binding(6,0)]] ConstantBuffer<SourceEffectUniforms> gEffect;
#define viewMatrix gEffect.view
#define cameraPosition gSource.eyeTime.xyz
#define uTime gSource.eyeTime.w
#define uSunDir gEffect.values[6].xyz
#define uSunCol gEffect.values[1].xyz
#define uAmb gEffect.values[2].xyz
#define uSun gEffect.values[0].xyz
#define uBright gEffect.values[3].x
#define uZen gEffect.values[4].xyz
#define uHor gEffect.values[5].xyz
#define uSeed gEffect.values[3].x
#define uInt gEffect.values[3].y
#define uHeat gEffect.values[3].z
#define uJet gEffect.values[3].w
#define uRain gEffect.values[3].x
#define uPix gEffect.values[3].y
#define uDrip gEffect.values[3].z
#define uVel gEffect.values[4].xyz
#define uBox gEffect.values[5].xyz
#define uBoxMin gEffect.values
#define uAtlas gEffect.values[3].xy
#define uPx gEffect.values[3].z
#define uMaskRect gEffect.values[4].xyz
#define uMask texMap
#define uTex texMap
#define uSoft gEffect.values[3].w
#define uAmbLo gEffect.values[1].xyz
#define uAmbHi gEffect.values[2].xyz
#define uColor gEffect.values[0].xyz
#define uGain gEffect.values[3].x
float glslMod(float x,float y){return x-y*floor(x/y);}
float3 glslMod(float3 x,float3 y){return x-y*floor(x/y);}
struct VertexInput{float4 p:TEXCOORD0;float4 a:TEXCOORD1;float4 b:TEXCOORD2;float4 c:TEXCOORD3;float4 d:TEXCOORD4;float4 e:TEXCOORD5;};
struct VertexOutput{float4 position:SV_Position;float2 uv:TEXCOORD0;float4 color:COLOR0;float3 off:TEXCOORD1;float3 toCam:TEXCOORD2;float3 info:TEXCOORD3;float4 tangent:TEXCOORD4;float3 bitangent:TEXCOORD5;float3 world:TEXCOORD6;float3 normal:TEXCOORD7;float3 right:TEXCOORD8;float3 up:TEXCOORD9;};
struct EffectAlgorithm {
float3 position;float2 uv;float4 aSeed,aPos,aAxis,aCol,aMisc;
float4 gl_Position,gl_FragColor,gl_FragCoord;
float2 vUv;float4 vCol;float vA,vLife,vSoftD,vType,vTeye;
float3 vView,vFwd,vRight,vUp,vWPos,vWN,vOff,vToCam,vInfo,vT,vB,vN,vV;
'''
 # Shared roof/box tests: array slots are explicit uniform bindings, not inferred bounds.
 head+='''bool wInside(float3 p){for(int j=0;j<4;j++)if(all(p>gEffect.values[8+j].xyz)&&all(p<gEffect.values[12+j].xyz))return true;return false;}
bool wSky(float3 p){for(int j=0;j<8;j++)if(abs(p.x-gEffect.values[16+j].x)<gEffect.values[16+j].z&&abs(p.z-gEffect.values[16+j].y)<gEffect.values[16+j].w)return true;return false;}
float wPhase(float c){float g=.72;return (1-g*g)/(12.566*pow(1+g*g-2*g*c,1.5));}
'''
 for ix,name in [(2,'rain'),(3,'splash')]:
  s=effects[ix]['vertex'];s=s[s.index('void main()'):]
  if ix==3:
   h=effects[ix]['vertex'];s=h[h.index('vec2 sHash'):h.index('void main()')]+s
  s=method(s,name+'Vertex').replace('vCol =','vCol.rgb =')
  s=s.replace('projectionMatrix * viewMatrix * float4(wp, 1.0)','mul(gSource.viewProjection, float4(wp, 1.0))')
  head+=s+'\n'
  head+=method(effects[ix]['fragment'],name+'Fragment').replace('float4(vCol,','float4(vCol.rgb,')+'\n'
 s=method(effects[4]['vertex'],'particleVertex')
 s=s.replace('float3(viewMatrix[0][0], viewMatrix[1][0], viewMatrix[2][0])','viewMatrix[0].xyz')
 s=s.replace('float3(viewMatrix[0][1], viewMatrix[1][1], viewMatrix[2][1])','viewMatrix[1].xyz')
 s=s.replace('viewMatrix * float4(center + off, 1.0)','mul(viewMatrix,float4(center + off, 1.0))')
 s=s.replace('projectionMatrix * mv','mul(gSource.viewProjection,float4(center+off,1))')
 head+=s+'\n'
 for ix,name in [(0,'lens'),(1,'muzzle'),(4,'lit'),(5,'add'),(6,'eye')]:
  s=effects[ix]['fragment']
  # The source disables soft depth without a live renderer depth texture; preserve that exact contract.
  if ix in (4,5):
   a=s.index('float softFade()');z=s.index('\n}',a)+2;s=s[:a]+s[z:];s=s.replace('softFade()','1.0')
  s=method(s,name+'Fragment')
  if ix==6:s=s.replace('vT','vTeye')
  head+=s+'\n'
 head+='''};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){
EffectAlgorithm a=(EffectAlgorithm)0;a.position=i.p.xyz;a.uv=float2(i.p.w,i.e.w);a.aSeed=i.a;a.aPos=i.a;a.aAxis=i.b;a.aCol=i.c;a.aMisc=i.d;
int kind=int(gSource.mode.x)-7;
if(kind==2)a.rainVertex();else if(kind==3)a.splashVertex();else if(kind==4||kind==5)a.particleVertex();
else {a.gl_Position=mul(gSource.viewProjection,float4(i.p.xyz,1));a.vUv=a.uv;a.vType=i.d.x;
a.vView=i.p.xyz-cameraPosition;a.vWPos=i.p.xyz;a.vWN=i.e.xyz;a.vRight=i.a.xyz;a.vUp=i.b.xyz;a.vFwd=-normalize(cross(i.a.xyz,i.b.xyz));
a.vN=i.e.xyz;a.vV=cameraPosition-i.p.xyz;a.vTeye=1-a.uv.y;}
VertexOutput o;o.position=a.gl_Position;o.uv=a.vUv;o.color=(kind==2||kind==3)?float4(a.vCol.rgb,a.vA):a.vCol;
o.off=a.vOff;o.toCam=a.vToCam;o.info=(kind==2||kind==3)?float3(a.vLife,0,0):a.vInfo;o.tangent=float4(a.vT,a.vSoftD);o.bitangent=a.vB;
o.world=a.vWPos;o.normal=a.vWN;o.right=a.vRight;o.up=a.vUp;return o;
}
[shader("fragment")] float4 fragmentMain(VertexOutput i):SV_Target {
EffectAlgorithm a=(EffectAlgorithm)0;a.gl_FragCoord=i.position;a.vUv=i.uv;a.vCol=i.color;a.vA=i.color.a;a.vLife=i.info.x;
a.vOff=i.off;a.vToCam=i.toCam;a.vInfo=i.info;a.vT=i.tangent.xyz;a.vSoftD=i.tangent.w;a.vB=i.bitangent;
a.vWPos=i.world;a.vWN=i.normal;a.vView=i.world-cameraPosition;a.vRight=i.right;a.vUp=i.up;a.vFwd=-normalize(cross(i.right,i.up));a.vType=i.info.x;
a.vN=i.normal;a.vV=cameraPosition-i.world;a.vTeye=1-i.uv.y;
int kind=int(gSource.mode.x)-7;
if(kind==0)a.lensFragment();else if(kind==1)a.muzzleFragment();else if(kind==2)a.rainFragment();else if(kind==3)a.splashFragment();else if(kind==4)a.litFragment();else if(kind==5)a.addFragment();else a.eyeFragment();
return a.gl_FragColor;
}
'''
 # Preserve muzzle type and eye normal through the shared interpolators.
 head=head.replace('o.world=a.vWPos;', 'if(kind==1)o.info.x=a.vType;o.world=a.vWPos;')
 # Source effect geometry is already CPU-skinned, as the original skinning include specifies.
 (ROOT/'shaders/examples/jimao_source_effect.slang').write_text(head,encoding='utf-8')
if __name__=='__main__':main()
