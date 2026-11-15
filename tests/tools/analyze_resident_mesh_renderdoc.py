"""Replay finite device-local uploads and, optionally, the owning indexed mesh draw."""
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import traceback

import renderdoc as rd

sys.path.insert(0, str(Path(os.environ['ARP_REPO_ROOT']) / 'tests/tools'))
from analyze_ui_text_renderdoc import flatten, descriptor_resource, texture_bytes, write_bmp
from renderdoc_cloud_common import succeeded


def vertex_bytes():
    if os.environ.get('ARP_RENDERDOC_ENCODED_MESH') == '1':
        return b''.join(struct.pack('<II3fI', 0x12345678, 0x90abcdef, x, y, 0, 0xfedcba09)
                        for x, y in ((-.75, -.5), (.625, -.5), (0, .75)))
    return b''.join(struct.pack('<12f', x, y, 0, 0, 0, 1, 0, 0, 1, 0, 0, 1)
                    for x, y in ((-.75, -.5), (.625, -.5), (0, .75)))


def main():
    path = Path(os.environ['ARP_RENDERDOC_ANALYZE_CAPTURE'])
    resident = os.environ.get('ARP_RENDERDOC_RESIDENT_MESH') == '1'
    range_copy = os.environ.get('ARP_RENDERDOC_INDEX_RANGE_COPY') == '1'
    vertex_data = vertex_bytes()
    stride = len(vertex_data) // 3
    cap = rd.OpenCaptureFile()
    assert succeeded(cap.OpenFile(str(path), '', None))
    options = rd.ReplayOptions()
    options.optimisation = rd.ReplayOptimisationLevel.NoOptimisation
    options.apiValidation = True
    status, controller = cap.OpenCapture(options, None)
    assert succeeded(status) and controller
    report = dict(capture=str(path), captureSha256=hashlib.sha256(path.read_bytes()).hexdigest(),
                  scope='Finite owning device-local mesh upload/indexed draw' if resident else 'Finite index upload transfer; no image claim',
                  captureHasPendingGate=False)
    try:
        actions = flatten(controller.GetRootActions())
        buffers = {b.resourceId:b for b in controller.GetBuffers()}
        copies = [a for a in actions if a.flags & rd.ActionFlags.Copy]
        destinations = {}
        for action in copies:
            if action.copyDestination in buffers:
                destinations[action.copyDestination] = action
        if range_copy and not resident:
            # Two uploaded banks, one device-local compacted stream and its
            # actual readback. Inspect each GPU-copy prefix, including chunks
            # crossing the repeated source bank, rather than only CPU metadata.
            ordered = struct.pack('<9I', 3,4,5,6,7,8,0,1,2)
            streams = {rid: [a for a in copies if a.copyDestination == rid]
                       for rid in destinations if buffers[rid].length == len(ordered)}
            compacted = [(rid, rows) for rid, rows in streams.items() if len(rows) == 6]
            assert len(compacted) == 1, [(str(r),len(v)) for r,v in streams.items()]
            resource, rows = compacted[0]
            prefixes = []
            for action, length, source_length in zip(rows, (8,12,20,24,32,36), (24,24,12,12,24,24)):
                controller.SetFrameEvent(action.eventId, True)
                assert buffers[action.copySource].length == source_length
                actual = bytes(controller.GetBufferData(resource, 0, length))
                assert actual == ordered[:length], (action.eventId,actual.hex(),ordered[:length].hex())
                prefixes.append(dict(event=action.eventId, bytes=length,
                                     source=str(action.copySource), sha256=hashlib.sha256(actual).hexdigest()))
            readbacks = [(rid, rows) for rid, rows in streams.items()
                         if len(rows) == 1 and rows[0].copySource == resource]
            assert len(readbacks) == 1, [(str(r),len(v)) for r,v in streams.items()]
            readback, readback_rows = readbacks[0]
            controller.SetFrameEvent(readback_rows[0].eventId, True)
            assert bytes(controller.GetBufferData(readback,0,len(ordered))) == ordered
            assert not [a for a in actions if a.flags & rd.ActionFlags.Drawcall]
            messages = [dict(severity=str(m.severity),description=str(m.description))
                        for m in controller.GetDebugMessages()]
            assert not [m for m in messages if 'High' in m['severity'] or 'Error' in m['severity']], messages
            report.update(success=True, scope='Finite owning GPU index range transfer; no image claim',
                          orderedIndices=list(struct.unpack('<9I',ordered)), gpuCopyCount=6,
                          copyPrefixes=prefixes, readback=str(readback), drawCount=0, debugMessages=messages)
            path.with_suffix('.json').write_text(json.dumps(report,indent=2),encoding='utf-8')
            return
        expected = {12:struct.pack('<3I', 0,1,2), len(vertex_data):vertex_data} if resident else {
            8:struct.pack('<4H', 2,6,4,1), 12:struct.pack('<3I', 2,6,4)}
        checked = []
        for resource, action in destinations.items():
            length = buffers[resource].length
            if length not in expected:
                continue
            controller.SetFrameEvent(action.eventId, True)
            data = bytes(controller.GetBufferData(resource, 0, length))
            allowed = [expected[length]]
            if range_copy and length == 12:
                allowed.append(struct.pack('<3I', 1,2,0))
            assert data in allowed, (str(resource), length, data.hex(), [v.hex() for v in allowed])
            checked.append(dict(resource=str(resource), bytes=length, lastCopyEvent=action.eventId,
                                sha256=hashlib.sha256(data).hexdigest()))
        assert len(checked) == (3 if range_copy else 6 if resident else 4), checked
        report['checkedBuffers'] = checked
        draws = [a for a in actions if a.flags & rd.ActionFlags.Drawcall]
        assert len(draws) == (1 if resident else 0), len(draws)
        if resident:
            draw = draws[0]
            controller.SetFrameEvent(draw.eventId, True)
            pipeline = controller.GetPipelineState()
            streams = pipeline.GetVBuffers()
            assert len(streams) == 2, len(streams)
            assert streams[0].byteStride == stride and streams[1].byteStride == 24
            assert bytes(controller.GetBufferData(streams[0].resourceId, streams[0].byteOffset, len(vertex_data))) == vertex_data
            assert bytes(controller.GetBufferData(streams[1].resourceId, streams[1].byteOffset, 24)) == struct.pack('<6f',0,0,1,.25,.5,1)
            indices = pipeline.GetIBuffer()
            expected_indices = struct.pack('<3I', 1,2,0) if range_copy else expected[12]
            assert bytes(controller.GetBufferData(indices.resourceId, indices.byteOffset, 12)) == expected_indices
            mesh = controller.GetPostVSData(0,0,rd.MeshDataStage.VSOut)
            assert mesh.numIndices == 3
            data = bytes(controller.GetBufferData(mesh.vertexResourceId, mesh.vertexByteOffset, mesh.vertexByteStride*3))
            positions = [struct.unpack_from('<4f',data,i*mesh.vertexByteStride) for i in range(3)]
            oracle = [(-.75,-.5,0,1),(.625,-.5,0,1),(0,.75,0,1)]
            if range_copy:
                assert mesh.indexByteStride in (2,4), mesh.indexByteStride
                remap = bytes(controller.GetBufferData(mesh.indexResourceId, mesh.indexByteOffset,
                    mesh.indexByteStride*3))
                remap = struct.unpack('<3' + ('H' if mesh.indexByteStride == 2 else 'I'), remap)
                positions = [positions[i] for i in remap]
                oracle = [oracle[i] for i in (1,2,0)]
            assert max(abs(a-b) for row,exp in zip(positions,oracle) for a,b in zip(row,exp)) < 1.e-7
            target = descriptor_resource(pipeline.GetOutputTargets()[0])
            texture = next(t for t in controller.GetTextures() if t.resourceId == target)
            assert (texture.width,texture.height)==(64,64)
            rgba = texture_bytes(controller,target)
            center = tuple(rgba[(32*64+32)*4:(32*64+32)*4+4])
            assert center[0] == center[3] == 255 and center[1] in (63,64) and center[2] in (127,128), center
            assert rgba[:4] == bytes((0,0,0,255))
            colored = sum(rgba[i] > 0 for i in range(0,len(rgba),4))
            assert 800 < colored < 950, colored
            image = path.with_name(path.stem+'-image.bmp')
            write_bmp(str(image),64,64,[tuple(rgba[i:i+4]) for i in range(0,len(rgba),4)])
            report.update(drawEvent=draw.eventId, vertexStride=stride, postVsPositions=positions, centerRgba8=center,
                          coloredPixels=colored, image=str(image), imageSha256=hashlib.sha256(rgba).hexdigest())
        controller.SetFrameEvent(max(a.eventId for a in actions), True)
        messages = [dict(severity=str(m.severity), description=str(m.description)) for m in controller.GetDebugMessages()]
        high = [m for m in messages if 'High' in m['severity'] or 'Error' in m['severity']]
        assert not high, high
        report.update(success=True, debugMessages=messages, drawCount=len(draws))
        if range_copy:
            report.update(scope='Finite owning GPU index range copy and indexed draw',
                orderedIndices=[1,2,0])
        path.with_suffix('.json').write_text(json.dumps(report,indent=2),encoding='utf-8')
    finally:
        controller.Shutdown()
        cap.Shutdown()


if __name__ == '__main__':
    try:
        main()
        os._exit(0)
    except Exception:
        Path(os.environ['ARP_RENDERDOC_ANALYZE_CAPTURE']+'.error.txt').write_text(traceback.format_exc(),encoding='utf-8')
        os._exit(1)
