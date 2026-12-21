"""Run with qrenderdoc --python. Verify the sprite2d and lit3d fixtures at Present."""
from collections import Counter
import json
import math
import os
import struct
import sys
import traceback


def check_fxaa(source, output, width, threshold):
    """Compare the five taps and directional blend in fxaa.slang in UNORM8 space."""
    def luminance(color):
        return .299 * color[0] + .587 * color[1] + .114 * color[2]

    assert len(source) == len(output)
    luma = {c: luminance(c) for c in set(source)}
    changed = 0
    for i, center in enumerate(source):
        x = i % width
        west = source[i - 1] if x else center
        east = source[i + 1] if x + 1 < width else center
        north = source[i - width] if i >= width else center
        south = source[i + width] if i + width < len(source) else center
        samples = (luma[center], luma[west], luma[east], luma[north], luma[south])
        if max(samples) - min(samples) < threshold * 255:
            assert output[i] == center, (i, center, output[i])
            continue
        c, w, e, n, s = samples
        a, b = ((north, south) if abs(w - c) + abs(e - c) >= abs(n - c) + abs(s - c)
                else (west, east))
        wanted = [center[k] + .75 * (a[k] + b[k] - 2 * center[k]) / 4 for k in range(3)]
        assert output[i][3] == center[3]
        assert all(abs(v - t) <= .501 for v, t in zip(output[i], wanted)), (i, wanted, output[i])
        changed += int(output[i] != center)
    return changed


def check_particles(pixels, expected, draws, controller):
    assert len(draws) == 1 and draws[0].numIndices == 6
    count = 256 if expected == "particles-limit" else 1
    assert draws[0].numInstances == count + 1, draws[0].numInstances
    controller.SetFrameEvent(draws[0].eventId, True)
    assert controller.GetPipelineState().GetColorBlends()[0].enabled
    finish = expected in ("finish-front", "finish-behind")
    behind = expected in ("particles-behind", "finish-behind")
    if finish:
        # A hidden particle still has to be drawn before the opaque resting sprite.
        batch = sprite_batches(controller, draws)[0]
        actor, spark = (0, 0, 8, 8), (8, 0, 8, 8)
        assert batch["rects"] == ([spark, actor] if behind else [actor, spark]), batch
    # In mixed2d the first post-completion tick spawns the particle, the next
    # ages it 1/16 s out of 1/4 s. The sprite2d fixture samples at half life.
    size = 90 if finish else 128
    remaining = .75 if finish else .5
    cx = 320 if finish or expected == "particles-world" else 384
    alpha = remaining * 128 / 255
    visible = 0
    for i, color in enumerate(pixels):
        y, x = divmod(i, 640)
        base = abs(x + .5 - 320) < size / 2 and abs(y + .5 - 180) < size / 2
        background = ((255, 50, 20) if y < 180 else (30, 210, 70)) if base else pixels[0][:3]
        covered = max(abs(x + .5 - cx), abs(y + .5 - 180)) < size * remaining / 2
        if covered and not (base and behind):
            visible += 1
            opacity = 1 - (1 - alpha)**count
            wanted = [a * opacity + b * (1 - opacity)
                      for a, b in zip((40, 80, 255), background)]
            # Bound repeated UNORM8 rounding by the geometric sum of per-blend errors.
            tolerance = math.ceil(.5 * opacity / alpha) + 1
            assert all(abs(a - b) <= tolerance for a, b in zip(color, wanted)), (x, y, color, wanted)
        else:
            assert color[:3] == background, (x, y, color, background)
    return dict(mode=expected, instances=count + 1, particleCenterX=cx, visiblePixels=visible)


def sprite_rects(raw, count, width, height):
    # scene_2d_sprites.VertexInput: six float4 attributes, UV origin/extent in TEXCOORD3.
    layout = struct.Struct("<24f")
    if count <= 0 or len(raw) != count * layout.size:
        raise ValueError("ARP-SPRITE-INSTANCE-SIZE")
    rects = []
    for row in layout.iter_unpack(raw):
        uv = row[12:16]
        if not all(math.isfinite(v) and 0 <= v <= 1 for v in uv):
            raise ValueError("ARP-SPRITE-UV")
        texels = [v * size for v, size in zip(uv, (width, height) * 2)]
        rect = tuple(round(v) for v in texels)
        # Only integer atlas rectangles, allowing binary32 normalization error.
        if not all(math.isclose(a, b, rel_tol=2 ** -23) for a, b in zip(texels, rect)):
            raise ValueError("ARP-SPRITE-UV")
        x, y, w, h = rect
        if not w or not h or x + w > width or y + h > height:
            raise ValueError("ARP-SPRITE-UV")
        rects.append(rect)
    return rects


