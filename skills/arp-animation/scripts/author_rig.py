"""Author and verify a glTF 2.0 motion, articulated Wave character or static Dock Shift deck."""
import base64
import argparse
import json
import math
from pathlib import Path
import struct
import subprocess
import tempfile


def make_dock_maps(output, *, uv_guide=False):
    """Offline only. Slot order matches the five glTF material texture bindings below."""
    from PIL import Image
    output.mkdir(parents=True, exist_ok=False)
    for slot, color in enumerate(("#fff9ef", "#8080ff", "#ffcf8f", "#ffffff", "#e6e6e6")):
        if uv_guide and slot == 0:
            image = Image.new("RGBA", (32, 32))
            for index, channel in enumerate(("#ff0000", "#00ff00", "#0000ff", "#ffffff")):
                x, y = index % 2 * 16, index // 2 * 16
                image.paste(channel, (x, y, x + 16, y + 16))
        else:
            image = Image.new("RGBA", (4, 4), "#000000" if uv_guide and slot == 4 else color)
        image.save(output / f"{slot}.png")


def character(attribute, folder, dock=False, signal=False, motion="Wave", offset_rig=False, clip_name=None):
    """Author static deck geometry or an articulated inspection droid in model space."""
    # A second authoring convention for placement tests: rescale geometry and joint together.
    def authored(point):
        if not offset_rig:
            return point
        return [x * .5 + d for x, d in zip(point, (.25, -.75, .125), strict=True)]

    if not dock:
        shoulder = authored([0.60, 1.46, 0])
        identity = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
        inverse = identity.copy()
        inverse[12:15] = [-v for v in shoulder]
        bind = attribute(5126, "MAT4", identity + inverse)
        times = attribute(5126, "SCALAR", [0, .5, 1, 1.5, 2], min=[0], max=[2])
        rotations = []
        angles = {"Wave": (-50, 56, 26, 56, -50), "Reach": (-50, 0, -42, 0, -50)}
        for angle in angles[motion]:
            r = math.radians(angle) / 2
            rotations.extend([0, 0, math.sin(r), math.cos(r)])
        turn = attribute(5126, "VEC4", rotations)
    # Each panel is an octagonal prism with flat normals and authored UV0 tangents.
    primitives, materials = [], []

    def panels(name, color, glow, boxes):
        pos, normals, tangents, uv, joints, indices = [], [], [], [], [], []

        def face(corners, normal, tangent, joint, coordinates):
            start = len(pos) // 3
            for xyz, st in zip(corners, coordinates, strict=True):
                pos.extend(authored(xyz))
                normals.extend(normal)
                # glTF bitangent = sign * cross(N, T). V grows down the image.
                tangents.extend([*tangent, -1])
                joints.extend([joint, 0, 0, 0])
                uv.extend(st)
            for k in range(1, len(corners) - 1):
                indices.extend([start, start + k, start + k + 1])

        for joint, x, y, z, width, height, depth in boxes:
            a, b, d = width / 2, height / 2, depth / 2
            c = min(a, b) * .35
            ring = [(-a+c, -b), (a-c, -b), (a, -b+c), (a, b-c),
                    (a-c, b), (-a+c, b), (-a, b-c), (-a, -b+c)]
            front = [(x+u, y+v, z+d) for u, v in ring]
            back = [(x+u, y+v, z-d) for u, v in ring]
            face(front, (0, 0, 1), (1, 0, 0), joint,
                 [((a+u)/width, (b-v)/height) for u, v in ring])
            face(back[::-1], (0, 0, -1), (-1, 0, 0), joint,
                 [((a-u)/width, (b-v)/height) for u, v in reversed(ring)])
            for i in range(8):
                dx = front[i][0] - front[i-1][0]
                dy = front[i][1] - front[i-1][1]
                length = math.hypot(dx, dy)
                # Each side has its own island. On the walking surface U = +X, V = +Z.
                face([back[i-1], back[i], front[i], front[i-1]],
                     (dy/length, -dx/length, 0), (-dx/length, -dy/length, 0), joint,
                     [(1, 0), (0, 0), (0, 1), (1, 1)])
        bounds = [pos[k::3] for k in range(3)]
        streams = {
            "POSITION": attribute(5126, "VEC3", pos, min=list(map(min, bounds)), max=list(map(max, bounds))),
            "NORMAL": attribute(5126, "VEC3", normals), "TANGENT": attribute(5126, "VEC4", tangents),
            "TEXCOORD_0": attribute(5126, "VEC2", uv)}
        if not dock:
            streams["JOINTS_0"] = attribute(5121, "VEC4", joints)
            streams["WEIGHTS_0"] = attribute(5126, "VEC4", [1, 0, 0, 0] * (len(pos) // 3))
        primitives.append({"attributes": streams, "indices": attribute(5123, "SCALAR", indices),
                           "material": len(materials)})
        materials.append({"name": name, "pbrMetallicRoughness": {
            "baseColorFactor": [*color, 1], "baseColorTexture": {"index": 0},
            "metallicRoughnessTexture": {"index": 2}, "metallicFactor": .32, "roughnessFactor": .95},
            "normalTexture": {"index": 1}, "occlusionTexture": {"index": 3},
            "emissiveTexture": {"index": 4}, "emissiveFactor": glow})

    if dock:
        # Local origin is the walkable surface. Leave a bevel between adjacent decks.
        panels("Hull", [.065, .21, .38], [.015, .08, .23], [
            (0, 0, -.33, 0, 1.89, .54, 1.89), (0, 0, -.69, 0, 1.63, .22, 1.63)])
        panels("Deck", [.27, .65, .71], [.09, .27, .32], [
            (0, 0, -.09, 0, 1.97, .18, 1.97)])
        panels("Strip", [1, .6, .08], [1, .34, .01], [
            (0, 0, -.31, 0, 1.93, .065, 1.93),
            (0, -.64, .003, 0, .13, .006, 1.60), (0, .64, .003, 0, .13, .006, 1.60)])
        if signal:
            # Inlaid lights inside the existing rails, not additional walkable surfaces.
            panels("Signal", [.05, .95, .64], [.02, 1, .55], [
                (0, 0, .003, -.55, .92, .006, .18), (0, 0, .003, .55, .92, .006, .18)])
    else:
        panels("Ceramic", [1, 1, .6], [.65, .6, .42], [
            (0, 0, 2.14, 0, 1.50, .88, .82), (0, 0, 1.18, 0, 1.07, .93, .72),
            (0, -.72, 1.05, 0, .29, .64, .45), (0, -.31, .33, 0, .36, .52, .5),
            (0, .31, .33, 0, .36, .52, .5)])
        panels("Graphite", [.04, .09, .06], [0, 0, 0], [
            (0, 0, 2.14, .45, 1.24, .54, .12), (0, 0, .66, 0, .76, .24, .52),
            (0, -.34, .14, .09, .47, .27, .72), (0, .34, .14, .09, .47, .27, .72),
            (0, -.67, 1.48, 0, .32, .33, .4), (0, .60, 1.46, 0, .35, .35, .48),
            (0, -.72, .68, 0, .32, .28, .39), (0, 0, 1.24, .38, .61, .36, .05),
            (0, 0, 2.72, 0, .055, .34, .06)])
        panels("Lenses", [.15, 1, .56], [0, 1, 1], [
            (0, -.26, 2.16, .53, .14, .23, .052), (0, .26, 2.16, .53, .14, .23, .052),
            (0, -.09, 1.24, .42, .29, .069, .05)])
        panels("Trim", [1, .38, .013], [1, .08, 0], [
            (0, 0, 2.91, 0, .18, .18, .16), (0, .81, 2.14, 0, .21, .42, .4),
            (0, -.81, 2.14, 0, .21, .42, .4), (0, 0, .85, .34, .71, .081, .07)])
        panels("Arm", [1, .38, .013], [1, .08, 0], [
            (1, 1.09, 1.46, 0, .79, .28, .38), (1, 1.59, 1.46, 0, .35, .44, .43),
            (1, 1.81, 1.57, 0, .26, .11, .24), (1, 1.81, 1.35, 0, .26, .11, .24)])
    images = [{"uri": "data:image/png;base64," + base64.b64encode(
        (folder / f"{slot}.png").read_bytes()).decode("ascii")} for slot in range(5)]
    if dock:
        return {"materials": materials, "images": images, "textures": [{"source": i} for i in range(5)],
                "meshes": [{"primitives": primitives}], "nodes": [{"mesh": 0}],
                "scenes": [{"nodes": [0]}], "scene": 0}
    return {"materials": materials, "images": images, "textures": [{"source": i} for i in range(5)],
            "meshes": [{"primitives": primitives}],
            "nodes": [{"name": "Root", "children": [1]}, {"name": "Arm", "translation": shoulder},
                      {"mesh": 0, "skin": 0}],
            "scenes": [{"nodes": [0, 2]}], "scene": 0,
            "skins": [{"joints": [0, 1], "skeleton": 0, "inverseBindMatrices": bind}],
            "animations": [{"name": motion if clip_name is None else clip_name, "samplers": [
                {"input": times, "output": turn, "interpolation": "LINEAR"}],
                "channels": [{"sampler": 0, "target": {"node": 1, "path": "rotation"}}]}]}


def make_rig(height, lift=None, character_maps=None, *, dock=False, signal=False, motion="Wave",
             offset_rig=False, clip_name=None, paint=None):
    payload = bytearray()
    views, accessors = [], []

    def attribute(component, shape, values, **metadata):
        width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[shape]
        code = {5121: "B", 5123: "H", 5126: "f"}[component]
        raw = struct.pack(f"<{len(values)}{code}", *values)
        payload.extend(bytes(-len(payload) % 4))
        accessors.append(dict(bufferView=len(views), componentType=component,
                              count=len(values) // width, type=shape, **metadata))
        views.append(dict(buffer=0, byteOffset=len(payload), byteLength=len(raw)))
        payload.extend(raw)
        return len(accessors) - 1

    if character_maps:
        model = character(attribute, character_maps, dock, signal, motion, offset_rig, clip_name)
        for name, factors in (paint or {}).items():
            matches = [m for m in model["materials"] if m["name"] == name]
            if len(matches) != 1:
                raise ValueError(f"ARP-RIG-PAINT-MATERIAL {name}")
            matches[0]["pbrMetallicRoughness"]["baseColorFactor"] = [*factors[:3], 1]
            matches[0]["emissiveFactor"] = factors[3:]
    else:
        streams = {
            "POSITION": attribute(5126, "VEC3", [-1, 0, 0, 1, 0, 0, 0, 1, 0],
                                  min=[-1, 0, 0], max=[1, 1, 0]),
            "NORMAL": attribute(5126, "VEC3", [0, 0, 1] * 3),
            "TEXCOORD_0": attribute(5126, "VEC2", [0, 0, 1, 0, 0.5, 1]),
            "TANGENT": attribute(5126, "VEC4", [1, 0, 0, 1] * 3),
            "JOINTS_0": attribute(5121, "VEC4", [0, 0, 0, 0] * 3),
            "WEIGHTS_0": attribute(5126, "VEC4", [1, 0, 0, 0] * 3),
        }
        triangles = attribute(5123, "SCALAR", [0, 1, 2])
        inverse_bind = attribute(5126, "MAT4", [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1])
        times = attribute(5126, "SCALAR", [0, 1], min=[0], max=[1])
        offsets = attribute(5126, "VEC3", [0, 0, 0, 0, height, 0])
        def translation_clip(name, inputs, outputs):
            return {"name": name, "samplers": [{"input": inputs, "output": outputs, "interpolation": "LINEAR"}],
                    "channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}}]}

        clips = [translation_clip("Rise", times, offsets)]
        if lift is not None:
            clips.append(translation_clip("Lift", attribute(5126, "SCALAR", [0, 2], min=[0], max=[2]),
                                          attribute(5126, "VEC3", [0, 0, 0, 0, lift, 0])))
        model = {
            "materials": [{"name": "Surface"}],
            "meshes": [{"primitives": [{"attributes": streams, "indices": triangles, "material": 0}]}],
            "nodes": [{"name": "Root"}, {"mesh": 0, "skin": 0}],
            "scenes": [{"nodes": [0, 1]}], "scene": 0,
            "skins": [{"joints": [0], "skeleton": 0, "inverseBindMatrices": inverse_bind}],
            "animations": clips,
        }
    model.update(asset={"version": "2.0"}, buffers=[{"byteLength": len(payload)}],
                 bufferViews=views, accessors=accessors)
    document = json.dumps(model, separators=(",", ":"), allow_nan=False).encode()
    document += b" " * (-len(document) % 4)
    payload.extend(bytes(-len(payload) % 4))
    return (struct.pack("<4sIII4s", b"glTF", 2, 28 + len(document) + len(payload),
                        len(document), b"JSON") + document
            + struct.pack("<I4s", len(payload), b"BIN\0") + payload)


def author_deck(style, maps, tools):
    for slot in range(5):
        if not (maps / f"{slot}.png").is_file():
            raise ValueError(f"ARP-DOCK-MAP-MISSING {slot}")
    data = make_rig(None, character_maps=maps, dock=True, signal=style == "signal")
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "deck.glb"
        source.write_bytes(data)
        run = subprocess.run([tools / "arp_mesh_inspect.exe", "--textures", source],
                             capture_output=True, timeout=30)
        if run.returncode:
            raise ValueError("ARP-DOCK-IMPORT " + run.stderr.decode(errors="replace"))
        receipt = json.loads(run.stdout)
    bindings = [(t.get("sourceImage"), t.get("srgb")) for t in receipt["textures"]]
    if bindings != [(0, True), (1, False), (2, False), (3, False), (4, True)]:
        raise ValueError("ARP-DOCK-TEXTURE-BINDINGS")
    sections = 4 if style == "signal" else 3
    if len(receipt["materials"]) != sections or receipt["sections"] != sections:
        raise ValueError("ARP-DOCK-MATERIALS")
    return data, receipt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--height", type=float)
    mode.add_argument("--character", action="store_true")
    parser.add_argument("--paint", nargs=7, action="append", default=[],
                        metavar=("MATERIAL", "R", "G", "B", "ER", "EG", "EB"),
                        help="Character material linear base and emission RGB, each in [0,1]")
    parser.add_argument("--motion", choices=("Wave", "Reach"), help="Motion curves to author with --character")
    parser.add_argument("--clip-name", help="Export the motion under this existing project clip name")
    parser.add_argument("--offset-rig", action="store_true",
                        help="Half-size character with shifted origin, for the Dock Shift alignment lesson")
    mode.add_argument("--deck", choices=("standard", "signal"))
    mode.add_argument("--uv-guide", action="store_true", help="Write five calibration PNGs into a new directory")
    parser.add_argument("--maps", type=Path, help="Deck: folder of five PNG maps named 0.png through 4.png")
    parser.add_argument("--lift", type=float, help="Add Lift with this final translation Y")
    args = parser.parse_args()
    paint = {}
    for name, *values in args.paint:
        if not args.character or not name or name in paint:
            parser.error("ARP-RIG-PAINT: use each material once with --character")
        try:
            paint[name] = [float(value) for value in values]
        except ValueError:
            parser.error("ARP-RIG-PAINT-FACTOR")
        if not all(0 <= v <= 1 for v in paint[name]):
            parser.error("ARP-RIG-PAINT-FACTOR")
    if args.motion and not args.character:
        parser.error("--motion requires --character")
    if args.clip_name is not None and (not args.character or not args.clip_name.strip()
                                       or not args.clip_name.isprintable()):
        parser.error("ARP-RIG-CLIP-NAME: use a nonempty printable clip name with --character")
    if args.offset_rig and not args.character:
        parser.error("--offset-rig requires --character")
    if args.maps is not None and not args.deck:
        parser.error("--maps requires --deck")
    if args.uv_guide:
        if args.lift is not None:
            parser.error("--uv-guide cannot use --lift")
        try:
            make_dock_maps(args.output, uv_guide=True)
        except ImportError as error:
            raise SystemExit("ARP-DOCK-PILLOW-REQUIRED") from error
        except FileExistsError:
            raise SystemExit("ARP-RIG-OUTPUT-EXISTS")
        except OSError as error:
            raise SystemExit(f"ARP-DOCK-MAPS {error}")
        print(json.dumps({"type": "arp.dock-uv-guide/1", "corners": ["red", "green", "blue", "white"]}))
        return
    if args.deck:
        if args.lift is not None:
            parser.error("--deck cannot use --lift")
        root = Path(__file__).resolve().parents[1]
        try:
            data, receipt = author_deck(args.deck, args.maps or root / "examples/pbr", root / "tools")
            with args.output.open("xb") as output:
                output.write(data)
        except FileExistsError:
            raise SystemExit("ARP-RIG-OUTPUT-EXISTS")
        except (OSError, ValueError, subprocess.TimeoutExpired) as error:
            raise SystemExit(f"ARP-DOCK-AUTHOR {error}")
        print(json.dumps(receipt))
        return
    if args.character and args.lift is not None:
        raise SystemExit("ARP-RIG-CHARACTER-OPTIONS")
    if not args.character and (not math.isfinite(args.height) or args.height <= 0):
        raise SystemExit("ARP-RIG-HEIGHT")
    if args.lift is not None and (not math.isfinite(args.lift) or args.lift <= 0):
        raise SystemExit("ARP-RIG-LIFT")
    tool = Path(__file__).resolve().parents[1] / "tools/arp_skinned_sample.exe"
    try:
        maps = tool.parents[1] / "examples/pbr" if args.character else None
        motion = args.motion or "Wave"
        clip = motion if args.clip_name is None else args.clip_name
        data = make_rig(args.height, args.lift, maps, motion=motion, offset_rig=args.offset_rig,
                        clip_name=clip, paint=paint)
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "rig.glb"
            source.write_bytes(data)
            run = subprocess.run([tool, "--input", source, "0", clip if args.character else "Rise", "0.5"],
                                 capture_output=True, timeout=30)
            if run.returncode:
                raise SystemExit(run.stderr.decode(errors="replace"))
            receipt = json.loads(run.stdout)
            if args.character:
                if receipt["vertices"] != 25*48 or receipt["clips"] != 1 or receipt["sampleY"] != 0:
                    raise SystemExit("ARP-RIG-CHARACTER-MISMATCH")
                if args.offset_rig:
                    receipt["placement"] = {"space": "imported", "foot": [-.25, -.75, .125],
                                            "worldUnitsPerModelUnit": 1.12, "clip": clip, "scene": 0}
            elif not math.isclose(receipt["sampleY"], args.height / 2, rel_tol=1e-6):
                raise SystemExit("ARP-RIG-SAMPLE-MISMATCH")
            if args.lift is not None:
                mixed = subprocess.run([tool, "--input", source, "--blend", "Lift", ".5", "0", "Rise", ".5"],
                                       capture_output=True, timeout=30)
                if mixed.returncode:
                    raise SystemExit(mixed.stderr.decode(errors="replace"))
                receipt["blendY"] = json.loads(mixed.stdout)["sampleY"]
                if not math.isclose(receipt["blendY"], (args.height + args.lift) / 4, rel_tol=1e-6):
                    raise SystemExit("ARP-RIG-BLEND-MISMATCH")
        with args.output.open("xb") as output:
            output.write(data)
    except FileExistsError:
        raise SystemExit("ARP-RIG-OUTPUT-EXISTS")
    except (OSError, OverflowError, ValueError, subprocess.TimeoutExpired) as error:
        raise SystemExit(f"ARP-RIG-AUTHOR {error}")
    print(json.dumps(receipt))


if __name__ == "__main__":
    main()
