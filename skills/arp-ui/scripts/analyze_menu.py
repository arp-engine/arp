"""Run inside qrenderdoc --python against an installed pause menu capture."""
import hashlib
import json
import os
import sys
import traceback

import renderdoc as rd


def analyze(path, case):
    sys.path.insert(0, os.environ["ARP_MENU_SCRIPTS"])
    from analyze_ui_text_renderdoc import flatten, rgba8_pixels, texture_bytes, write_bmp

    width, height, scale, ox, oy, score, focus = {
        "resume": (640, 360, 1, 0, 0, 73, "resume"),
        "ship0": (640, 360, 1, 0, 0, 73, "resume"),
        "ship1": (640, 360, 1, 0, 0, 73, "resume"),
        "badge": (640, 360, 1, 0, 0, 73, "resume"),
        "font": (640, 360, 1, 0, 0, 73, "resume"),
        "zh": (640, 360, 1, 0, 0, 73, "resume"),
        "zh-update": (640, 360, 1, 0, 0, 123456, "resume"),
        "zh-anchor": (640, 360, 1, 0, 0, 73, "resume"),
        "zh-pan": (640, 360, 1, 0, 0, 73, "resume"),
        "zh-reset": (960, 600, 1.5, 0, 30, 0, "restart"),
        "restart": (960, 600, 1.5, 0, 30, 0, "restart"),
        "wide": (960, 360, 1, 160, 0, 999999, "resume"),
    }[case]
    capture = rd.OpenCaptureFile()
    controller = None
    try:
        assert capture.OpenFile(path, "", None).code == rd.ResultCode.Succeeded
        status, controller = capture.OpenCapture(rd.ReplayOptions(), None)
        assert status.code == rd.ResultCode.Succeeded and controller
        actions = flatten(controller.GetRootActions())
        draws = [a for a in actions if "Drawcall" in str(a.flags)]
        presents = [a for a in actions if "Present" in str(a.flags)]
        custom = case == "font" or case.startswith("zh")
        if case.startswith("zh"):
            labels = "游戏暂停得分 %d继续游戏重新开始" % score
        else:
            labels = ("MEN\u00da" if case == "font" else "PAUSED") + "Score %dResumeRestart" % score
        icon = case in ("ship0", "ship1", "badge")
        assert len(presents) == 1 and len(draws) == 3 + len(labels) + int(icon), len(draws)
        assert all("Indexed" in str(d.flags) and d.numIndices == 6 for d in draws)
        textures = {t.resourceId: t for t in controller.GetTextures()}
        controller.SetFrameEvent(draws[-2 if icon else -1].eventId, True)
        pipe = controller.GetPipelineState()
        target = textures[presents[0].copyDestination]
        assert pipe.GetOutputTargets()[0].resource == target.resourceId
        assert (target.width, target.height) == (width, height)
        sampled = {d.descriptor.resource for d in pipe.GetAllUsedDescriptors()
                   if d.access.stage == rd.ShaderStage.Fragment and d.descriptor.resource in textures}
        assert len(sampled) == 1, sampled
        atlas = textures[sampled.pop()]
        assert (atlas.width, atlas.height) == (768, 96 if custom else 288)
        texels = texture_bytes(controller, atlas.resourceId)
        digest = hashlib.sha256(texels).hexdigest()
        if custom:
            assert digest == os.environ["ARP_MENU_FONT_SHA256"], ("ARP-MENU-FONT-IDENTITY", digest)
        alpha = set(texels[3::4])
        assert 0 in alpha and 255 in alpha and len(alpha) > 2
        if icon:
            controller.SetFrameEvent(draws[-1].eventId, True)
            sampled = {d.descriptor.resource for d in controller.GetPipelineState().GetAllUsedDescriptors()
                       if d.access.stage == rd.ShaderStage.Fragment and d.descriptor.resource in textures}
            assert len(sampled) == 1 and atlas.resourceId not in sampled, sampled
            external = textures[sampled.pop()]
            source = rgba8_pixels(texture_bytes(controller, external.resourceId), external.format.Name())
            if case == "badge":
                # One full-frame PNG. The expected digest comes from the artist input, not the release.
                assert 0 < external.width <= 48 and 0 < external.height <= 40
                image_hash = hashlib.sha256(bytes(b for p in source for b in p)).hexdigest()
                assert image_hash == os.environ["ARP_MENU_ICON_SHA256"], ("ARP-MENU-ICON-IDENTITY", image_hash)
                left, top, iw, ih = 0, 0, external.width, external.height
            else:
                assert (external.width, external.height) == (320, 224)
                left, top, iw, ih = (0 if case == "ship0" else 44), 184, 44, 30
        controller.SetFrameEvent(presents[0].eventId, True)
        fmt = target.format.Name()
        assert "R8G8B8A8" in fmt or "B8G8R8A8" in fmt, fmt
        pixels = rgba8_pixels(texture_bytes(controller, target.resourceId), fmt)
        assert len(pixels) == width * height
        base = os.path.splitext(path)[0]
        write_bmp(base + ".bmp", width, height, pixels)

        def pixel(x, y):
            return pixels[(oy + int(scale*y))*width + ox + int(scale*x)][:3]

        # Check every pixel of the margins and the boundaries of both options.
        for i, p in enumerate(pixels):
            if not (ox <= i % width < ox+640*scale and oy <= i // width < oy+360*scale):
                assert p[:3] == (0, 0, 0), (i, p)
        background = pixel(0, 0)
        assert background != (0, 0, 0)
        levels = {}
        position = {"zh-anchor": (70, 40), "zh-pan": (30, 40)}.get(case, (64, 48))
        for name, x, y, w, h in [("title", *position, 260, 40), ("score", 384, 48, 224, 40),
                                 ("resume", 64, 126, 512, 64), ("restart", 64, 210, 512, 64)]:
            colors = {pixel(i, j) for i in range(x, x+w) for j in range(y, y+h)}
            levels[name] = len(colors)
            assert len(colors) > 2, (name, colors)
            if name in ("resume", "restart"):
                fill = pixel(x, y)
                assert fill != background and pixel(x+w-1, y+h-1) == fill
                assert pixel(x-1, y) == pixel(x+w, y) == pixel(x, y-1) == pixel(x, y+h) == background
                assert (fill[1] > fill[2] > fill[0]) == (name == focus), (name, fill)
                assert any((p[1] < fill[1] if name == focus else p[1] > fill[1]) for p in colors)
        regions = {}
        if icon:
            if case == "badge":
                regions["sourceRgba"] = image_hash
            x0, y0 = 32 - iw // 2, 68 - ih // 2
            opaque = transparent = 0
            for y in range(ih):
                for x in range(iw):
                    expected = source[(top + y) * external.width + left + x]
                    actual = pixel(x0 + x, y0 + y)
                    if expected[3] == 0:
                        assert actual == background, (x, y, actual)
                        transparent += 1
                    elif expected[3] == 255:
                        assert actual != background, (x, y, actual)
                        opaque += 1
            assert opaque and transparent
            regions["icon"] = hashlib.sha256(bytes(b for y in range(y0, y0 + ih)
                                                  for x in range(x0, x0 + iw) for b in pixel(x, y))).hexdigest()
            if case == "badge":
                regions["outsideSlot"] = hashlib.sha256(bytes(
                    b for i, p in enumerate(pixels) if not (8 <= i % width < 56 and 48 <= i // width < 88)
                    for b in p)).hexdigest()
        if case in ("zh-anchor", "zh-pan"):
            # Compare the translated label in its local coordinates, and all
            # pixels outside the label region in absolute screen coordinates.
            x, y = position
            assert all(pixel(i, j) == background for j in range(126) for i in range(384)
                       if not (x <= i < x+260 and y <= j < y+40))
            for name, data in (("anchor", (pixel(i, j) for j in range(y, y+40) for i in range(x, x+260))),
                               ("hud", (pixel(i, j) for j in range(height) for i in range(width)
                                        if j >= 126 or i >= 384))):
                regions[name] = hashlib.sha256(bytes(b for p in data for b in p)).hexdigest()
        errors = [m.description for m in controller.GetDebugMessages()
                  if "Error" in str(m.severity) or "High" in str(m.severity)]
        assert not errors, errors
        with open(base + ".json", "w") as stream:
            json.dump(dict(width=width, height=height, indexed=len(draws), atlasAlphaLevels=len(alpha),
                           atlasSha256=digest, atlasSize=[atlas.width, atlas.height],
                           expectedScore=score, focus=focus, colors=levels, errors=errors,
                           regionHashes=regions), stream)
    finally:
        if controller:
            controller.Shutdown()
        capture.Shutdown()


try:
    analyze(os.environ["ARP_MENU_CAPTURE"], os.environ["ARP_MENU_CASE"])
except Exception:
    with open(os.environ["ARP_MENU_CAPTURE"] + ".error.txt", "w") as stream:
        traceback.print_exc(file=stream)
    os._exit(1)
os._exit(0)