def sprite_batches(controller, draws):
    textures = {t.resourceId: t for t in controller.GetTextures()}
    batches = []
    if not draws:
        raise ValueError("ARP-SPRITE-NO-DRAWS")
    for draw in draws:
        controller.SetFrameEvent(draw.eventId, True)
        pipe = controller.GetPipelineState()
        buffers = pipe.GetVBuffers()
        if (draw.numIndices != 6 or "Indexed" in str(draw.flags) or not buffers
                or buffers[0].byteStride != 96 or not pipe.GetColorBlends()[0].enabled
                or pipe.GetShaderReflection(rd.ShaderStage.Vertex).entryPoint != "vertexMain"
                or pipe.GetShaderReflection(rd.ShaderStage.Fragment).entryPoint != "fragmentMain"):
            raise ValueError(f"ARP-SPRITE-LAYOUT {draw.eventId}")
        bound = {item.descriptor.resource for item in pipe.GetAllUsedDescriptors()
                 if item.access.stage == rd.ShaderStage.Fragment and item.descriptor.resource in textures}
        if len(bound) != 1:
            raise ValueError(f"ARP-SPRITE-ATLAS {draw.eventId}")
        atlas = textures[bound.pop()]
        vb = buffers[0]
        offset = vb.byteOffset + draw.instanceOffset * vb.byteStride
        raw = controller.GetBufferData(vb.resourceId, offset, vb.byteStride * draw.numInstances)
        rects = sprite_rects(raw, draw.numInstances, atlas.width, atlas.height)
        batches.append(dict(event=draw.eventId, atlas=str(atlas.resourceId), width=atlas.width,
                            height=atlas.height, instances=draw.numInstances, rects=rects))
    return batches


