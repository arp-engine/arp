"""RenderDoc evidence for original fabric ORM and runtime mip filtering."""
import json
import math
import os
from pathlib import Path
import struct
import sys
import traceback
import renderdoc as rd

out = Path(os.environ['ARP_JIMAO_EVIDENCE'])
root = Path(json.loads((out / 'config.json').read_text())['root'])
sys.path.insert(0, str(root / 'tests/tools'))
from analyze_ui_text_renderdoc import descriptor_resource, texture_bytes, rgba8_pixels, write_bmp

report = {}
controller = capture = None
try:
    manifest = json.loads((out / 'material-manifest.json').read_text())
    replay = json.loads((out / 'source-replay-report.json').read_text())
    assert replay['success']
    frame = replay['frames'][0]
    glove = next(m for m in manifest['materials'] if m['name'] == 'glove_fabric' and m['view'])
    draws = [d for d in frame['draws'] if d['extent'] == [1280, 720]
             and len(d.get('constants', [])) == 64
             and max(abs(a-b) for a, b in zip(d['constants'][36:60], glove['constants'][:24])) < 1e-6]
    assert draws, 'JIMAO-FABRIC-DRAW-MISSING'
    capture = rd.OpenCaptureFile()
    capture.OpenFile(frame['capture'], '', None)
    status, controller = capture.OpenCapture(rd.ReplayOptions(), None)
    assert status.code == rd.ResultCode.Succeeded
    controller.SetFrameEvent(draws[0]['event'], True)
    pipeline = controller.GetPipelineState()
    reflection = pipeline.GetShaderReflection(rd.ShaderStage.Fragment)
    material_index = next(i for i, b in enumerate(reflection.constantBlocks) if b.byteSize == 80)
    block = pipeline.GetConstantBlocks(rd.ShaderStage.Fragment)[material_index].descriptor
    material = struct.unpack('<20f', bytes(controller.GetBufferData(block.resource, block.byteOffset, 80)))
    expected = manifest['textures'][glove['textures'][0]]
    width, height = expected['width'], expected['height']
    levels = 1 + int(math.log2(max(width, height)))
    atlas_height = sum(max(1, height >> level) + 2 for level in range(levels))
    for slot in range(3):
        assert material[4+slot*4:8+slot*4] == (width, height, atlas_height, 1)
    textures = {t.resourceId: t for t in controller.GetTextures()}
    checks = []
    seen = set()
    for entry in pipeline.GetReadOnlyResources(rd.ShaderStage.Fragment):
        rid = descriptor_resource(entry.descriptor)
        if rid in seen or rid not in textures:
            continue
        seen.add(rid)
        t = textures[rid]
        if (t.width, t.height) != (width+2, atlas_height):
            continue
        pixels = rgba8_pixels(texture_bytes(controller, rid), t.format.Name())
        means = [sum(pixels[(y+1)*t.width+x+1][channel] for y in range(height) for x in range(width)) / (width*height) for channel in range(4)]
        last = pixels[(atlas_height-2)*t.width+1]
        # Each stored UNORM reduction contributes at most half a code value of
        # rounding. This bound follows chain depth, not an appearance threshold.
        tolerance = math.ceil(.5*(levels-1))
        assert all(abs(mean-value) <= tolerance for mean, value in zip(means, last)), (means, last)
        role = 'albedo' if max(means[:3]) == 0 else 'orm' if means[2] == 0 else 'normal'
        if role == 'orm':
            assert abs(means[1] - round(.92*255)) <= 1 and means[2] == 0, means
        if role == 'normal':
            assert abs(last[0]-127.5) <= tolerance and abs(last[1]-127.5) <= tolerance
        write_bmp(str(out / f'fabric-{role}-mips.bmp'), t.width, t.height, pixels)
        checks.append(dict(role=role, resource=str(rid), extent=[t.width, t.height], baseMean=means, lastMip=last, roundingBound=tolerance))
    assert {c['role'] for c in checks} == {'albedo', 'orm', 'normal'}, checks
    ground = next(m for m in manifest['materials'] if m['name'] == 'apron_wet')
    ground_draw = next(d for d in frame['draws'] if d['extent'] == [1280, 720] and len(d.get('constants', [])) == 64 and d['constants'][56] == 2)
    controller.SetFrameEvent(ground_draw['event'], True)
    pipeline = controller.GetPipelineState()
    material_index = next(i for i, b in enumerate(pipeline.GetShaderReflection(rd.ShaderStage.Fragment).constantBlocks) if b.byteSize == 80)
    block = pipeline.GetConstantBlocks(rd.ShaderStage.Fragment)[material_index].descriptor
    material = struct.unpack('<20f', bytes(controller.GetBufferData(block.resource, block.byteOffset, 80)))
    ground_extents = set()
    for slot in range(4):
        original = manifest['textures'][ground['textures'][slot]]
        w, h = original['width'], original['height']
        assert original['mipmaps']
        count = 1 + int(math.log2(max(w, h)))
        ah = sum(max(1, h >> level) + 2 for level in range(count))
        assert material[4+slot*4:7+slot*4] == (w, h, ah)
        ground_extents.add((w+2, ah))
    ground_textures = []
    seen = set()
    for entry in pipeline.GetReadOnlyResources(rd.ShaderStage.Fragment):
        rid = descriptor_resource(entry.descriptor)
        if rid in seen or rid not in textures:
            continue
        seen.add(rid)
        t = textures[rid]
        if (t.width, t.height) not in ground_extents:
            continue
        pixels = rgba8_pixels(texture_bytes(controller, rid), t.format.Name())
        w = t.width-2
        h = w  # All four original O1 data maps are square, verified by manifest above.
        assert any(manifest['textures'][i]['width'] == w and manifest['textures'][i]['height'] == h for i in ground['textures'])
        count = 1 + int(math.log2(w))
        means = [sum(pixels[(y+1)*t.width+x+1][channel] for y in range(h) for x in range(w))/(w*h) for channel in range(4)]
        last = pixels[(t.height-2)*t.width+1]
        bound = math.ceil(.5*(count-1))
        assert all(abs(mean-value) <= bound for mean, value in zip(means, last)), (means, last)
        write_bmp(str(out/f'ground-map-{len(ground_textures)}-mips.bmp'), t.width, t.height, pixels)
        ground_textures.append(dict(resource=str(rid), extent=[t.width,t.height], levels=count, baseMean=means, lastMip=last, roundingBound=bound))
    assert len(ground_textures) == 4, ground_textures
    report = dict(success=True, capture=frame['capture'], event=draws[0]['event'], material='glove_fabric', originalGenerator='fabric', originalTileMetres=.05, originalScale=3, levels=levels, textures=checks, ground=dict(event=ground_draw['event'], textures=ground_textures))
except Exception:
    report = dict(success=False, error=traceback.format_exc())
finally:
    if controller:
        controller.Shutdown()
    if capture:
        capture.Shutdown()
    (out / 'fabric-replay-report.json').write_text(json.dumps(report, indent=2))
os._exit(0 if report['success'] else 1)
