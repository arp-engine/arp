"""Original Three PMREM blur and cubeUV lookup, executed by ARP at runtime."""
import json
import re
from pathlib import Path
from translate_procedural import translate

ROOT = Path(__file__).resolve().parents[3]


def cube_uv(data):
    text=data['threeChunks']['cube_uv_reflection_fragment']
    text=text.replace('#ifdef ENVMAP_TYPE_CUBE_UV','',1)
    text=text[:text.rindex('#endif')]
    text=re.sub(r'#ifdef texture2DGradEXT.*?#else\s*', '', text, flags=re.S)
    text=text.replace('#endif','').replace('highp ','')
    text=translate(text).replace('sampler2D','Texture2D<float4>')
    return text


def main():
    data=json.loads((ROOT/'build/jimao-replica-assessment/procedural-source.json').read_text())
    # Sharing equations in generated source does not introduce a second shader source language.
    cube='''#define CUBEUV_MAX_MIP gEnvironment.options.y
#define CUBEUV_TEXEL_WIDTH gEnvironment.options.z
#define CUBEUV_TEXEL_HEIGHT gEnvironment.options.w
'''+cube_uv(data)
    (ROOT/'shaders/examples/jimao_cube_uv.slang').write_text(cube,encoding='utf8')
    sky=translate(data['sky']['fragment'])
    sky=re.sub(r'precision [^;]+;|varying [^;]+;|uniform [^;]+;','',sky)
    sky=sky.replace('mat2(1.6, 1.2, -1.2, 1.6) * p','mul(float2x2(1.6,-1.2,1.2,1.6),p)')
    sky=sky.replace('void main(){','float3 sourceSky(float3 vDir){').replace('gl_FragColor = float4(max(col, float3(0.0)), 1.0);','return max(col,float3(0));')
    constants='static const float uEnv=1,uTime=0,uFlash=0;\n'
    for key,value in data['sky']['uniforms'].items():
        if key in ('uEnv','uTime','uFlash'):continue
        fields=('r','g','b') if 'r' in value else ('x','y','z')
        constants+='static const float3 '+key+'=float3('+','.join(str(value[f]) for f in fields)+');\n'
    vertex=data['pmrem']['vertex'];direction=vertex[vertex.index('vec3 getDirection'):vertex.index('void main()')]
    blur=translate(data['pmrem']['fragment'])
    blur=blur[blur.index('float3 getSample'):]
    blur=blur.replace('void main()','float4 evaluateBlur()').replace('gl_FragColor =','float4 result =').replace('gl_FragColor.rgb','result.rgb')
    blur=blur[:blur.rindex('}')]+ 'return result;\n}\n'
    blur=blur.replace('equal( axis, float3( 0.0 ) )','axis == float3(0)')
    header='''// Runtime original PMREMGenerator pass contract, fixed original fromScene size=256.
struct JimaoEnvironmentPushConstants
{
    float4 settings;
    float4 axis;
    float4 weights[5];
    float4 options;
};
[[vk::push_constant]] JimaoEnvironmentPushConstants gEnvironment;
[[vk::binding(0,0)]] Texture2D<float4> envMap;
[[vk::binding(1,0)]] SamplerState clampLinear;
[[vk::binding(2,0)]] Texture2D<float4> tNoise;
[[vk::binding(3,0)]] SamplerState repeatLinear;
float4 texture2D(Texture2D<float4> t,float2 uv){return t.SampleLevel(clampLinear,float2(uv.x,1-uv.y),0);}
'''
    # The sky noise uses its original repeat sampler and original UV orientation.
    sky=sky.replace('texture2D(tNoise,','skyNoise(')
    header+='float4 skyNoise(float2 uv){return tNoise.SampleLevel(repeatLinear,uv,0);}\n'
    blur=re.sub(r'weights\[\s*([^\]]+)\s*\]',r'gEnvironment.weights[int(\1)/4][int(\1)%4]',blur)
    body=header+cube+constants+sky+translate(direction)+'''
struct VertexInput{float3 position:TEXCOORD0;float2 uv:TEXCOORD1;float face:TEXCOORD2;};
struct VertexOutput{float4 position:SV_Position;float3 direction:TEXCOORD0;float3 skyDirection:TEXCOORD1;};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){VertexOutput o;o.position=float4(i.position,1);
o.direction=getDirection(i.uv,i.face);float border=gEnvironment.options.x;
o.skyDirection=getDirection((i.uv+border)/(1+2*border),i.face);return o;}
struct EnvironmentAlgorithm {
float3 vOutputDirection;
'''+'''#define samples int(gEnvironment.settings.x)
#define latitudinal (gEnvironment.settings.y>0)
#define dTheta gEnvironment.settings.z
#define mipInt gEnvironment.axis.w
#define poleAxis gEnvironment.axis.xyz
#define n 20
'''+blur+'''};
[shader("fragment")] float4 fragmentMain(VertexOutput i):SV_Target {
if(gEnvironment.settings.w==0)return float4(sourceSky(normalize(i.skyDirection)),1);
EnvironmentAlgorithm a;a.vOutputDirection=i.direction;return a.evaluateBlur();}
'''
    (ROOT/'shaders/examples/jimao_environment.slang').write_text(body,encoding='utf8')


if __name__=='__main__':main()
