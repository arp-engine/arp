import json
import os
from pathlib import Path
import sys
import traceback

import renderdoc as rd

sys.path.insert(0, str(Path(os.environ["ARP_REPO_ROOT"]) / "tests/tools"))
from analyze_ui_text_renderdoc import descriptor_resource, flatten, rgba8_pixels, texture_bytes, write_bmp

root = Path(os.environ["ARP_WEBGL_PROGRAM_CAPTURE"])


def check(capture_path):
    capture = rd.OpenCaptureFile()
    capture.OpenFile(str(capture_path), "", None)
    status, replay = capture.OpenCapture(rd.ReplayOptions(), None)
    assert status.code == rd.ResultCode.Succeeded
    shapes = ([3, 3, 2], [2])
    expected = ((64, 16, 1, 128), (137, 71, 13, 255))
    matches = []
    try:
        textures = {t.resourceId: t for t in replay.GetTextures()}
        for action in flatten(replay.GetRootActions()):
            if not action.flags & rd.ActionFlags.Drawcall or action.numIndices != 3:
                continue
            replay.SetFrameEvent(action.eventId, True)
            pipe = replay.GetPipelineState()
            shape = [a.format.compCount for a in pipe.GetVertexInputs() if a.used]
            if shape not in shapes:
                continue
            for target in map(descriptor_resource, pipe.GetOutputTargets()):
                image = textures.get(target)
                if image is None or (image.width, image.height) != (64, 64):
                    continue
                actual = rgba8_pixels(texture_bytes(replay, target), image.format.Name())
                if len(actual) != 4096:
                    continue
                role = shapes.index(shape)
                if not all(all(abs(c - x) <= 1 for c, x in zip(p, expected[role])) for p in actual):
                    raise ValueError((capture_path.name, action.eventId, role, actual[0]))
                screenshot = capture_path.with_name(f"{capture_path.stem}-{len(matches)}.bmp")
                write_bmp(str(screenshot), 64, 64, actual)
                matches.append({"role": ("surface", "display")[role], "event": action.eventId,
                                "firstPixel": actual[0], "verifiedPixels": len(actual),
                                "image": str(screenshot)})
        sequence = ["surface", "surface", "display"]
        scene_count, remainder = divmod(len(matches), len(sequence))
        assert not remainder, (capture_path.name, matches)
        assert [item["role"] for item in matches] == sequence * scene_count, matches
        errors = [m.description for m in replay.GetDebugMessages() if "Error" in str(m.severity)]
        assert not errors, errors
    finally:
        replay.Shutdown()
        capture.Shutdown()
    return {"capture": str(capture_path), "draws": matches}


try:
    frames = [check(path) for path in sorted(root.glob("program_frame*.rdc"))]
    assert frames, "No RenderDoc captures"
    drawn_frames = sum(bool(frame["draws"]) for frame in frames)
    assert drawn_frames >= 2, "Too few captures contain draws from the scene"
    report = {"success": True, "drawnFrames": drawn_frames, "frames": frames}
except Exception:
    report = {"success": False, "error": traceback.format_exc()}
(root / "replay.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
os._exit(0 if report["success"] else 1)
