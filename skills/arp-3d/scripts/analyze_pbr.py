"""Replay the two-node or Wave PBR regression with qrenderdoc --python."""
import hashlib
import struct
import json
import math
import os
import sys
import traceback

def project_section(clip, width, height):
    """Post-VS bounds before clipping, not a visibility or occlusion test."""
    if not clip or not all(math.isfinite(v) for point in clip for v in point):
        raise ValueError("ARP-PBR-POSTVS")
    inside = sum(0 <= z <= w and w > 0 and abs(x) <= w and abs(y) <= w for x, y, z, w in clip)
    behind = sum(w <= 0 for x, y, z, w in clip)
    bounds = None
    if not behind:
        bounds = [limit((v[k] / v[3] + 1) * size / 2 for v in clip)
                  for k, size in enumerate((width, height)) for limit in (min, max)]
    return dict(vertices=len(clip), inside=inside, behind=behind, bounds=bounds)


def project_slots(pipe, images):
    # Resource indices refer to the reflected read-only list, not the order
    # of descriptors or a presumed one-to-one mapping of slots to images.
    reflection = pipe.GetShaderReflection(rd.ShaderStage.Fragment)
    slots = {}
    for item in pipe.GetAllUsedDescriptors():
        if item.access.stage != rd.ShaderStage.Fragment or item.descriptor.resource not in images:
            continue
        index = item.access.index
        if not 0 <= index < len(reflection.readOnlyResources):
            raise ValueError("ARP-PBR-DESCRIPTOR")
        name = reflection.readOnlyResources[index].name
        image = images[item.descriptor.resource]
        if name in slots:
            raise ValueError("ARP-PBR-DUPLICATE-SLOT " + name)
        slots[name] = dict(resource=str(image.resourceId), width=image.width,
                           height=image.height, format=image.format.Name())
    colors = {"BaseColorTexture", "EmissiveTexture"}
    if set(slots) != colors | {"NormalTexture", "MetallicRoughnessTexture", "OcclusionTexture"}:
        raise ValueError("ARP-PBR-SLOTS")
    for name, image in slots.items():
        if ("SRGB" in image["format"].upper()) != (name in colors):
            raise ValueError("ARP-PBR-COLORSPACE " + name)
    return slots


def check_deck_uv(controller, pipe, clip, pixels, width, height):
    # ScenePbrVertex consists of five float4s. Select the first walkable top
    # from the captured positions and normals, not from the UVs under test.
    buffers = {b.resourceId: b.length for b in controller.GetBuffers()}
    vertices = {item.descriptor.resource for item in pipe.GetAllUsedDescriptors()
                if item.access.stage == rd.ShaderStage.Vertex
                and buffers.get(item.descriptor.resource) == 80 * len(clip)}
    assert len(vertices) == 1, ("DOCK-UV-VERTICES", len(clip), buffers)
    raw = controller.GetBufferData(vertices.pop(), 0, 80 * len(clip))
    top = [(v, p) for v, p in zip(struct.iter_unpack("<20f", raw), clip) if v[4:7] == (0, 1, 0)]
    assert len(top) == 6, ("DOCK-UV-SURFACE", top)
    xmin, xmax = sorted({v[0] for v, _ in top})
    zmin, zmax = sorted({v[2] for v, _ in top})
    corners = {}
    for vertex, projected in top:
        u, v = int(vertex[0] == xmax), int(vertex[2] == zmax)
        assert vertex[12:14] == (u, v), ("DOCK-UV-ORIENTATION", vertex, u, v)
        assert vertex[8:12] == (1, 0, 0, -1), ("DOCK-UV-TANGENT", vertex)
        corners[u, v] = projected
    assert len(corners) == 4 and xmax > xmin and zmax > zmin
    samples = []
    for u, v in ((.25, .25), (.75, .25), (.25, .75), (.75, .75)):
        # Interpolate in clip space before the perspective divide.
        x, y, _, w = [sum((u if i else 1-u) * (v if j else 1-v) * p[k]
                          for (i, j), p in corners.items()) for k in range(4)]
        px, py = int((x/w + 1) * width/2), int((y/w + 1) * height/2)
        assert 0 <= px < width and 0 <= py < height
        samples.append(dict(uv=[u, v], pixel=[px, py], rgb=pixels[py*width + px][:3]))
    # The white quadrant and each primary must outrank the two quadrants
    # without that channel, even after lighting and display conversion.
    for channel in range(3):
        values = [sample["rgb"][channel] for sample in samples]
        assert min(values[channel], values[3]) > max(values[i] for i in range(3) if i != channel), (
            "DOCK-UV-COLORS", samples)
    return samples


