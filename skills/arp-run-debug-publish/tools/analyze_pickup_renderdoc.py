"""Replay the stock Window2D pickup or tile-room captures inside qrenderdoc."""
import json
import os
import struct
import sys
import traceback

import renderdoc as rd

sys.path.insert(0, os.environ["ARP_RENDERDOC_TOOLS"])
from analyze_ui_text_renderdoc import descriptor_resource, flatten


def hud_text(controller, draw):
    controller.SetFrameEvent(draw.eventId, True)
    pipe = controller.GetPipelineState()
    vb = pipe.GetVBuffers()[0]
    assert vb.byteStride == 96 and pipe.GetColorBlends()[0].enabled
    offset = vb.byteOffset + draw.instanceOffset * vb.byteStride
    raw = controller.GetBufferData(vb.resourceId, offset, vb.byteStride * draw.numInstances)
    # StaticBitmapFontRasterizer places ASCII 32..126 on a 16 by 6 grid.
    return "".join(chr(32 + round(row[12] * 16) + 16 * round(row[13] * 6))
                   for row in struct.iter_unpack("<24f", raw))


def analyze_room(controller, case):
    expected = {"Initial": "COINS 10KEY NOSTAGE 0", "Arrival": "COINS 15KEY YESSTAGE 1",
                "Finish": "COINS 15KEY NOSTAGE 2", "Restored": "COINS 15KEY YESSTAGE 1",
                "Approach": "COINS 15KEY YESSTAGE 1", "Blocked": "COINS 15KEY YESSTAGE 1"}.get(case)
    draws = [a for a in flatten(controller.GetRootActions()) if a.flags & rd.ActionFlags.Drawcall]
    assert len(draws) == (2 if expected else 1) and all(d.numIndices == 6 for d in draws)
    assert draws[0].numInstances == 49
    controller.SetFrameEvent(draws[0].eventId, True)
    pipe = controller.GetPipelineState()
    vb = pipe.GetVBuffers()[0]
    assert vb.byteStride == 96 and pipe.GetColorBlends()[0].enabled
    data = controller.GetBufferData(vb.resourceId, vb.byteOffset, 49 * vb.byteStride)
    rows = list(struct.iter_unpack("<24f", data))
    # Stock atlas: deck, wall, vent, actor, lamp. Tile and actor pivots are centered.
    x, tile = {"Wall": (2, 1), "Passage": (3, 0), "Portal": (5, 2), "PortalDefault": (6, 2),
               "Resume": (4, 2), "ResumeDefault": (5, 2), "Initial": (1, 1),
               "Arrival": (5, 2), "Finish": (6, 2), "Restored": (5, 2),
               "Approach": (6, 2), "Blocked": (6, 2)}[case]
    y = 1 if case in ("Approach", "Blocked") else 2
    assert rows[-1][:2] == (x, y) and round(rows[-1][12] * 5) == 3
    cells = {row[:2]: round(row[12] * 5) for row in rows[:-1]}
    assert len(cells) == 48 and cells[3, 2] == tile
    if case in ("Portal", "PortalDefault", "Resume", "ResumeDefault") or (expected and case != "Initial"):
        assert cells[1, 1] == 2 and cells[4, 1] == 1
    report = dict(case=case, instances=len(rows), actorX=x + 0.5, actorY=y + 0.5, tileSlice=tile)
    if expected:
        if case != "Initial":
            assert [pos for pos, index in cells.items() if index == 4] == [(6, 2)]
            report["objective"] = [6.5, 2.5]
        report["hud"] = hud_text(controller, draws[1])
        assert report["hud"] == expected, report
    return report


def analyze(controller, frame):
    # The left slice is the score marker. The bar switches to right at tick 9.
    # Six right-slice particles expire after half a second at 60 Hz.
    left, right = {0: (2, 0), 1: (2, 6), 12: (1, 7), 40: (2, 0)}[frame]
    draws = [a for a in flatten(controller.GetRootActions()) if a.flags & rd.ActionFlags.Drawcall]
    assert len(draws) == 2 and all(a.numIndices == 6 for a in draws)
    assert draws[0].numInstances == left + right and draws[1].numInstances == 7
    controller.SetFrameEvent(draws[0].eventId, True)
    pipe = controller.GetPipelineState()
    vb = pipe.GetVBuffers()[0]
    assert vb.byteStride == 96 and pipe.GetColorBlends()[0].enabled
    raw = controller.GetBufferData(vb.resourceId, vb.byteOffset, vb.byteStride * (left + right))
    rects = [row[12:16] for row in struct.iter_unpack("<24f", raw)]
    assert rects.count((0.0, 0.0, 0.5, 1.0)) == left, rects
    assert rects.count((0.5, 0.0, 0.5, 1.0)) == right, rects
    text = hud_text(controller, draws[1])
    assert text == ("SCORE 0" if frame == 0 else "SCORE 1"), text
    return dict(frame=frame, instances=len(rects), left=left, right=right, hud=text)


def evidence(controller, path):
    if "ARP_ROOM_CASE" in os.environ:
        report = analyze_room(controller, os.environ["ARP_ROOM_CASE"])
    else:
        report = analyze(controller, int(os.environ["ARP_PICKUP_FRAME"]))
    pipe = controller.GetPipelineState()
    pic = rd.TextureSave()
    pic.resourceId = descriptor_resource(pipe.GetOutputTargets()[0])
    pic.destType = rd.FileType.PNG
    assert controller.SaveTexture(pic, path + ".png").code == rd.ResultCode.Succeeded
    errors = [m.description for m in controller.GetDebugMessages() if "Error" in str(m.severity)]
    assert not errors, errors
    return dict(report, errors=errors)


path = os.environ["ARP_RENDERDOC_ANALYZE_CAPTURE"]
try:
    capture = rd.OpenCaptureFile()
    assert capture.OpenFile(path, "", None).code == rd.ResultCode.Succeeded
    status, replay = capture.OpenCapture(rd.ReplayOptions(), None)
    assert status.code == rd.ResultCode.Succeeded and replay
    try:
        report = evidence(replay, path)
        with open(path + ".json", "w") as output:
            json.dump(report, output)
    finally:
        replay.Shutdown()
        capture.Shutdown()
except Exception:
    with open(path + ".error.txt", "w") as output:
        traceback.print_exc(file=output)
    os._exit(1)
os._exit(0)
