"""Independent finite upload-to-PBR sampling replay; no scene quality claim."""
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import sys
import traceback

import renderdoc as rd
sys.path.insert(0, str(Path(os.environ['ARP_REPO_ROOT']) / 'tests/tools'))
from analyze_ui_text_renderdoc import flatten, descriptor_resource, texture_bytes, write_bmp
from analyze_ordinary_mixed_cloud_renderdoc import binding
from renderdoc_cloud_common import succeeded, display


def main():
    path = Path(os.environ['ARP_RENDERDOC_ANALYZE_CAPTURE'])
    skinning = os.environ.get('ARP_PBR_SKINNING') == '1'
    cap = rd.OpenCaptureFile()
    assert succeeded(cap.OpenFile(str(path), '', None))
    options = rd.ReplayOptions()
    options.optimisation = rd.ReplayOptimisationLevel.NoOptimisation
    options.apiValidation = True
    status, controller = cap.OpenCapture(options, None)
    assert succeeded(status) and controller
    report = dict(scope='Finite five-texture upload publication to ordinary PBR draw; ambient plus emissive oracle, not representative cloud quality',
                  capture=str(path), captureSha256=hashlib.sha256(path.read_bytes()).hexdigest())
    try:
        actions = flatten(controller.GetRootActions())
        draws = [a for a in actions if a.flags & rd.ActionFlags.Drawcall]
        assert len(draws) == 1 and not [a for a in actions if a.flags & rd.ActionFlags.Dispatch]
        draw = draws[0]
        controller.SetFrameEvent(draw.eventId, True)
        pipeline = controller.GetPipelineState()
        reflection = pipeline.GetShaderReflection(rd.ShaderStage.Fragment)
        assert reflection.entryPoint == 'fragmentMain'
        textures = {t.resourceId:t for t in controller.GetTextures()}
        source_pixels = [(128,64,192,128),(128,128,255,255),(0,128,128,255),(160,160,160,255),(64,96,128,255)]
        report['sampledTextures'] = []
        for i, expected in enumerate(source_pixels):
            descriptor = binding(pipeline, rd.ShaderStage.Fragment, reflection, i+3)
            texture = textures[descriptor.resource]
            assert texture.width == texture.height == texture.mips == texture.arraysize == 1
            data = texture_bytes(controller, descriptor.resource)
            assert data == bytes(expected), (i, data.hex(), expected)
            name = texture.format.Name()
            assert ('SRGB' in name.upper()) == (i in (0,4)), name
            report['sampledTextures'].append(dict(binding=i+3, resource=str(descriptor.resource),format=name,rgba8=list(data)))
        samplers = pipeline.GetSamplers(rd.ShaderStage.Fragment)
        assert len(samplers) == 1
        assert reflection.samplers[samplers[0].access.index].fixedBindNumber == 8
        report['samplerBinding'] = 8
        blocks = pipeline.GetConstantBlocks(rd.ShaderStage.Fragment)
        block_sizes = {reflection.constantBlocks[b.access.index].fixedBindNumber:b.descriptor.byteSize for b in blocks}
        assert block_sizes == {0:128,2:64}, block_sizes
        report['constantBytes'] = block_sizes
        mesh = controller.GetPostVSData(0,0,rd.MeshDataStage.VSOut)
        assert mesh.numIndices == 3
        data = bytes(controller.GetBufferData(mesh.vertexResourceId,mesh.vertexByteOffset,mesh.vertexByteStride*3))
        positions = [struct.unpack_from('<4f',data,i*mesh.vertexByteStride) for i in range(3)]
        expected_positions = [(-1.,-1.,.5,1.),(3.,-1.,.5,1.),(-1.,3.,.5,1.)]
        if skinning:
            vertex_reflection = pipeline.GetShaderReflection(rd.ShaderStage.Vertex)
            streams = {}
            for index, size in ((1, 240), (9, 96), (10, 128)):
                descriptor = binding(pipeline, rd.ShaderStage.Vertex, vertex_reflection, index)
                assert descriptor.byteSize == size, (index, descriptor.byteSize)
                streams[index] = bytes(controller.GetBufferData(descriptor.resource, descriptor.byteOffset, size))
            influences = [struct.unpack_from('<4I4f', streams[9], i*32) for i in range(3)]
            assert influences == [(0, 1, 0, 0, .25, .75, 0., 0.)]*3
            palette = [struct.unpack_from('<16f', streams[10], i*64) for i in range(2)]
            world = [-1.1,.2,0,.2, 0,.9,0,-.1, .1,-.15,1,0, 0,0,0,1]
            pose_a = [1,0,0,.2, 0,1,0,0, 0,0,1,0, 0,0,0,1]
            pose_b = [1.2,0,0,-.1, 0,.8,0,.15, 0,0,1,0, 0,0,0,1]
            def multiply(a,b):
                return [sum(a[4*r+k]*b[4*k+c] for k in range(4)) for r in range(4) for c in range(4)]
            expected_palette = [multiply(world, p) for p in (pose_a,pose_b)]
            palette_error = max(abs(a-e) for arow,erow in zip(palette,expected_palette) for a,e in zip(arow,erow))
            assert palette_error < 3.e-7, (palette, expected_palette)
            blended = [sum(palette[lane][i]*weight for lane,weight in ((0,.25),(1,.75))) for i in range(16)]
            vertices = [struct.unpack_from('<20f',streams[1],i*80) for i in range(3)]
            blocks = pipeline.GetConstantBlocks(rd.ShaderStage.Vertex)
            assert len(blocks) == 1 and blocks[0].descriptor.byteSize == 128
            block = blocks[0].descriptor
            projection = struct.unpack_from('<16f',bytes(controller.GetBufferData(block.resource,block.byteOffset,64)))
            expected_projection = [.8,.1,0,.05, -.05,.9,0,-.1, 0,0,.75,.05, 0,0,0,1]
            assert max(abs(a-e) for a,e in zip(projection,expected_projection)) < 3.e-8
            def transform(m,v):
                return [sum(m[4*r+c]*v[c] for c in range(4)) for r in range(4)]
            oracle = [transform(projection,transform(blended,v[:4])) for v in vertices]
            post_error = max(abs(a-e) for row,exp in zip(positions,oracle) for a,e in zip(row,exp))
            assert post_error < 3.e-6, (positions,oracle)
            assert max(abs(a-e) for row,exp in zip(positions,expected_positions) for a,e in zip(row,exp)) < 3.e-6
            assert any(abs(a-e) > .1 for v,p in zip(vertices,positions) for a,e in zip(v[:4],p))
            # Post-VS storage follows reflected register order; verify normal
            # and tangent values as well as clip positions (ambient HDR alone
            # cannot observe the inverse-transpose or handedness calculation).
            signature = [dict(name=x.varName, semantic=x.semanticName, index=x.semanticIndex,
                              register=x.regIndex, components=x.compCount) for x in vertex_reflection.outputSignature]
            report['vertexSignature'] = signature
            def dot(a,b): return sum(x*y for x,y in zip(a,b))
            def cross(a,b): return [a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]]
            def unit(v): return [x/math.sqrt(dot(v,v)) for x in v]
            rows = [blended[i:i+3] for i in (0,4,8)]
            cofactor = [cross(rows[1],rows[2]),cross(rows[2],rows[0]),cross(rows[0],rows[1])]
            det = dot(rows[0],cofactor[0])
            normal = unit([dot(row,vertices[0][4:7])/det for row in cofactor])
            tangent = [dot(row,vertices[0][8:11]) for row in rows]
            projection_on_normal = dot(tangent,normal)
            tangent = unit([t-n*projection_on_normal for t,n in zip(tangent,normal)]) + [-1.]
            # RenderDoc's Vulkan VSOut stores Position first, followed by
            # location-indexed 16-byte slots (vec3 retains its slot padding).
            varyings = {x.varName.rsplit('.',1)[-1]: (x.regIndex,x.compCount)
                        for x in vertex_reflection.outputSignature if x.varName != '_Position'}
            assert varyings == {'worldPosition': (0,3), 'normal': (1,3), 'tangent': (2,4), 'uv': (3,2), 'tint': (4,4)}, signature
            assert mesh.vertexByteStride == 16*(2+max(index for index,_ in varyings.values())), (mesh.vertexByteStride,signature)
            normal_offset = 16*(1+varyings['normal'][0])
            tangent_offset = 16*(1+varyings['tangent'][0])
            for i in range(3):
                actual_normal = struct.unpack_from('<3f',data,i*mesh.vertexByteStride+normal_offset)
                actual_tangent = struct.unpack_from('<4f',data,i*mesh.vertexByteStride+tangent_offset)
                assert max(abs(a-e) for a,e in zip(actual_normal,normal)) < 3.e-6, (actual_normal,normal,signature)
                assert max(abs(a-e) for a,e in zip(actual_tangent,tangent)) < 3.e-6, (actual_tangent,tangent,signature)
            report['skinning'] = dict(palette=palette,paletteMaxError=palette_error,influences=influences,
                postVsPositions=positions,postVsOracleMaxError=post_error,expectedNormal=normal,expectedTangent=tangent,
                bindPositionsDiffer=True,checkedNormalsAndTangents=3)
        else:
            assert positions == expected_positions, positions
        target = descriptor_resource(pipeline.GetOutputTargets()[0])
        depth = descriptor_resource(pipeline.GetDepthTarget())
        hdr = texture_bytes(controller,target)
        depth_data = texture_bytes(controller,depth)
        assert (textures[target].width,textures[target].height)==(32,24)
        assert all(abs(v[0]-.5) < (3.e-6 if skinning else 0.) or v[0] == .5 for v in struct.iter_unpack('<f',depth_data))
        def linear(x):
            s=x/255.
            return s/12.92 if s <= .04045 else ((s+.055)/1.055)**2.4
        metallic = (128/255.)*.5
        expected = [linear(128)*.5*(1-metallic)*.2*(160/255.)+linear(64)*.4,
                    linear(64)*.25*(1-metallic)*.3*(160/255.)+linear(96)*.3,
                    linear(192)*.125*(1-metallic)*.4*(160/255.)+linear(128)*.2,1.]
        values = list(struct.iter_unpack('<4e',hdr))
        error = max(abs(a-e) for value in values for a,e in zip(value,expected))
        assert len(values) == 32*24 and error < .002, (error,values[0],expected)
        image = path.with_name(path.stem+'-hdr.bmp')
        write_bmp(str(image),32,24,[tuple(display(v) for v in p[:3])+(255,) for p in values])
        copies = [a for a in actions if a.flags & rd.ActionFlags.Copy]
        assert len(copies)==1
        controller.SetFrameEvent(copies[0].eventId,True)
        copied = bytes(controller.GetBufferData(copies[0].copyDestination,0,len(hdr)))
        assert copied==hdr
        controller.SetFrameEvent(max(a.eventId for a in actions),True)
        messages = [str(m.description) for m in controller.GetDebugMessages()]
        assert not messages, messages
        report.update(success=True,drawEvent=draw.eventId,copyEvent=copies[0].eventId,
                      checkedHdrTexels=len(values),checkedReadbackBytes=len(copied),
                      expectedLinearHdr=expected,hdrMaxError=error,hdrSha256=hashlib.sha256(hdr).hexdigest(),
                      alpha128SurvivesMask04=True,allDepthHalf=True,debugMessages=messages,image=str(image))
        path.with_suffix('.json').write_text(json.dumps(report,indent=2))
    finally:
        controller.Shutdown()
        cap.Shutdown()


if __name__ == '__main__':
    try:
        main()
        os._exit(0)
    except Exception:
        Path(os.environ['ARP_RENDERDOC_ANALYZE_CAPTURE']+'.error.txt').write_text(traceback.format_exc())
        os._exit(1)
