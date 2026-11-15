"""Preserve the source sky's equations and source colour constants in Slang."""
import json
import re
from pathlib import Path
from translate_procedural import translate
ROOT=Path(__file__).resolve().parents[3]

def main():
    data=json.loads((ROOT/'build/jimao-replica-assessment/procedural-source.json').read_text())['sky']
    source=translate(data['fragment'])
    source=re.sub(r'precision [^;]+;|varying [^;]+;|uniform [^;]+;','',source)
    source=source.replace('mat2(1.6, 1.2, -1.2, 1.6) * p','mul(float2x2(1.6,-1.2,1.2,1.6),p)')
    source=source.replace('void main(){','float3 sourceSky(float3 vDir){')
    source=source.replace('gl_FragColor = float4(max(col, float3(0.0)), 1.0);','return max(col,float3(0));')
    header='''// Original SALTLINE_SKY algorithm. No pre-generated sky image.
struct JimaoSourceSkyPushConstants
{
    float4 right;
    float4 up;
    float4 forward;
};
[[vk::push_constant]] JimaoSourceSkyPushConstants gSky;
[[vk::binding(0,0)]] Texture2D<float4> tNoise;
[[vk::binding(1,0)]] SamplerState repeatLinear;
float4 texture2D(Texture2D<float4> t,float2 uv){return t.SampleLevel(repeatLinear,uv,0);}
#define uTime gSky.forward.w
#define uFlash gSky.right.w
static const float uEnv=0;
'''
    for key,value in data['uniforms'].items():
        if key in ('uTime','uEnv','uFlash'):continue
        fields=('r','g','b') if 'r' in value else ('x','y','z')
        header+='static const float3 '+key+'=float3('+','.join(str(value[f]) for f in fields)+');\n'
    tail='''
struct VertexInput{float2 corner:TEXCOORD0;};
struct VertexOutput{float4 position:SV_Position;float3 ray:TEXCOORD0;};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){VertexOutput o;float2 ndc=i.corner*2-1;o.position=float4(ndc,1,1);o.ray=gSky.forward.xyz+gSky.right.xyz*ndc.x+gSky.up.xyz*ndc.y;return o;}
[shader("fragment")] float4 fragmentMain(VertexOutput i):SV_Target {return float4(sourceSky(normalize(i.ray)),1);}
'''
    (ROOT/'shaders/examples/jimao_source_sky.slang').write_text(header+source+tail,encoding='utf-8')

if __name__=='__main__':main()
