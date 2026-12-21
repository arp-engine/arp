"""Stage replacement assets in a new Windows release without running the game."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import tempfile

def validate_rig(rig, required, label):
    names = rig["jointNames"]
    if (not isinstance(names, list) or not names or len(names) != rig["joints"]
            or not isinstance(rig.get("bindings"), list) or len(rig["bindings"]) != len(names)):
        raise SystemExit(f"ARP-REIMPORT-{label}-BINDINGS")
    for name in required:
        if names.count(name) != 1:
            raise SystemExit(f"ARP-REIMPORT-{label}-JOINT {name}")


def compare_rigs(before, after, required):
    """Direct replacement preserves the imported rest skeleton, not the animation curves."""
    validate_rig(before, required, "BASE")
    validate_rig(after, required, "MODEL")
    if before["joints"] != after["joints"]:
        raise SystemExit("ARP-REIMPORT-JOINT-COUNT")
    for index, name in enumerate(before["jointNames"]):
        if after["jointNames"][index] != name:
            raise SystemExit(f"ARP-REIMPORT-JOINT-ORDER {index} {name}")
        for key, code in (("parent", "PARENT"), ("localTRS", "POSE"), ("inverseBind", "INVERSE-BIND")):
            if before["bindings"][index][key] != after["bindings"][index][key]:
                raise SystemExit(f"ARP-REIMPORT-JOINT-{code} {index} {name}")
    return {name: before["jointNames"].index(name) for name in required}


def material_sections(report, required):
    """Match declared material names to consuming sections, not table indices."""
    names = [item["name"] for item in report["materials"]]
    slots = report["sectionMaterials"]
    if (len(slots) != report["sections"]
            or any(type(slot) is not int or not 0 <= slot < len(names) for slot in slots)):
        raise SystemExit("ARP-MODEL-MATERIAL-SLOTS")
    result = {}
    for name in required:
        if not name or name in result or names.count(name) != 1:
            raise SystemExit(f"ARP-MODEL-MATERIAL-NAME {name}")
        result[name] = [index for index, slot in enumerate(slots) if names[slot] == name]
        if not result[name]:
            raise SystemExit(f"ARP-MODEL-MATERIAL-UNUSED {name}")
    return result


def reimport(args):
    from project import checked_pbr_model, import_atlas, project_atlas
    from verify_release import read_receipt, verify_contents

    skill = Path(__file__).resolve().parents[1]
    source = args.release.resolve(strict=True)
    output = args.output.resolve()
    if os.name != "nt" or not (source / "MyGame.exe").is_file():
        raise SystemExit("ARP-REIMPORT-RELEASE: expected a Windows MyGame release")
    if output.exists() or output.is_relative_to(source) or not output.parent.is_dir():
        raise SystemExit("ARP-REIMPORT-OUTPUT: choose a new sibling of the original release")
    def require_contents(path, expected):
        result = verify_contents(path, expected)
        if "diagnostic" in result:
            raise SystemExit("ARP-REIMPORT-CONTENT " + json.dumps(result))

    receipt = None
    if args.base_receipt is not None:
        if args.base_receipt.resolve().is_relative_to(source):
            raise SystemExit("ARP-REIMPORT-RECEIPT: keep the trusted receipt outside the release")
        try:
            receipt = read_receipt(args.base_receipt)
        except (OSError, ValueError, RecursionError) as error:
            raise SystemExit("ARP-REIMPORT-RECEIPT: expected arp.project-build/1") from error
        profile = receipt["profile"]
        if (receipt["sdkTarget"]["system"] != "Windows"
                or (not project_atlas(profile, "Windows") if args.atlas else profile != "pbr3d")):
            raise SystemExit("ARP-REIMPORT-PROFILE: receipt does not match the asset kind")
        expected = receipt["package"]["sha256"]
        require_contents(args.release, expected)
    names = ("atlas.yaml", "atlas.png") if args.atlas else ("model.glb",)
    if not all((source / "assets" / name).is_file() for name in names):
        raise SystemExit("ARP-REIMPORT-LAYOUT")

    def check_entries(folder, entries):
        for name in entries:
            path = Path(folder) / name
            if path.lstat().st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT:
                raise SystemExit(f"ARP-REIMPORT-LINK: {path}")
        return ()

    # Keep the unmodified release and the verified bytes separate until publication.
    with tempfile.TemporaryDirectory(dir=output.parent, prefix="ARP reimport ") as temp:
        candidate = Path(temp) / "release"
        shutil.copytree(source, candidate, ignore=check_entries)
        if receipt is not None:
            require_contents(candidate, expected)
        assets = candidate / "assets"
        report = {"type": "arp.reimport/1", "files": {}}
        if args.atlas:
            original = Path(temp) / "previous"
            import_atlas(skill, [assets / name for name in names], original)
            updated = Path(temp) / "atlas"
            report["atlas"] = import_atlas(skill, args.atlas, updated, retain=original / "atlas.yaml")
        else:
            terrain = (assets / "terrain.arpkg").exists()
            if terrain and args.model_clip:
                raise SystemExit("ARP-REIMPORT-TERRAIN-CLIP")
            _, before = checked_pbr_model(skill, assets / "model.glb", "ARP-REIMPORT-BASE",
                                          clip=args.model_clip, terrain=terrain)
            model, after = checked_pbr_model(skill, args.model, "ARP-REIMPORT-MODEL",
                                             clip=args.model_clip, terrain=terrain)
            if args.model_clip:
                report["jointIndices"] = compare_rigs(before, after, args.require_joint)
                report["joints"] = after["joints"]
                if args.require_material:
                    sections = material_sections(before["surface"], args.require_material)
                    if material_sections(after["surface"], args.require_material) != sections:
                        raise SystemExit("ARP-MODEL-MATERIAL-SECTIONS")
                    report["materialSections"] = sections
            report["clip"] = args.model_clip

        for name in names:
            target = assets / name
            before = hashlib.sha256(target.read_bytes()).hexdigest()
            data = (updated / name).read_bytes() if args.atlas else model
            target.write_bytes(data)
            report["files"][name] = {"before": before, "after": hashlib.sha256(data).hexdigest()}
        if receipt is not None:
            # Derive from the trusted manifest, never bless unrelated staged changes.
            revised = expected.copy()
            for name, change in report["files"].items():
                path = "assets/" + name
                if expected.get(path) != change["before"]:
                    raise SystemExit(f"ARP-REIMPORT-CONTENT {path}")
                revised[path] = change["after"]
            require_contents(candidate, revised)
            require_contents(args.release, expected)
            receipt["package"]["sha256"] = revised
            receipt["reimport"] = report
        # On Windows rename rejects an existing destination, including a racing publisher.
        candidate.rename(output)
        return receipt if receipt is not None else report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("release", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--base-receipt", type=Path,
                        help="Verify a trusted external receipt and emit the updated whole-package receipt")
    asset = parser.add_mutually_exclusive_group(required=True)
    asset.add_argument("--atlas", type=Path, nargs=2, metavar=("YAML", "PNG"))
    asset.add_argument("--model", type=Path, help="pbr3d GLB with five texture slots")
    parser.add_argument("--model-clip", help="Require this scene 0 clip in both GLBs")
    parser.add_argument("--require-material", action="append", default=[],
                        help="Require this named material on the same sections in both animated GLBs")
    parser.add_argument("--require-joint", action="append", default=[],
                        help="Require a unique named attachment joint in both GLBs; repeat for other joints")
    args = parser.parse_args()
    if args.require_material and not args.model_clip:
        parser.error("ARP-MODEL-MATERIAL-NAME: --require-material needs --model-clip")
    if args.require_joint and (not args.model_clip or not all(args.require_joint)):
        parser.error("ARP-REIMPORT-JOINT: --require-joint needs --model-clip and a nonempty joint name")
    if args.model_clip is not None and (not args.model or not args.model_clip):
        parser.error("ARP-REIMPORT-CLIP: supply --model and a nonempty --model-clip")
    try:
        print(json.dumps(reimport(args)))
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        parser.error(f"ARP-REIMPORT-FAILED: {error}")
