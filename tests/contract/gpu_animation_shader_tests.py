"""Validate original compiler ABI for GPU animation; no backend capability guesses."""
import argparse
from pathlib import Path
import sys

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from spirv_layout import SpirvLayoutFacts


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--directory", type=Path, required=True)
    parser.add_argument("--surface-directory", type=Path)
    args = parser.parse_args()
    directory = args.directory
    stem = directory / "gpu_animation_pose"
    facts = SpirvLayoutFacts(stem.with_suffix(".spv"))
    layouts = facts.buffer_layouts()
    assert set(layouts) == {(0, i) for i in range(8)}
    assert layouts[(0, 0)]["staticOccupiedExtentBytes"] == 16
    for binding, stride in {1: 128, 2: 48, 3: 32, 4: 32, 5: 48, 6: 48, 7: 128}.items():
        assert layouts[(0, binding)]["runtimeArrayStrideBytes"] == stride, (binding, layouts[(0, binding)])
    assert not facts.push_constant_layouts()
    # Default float4x4 declarations + explicit row-major compiler option must
    # lower to ColMajor/stride16. Native numerical probes verify actual M*v.
    matrices = [(key, value) for key, value in facts.members.items() if key[2] == 7]
    assert len(matrices) == 3
    for (struct, member, _), stride in matrices:
        assert stride == (16,)
        assert (struct, member, 5) in facts.members
        assert (struct, member, 4) not in facts.members
    source = stem.with_suffix(".slang").read_text(encoding="utf-8")
    for name in ("inverseBind", "model", "skin"):
        assert "    float4x4 " + name + ";" in source
    assert "row_major" not in source and "column_major" not in source
    reflection = yaml.safe_load(stem.with_suffix(".reflection.yaml").read_text(encoding="utf-8"))
    assert {entry["name"] for entry in reflection["entryPoints"]} == {"sampleLocalMain", "buildPaletteMain"}
    for entry in reflection["entryPoints"]:
        assert (entry["computeWorkgroupSizeX"], entry["computeWorkgroupSizeY"], entry["computeWorkgroupSizeZ"]) == (64, 1, 1)
    for target in ("metal", "webGpu"):
        assert reflection[target + "BindingSpaceStatus"] == "Available"
        assert len(reflection[target + "BindingSpace"]) == 8
    for suffix in (".spv", ".metal", ".wgsl", ".artifact-set.yaml"):
        assert Path(str(stem) + suffix).stat().st_size > 0
    print("PASS GPU animation SPIR-V/MSL/WGSL ABI; 8 bindings, matrix stride16, local64")
    if args.surface_directory:
        stem = args.surface_directory / "gpu_animation_surface"
        facts = SpirvLayoutFacts(stem.with_suffix(".spv"))
        layouts = facts.buffer_layouts()
        assert set(layouts) == {(0, i) for i in range(6)}
        assert layouts[(0, 0)]["staticOccupiedExtentBytes"] == 32
        for binding, stride in {1: 128, 2: 128, 3: 4, 4: 64, 5: 16}.items():
            layout = layouts[(0, binding)]
            assert layout["runtimeArrayStrideBytes"] == stride, (binding, layout)
            assert layout["runtimeElementOccupiedExtentBytes"] == stride, (binding, layout)
        assert not facts.push_constant_layouts()
        matrices = [(k, v) for k, v in facts.members.items() if k[2] == 7]
        assert len(matrices) == 4
        for (struct, member, _), stride in matrices:
            assert stride == (16,)
            assert (struct, member, 5) in facts.members
            assert (struct, member, 4) not in facts.members
        source = stem.with_suffix(".slang").read_text(encoding="utf-8")
        for name in ("parentWorld", "model", "skin"):
            assert "    float4x4 " + name + ";" in source
        assert "row_major" not in source and "column_major" not in source
        reflection = yaml.safe_load(stem.with_suffix(".reflection.yaml").read_text(encoding="utf-8"))
        assert len(reflection["entryPoints"]) == 1
        entry = reflection["entryPoints"][0]
        assert entry["name"] == "writeSurfacePaletteMain"
        assert (entry["computeWorkgroupSizeX"], entry["computeWorkgroupSizeY"], entry["computeWorkgroupSizeZ"]) == (64, 1, 1)
        for target in ("metal", "webGpu"):
            assert reflection[target + "BindingSpaceStatus"] == "Available"
            assert len(reflection[target + "BindingSpace"]) == 6
        assert [binding["type"] for binding in reflection["bindings"]] == [
            "UniformBuffer", "ReadOnlyStorageBuffer", "ReadOnlyStorageBuffer",
            "ReadOnlyStorageBuffer", "ReadOnlyStorageBuffer", "StorageBuffer"]
        for suffix in (".spv", ".metal", ".wgsl", ".artifact-set.yaml"):
            assert Path(str(stem) + suffix).stat().st_size > 0
        print("PASS fixed-UBO exporter SPIR-V/MSL/WGSL ABI; 6 bindings, aligned row slices, matrix stride16")



if __name__ == "__main__":
    main()
