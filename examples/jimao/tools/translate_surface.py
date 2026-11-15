"""Source shader algorithms adapted to the ARP vertex/material contract."""
import json
import re
from pathlib import Path
from translate_procedural import translate
from translate_environment import cube_uv

ROOT = Path(__file__).resolve().parents[3]


def conditionals(text):
    conditions = {'SL_TRIPLANAR':'gSource.mode.y > 0', 'SL_FX':'gSource.mode.w > .5',
                  'SL_ACUT':'gSource.surface.z > 0', 'FLAT_SHADED':'false',
                  'DOUBLE_SIDED':'true', 'USE_NORMALMAP_TANGENTSPACE':'true'}
    lines=[]
    for line in text.splitlines():
        stripped=line.strip()
        if stripped.startswith('#ifdef '):line='if('+conditions[stripped[7:]]+') {'
        elif stripped.startswith('#ifndef '):line='if(!('+conditions[stripped[8:]]+')) {'
        elif stripped.startswith('#if SL_TINT == '):line='if(int(gSource.mode.z)=='+stripped.split()[-1]+') {'
        elif stripped.startswith('#elif SL_TINT == '):line='} else if(int(gSource.mode.z)=='+stripped.split()[-1]+') {'
        elif stripped.startswith('#elif defined( USE_NORMALMAP_TANGENTSPACE )'):line='} else {'
        elif stripped.startswith('#if defined( USE_NORMALMAP_TANGENTSPACE )'):line='if(gSource.mode.y<=0) {'
        elif stripped=='#else':line='} else {'
        elif stripped=='#endif':line='}'
        elif stripped.startswith('#'):raise ValueError('Unmapped source conditional: '+stripped)
        lines.append(line)
    return '\n'.join(lines)


def strip_uniforms(text):
    text=re.sub(r'uniform [^;]+;', '', text)
    return re.sub(r'varying [^;]+;', '', text)


