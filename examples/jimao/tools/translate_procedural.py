"""Translate the original procedural shader algorithms to Slang, without baking assets."""
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def translate(text):
    for a, b in [('uvec2', 'uint2'), ('uvec3', 'uint3'), ('uvec4', 'uint4'),
                 ('vec2', 'float2'), ('vec3', 'float3'), ('vec4', 'float4'),
                 ('mix', 'lerp'), ('fract', 'frac'), ('mod', 'glslMod'), ('emit', 'writeSurface'),
                 ('dFdx', 'ddx'), ('dFdy', 'ddy')]:
        text = re.sub(r'\b'+a+r'\b', b, text)
    return text


def main():
    data = json.loads((ROOT / 'build/jimao-replica-assessment/procedural-source.json').read_text())
    p = data['procedural']
    common = p['common']
    common = re.sub(r'precision \w+ \w+;', '', common)
    common = re.sub(r'uniform [^;]+;', '', common)
    common = re.sub(r'in vec2 vUv;', '', common)
    common = re.sub(r'layout\(location=\d\) out vec4 o\d;', '', common)
    common = translate(common).replace('void writeSurface(', '[mutating] void writeSurface(')
    surfaces = list(p['surfaces'])
    header = '''// Generated from original source algorithms; regenerate with translate_procedural.py.
struct JimaoGeneratePushConstants
{
    float4 parameters;
    float4 recipe;
};
[[vk::push_constant]] JimaoGeneratePushConstants gGenerate;
#define uP gGenerate.parameters
#define uSeed gGenerate.recipe.x
#define uTexel gGenerate.recipe.y
float glslMod(float x,float y){return x-y*floor(x/y);}
float2 glslMod(float2 x,float2 y){return x-y*floor(x/y);}
float3 glslMod(float3 x,float3 y){return x-y*floor(x/y);}
struct VertexInput {float2 corner:TEXCOORD0;};
struct VertexOutput {float4 position:SV_Position;float2 uv:TEXCOORD0;};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){VertexOutput o;o.position=float4(i.corner*2-1,0,1);o.uv=float2(i.corner.x,1-i.corner.y);return o;}
struct SurfaceAlgorithm {
float4 o0,o1,o2;
'''
    body = common + '\n'
    for name in surfaces:
        source = translate(p['surfaces'][name])
        assert source.count('void surf(') == 1
        body += source.replace('void surf(', '[mutating] void surf_'+name+'(') + '\n'
    tail = '''};
struct SurfaceOutput {float4 albedo:SV_Target0;float4 orm:SV_Target1;float4 height:SV_Target2;};
[shader("fragment")] SurfaceOutput fragmentMain(VertexOutput i){
SurfaceAlgorithm a;int kind=int(gGenerate.recipe.z);
'''
    for index, name in enumerate(surfaces):
        tail += ('if' if index == 0 else 'else if')+f'(kind=={index})a.surf_{name}(i.uv);\n'
    tail += 'else {a.o0=float4(1,0,1,1);a.o1=0;a.o2=0;}\nSurfaceOutput o;o.albedo=a.o0;o.orm=a.o1;o.height=a.o2;return o;}\n'
    (ROOT / 'shaders/examples/jimao_generate.slang').write_text(header+body+tail, encoding='utf-8')
    post = '''// Same copy and eight-neighbour normal algorithm as original Gg.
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
'''
    (ROOT / 'shaders/examples/jimao_generate_post.slang').write_text(post, encoding='utf-8')
    (ROOT / 'examples/jimao/web/source/surface-kinds.js').write_text('window.JimaoSurfaceKinds='+repr(surfaces).replace("'", '"')+';\n', encoding='utf-8')
    print(f'Translated {len(surfaces)} original surface algorithms and exact normal/copy passes; no static assets.')


if __name__ == '__main__':
    main()
