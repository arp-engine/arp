"""Cook, relocate and read a terrain package using only the asset skill."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile


CATALOG_ID = "3ea4c197-d012-4e64-8f5f-6a415ec2c109"
TERRAIN_ID = "3f6fbcca-17d2-46a6-9817-2af357399301"
TEMPLATE = "grass-a"


class TerrainCatalogExample:
    def __init__(self, tool, workspace):
        self.tool = tool
        self.workspace = workspace

    def invoke(self, *arguments, rejected=None):
        result = subprocess.run(
            [self.tool, *arguments], cwd=self.workspace, capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=30,
        )
        if rejected is not None:
            if result.returncode == 0 or rejected not in result.stderr:
                raise RuntimeError(f"Expected {rejected}, got {result.returncode}: {result.stderr}")
        elif result.returncode != 0:
            raise RuntimeError(f"{arguments[0]} failed ({result.returncode}): {result.stderr}")
        return result.stdout

    def run(self, example):
        authoring = self.workspace / "资产 authoring"
        shutil.copytree(example, authoring)
        source_glb = authoring / "plant.glb"
        good_glb = source_glb.read_bytes()
        bad_output = authoring / "invalid.arpkg"
        catalog = authoring / "catalog.arpkg"
        declared_catalog = authoring / "catalog.yaml"
        source_glb.write_bytes(good_glb[:-1])
        self.invoke("cook-catalog", declared_catalog, bad_output, rejected="GLB")
        if bad_output.exists():
            raise RuntimeError("Rejected GLB published a package")
        source_glb.write_bytes(good_glb)
        self.invoke("cook-catalog", declared_catalog, catalog)
        published = self.workspace / "published terrain"
        self.invoke("build", authoring / "terrain.yaml", published)

        fresh_workspace = self.workspace / "重新定位 relocated"
        fresh_workspace.mkdir()
        final_package = fresh_workspace / "relocated.arpkg"
        published.rename(final_package)
        shutil.rmtree(authoring)
        self.workspace = fresh_workspace
        if list(final_package.rglob("*.glb")) or list(final_package.rglob("*.f32le")):
            raise RuntimeError("Published package contains authoring input")

        geometry = json.loads(self.invoke("inspect-catalog", final_package, CATALOG_ID, TEMPLATE))
        sample = json.loads(self.invoke("sample", final_package, TERRAIN_ID, "1", "1"))
        if geometry != {"vertexCount": 3, "indexCount": 3} or sample != {
            "height": 4, "hasSurfaceWeights": False, "hasVegetation": True,
        }:
            raise RuntimeError(f"Unexpected read-back data: {geometry}, {sample}")
        self.invoke("inspect-catalog", final_package, CATALOG_ID, "missing-template",
                    rejected="ARP-VEGETATION-TEMPLATE-NOT-FOUND")
        self.invoke("sample", final_package, TERRAIN_ID, "3", "1",
                    rejected="ARP-TERRAIN-SAMPLE-OUT-OF-BOUNDS")
        self.invoke("sample", final_package, TERRAIN_ID, "NaN", "1",
                    rejected="ARP-TERRAIN-SAMPLE-COORDINATE")
        return {"geometry": geometry, "terrainSample": sample}


def main():
    skill = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tool", type=Path, default=skill / "tools/arp_terrain_asset_tool.exe")
    parser.add_argument("--output", type=Path, help="Copy the verified package to an absent directory")
    arguments = parser.parse_args()
    tool = arguments.tool.resolve()
    if not tool.is_file():
        parser.error(f"asset tool missing: {tool}")
    with tempfile.TemporaryDirectory(prefix="ARP terrain example ") as directory:
        runner = TerrainCatalogExample(tool, Path(directory))
        receipt = runner.run(skill / "examples/terrain-catalog")
        if arguments.output:
            shutil.copytree(runner.workspace / "relocated.arpkg", arguments.output.resolve())
        print(json.dumps(receipt))


if __name__ == "__main__":
    main()
