"""Validate the actual Slang artifacts; no hand-authored shader backend source."""
import argparse
import re
import struct
from pathlib import Path
import sys
import yaml

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'scripts'))
from spirv_layout import SpirvLayoutFacts
from shader_bindings_codegen import reflect_push_constant_block


def verify(directory):
    # D32 -> RGBA8 UNORM -> uint32 is bit-exact with float32 arithmetic for
    # every possible byte value. This is the JimaoSoftDepth/1 transfer contract.
    def f32(x): return struct.unpack('<f',struct.pack('<f',x))[0]
    for value in range(256):
        encoded=f32(value/255)
        assert int(f32(f32(encoded*255)+.5))==value
    for depth in (0.,1.,.08,.5,.999999,1e-30):
        bits=struct.unpack('<I',struct.pack('<f',depth))[0]
        channels=[f32(((bits>>(8*i))&255)/255) for i in range(4)]
        decoded=sum(int(f32(f32(c*255)+.5))<<(8*i) for i,c in enumerate(channels))
        assert decoded==bits

    for name, size in [('jimao_world', 160), ('jimao_sky', 48), ('jimao_shadow',64),
            ('jimao_generate',32),('jimao_generate_post',16),('jimao_source',256),
            ('jimao_source_sky',48),('jimao_source_effect',256),('jimao_source_depth_copy',16),('jimao_source_post',64),('jimao_environment',128),('jimao_reflection',16)]:
        source = (ROOT / f'shaders/examples/{name}.slang').read_text()
        for suffix in ['.spv', '.metal', '.wgsl', '.reflection.yaml', '.artifact-set.yaml']:
            assert (directory / (name + suffix)).stat().st_size > 0
        reflection = yaml.safe_load((directory / (name + '.reflection.yaml')).read_text())
        assert reflection['pushConstantSizeBytes'] == size
        block = reflect_push_constant_block('C:/VulkanSDK/1.4.350.0/Bin/spirv-reflect.exe', directory / (name + '.spv'))
        assert block.size == size
        if name in ('jimao_world','jimao_shadow','jimao_source','jimao_source_effect'):
            fields=['lightViewProjection'] if name=='jimao_shadow' else ['viewProjection','lightViewProjection']
            assert 'row_major' not in source and 'column_major' not in source
            assert '//' not in source.split('struct Jimao',1)[1].split('};',1)[0]
            facts=SpirvLayoutFacts(directory/(name+'.spv'))
            for index,field in enumerate(fields):
                assert '    float4x4 '+field+';' in source
                matrix=block.members[index]
                assert matrix.name==field and matrix.matrix_stride==16
                assert matrix.decorations&8 and not matrix.decorations&4
            assert any(key[2]==5 for key in facts.members)
            assert not any(key[2]==4 for key in facts.members)
            assert any(opcode==144 for _,opcode,_ in facts.instructions)
        facts=SpirvLayoutFacts(directory/(name+'.spv'))
        if name in ('jimao_source_effect','jimao_source_post','jimao_source'):
            structures={}
            member_names={}
            decode=lambda words:struct.pack('<'+'I'*len(words),*words).split(b'\0')[0].decode()
            for _,opcode,operands in facts.instructions:
                if opcode==5:structures[operands[0]]=decode(operands[1:])
                if opcode==6:member_names[(operands[0],operands[1])]=decode(operands[2:])
            fields=['view'] if name=='jimao_source_effect' else ['matrix'] if name=='jimao_source' else ['shadow','cameraWorld','inverseViewProjection','previousViewProjection']
            for field in fields:
                found=[key for key,value in member_names.items() if value==field and structures.get(key[0],'').endswith('_std140')]
                assert found,(name,field)
                for key in found:
                    assert (*key,5) in facts.members and (*key,4) not in facts.members
        if name in ('jimao_source','jimao_source_effect','jimao_environment'):
            wgsl=(directory/(name+'.wgsl')).read_text()
            inputs=re.search(r'struct vertexInput[^\{]*\{([^}]+)\}',wgsl)
            assert inputs,name
            locations=dict((int(index),field) for index,field in re.findall(r'@location\((\d+)\)\s+(\w+)\s*:',inputs[1]))
            expected={'jimao_source':['position','normal','uv','color','localPosition','localNormal','axisX','axisY'],
                      'jimao_source_effect':['p','a','b','c','d','e'],
                      'jimao_environment':['position','uv','face']}[name]
            assert len(locations)==len(expected),(name,locations)
            for index,field in enumerate(expected):assert re.fullmatch(field+r'_\d+',locations[index]),(name,index,locations)
        if name=='jimao_source_post':
            assert any(b['binding']==2 and b.get('depthTexture') for b in reflection['bindings'])
        if name=='jimao_source_depth_copy':
            assert any(b['binding']==0 and b.get('depthTexture') for b in reflection['bindings'])
            assert 'asuint(opaqueDepth.Load' in source
        if name=='jimao_source_effect':
            assert 'softFade() * smoothstep' in source and 'vCol.a * softFade()' in source
            assert 'opaqueDepthBits.Load' in source and 'asfloat(bytes.x|' in source
        if name=='jimao_source':
            assert {6,7,8,9}.issubset({b['binding'] for b in reflection['bindings']})
            assert 'float alpha=a.diffuseColor.a;' in source
            assert 'float alpha=a.diffuseColor.a*gSource.surface.w' not in source
            assert 'diffuseColor *= sampledDiffuseColor;' in source
            assert 'float4 sampling[4]' in source
            assert 'sourceSample(t,slot, slUx)' in source
            assert 'sourceSample(normalMap,2, slUx)' in source
            assert 'sourceSampleLod(t,slot, float2(h0.x, h0.y), 0.0)' in source
            assert 'textureLod(t, float2(h0.x' not in source
            assert 'float2 dx=ddx(uv)*info.xy,dy=ddy(uv)*info.xy;' in source
            assert 'return lerp(sourceMip(t,wrapped,info,lo),sourceMip(t,wrapped,info,hi),frac(lod));' in source
    print('PASS Jimao shader source, SPIR-V matrix mapping, push sizes and four-target artifacts')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('directory', type=Path)
    verify(parser.parse_args().directory)