def check_skyrelay(controller, draws, pixels, feedback):
    # Replay tick 181 = 151 active steps. The first light was collected seven
    # steps ago; the next two signals are visible. UVs reference cooked slices.
    ship, sparks, score = (0, 6, "POINTS 1") if feedback else (1, 12, "LIGHTS 1")
    assert [a.numInstances for a in draws] == [4 + sparks, len(f"SKY RELAY{score}BEST 8LIVES 3IN FLIGHT")]
    batches = sprite_batches(controller, draws)
    assert [(b["width"], b["height"]) for b in batches] == [(320, 224), (768, 288)]
    for index, batch in enumerate(batches):
        rects = batch["rects"]
        if index == 0:
            assert Counter(rects) == {(0, 0, 320, 180): 1, (44 * ship, 184, 44, 30): 1,
                                      (182, 185, 19, 23): 2, (204, 186, 5, 5): sparks}, rects
        else:
            # Reference slices from the shipped 24px ui.menu font.atlas.yaml.
            # Both labels have the same instance count, so check the ordered UVs.
            glyphs = {" ": (0, 0, 6, 1), "1": (48, 48, 13, 17), "G": (336, 96, 17, 17),
                      "H": (384, 96, 17, 17), "I": (432, 96, 8, 17), "L": (576, 96, 12, 17),
                      "N": (672, 96, 18, 17), "O": (720, 96, 18, 17), "P": (0, 144, 14, 17),
                      "S": (144, 144, 12, 17), "T": (192, 144, 13, 17)}
            start = len("SKY RELAY")
            actual = rects[start:start + len(score)]
            assert actual == [glyphs[c] for c in score], ("RELAY-SCORE-GLYPHS", score, actual)
    assert len({b["atlas"] for b in batches}) == 2
    for start in (0, 486):
        band = pixels[start * 960:(start + 54) * 960]
        rows = {i // 960 for i, (r, g, b, a) in enumerate(band) if r > 230 and g > 180}
        assert rows and min(rows) >= 10 and max(rows) < 44, rows
    return dict(particles=sparks, ship=ship, scoreLabel=score, beacons=2, atlases=2, glyphs=draws[1].numInstances)


def analyze(path, expected):
    sys.path.insert(0, os.environ["ARP_SPRITE_ANALYZER"])
    from analyze_ui_text_renderdoc import flatten, rgba8_pixels, texture_bytes, write_bmp

    capture = rd.OpenCaptureFile()
    controller = None
    try:
        assert capture.OpenFile(path, "", None).code == rd.ResultCode.Succeeded
        status, controller = capture.OpenCapture(rd.ReplayOptions(), None)
        assert status.code == rd.ResultCode.Succeeded and controller
        actions = flatten(controller.GetRootActions())
        draws = [a for a in actions if "Drawcall" in str(a.flags)]
        present = [a for a in actions if "Present" in str(a.flags)]
        assert len(present) == 1, len(present)
        controller.SetFrameEvent(present[0].eventId, True)
        target = next(t for t in controller.GetTextures() if t.resourceId == present[0].copyDestination)
        relay = expected in ("skyrelay", "skyrelay-feedback")
        if expected != "project":
            assert (target.width, target.height) == ((960, 540) if relay else (640, 360))
        fmt = target.format.Name()
        assert "R8G8B8A8" in fmt or "B8G8R8A8" in fmt, fmt
        pixels = rgba8_pixels(texture_bytes(controller, target.resourceId), fmt)
        assert len(pixels) == target.width * target.height
        output = os.path.splitext(path)[0]
        write_bmp(output + ".bmp", target.width, target.height, pixels)
        report = {"draws": len(draws), "format": fmt, "present": present[0].eventId,
                  "width": target.width, "height": target.height}
        if expected in ("upload-shadow", "reuse-shadow"):
            assert len(draws) == 3
            receiver = draws[1]
            controller.SetFrameEvent(receiver.eventId, True)
            # Match the actual sampled color texture, not a pass label or the shadow depth map.
            textures = {t.resourceId for t in controller.GetTextures() if "R8G8B8A8" in t.format.Name()}
            sampled = {item.descriptor.resource for item in controller.GetPipelineState().GetAllUsedDescriptors()
                       if item.access.stage == rd.ShaderStage.Fragment and item.descriptor.resource in textures}
            assert len(sampled) == 1, sampled
            copies = [a.eventId for a in actions if a.flags & rd.ActionFlags.Copy and a.copyDestination in sampled]
            if expected == "upload-shadow":
                assert len(copies) == 1 and copies[0] < receiver.eventId, (copies, receiver.eventId)
            else:
                assert not copies, copies
            report.update(paintTexture=str(next(iter(sampled))), paintCopies=copies, receiver=receiver.eventId)
            expected = "fxaa-shadow"
        if expected in ("fxaa", "fxaa-shadow", "fxaa-high"):
            assert len(draws) == (3 if expected == "fxaa-shadow" else 2)
            controller.SetFrameEvent(draws[-2].eventId, True)
            source = controller.GetPipelineState().GetOutputTargets()[0].resource
            assert source != target.resourceId
            image = next(t for t in controller.GetTextures() if t.resourceId == source)
            assert (image.width, image.height) == (target.width, target.height)
            assert "R8G8B8A8" in image.format.Name()
            before = rgba8_pixels(texture_bytes(controller, source), image.format.Name())
            write_bmp(output + "-input.bmp", image.width, image.height, before)
            controller.SetFrameEvent(draws[-1].eventId, True)
            pipe = controller.GetPipelineState()
            assert pipe.GetOutputTargets()[0].resource == target.resourceId
            assert any(item.access.stage == rd.ShaderStage.Fragment and item.descriptor.resource == source
                       for item in pipe.GetAllUsedDescriptors())
            assert "Indexed" not in str(draws[-1].flags)
            assert draws[-1].numIndices == 3 and draws[-1].numInstances == 1
            threshold = 1. if expected == "fxaa-high" else .125
            changed = check_fxaa(before, pixels, target.width, threshold)
            if expected == "fxaa":
                assert changed > 0
            if expected == "fxaa-high":
                assert changed == 0
            report.update(post=expected, source=str(source), threshold=threshold, changedPixels=changed)
            # Validate the actual pre-filter scene using the same lighting/shadow oracles.
            expected = "shadow-left" if expected == "fxaa-shadow" else "lit"
            draws, pixels = draws[:-1], before
        if expected == "project":
            report.update(mode="project", batches=sprite_batches(controller, draws))
        elif expected in ("tile-wall", "tile-open"):
            # Default four-unit view at 90 px/unit, origin at the lower left.
            batches = sprite_batches(controller, draws)
            assert len(batches) == 1 and (batches[0]["width"], batches[0]["height"]) == (16, 8)
            floor = (0, 0, 8, 8)
            wall = (8, 0, 8, 8)
            assert batches[0]["rects"] == [floor, wall if expected == "tile-wall" else floor], batches
            background = pixels[0]
            wanted = [(v * 128 + b * 127) / 255 for v, b in zip((40, 80, 255), background)]
            for i, pixel in enumerate(pixels):
                y, x = divmod(i, 640)
                if y < 270 or x < 140 or x >= 320:
                    assert pixel == background, (x, y, pixel)
                elif x >= 230 and expected == "tile-wall":
                    assert all(abs(k - v) <= 1 for k, v in zip(pixel, wanted)), (x, y, pixel, wanted)
                else:
                    assert pixel[:3] in ((255, 50, 20), (30, 210, 70)), (x, y, pixel)
                    if x >= 230:
                        assert pixel == pixels[i - 90], (x, y, pixel)
            report.update(mode=expected, batches=batches, bounds=[140, 270, 319, 359], tilePixels=90 * 90)
        elif relay:
            report.update(check_skyrelay(controller, draws, pixels, expected == "skyrelay-feedback"))
        elif expected in ("particles-front", "particles-world", "particles-behind", "particles-limit",
                          "finish-front", "finish-behind"):
            report.update(check_particles(pixels, expected, draws, controller))
        elif expected == "grid":
            assert len(draws) == 1 and draws[0].numIndices == 6 and draws[0].numInstances == 1024
            assert (target.width, target.height) == (640, 360)
            colors = Counter(pixel[:3] for pixel in pixels)
            assert colors[(255, 50, 20)] == colors[(30, 210, 70)] == 1024 * 32
            assert colors[pixels[0][:3]] == len(pixels) - 1024 * 64
            for i, pixel in enumerate(pixels):
                y, x = divmod(i, 640)
                row, dy = divmod(y - 21, 10)
                col, dx = divmod(x - 37, 18)
                visible = 0 <= row < 32 and 0 <= col < 32 and dy < 8 and dx < 8
                assert visible == (pixel != pixels[0]), (x, y)
            report.update(mode="grid", instances=1024, pixels=1024 * 64)
        elif expected == "clear":
            assert not draws and set(pixels) == {(0, 255, 0, 255)}, set(pixels)
            report["clearPixels"] = len(pixels)
        elif expected in ("shadow-off", "shadow-left", "shadow-right"):
            shadowed = expected != "shadow-off"
            assert len(draws) == (2 if shadowed else 1)
            assert all("Indexed" in str(d.flags) and d.numIndices == 12 and d.numInstances == 1
                       for d in draws)
            if shadowed:
                controller.SetFrameEvent(draws[0].eventId, True)
                caster = controller.GetPipelineState().GetDepthTarget().resource
                depth = next(t for t in controller.GetTextures() if t.resourceId == caster)
                assert (depth.width, depth.height, depth.format.Name()) == (512, 512, "D32")
                controller.SetFrameEvent(draws[1].eventId, True)
                receiver = controller.GetPipelineState()
                assert receiver.GetDepthTarget().resource != caster
                assert any(item.access.stage == rd.ShaderStage.Fragment and item.descriptor.resource == caster
                           for item in receiver.GetAllUsedDescriptors())
                report["shadowMap"] = str(caster)
            colors = Counter(pixels)
            assert colors.pop((0, 0, 0, 255)) > 0
            # RGB for both opaque swatches at cos(theta)=.8. Only the receiver
            # can be shadowed. Camera and model are fixed by the standard fixture.
            direct = .25 + .75 * .8
            def matches(c, k, base):
                return c[3] == 255 and all(abs(x - y * k) <= .501 for x, y in zip(c, base))
            swatches = ((255, 50, 20), (30, 210, 70))
            assert all(any(matches(c, direct, base) for c in colors) for base in swatches), colors
            occluded = {c for c in colors if any(matches(c, .25, base) for base in swatches)}
            assert len(colors) == 2 + int(shadowed) and len(occluded) == int(shadowed), colors
            report.update(mode=expected, shadowPixels=sum(colors[c] for c in occluded))
            if shadowed:
                xs = [i % 640 for i, c in enumerate(pixels) if c in occluded]
                ys = [i // 640 for i, c in enumerate(pixels) if c in occluded]
                scale = 180 / math.tan(math.radians(45) / 2) / 2
                side = -1 if expected == "shadow-left" else 1
                x = 320 + side * .5 * .75 * scale
                target_bounds = (x - .14 * scale, 180 - .18 * scale,
                                 x + .14 * scale, 180 + .18 * scale)
                bounds = (min(xs), min(ys), max(xs) + 1, max(ys) + 1)
                # One light texel at the receiver plane plus raster rounding.
                tolerance = 3 / 512 / .8 * scale + 1
                assert all(abs(a - b) <= tolerance for a, b in zip(bounds, target_bounds)), bounds
                assert len(xs) == (bounds[2] - bounds[0]) * (bounds[3] - bounds[1])
                report.update(shadowBounds=bounds, predictedX=x)
        elif expected in ("lit", "ambient", "tint"):
            assert len(draws) == 1 and draws[0].numIndices == 3 and draws[0].numInstances == 1
            assert "Indexed" in str(draws[0].flags)
            controller.SetFrameEvent(draws[0].eventId, True)
            pipe = controller.GetPipelineState()
            assert pipe.GetShaderReflection(rd.ShaderStage.Fragment).entryPoint == "fragmentMain"
            assert not pipe.GetColorBlends()[0].enabled
            depth = next(t for t in controller.GetTextures() if t.resourceId == pipe.GetDepthTarget().resource)
            assert (depth.width, depth.height) == (640, 360)
            # The supplied linear atlas contains three RGB colors. Opaque Lambert,
            # unit cosine, ambient .25, direct light .75 or zero; UNORM rounding.
            colors = Counter(pixels)
            background = colors.pop((0, 0, 0, 255))
            assert 0 < background < len(pixels) and len(colors) == 3, colors
            intensity = .25 if expected == "ambient" else 1.
            red = .5 if expected == "tint" else 1.
            for r, g, b in ((255, 50, 20), (30, 210, 70), (40, 80, 255)):
                wanted = (r * red * intensity, g * intensity, b * intensity, 255)
                assert any(all(abs(v - w) <= .5 for v, w in zip(c, wanted)) for c in colors), colors
            report.update(depth=depth.format.Name(), mode=expected, litPixels=sum(colors.values()),
                          colors=[{"rgba": c, "pixels": n} for c, n in sorted(colors.items())])
        else:
            assert len(draws) == 1 and draws[0].numIndices == 6 and draws[0].numInstances == 1
            controller.SetFrameEvent(draws[0].eventId, True)
            pipe = controller.GetPipelineState()
            assert pipe.GetShaderReflection(rd.ShaderStage.Fragment).entryPoint == "fragmentMain"
            assert pipe.GetColorBlends()[0].enabled
            center_x = 320 if expected in ("bgr", "sequence-left", "sequence-right") else int(expected)
            assert 64 <= center_x <= 576
            region = [i for i, color in enumerate(pixels) if color != pixels[0]]
            assert len(region) == 128 * 128, len(region)
            bounds = [min(i % 640 for i in region), min(i // 640 for i in region),
                      max(i % 640 for i in region), max(i // 640 for i in region)]
            assert bounds == [center_x - 64, 116, center_x + 63, 243], bounds
            red = sum(r > max(g, b) for r, g, b, _ in (pixels[i] for i in region))
            green = sum(g > max(r, b) for r, g, b, _ in (pixels[i] for i in region))
            blue = sum(b > max(r, g) for r, g, b, _ in (pixels[i] for i in region))
            colors = (red, green, blue)
            if expected == "sequence-right":
                # Right slice: straight RGBA (40,80,255,128) over the clear color.
                wanted = [(v * 128 + b * 127) / 255 for v, b in zip((40, 80, 255), pixels[0])]
                assert colors == (0, 0, 16384), colors
                assert all(all(abs(k - v) <= 1 for k, v in zip(pixels[i], wanted))
                           for i in region), (pixels[region[0]], wanted)
                report.update(slice="right", rgba=pixels[region[0]])
            else:
                assert colors == ((0, 8192, 8192) if expected == "bgr" else (8192, 8192, 0)), colors
                if expected == "sequence-left":
                    report.update(slice="left")
            report.update(bounds=bounds, red=red, green=green, blue=blue)
        errors = [m.description for m in controller.GetDebugMessages() if "Error" in str(m.severity)]
        assert not errors, errors
        with open(output + ".json", "w") as stream:
            json.dump(report, stream)
    finally:
        if controller:
            controller.Shutdown()
        capture.Shutdown()


if __name__ == "__main__" or "pyrenderdoc" in globals():
    import renderdoc as rd
    try:
        analyze(os.environ["ARP_SPRITE_CAPTURE"], os.environ["ARP_SPRITE_EXPECT"])
    except Exception:
        with open(os.environ["ARP_SPRITE_CAPTURE"] + ".error.txt", "w") as stream:
            traceback.print_exc(file=stream)
        os._exit(1)
    os._exit(0)
