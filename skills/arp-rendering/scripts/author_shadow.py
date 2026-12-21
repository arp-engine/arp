"""Author a strict GLB with a receiving plane and a raised opaque rectangle."""
import argparse
import json
from pathlib import Path
import struct


def build(height):
    if not 0 < height <= 0.75:
        raise ValueError("ARP-SHADOW-HEIGHT")
    positions = [(x * w, y * h, z) for w, h, z in ((1., .65, 0.), (.14, .18, height))
                 for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
    indices = [offset + i for offset in (0, 4) for i in (0, 1, 2, 0, 2, 3)]
    payload = bytearray()
    views, accessors = [], []
    # The atlas's two opaque regions are the receiver and caster swatches.
    for kind, fmt, values in (("VEC3", "3f", positions), ("VEC3", "3f", [(0., 0., 1.)] * 8),
                              ("VEC2", "2f", [(.125, .125)] * 4 + [(.125, .875)] * 4),
                              ("VEC4", "4f", [(1., 0., 0., 1.)] * 8),
                              ("SCALAR", "H", [(i,) for i in indices])):
        data = b"".join(struct.pack("<" + fmt, *value) for value in values)
        accessors.append(dict(bufferView=len(views), componentType=5123 if fmt == "H" else 5126,
                              count=len(values), type=kind))
        views.append(dict(buffer=0, byteOffset=len(payload), byteLength=len(data)))
        payload.extend(data)
    accessors[0].update(min=[-1, -.65, 0], max=[1, .65, height])
    primitive = {"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2, "TANGENT": 3},
                 "indices": 4, "material": 0}
    scene = {"asset": {"version": "2.0"}, "buffers": [{"byteLength": len(payload)}],
             "bufferViews": views, "accessors": accessors, "materials": [{"name":"external-slot-zero"}],
             "meshes": [{"primitives": [primitive]}], "nodes": [{"mesh": 0}],
             "scenes": [{"nodes": [0]}], "scene": 0}
    document = json.dumps(scene, separators=(",", ":"), allow_nan=False).encode()
    document += b" " * (-len(document) % 4)
    return (struct.pack("<4sIII4s", b"glTF", 2, 28 + len(document) + len(payload),
                        len(document), b"JSON") + document +
            struct.pack("<I4s", len(payload), b"BIN\0") + payload)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--height", type=float, required=True)
    args = parser.parse_args()
    try:
        data = build(args.height)
        with args.output.open("xb") as file:
            file.write(data)
    except FileExistsError:
        raise SystemExit("ARP-SHADOW-OUTPUT-EXISTS")
    except (OSError, ValueError) as error:
        raise SystemExit(str(error))
    print(json.dumps({"vertices": 8, "indices": 12, "height": args.height}))
