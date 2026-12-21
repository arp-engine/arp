"""Author a two-node static GLB from the package's geometry and embedded PNG."""
import argparse
import base64
import json
from pathlib import Path
import struct
import subprocess
import tempfile


def make_scene(examples, metallic, roughness, scene_pbr=False):
    # Only read the packaged geometry seed. Arbitrary GLBs belong to the Resource importer.
    seed = (examples / "plant.glb").read_bytes()
    magic, version, size, length, chunk = struct.unpack_from("<4sIII4s", seed)
    if (magic, version, size, chunk) != (b"glTF", 2, len(seed), b"JSON"):
        raise ValueError("ARP-PBR-SEED")
    model = json.loads(seed[20:20 + length])
    binary = seed[20 + length:]
    if (struct.unpack_from("<I4s", binary) != (len(binary) - 8, b"BIN\0")
            or model["materials"] != [{"name": "external-slot-zero"}]
            or model["nodes"] != [{"mesh": 0}] or model["scenes"] != [{"nodes": [0]}]):
        raise ValueError("ARP-PBR-SEED")
    maps = [examples / "swatch" / f"{slot}.png" for slot in range(5)] if scene_pbr else [examples / "atlas.png"]
    model["images"] = [{"uri": "data:image/png;base64," + base64.b64encode(path.read_bytes()).decode("ascii")}
                       for path in maps]
    model["textures"] = [{"source": index} for index in range(len(maps))]
    model["materials"] = [{"name": "Swatch", "pbrMetallicRoughness": {
        "metallicFactor": metallic, "roughnessFactor": roughness, "baseColorTexture": {"index": 0}}}]
    if scene_pbr:
        material = model["materials"][0]
        material["pbrMetallicRoughness"]["metallicRoughnessTexture"] = {"index": 2}
        material.update(normalTexture={"index": 1}, occlusionTexture={"index": 3},
                        emissiveTexture={"index": 4}, emissiveFactor=[1, 1, 1])
    model["nodes"].append({"mesh": 0, "translation": [3, 0, 0]})
    model["scenes"][0]["nodes"].append(1)
    document = json.dumps(model, separators=(",", ":"), allow_nan=False).encode()
    document += b" " * (-len(document) % 4)
    return (struct.pack("<4sIII4s", magic, version, 20 + len(document) + len(binary),
                        len(document), chunk) + document + binary)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--metallic", required=True, type=float)
    parser.add_argument("--roughness", required=True, type=float)
    parser.add_argument("--scene-pbr", action="store_true", help="Use the five authored ScenePbr texture slots")
    args = parser.parse_args()
    if not (0 <= args.metallic <= 1 and 0 <= args.roughness <= 1):
        raise SystemExit("ARP-PBR-FACTOR")
    skill = Path(__file__).resolve().parents[1]
    try:
        data = make_scene(skill / "examples", args.metallic, args.roughness, args.scene_pbr)
        with tempfile.TemporaryDirectory() as folder:
            model = Path(folder) / "scene.glb"
            model.write_bytes(data)
            mode = "--pbr" if args.scene_pbr else "--scene"
            result = subprocess.run([skill / "tools/arp_mesh_inspect.exe", mode, model],
                                    capture_output=True, timeout=30)
            if result.returncode:
                raise SystemExit(result.stderr.decode(errors="replace"))
            receipt = json.loads(result.stdout)
        with args.output.open("xb") as output:
            output.write(data)
    except FileExistsError:
        raise SystemExit("ARP-PBR-OUTPUT-EXISTS")
    except (OSError, ValueError, KeyError, struct.error, subprocess.TimeoutExpired) as error:
        raise SystemExit(f"ARP-PBR-AUTHOR {error}")
    print(json.dumps(receipt))


if __name__ == "__main__":
    main()