def analyze(path):
    sys.path.insert(0, os.environ["ARP_PBR_ANALYZER"])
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
        profile = os.environ.get("ARP_PBR_PROFILE", "static")
        project = profile == "project"
        if not project:
            assert (target.width, target.height) == (640, 360)
        fmt = target.format.Name()
        assert "R8G8B8A8" in fmt or "B8G8R8A8" in fmt, fmt
        pixels = rgba8_pixels(texture_bytes(controller, target.resourceId), fmt)
        assert len(pixels) == target.width * target.height
        output = os.path.splitext(path)[0]
        write_bmp(output + ".bmp", target.width, target.height, pixels)
        report = {"draws": len(draws), "format": fmt, "present": present[0].eventId,
                  "width": target.width, "height": target.height}
        assert profile in ("project", "static", "wave", "wave-paint", "wave-placed", "ridge", "dock", "dock-signal", "dock-camera",
                           "dock-uv", "dock-reach", "dock-aligned"), profile
        wave = profile in ("wave", "wave-paint", "wave-placed")
        dock = profile.startswith("dock")
        if project:
            if len(draws) < 2 or draws[-1].numIndices != 3 or any(
                    d.numInstances != 1 or "Indexed" in str(d.flags) for d in draws):
                raise ValueError("ARP-PBR-DRAW-LAYOUT")
            report.update(profile=profile, sections=[], transfer=draws[-1].eventId)
        elif dock:
            # Five pilot sections, seven decks, one floating marker, display transfer.
            deck = [2, 1, 3, 2] if profile in ("dock-signal", "dock-camera") else [2, 1, 3]
            expected = [5, 9, 3, 4, 4] + deck * 8
            assert [d.numIndices for d in draws] == [84*n for n in expected] + [3], report
            report.update(profile=profile, sectionHashes=[], centers=[], pilotBounds=[], deckSections=len(deck))
        elif wave:
            # Octagonal prisms: six front and back triangles each, sixteen side triangles.
            assert [d.numIndices for d in draws] == [84*n for n in (5, 9, 3, 4, 4)] + [3], report
            report.update(sectionHashes=[], palette=[], sectionCenters=[])
        elif profile == "ridge":
            assert [d.numIndices for d in draws] == [32 * 32 * 6, 3], report
        else:
            assert len(draws) == 3 and all(d.numIndices == 3 for d in draws), report
        sources = []
        report["clip"] = []
        images = {t.resourceId: t for t in controller.GetTextures()}
        for draw in draws[:-1]:
            controller.SetFrameEvent(draw.eventId, True)
            pipe = controller.GetPipelineState()
            hdr = pipe.GetOutputTargets()[0].resource
            texture = images[hdr]
            if project and ("R16G16B16A16" not in texture.format.Name()
                            or hdr == target.resourceId):
                raise ValueError(f"ARP-PBR-HDR {draw.eventId}")
            assert "R16G16B16A16" in texture.format.Name() and hdr != target.resourceId
            sources.append(hdr)
            mesh = controller.GetPostVSData(0, 0, rd.MeshDataStage.VSOut)
            data = controller.GetBufferData(mesh.vertexResourceId, mesh.vertexByteOffset,
                                            mesh.vertexByteStride * mesh.numIndices)
            clip = [struct.unpack_from("<4f", data, mesh.vertexByteStride * i)
                    for i in range(mesh.numIndices)]
            if not project:
                assert all(0 < z < w and abs(x) < w and abs(y) < w for x, y, z, w in clip)
            if project:
                section = project_section(clip, target.width, target.height)
                section.update(event=draw.eventId, slots=project_slots(pipe, images),
                               postVS=hashlib.sha256(bytes(data)).hexdigest())
                report["sections"].append(section)
            elif dock:
                if profile == "dock-uv" and draw.eventId == draws[6].eventId:
                    report["uvSamples"] = check_deck_uv(controller, pipe, clip, pixels, target.width, target.height)
                report["sectionHashes"].append(hashlib.sha256(bytes(data)).hexdigest())
                report["centers"].append([sum(v[k]/v[3] for v in clip)/len(clip) for k in (0, 1)])
                if len(report["centers"]) <= 5:
                    report["pilotBounds"].append([
                        limit((v[k]/v[3] + 1) * size / 2 for v in clip)
                        for k, size in enumerate((target.width, target.height)) for limit in (min, max)])
            elif wave:
                buffers = {buf.resourceId: buf for buf in controller.GetBuffers()}
                vertex_inputs = {item.descriptor.resource for item in pipe.GetAllUsedDescriptors()
                                 if item.access.stage == rd.ShaderStage.Vertex and item.descriptor.resource in buffers}
                sizes = {buffers[rid].length: rid for rid in vertex_inputs}
                # Frame, expanded vertices, four joint-weight pairs, five model-space matrices.
                assert sorted(sizes) == sorted([128, 80*mesh.numIndices, 32*mesh.numIndices, 5*64]), sorted(sizes)
                palette = bytes(controller.GetBufferData(sizes[5*64], 0, 5*64))
                matrices = struct.unpack("<80f", palette)
                assert all(math.isfinite(v) for v in matrices)
                if not report["palette"]:
                    report["jointMatrices"] = matrices
                report["palette"].append(hashlib.sha256(palette).hexdigest())
                report["sectionHashes"].append(hashlib.sha256(bytes(data)).hexdigest())
                report["sectionCenters"].append(sum(y/w for _, y, _, w in clip) / len(clip))
            elif profile == "ridge":
                assert len(set(clip)) == 33 * 33
                report["surface"] = hashlib.sha256(bytes(data)).hexdigest()
                report["top"] = min(y/w for _, y, _, w in clip)
            else:
                report["clip"].append(clip)
            depth_id = pipe.GetDepthTarget().resource
            if project:
                if depth_id not in images or images[depth_id].format.Name() != "D32":
                    raise ValueError(f"ARP-PBR-DEPTH {draw.eventId}")
                if draw.eventId != draws[-2].eventId:
                    continue
            depth = texture_bytes(controller, depth_id)
            report["depthMin"] = min(z for (z,) in struct.iter_unpack("<f", depth))
            if project:
                report["hdr"] = texture.format.Name()
                continue
            sampled = {item.descriptor.resource for item in pipe.GetAllUsedDescriptors()
                       if item.access.stage == rd.ShaderStage.Fragment and item.descriptor.resource in images}
            formats = sorted(images[rid].format.Name() for rid in sampled)
            report.update(sampled=formats, hdr=texture.format.Name())
            assert len(sampled) == 5 and sum("SRGB" in fmt.upper() for fmt in formats) == 2, report
        assert len(set(sources)) == 1
        if dock:
            assert len(set(report["sectionHashes"])) == len(expected)
            assert report["centers"][0][0] < 0 < report["centers"][-1][0]
            assert report["centers"][-1][1] < report["centers"][-1-len(deck)][1]
        if project and not 0 <= report["depthMin"] < 1:
            raise ValueError("ARP-PBR-NO-DEPTH-WRITES")
        assert report["depthMin"] < 1.0, report
        for index, vertices in enumerate(report["clip"]):
            assert all(0 < z < w and abs(x) < w and abs(y) < w and (x > 0) == bool(index)
                       for x, y, z, w in vertices), report
        controller.SetFrameEvent(draws[-1].eventId, True)
        pipe = controller.GetPipelineState()
        assert pipe.GetOutputTargets()[0].resource == target.resourceId
        assert any(item.access.stage == rd.ShaderStage.Fragment and item.descriptor.resource == sources[0]
                   for item in pipe.GetAllUsedDescriptors())
        if project:
            if [r.name for r in pipe.GetShaderReflection(rd.ShaderStage.Fragment).readOnlyResources] != ["LinearSceneColor"]:
                raise ValueError("ARP-PBR-TRANSFER")
            if not any(pixel[:3] != pixels[0][:3] for pixel in pixels):
                raise ValueError("ARP-PBR-UNIFORM-FRAME")
            report["presentHash"] = hashlib.sha256(bytes(v for pixel in pixels for v in pixel)).hexdigest()
        halves = []
        for side in (() if project else (0, 1)):
            region = [i for i, pixel in enumerate(pixels)
                      if (i % target.width >= target.width // 2) == side and pixel != pixels[0]]
            assert region, ("no visible surface", side, report)
            xs = [i % target.width for i in region]
            ys = [i // target.width for i in region]
            halves.append(dict(count=len(region), bounds=[min(xs), min(ys), max(xs), max(ys)],
                               averageRgb=[sum(pixels[i][channel] for i in region)/len(region) for channel in range(3)]))
            if profile == "ridge":
                # The reference swatch has a blue emissive map. A clipped white silhouette is not relief.
                red, green, blue = halves[-1]["averageRgb"]
                if not (blue > red and blue > green and blue < 255):
                    raise ValueError(f"ARP-PBR-RIDGE-SWATCH: half {side} RGB {red}, {green}, {blue}")
        if not project:
            report.update(halves=halves)
        if profile == "dock-aligned":
            with open(os.environ["ARP_PBR_BASELINE"]) as stream:
                prior = json.load(stream)
            assert prior["profile"] == "dock" and len(prior.get("pilotBounds", [])) == 5, "DOCK-BASELINE"
            assert prior["sectionHashes"][5:] == report["sectionHashes"][5:], "DOCK-STAGE-CHANGED"
            # Compare all four projected edges of each skinned section to half a display pixel.
            error = max(abs(x - y) for a, b in zip(prior["pilotBounds"], report["pilotBounds"])
                        for x, y in zip(a, b))
            assert error <= .5, ("DOCK-PILOT-ALIGNMENT", error)
            report["maxEdgeErrorPixels"] = error
        if profile == "dock-reach":
            with open(os.environ["ARP_PBR_BASELINE"]) as stream:
                prior = json.load(stream)
            assert prior["profile"] == "dock" and len(prior["sectionHashes"]) == len(expected)
            changed = [i for i, (a, b) in enumerate(zip(prior["sectionHashes"], report["sectionHashes"]))
                       if a != b]
            # The fifth primitive alone carries Arm weights. At tick 56 Reach points down.
            assert changed == [4], ("DOCK-ARM-SECTIONS", changed)
            assert report["centers"][4][1] > prior["centers"][4][1], "DOCK-ARM-POSE"
            assert halves[0]["averageRgb"] != prior["halves"][0]["averageRgb"], "DOCK-ARM-HIDDEN"
            report["changedSections"] = changed
        if profile in ("dock-signal", "dock-camera"):
            with open(os.environ["ARP_PBR_BASELINE"]) as stream:
                prior = json.load(stream)
            if profile == "dock-signal":
                assert prior["profile"] == "dock"
                # Removing only the inserted light sections must recover the same
                # pilot pose, walking surfaces, strips and marker at frame 56.
                original = [h for i, h in enumerate(report["sectionHashes"])
                            if i < 5 or (i - 5) % len(deck) != 3]
                assert original == prior["sectionHashes"], "existing geometry or camera changed"
                report["newSections"] = len(expected) - len(original)
            else:
                assert prior["profile"] == "dock-signal"
                assert len(report["centers"]) == len(prior["centers"])
                assert all(a != b for a, b in zip(report["centers"], prior["centers"])), "camera unchanged"
                report["reprojected"] = len(report["centers"])
            assert all(a["averageRgb"] != b["averageRgb"] for a, b in zip(halves, prior["halves"]))
        if profile == "ridge" and os.environ.get("ARP_PBR_BASELINE"):
            with open(os.environ["ARP_PBR_BASELINE"]) as stream:
                flat = json.load(stream)
            assert report["surface"] != flat["surface"] and report["top"] < flat["top"]
            assert all(a["averageRgb"] != b["averageRgb"] for a, b in zip(halves, flat["halves"]))
            report["verifiedRelief"] = True
        if wave:
            assert len(set(report["palette"])) == 1
            baseline = os.environ.get("ARP_PBR_BASELINE")
            if profile == "wave-paint":
                with open(os.environ["ARP_PBR_BASELINE"]) as stream:
                    prior = json.load(stream)
                assert report["palette"] == prior["palette"], "pose changed"
                assert report["sectionHashes"] == prior["sectionHashes"], "geometry changed"
                assert halves[1] == prior["halves"][1], "unexpected change outside the arm side"
                assert halves[0]["bounds"] == prior["halves"][0]["bounds"]
                assert halves[0]["count"] == prior["halves"][0]["count"]
                red, _, blue = halves[0]["averageRgb"]
                old_red, _, old_blue = prior["halves"][0]["averageRgb"]
                assert red < old_red and blue > old_blue, "expected blue Arm instead of orange"
                report["verifiedPaint"] = True
            elif profile == "wave-placed":
                with open(os.environ["ARP_PBR_BASELINE"]) as stream:
                    prior = json.load(stream)
                # Wave lesson: same sample, --place 0.35 0.2 -0.25 30 0.8.
                c, s = math.cos(math.radians(30)), math.sin(math.radians(30))
                for i in range(0, 80, 16):
                    for column in range(4):
                        x, y, z, w = prior["jointMatrices"][i+column:i+16:4]
                        expected = (.8*(c*x + s*z) + .35*w, .8*y + .2*w, .8*(c*z - s*x) - .25*w, w)
                        actual = report["jointMatrices"][i+column:i+16:4]
                        assert all(math.isclose(a, b, abs_tol=1e-5) for a, b in zip(actual, expected)), (
                            "ARP-PBR-PLACEMENT", i, column, actual, expected)
                assert all(a != b for a, b in zip(prior["sectionHashes"], report["sectionHashes"]))
                assert halves != prior["halves"], "placement did not affect visible pixels"
                report["verifiedPlacement"] = True
            elif baseline:
                with open(baseline) as stream:
                    prior = json.load(stream)
                assert report["palette"] != prior["palette"], "palette unchanged"
                assert report["sectionHashes"][:-1] == prior["sectionHashes"][:-1], "body moved"
                assert report["sectionHashes"][-1] != prior["sectionHashes"][-1], "arm unchanged"
                assert report["sectionCenters"][-1] < prior["sectionCenters"][-1], "arm not raised"
                # Animated GLB conversion mirrors source X: the Arm joint is on screen left.
                assert halves[0] != prior["halves"][0] and halves[1] == prior["halves"][1], "pixel mismatch"
                report["verifiedMotion"] = True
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
        analyze(os.environ["ARP_PBR_CAPTURE"])
    except Exception:
        with open(os.environ["ARP_PBR_CAPTURE"] + ".error.txt", "w") as stream:
            traceback.print_exc(file=stream)
        os._exit(1)
    os._exit(0)
