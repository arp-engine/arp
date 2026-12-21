"""Create the editable Ridge heightfield and publish it with the ARP terrain cooker."""
import argparse
import json
import math
from pathlib import Path
import struct
import subprocess
import tempfile


RIDGE_ID = "38d2a4fd-41f7-475f-9e23-7f63a96eff3e"
EDGE = 33


def height(x, z):
    # Authored relief in metres, with a flat outer boundary and two asymmetric peaks.
    rim = math.sin(math.pi * x) * math.sin(math.pi * z)
    west = 2.5 * math.exp(-12 * (x - 0.33)**2 - 24 * (z - 0.36)**2)
    east = 1.6 * math.exp(-30 * (x - 0.74)**2 - 10 * (z - 0.62)**2)
    return rim * (west + east)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--scale", type=float, default=1.0, help="Vertical scale in [0, 1]")
    args = parser.parse_args()
    if not 0 <= args.scale <= 1:
        parser.error("ARP-RIDGE-SCALE")
    if args.output.exists() or not args.output.parent.is_dir():
        parser.error("ARP-RIDGE-OUTPUT")
    tool = Path(__file__).resolve().parents[1] / "tools/arp_terrain_asset_tool.exe"
    with tempfile.TemporaryDirectory(dir=args.output.parent) as scratch:
        folder = Path(scratch).resolve() / "source"
        folder.mkdir()
        values = [height(x / (EDGE-1), z / (EDGE-1)) for z in range(EDGE) for x in range(EDGE)]
        (folder / "ridge.f32le").write_bytes(struct.pack(f"<{len(values)}f", *values))
        (folder / "ridge.yaml").write_text(f"""type: TerrainAssetAuthoring
contractVersion: terrain.authoring/v1
resourceId: {RIDGE_ID}
alias: terrain/ridge
minX: -3
minZ: -3
tileCountX: 1
tileCountZ: 1
samplesPerEdge: {EDGE}
tileWorldSize: 6
maxDecodedBytes: 1048576
input:
  type: r32-float-le/v1
  path: ridge.f32le
  width: {EDGE}
  height: {EDGE}
  rowDirection: increasing-z
  scale: {args.scale}
  offset: 0
""", encoding="ascii")
        built = subprocess.run([tool, "build", folder / "ridge.yaml", folder / "terrain.arpkg"],
                               cwd=folder, stdout=subprocess.PIPE)
        if built.returncode:
            raise SystemExit(built.returncode)
        sample = json.loads(subprocess.check_output(
            [tool, "sample", folder / "terrain.arpkg", RIDGE_ID, "0", "0"], cwd=folder))
        if not math.isclose(sample["height"], height(.5, .5) * args.scale, rel_tol=1e-6, abs_tol=1e-7):
            raise SystemExit("ARP-RIDGE-HEIGHT")
        folder.rename(args.output)
        print(json.dumps({"id": RIDGE_ID, "samplesPerEdge": EDGE, **sample}))


if __name__ == "__main__":
    main()