def main():
    data=json.loads((ROOT/'build/jimao-replica-assessment/procedural-source.json').read_text())
    chunks=data['chunks']
    common=re.sub(r'^\s*#.*$', '', translate(strip_uniforms(chunks['material'])), flags=re.M)
    common=common.replace('sampler2D','Texture2D<float4>')
    albedo=conditionals(translate(chunks['map'])).replace('float4 sampledDiffuseColor =','sampledDiffuseColor =')
    albedo=albedo.replace('float3 slVN =','slVN =')
    albedo=albedo.replace('inverseTransformDirection(slVN, viewMatrix)','slVN')
    rough=conditionals(translate(chunks['roughness'])).replace('float roughnessFactor =','roughnessFactor =')
    metal=translate(chunks['metalness']).replace('float metalnessFactor =','metalnessFactor =')
    normal=conditionals(translate(chunks['normal']))
    ground=translate(strip_uniforms(chunks['apronCommon'])).replace('sampler2D','Texture2D<float4>')
    ground=ground.replace('float gRough; float2 gNxz; float gPuddle; float gWet; float gFilm; float gSoak;','')
    sea=translate(chunks['seaMap'])
    weapon=translate(strip_uniforms(chunks['weaponCommon']))
    # Position derivatives are in world space throughout this boundary.
    weapon=weapon.replace('ddx(-vViewPosition)','ddx(vGWorld)').replace('ddy(-vViewPosition)','ddy(vGWorld)')
    shadow=data['softShadow']
    shadow=shadow[shadow.index('float slIGN'):shadow.index('vec2 cubeToUV')]
    shadow=translate(shadow).replace('sampler2D','Texture2D<float4>')
    shadow=shadow.replace('vec4 shadowCoord )','vec4 shadowCoord )')
    shadow=shadow.replace('float4 shadowCoord )','float4 shadowCoord, float2 fragmentCoord )')
    shadow=shadow.replace('gl_FragCoord.xy','fragmentCoord').replace('SL_FRUSTUM','gLighting.values[0].xy').replace('SL_DEPTH','gLighting.values[0].z')
    shadow=shadow.replace('unpackRGBAToDepth( texture2D( shadowMap, sc.xy + o ) )','sourceShadowDepth(sc.xy+o)')
    # Source qy compiles 16 taps, while its low quality contract uses 10.
    shadow=shadow.replace('i < 16','i < int(gLighting.values[0].w)').replace('i, 16,','i, int(gLighting.values[0].w),').replace('float( 16 )','gLighting.values[0].w')
    header='''// SourceSceneBridge/1. Original procedural material, wet-ground and PAC9 algorithms.
struct JimaoSourcePushConstants
{
    float4x4 viewProjection;
    float4x4 lightViewProjection;
    float4 eyeTime;
    float4 baseColor;
    float4 surface;
    float4 uvTransform;
    float4 wetParameters;
    float4 macroParameters;
    float4 mode;
    float4 state;
};
[[vk::push_constant]] JimaoSourcePushConstants gSource;
[[vk::binding(0,0)]] Texture2D<float4> texMap;
[[vk::binding(1,0)]] Texture2D<float4> texORM;
[[vk::binding(2,0)]] Texture2D<float4> texNormal;
[[vk::binding(3,0)]] Texture2D<float4> texExtra;
[[vk::binding(4,0)]] Texture2D<float4> shadowDepthRG16;
[[vk::binding(5,0)]] SamplerState repeatLinear;
struct JimaoSourceLighting {float4 values[16];};
struct JimaoSourceMaterial {float4 emissionEnvironment;float4 sampling[4];};
[[vk::binding(6,0)]] ConstantBuffer<JimaoSourceLighting> gLighting;
[[vk::binding(7,0)]] Texture2D<float4> environmentAtlas;
[[vk::binding(8,0)]] SamplerState clampLinear;
[[vk::binding(9,0)]] ConstantBuffer<JimaoSourceMaterial> gMaterial;
[[vk::binding(10,0)]] Texture2D<float4> interiorAtlas;
struct JimaoSourceReflection {
    float4x4 matrix;
    float4 settings;
    float4 dimensions;
};
[[vk::binding(11,0)]] Texture2D<float4> planarAtlas;
[[vk::binding(12,0)]] ConstantBuffer<JimaoSourceReflection> gReflection;
float4 sourceMip(Texture2D<float4> t,float2 uv,float4 info,int level){
float2 size=max(floor(info.xy/exp2(float(level))),1);float top=0;
for(int j=0;j<level;j++)top+=max(floor(info.y/exp2(float(j))),1)+2;
float2 coordinate=(float2(1,top+1)+uv*size)/float2(info.x+2,info.z);
return t.SampleLevel(clampLinear,coordinate,0);}
float4 sourceSampleLod(Texture2D<float4> t,int slot,float2 uv,float lod){
float4 info=gMaterial.sampling[slot];
if(info.z==0)return info.w>.5?t.SampleLevel(repeatLinear,uv,lod):t.SampleLevel(clampLinear,uv,lod);
lod=clamp(lod,0,floor(log2(max(info.x,info.y))));float2 wrapped=info.w>.5?frac(uv):saturate(uv);
int lo=int(floor(lod)),hi=min(lo+1,int(floor(log2(max(info.x,info.y)))));
return lerp(sourceMip(t,wrapped,info,lo),sourceMip(t,wrapped,info,hi),frac(lod));}
float4 sourceSample(Texture2D<float4> t,int slot,float2 uv){
float4 info=gMaterial.sampling[slot];
if(info.z==0)return info.w>.5?t.Sample(repeatLinear,uv):t.Sample(clampLinear,uv);
float2 dx=ddx(uv)*info.xy,dy=ddy(uv)*info.xy;
float lod=clamp(.5*log2(max(max(dot(dx,dx),dot(dy,dy)),1e-20)),0,floor(log2(max(info.x,info.y))));
float2 wrapped=info.w>.5?frac(uv):saturate(uv);int lo=int(floor(lod)),hi=min(lo+1,int(floor(log2(max(info.x,info.y)))));
return lerp(sourceMip(t,wrapped,info,lo),sourceMip(t,wrapped,info,hi),frac(lod));}
float4 texture2D(Texture2D<float4> t,float2 uv){return t.Sample(repeatLinear,uv);}
float4 environmentTexture(Texture2D<float4> t,float2 uv){return t.SampleLevel(clampLinear,float2(uv.x,1-uv.y),0);}
float4 textureLod(Texture2D<float4> t,float2 uv,float lod){return t.SampleLevel(repeatLinear,uv,lod);}
float sourceWidth(float v){return abs(ddx(v))+abs(ddy(v));}
float3 planarMipSample(float2 uv,int level){float2 size=max(floor(gReflection.dimensions.xy/exp2(float(level))),1);float top=0;
for(int j=0;j<level;j++)top+=max(floor(gReflection.dimensions.y/exp2(float(j))),1)+2;
float2 coordinate=float2(1+uv.x*size.x,top+1+(1-uv.y)*size.y)/gReflection.dimensions.zw;
return planarAtlas.SampleLevel(clampLinear,coordinate,0).rgb;}
float4 planarSample(float2 uv,float lod){int maxLevel=int(floor(log2(max(gReflection.dimensions.x,gReflection.dimensions.y))));float l=clamp(lod,0,float(maxLevel));int a=int(floor(l)),b=min(a+1,maxLevel);return float4(lerp(planarMipSample(uv,a),planarMipSample(uv,b),frac(l)),1);}
float2 sourceWidth(float2 v){return abs(ddx(v))+abs(ddy(v));}
float3 sourceWidth(float3 v){return abs(ddx(v))+abs(ddy(v));}
#define map texMap
#define roughnessMap texORM
#define normalMap texNormal
#define roughness gSource.surface.x
#define metalness gSource.surface.y
#define normalScale float2(gSource.state.z)
#define uSlWet gSource.state.x
#define uSlWetP gSource.wetParameters
#define uSlMacro gSource.macroParameters
#define uSlUv float3(1,1,gSource.mode.y)
#define uSlX float2(gSource.state.y,0)
#define uMask texMap
#define uMarks texORM
#define uDetail texNormal
#define uDetailN texExtra
#define uMaskRect gSource.uvTransform.xyz
#define uMarkRes gSource.uvTransform.w
#define uMaskRes gSource.state.z
#define uMarkRect gSource.macroParameters
#define uTime gSource.eyeTime.w
#define uWetG gSource.state.x
#define uRain gSource.state.y
#define uKind (gSource.mode.x-4)
struct VertexInput {
 float3 position:TEXCOORD0;float3 normal:TEXCOORD1;float2 uv:TEXCOORD2;float4 color:TEXCOORD3;
 float3 localPosition:TEXCOORD4;float3 localNormal:TEXCOORD5;float3 axisX:TEXCOORD6;float3 axisY:TEXCOORD7;
};
struct VertexOutput {
 float4 position:SV_Position;float3 world:TEXCOORD0;float3 normal:TEXCOORD1;float2 uv:TEXCOORD2;float4 color:COLOR0;
 float3 localPosition:TEXCOORD3;float3 localNormal:TEXCOORD4;float3 axisX:TEXCOORD5;float3 axisY:TEXCOORD6;
 float4 lightPosition:TEXCOORD7;
 float seaAmplitude:TEXCOORD8;
};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){
 VertexOutput o;float3 sdisp=0;float3 swp=i.position;
 float seaAmplitude=1-smoothstep(50.0,220.0,distance(swp.xz,float2(30,0)));
 SEA_VERTEX
 float3 world=i.position+sdisp*seaAmplitude;o.seaAmplitude=seaAmplitude;
 o.position=mul(gSource.viewProjection,float4(world,1));o.world=swp;o.normal=i.normal;o.uv=i.uv;o.color=i.color;
 o.localPosition=i.localPosition;o.localNormal=i.localNormal;o.axisX=i.axisX;o.axisY=i.axisY;
 o.lightPosition=mul(gSource.lightViewProjection,float4(world+i.normal*.02,1));return o;
}
struct SourceAlgorithm {
float3 vSlPos,vSlONrm,vSlAx,vSlAy,vNormal,vViewPosition,vGWorld,cameraPosition,vObjP,vWNrm,vONrm;
float2 vMapUv;float4 gl_FragCoord;bool gl_FrontFacing;float faceDirection;
float3 diffuse,normal;float4 diffuseColor;float3x3 tbn;float roughnessFactor,metalnessFactor;
float gRough;float2 gNxz;float gPuddle,gWet,gFilm,gSoak,gOcc,gSDist,gSpark,vSAmp;
'''
    header=header.replace('SEA_VERTEX','if(abs(gSource.mode.x-3)<.1){'+translate(chunks['seaVertex'])+'}')
    cube=cube_uv(data).replace('texture2D( envMap, uv )','environmentTexture( envMap, uv )')
    cube=re.sub(r'\broughness\b','cubeRoughness',cube)
    helpers='\n#define CUBEUV_MAX_MIP 8.0\n#define CUBEUV_TEXEL_WIDTH (1.0/768.0)\n#define CUBEUV_TEXEL_HEIGHT (1.0/1024.0)\n'+cube
    interiorCube=cube
    for name in ['getFace','getUV','bilinearCubeUV','roughnessToMip','textureCubeUV']:
        interiorCube=re.sub(r'\b'+name+r'\b','interior_'+name,interiorCube)
    helpers+='\n#undef CUBEUV_MAX_MIP\n#undef CUBEUV_TEXEL_WIDTH\n#undef CUBEUV_TEXEL_HEIGHT\n#define CUBEUV_MAX_MIP 7.0\n#define CUBEUV_TEXEL_WIDTH (1.0/384.0)\n#define CUBEUV_TEXEL_HEIGHT (1.0/512.0)\n'+interiorCube
    helpers+='''float sourceShadowDepth(float2 uv){uint w,h;shadowDepthRG16.GetDimensions(w,h);int2 p=clamp(int2(float2(uv.x,1-uv.y)*float2(w,h)),int2(0),int2(w-1,h-1));float2 d=shadowDepthRG16.Load(int3(p,0)).rg;return (d.x*65280+d.y*255)/65535;}\n'''+shadow
    header=header.replace('struct VertexInput {',helpers+'\nstruct VertexInput {')
    body=header+common+'\n'+ground+'\n'+weapon+'\n'
    body+='[mutating] void materialSurface(){float4 sampledDiffuseColor;float3 slVN;\n'+albedo+'\n'+rough+'\n'+metal+'\n'+normal+'}\n'
    body+='[mutating] void apronSurface(){\n'+translate(chunks['apronMap'])+'\nroughnessFactor=gRough;metalnessFactor=0;normal=normalize(float3(-gNxz.x,1,-gNxz.y));}\n'
    body+='[mutating] void seaSurface(){\n'+sea+'\nroughnessFactor=gRough;metalnessFactor=0;normal=normalize(float3(-gNxz.x,1,-gNxz.y));}\n'
    body+='[mutating] void weaponSurface(){\n'+translate(chunks['weaponRoughness'])+'\n'+translate(chunks['weaponNormal'])+'}\n'
    reflection=translate(chunks['apronReflection']).replace('uReflMatrix * float4(vGWorld.x, 0.0, vGWorld.z, 1.0)','mul(gReflection.matrix,float4(vGWorld.x,0,vGWorld.z,1))')
    reflection=reflection.replace('material.roughness','roughnessFactor').replace('uReflScale','gReflection.settings.xy').replace('uReflLod','gReflection.settings.z').replace('uReflOn','gReflection.settings.w')
    reflection=reflection.replace('textureLod(uRefl,','planarSample(')
    body+='[mutating] void planarReflection(inout float3 radiance){\n'+reflection+'\n}\n};\n'
    body+='''float3 displayColor(float3 color){color=max(color,0);color=saturate((color*(2.51*color+.03))/(color*(2.43*color+.59)+.14));return pow(color,float3(1/2.2));}
float shadowVisibility(float4 light,float2 pixel){float3 p=light.xyz/light.w;uint w,h;shadowDepthRG16.GetDimensions(w,h);
return getShadow(shadowDepthRG16,float2(w,h),1,-.00012,1,float4(p.xy*.5+.5,p.z,1),pixel);}
float3 directBRDF(float3 n,float3 v,float3 l,float3 base,float metal,float r){
float nl=saturate(dot(n,l)),nv=saturate(dot(n,v));float3 h=normalize(l+v);float nh=saturate(dot(n,h)),vh=saturate(dot(v,h));float aa=r*r*r*r;
float denom=nh*nh*(aa-1)+1;float D=aa/(3.141592653589793*denom*denom);
float V=.5/max(nl*sqrt(aa+(1-aa)*nv*nv)+nv*sqrt(aa+(1-aa)*nl*nl),1e-6);
float3 f0=lerp(float3(.04),base,metal),F=f0+(1-f0)*exp2((-5.55473*vh-6.98316)*vh);
return ((1-metal)*base/3.141592653589793+F*D*V)*nl;}
[shader("fragment")] float4 fragmentMain(VertexOutput i,bool front:SV_IsFrontFace):SV_Target {
SourceAlgorithm a=(SourceAlgorithm)0;a.cameraPosition=gSource.eyeTime.xyz;a.vGWorld=i.world;a.vViewPosition=i.world-gSource.eyeTime.xyz;
a.vSlPos=gSource.mode.y>0?i.localPosition:i.world;a.vSlONrm=i.localNormal;a.vSlAx=i.axisX;a.vSlAy=i.axisY;
a.vObjP=i.localPosition;a.vONrm=i.localNormal;a.vWNrm=normalize(i.normal);
a.vNormal=normalize(i.normal);a.normal=a.vNormal*(front?1:-1);a.gl_FrontFacing=front;a.faceDirection=front?1:-1;a.gl_FragCoord=i.position;
a.vSAmp=i.seaAmplitude;
a.diffuse=gSource.baseColor.rgb;a.diffuseColor=gSource.baseColor*i.color;a.vMapUv=i.uv*gSource.uvTransform.xy+gSource.uvTransform.zw;
a.roughnessFactor=gSource.surface.x;a.metalnessFactor=gSource.surface.y;
float3 dp1=ddx(i.world),dp2=ddy(i.world);float2 duv1=ddx(a.vMapUv),duv2=ddy(a.vMapUv);
float3 q1=cross(dp2,a.normal),q2=cross(a.normal,dp1);float3 tangent=q1*duv1.x+q2*duv2.x,bitangent=q1*duv1.y+q2*duv2.y;
float invScale=rsqrt(max(max(dot(tangent,tangent),dot(bitangent,bitangent)),1e-20));
a.tbn=transpose(float3x3(tangent*invScale,bitangent*invScale,a.normal));
// GLSL tbn * mapN is explicitly mul here, preserving mathematical matrix-vector order.
if(gSource.mode.x<.5)a.materialSurface();else if(gSource.mode.x<1.5)a.diffuseColor*=texture2D(texMap,a.vMapUv);
else if(gSource.mode.x<2.5)a.apronSurface();else if(gSource.mode.x<3.5)a.seaSurface();else a.weaponSurface();
if(a.diffuseColor.a<gSource.surface.z)discard;
float alpha=a.diffuseColor.a;
float3 color=a.diffuseColor.rgb;
if(abs(gSource.mode.x-1)>.1){
float3 n=normalize(a.normal),v=normalize(gSource.eyeTime.xyz-i.world),l=normalize(gLighting.values[13].xyz);
float3 dxy=max(abs(ddx(a.vNormal)),abs(ddy(a.vNormal)));float geometryRoughness=max(dxy.x,max(dxy.y,dxy.z));
float r=min(max(a.roughnessFactor,.0525)+geometryRoughness,1),m=saturate(a.metalnessFactor),nv=saturate(dot(n,v));
float3 f0=lerp(float3(.04),color,m);float ao=gSource.mode.x<.5?a.slORM.r:1;float shadow=gSource.state.w<0||gSource.state.w>2.5?1:shadowVisibility(i.lightPosition,i.position.xy);
float3 base=color;color=directBRDF(n,v,l,base,m,r)*gLighting.values[14].rgb*shadow;
for(int j=0;j<6;j++){float4 p=gLighting.values[1+j*2],c=gLighting.values[2+j*2];if(any(c.rgb>0)){float3 delta=p.xyz-i.world;float distance=length(delta);
float attenuation=1/max(pow(distance,c.w),.01);if(p.w>0)attenuation*=pow(saturate(1-pow(distance/p.w,4)),2);
color+=directBRDF(n,v,delta/max(distance,1e-6),base,m,r)*c.rgb*attenuation;}}
bool probe=gSource.state.w>1.5&&gSource.state.w<2.5;
bool interior=!probe&&(gMaterial.emissionEnvironment.w<0||(gSource.state.w<0&&gLighting.values[15].x>0));
float intensity=abs(gMaterial.emissionEnvironment.w)*(interior?1:2)*(gSource.state.w<0?1.35:1);
float3 irradiance=(interior?interior_textureCubeUV(interiorAtlas,n,1):textureCubeUV(environmentAtlas,n,1)).rgb*intensity;
float3 reflection=normalize(lerp(reflect(-v,n),n,r*r));float3 radiance=(interior?interior_textureCubeUV(interiorAtlas,reflection,r):textureCubeUV(environmentAtlas,reflection,r)).rgb*intensity;
if(abs(gSource.mode.x-3)<.1){irradiance*=a.gOcc;radiance*=a.gOcc;}
if(abs(gSource.mode.x-2)<.1&&!probe&&gReflection.settings.w>0)a.planarReflection(radiance);
float4 br=r*float4(-1,-.0275,-.572,.022)+float4(1,.0425,1.04,-.04);
float a004=min(br.x*br.x,exp2(-9.28*nv))*br.x+br.y;float2 fab=float2(-1.04,1.04)*a004+br.zw;
float3 FssEss=f0*fab.x+fab.y;float Ems=1-fab.x-fab.y;float3 Favg=f0+(1-f0)*.047619;
float3 multi=FssEss*Favg/(1-Ems*Favg)*Ems;float3 total=FssEss+multi;float3 diffuse=base*(1-m)*(1-max(total.r,max(total.g,total.b)));
float specularOcclusion=saturate(pow(nv+ao,exp2(-16*r-1))-1+ao);
color+=(radiance*FssEss+multi*irradiance)*specularOcclusion+diffuse*irradiance*ao;
}
color+=gMaterial.emissionEnvironment.rgb;
return float4(color,alpha);
}
'''
    body=body.replace('normal = normalize(tbn * mapN);','normal = normalize(mul(tbn, mapN));')
    body=body.replace('fwidth(', 'sourceWidth(')
    # Original custom texture calls bypass Three UV transforms. Preserve each
    # binding's source wrap and derivative-based trilinear filtering explicitly.
    body=body.replace('slTri(Texture2D<float4> t)', 'slTri(Texture2D<float4> t,int slot)')
    body=body.replace('gBicubic(Texture2D<float4> t,', 'gBicubic(Texture2D<float4> t,int slot,')
    for symbol,index in [('map',0),('roughnessMap',1),('normalMap',2),('texMap',0),('texORM',1),('texNormal',2),('texExtra',3),('uMask',0),('uMarks',1),('uDetail',2),('uDetailN',3)]:
        body=re.sub(r'texture2D\(\s*'+symbol+r'\s*,',f'sourceSample({symbol},{index},',body)
        body=re.sub(r'slTri\(\s*'+symbol+r'\s*\)',f'slTri({symbol},{index})',body)
        body=re.sub(r'gBicubic\(\s*'+symbol+r'\s*,',f'gBicubic({symbol},{index},',body)
    body=body.replace('texture2D(t,', 'sourceSample(t,slot,')
    body=body.replace('textureLod(t,', 'sourceSampleLod(t,slot,')
    # GLSL constructors use column values; avoid implicit HLSL vector/matrix multiplication.
    (ROOT/'shaders/examples/jimao_source.slang').write_text(body,encoding='utf-8')


if __name__=='__main__':main()
