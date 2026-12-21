"""Create, build and stage an external ARP project without a source checkout."""
import argparse
import hashlib
import json
import math
import platform
import re
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import uuid


PROFILES = {
    "minimal": "Native scene and object lifecycle",
    "physics2d": "2D rigid bodies and layer queries",
    "physics3d": "Drop a body on cooked terrain",
    "scene3d": "Load a static GLB and inspect its scene transforms",
    "mixed": "Call ArpScript module functions from C++",
    "mixed2d": "ArpScript sprites, particles, physics, clocks, sound and text",
    "component": "ArpScript components, scene switching, input and diagnostics",
    "levels": "Load and switch file-backed levels through Resource",
    "levelpack": "Pack a level with dependencies and reload it asynchronously",
    "skinned": "Sample and blend skeletal animation clips",
    "cooked": "Inspect a resource catalog and stream textures",
    "gameplay": "Events, timers, state transitions and save slots",
    "controls": "Input actions, focus, rebinding and UI consumption",
    "sprite2d": "Native sprite animation, text, particles and RenderGraph",
    "skyrelay": "Playable 2D project with ArpScript, HUD, sound and saves",
    "lit3d": "Static mesh, directional light, shadows and FXAA",
    "pbr3d": "PBR model, camera, skeleton and terrain",
    "dock3d": "Playable 3D project with a rigged character",
    "audio": "Cook and play music and sound effects",
    "ui": "Interactive menu, fonts, bindings and layout",
    "network": "Local room, messages and HTTP discovery",
    "tilemap": "Tile map rendering, animation, residency and collisions",
}
SCRIPT_PROFILES = ("mixed", "mixed2d", "component", "skyrelay")
PORTABLE_PROFILES = ("minimal", "mixed", "skyrelay")


def sdk_target(root):
    package = root / "lib/cmake/ArpGame"
    if not all((package / filename).is_file() for filename in (
            "ArpGameConfig.cmake", "ArpGameConfigVersion.cmake", "ArpGameTargets.cmake")):
        raise SystemExit("ARP-PROJECT-SDK-MISSING")
    try:
        target = json.loads((root / "share/ArpGame/target.json").read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise SystemExit("ARP-PROJECT-SDK-TARGET") from error
    if (not isinstance(target, dict) or type(target.get("contractVersion")) is not int
            or target["contractVersion"] != 1 or target.get("system") not in ("Windows", "Emscripten", "Darwin")
            or not all(isinstance(target.get(k), str) and target[k].strip() for k in ("compiler", "version"))):
        raise SystemExit("ARP-PROJECT-SDK-TARGET")
    return package, target


def list_profiles(root, selected):
    from verify_release import release_entry

    _, target = sdk_target(root)
    system = target["system"]
    inputs = {"physics3d": {"--terrain": "terrain.arpkg directory"},
              "skinned": {"--rig": "animated GLB"},
              "cooked": {"--delivery": "directory with catalog.arpbin and payload.arpbin"},
              "pbr3d": {"--model": "five-map PBR GLB"}}
    profiles = {}
    for name, purpose in PROFILES.items():
        if selected and name != selected:
            continue
        if system != "Windows" and name not in PORTABLE_PROFILES:
            continue
        required = inputs.get(name, {})
        if system == "Emscripten":
            if name == "skyrelay" and target.get("webExceptions") != "wasm":
                continue
            required = {**required, "--toolchain": "Emscripten.cmake"}
        profiles[name] = {"purpose": purpose, "required": required, "host": name + ".cpp",
                          "script": "logic.arp" if name in SCRIPT_PROFILES else None,
                          "entry": "release/" + release_entry(system, name)}
    if not profiles:
        raise SystemExit(f"ARP-PROJECT-PROFILE-TARGET {system} {selected}")
    print(json.dumps({"type": "arp.project-profiles/1", "sdkTarget": target, "profiles": profiles}))


def check_runtime(directory, target):
    files = target.get("runtimeSha256")
    if not isinstance(files, dict) or not files:
        raise SystemExit("ARP-PROJECT-RUNTIME-MANIFEST: install the matching Windows SDK and Skill")
    for name, digest in files.items():
        if (not re.fullmatch(r"[A-Za-z0-9_+-][A-Za-z0-9_.+-]*\.dll", name, re.ASCII | re.IGNORECASE)
                or not isinstance(digest, str) or not re.fullmatch("[a-f0-9]{64}", digest)):
            raise SystemExit("ARP-PROJECT-RUNTIME-MANIFEST: expected DLL names and SHA-256")
        path = directory / name
        if not path.is_file() or path.is_symlink():
            raise SystemExit(f"ARP-PROJECT-RUNTIME-MISSING {path}")
        try:
            actual = hashlib.sha256(path.read_bytes()).hexdigest()
        except OSError as error:
            raise SystemExit(f"ARP-PROJECT-RUNTIME-IO {path}") from error
        if actual != digest:
            raise SystemExit(f"ARP-PROJECT-RUNTIME-CONTENT {path}")


def build_project(configure, target, profile, project, build, release, receipt, objdump):
    from verify_release import launcher_path, release_entry, release_hashes

    cmake = configure[0]
    stages = (("CONFIGURE", [*configure, "-S", project, "-B", build, f"-DPROFILE={profile}"]),
              ("BUILD", [cmake, "--build", build]),
              ("INSTALL", [cmake, "--install", build, "--prefix", release]))
    for stage, command in stages:
        result = subprocess.run(command, stdout=sys.stderr if receipt else None)
        if result.returncode:
            raise SystemExit(f"ARP-PROJECT-{stage} exit={result.returncode}")
    entry = release_entry(target["system"], profile)
    executable = release / launcher_path(entry)
    if not executable.is_file() or not executable.stat().st_size:
        raise SystemExit(f"ARP-PROJECT-ENTRY-MISSING {entry}")
    if target["system"] == "Windows":
        check_runtime(release, target)
        checker = Path(__file__).with_name("check_release.cmake")
        command = [cmake, f"-DEXE={executable}", f"-DCMAKE_GET_RUNTIME_DEPENDENCIES_COMMAND={objdump}",
                   "-P", checker]
        audit = subprocess.run(command, stdout=sys.stderr if receipt else None)
        if audit.returncode:
            raise SystemExit(f"ARP-PROJECT-RUNTIME-IMPORTS {entry}")
    if receipt:
        try:
            hashes = release_hashes(release)
        except (ValueError, OSError) as error:
            raise SystemExit(f"ARP-PROJECT-INVENTORY {error}") from error
        return {"type": "arp.project-build/1", "profile": profile, "sdkTarget": target,
                "host": profile + ".cpp", "script": "logic.arp" if profile in SCRIPT_PROFILES else None,
                "package": {"entry": entry, "files": list(hashes), "sha256": hashes}}


def macos_options(target, architecture, root, check):
    slices = target.get("architectures")
    minimum = target.get("deploymentTarget")
    if (target.get("compiler") != "AppleClang" or not isinstance(minimum, str)
            or not re.fullmatch(r"[1-9][0-9]*[.][0-9]+(?:[.][0-9]+)?", minimum)
            or not isinstance(slices, list) or not slices
            or any(cpu not in ("arm64", "x86_64") for cpu in slices)
            or len(set(slices)) != len(slices)):
        raise SystemExit("ARP-PROJECT-MACOS-MANIFEST")
    if architecture and architecture not in slices:
        raise SystemExit(f"ARP-PROJECT-MACOS-ARCH: {architecture} not in {slices}")
    if platform.system() != "Darwin":
        raise SystemExit("ARP-PROJECT-MACOS-HOST: use macOS and AppleClang")
    cpu = architecture or platform.machine()
    if cpu not in slices:
        raise SystemExit(f"ARP-PROJECT-MACOS-ARCH: {cpu} not in {slices}")
    if check:
        archives = sorted((root / "lib").glob("*.a"))
        if not archives or not shutil.which("xcrun"):
            raise SystemExit("ARP-PROJECT-MACOS-ARCHIVES: need static libraries and xcrun")
        lipo = subprocess.run(["xcrun", "--find", "lipo"], capture_output=True, text=True, timeout=30)
        if lipo.returncode or not lipo.stdout.strip():
            raise SystemExit("ARP-PROJECT-MACOS-LIPO")
        for archive in archives:
            result = subprocess.run([lipo.stdout.strip(), "-archs", archive], capture_output=True,
                                    text=True, timeout=30)
            if result.returncode or sorted(result.stdout.split()) != sorted(slices):
                raise SystemExit(f"ARP-PROJECT-MACOS-ARCHIVE: {archive.name}, expected {slices}, "
                                 f"got {result.stdout.strip()} {result.stderr.strip()}")
    return [f"-DCMAKE_OSX_ARCHITECTURES={cpu}", f"-DCMAKE_OSX_DEPLOYMENT_TARGET={minimum}"]


def run_lesson(lesson, project, template, system, cmake):
    """Run the independent release and check both successful and rejected calls."""
    def run(release, *args, expected, code=0):
        folder = project / release
        command = {"Windows": [folder / "MyGame.exe"], "Darwin": [folder / "MyGame"],
                   "Emscripten": ["node", folder / "MyGame.js"]}[system]
        result = subprocess.run([*command, *args], cwd=project / release, capture_output=True,
                                text=True, encoding="utf-8", errors="replace", timeout=30)
        output = result.stderr if code else result.stdout
        if result.returncode != code or expected not in output.splitlines():
            raise SystemExit(f"ARP-LESSON-RESULT {release} {args}: expected {expected}, "
                             f"got {result.returncode} {result.stdout} {result.stderr}")
        print(f"{release} {' '.join(args)}: {expected}", flush=True)
        return {"exit": result.returncode, "result": expected}

    if lesson == "sprites":
        cases = {}
        for mode, function, api, expected, code in (
            ("local", "setup_visual", "ParticleEmitter2DComponent.configureEffect",
             "ARP-MIXED2D-SPRITES frame=1 actor=1 particle=-0.25", 0),
            ("world", "setup_visual", "ParticleEmitter2DComponent.configureEffect",
             "ARP-MIXED2D-SPRITES frame=1 actor=1 particle=-1.25", 0),
            ("paused", "setup_visual", "SpriteAnimationComponent.set_paused",
             "ARP-MIXED2D-SPRITES frame=0 actor=1 particle=-0.25", 0),
            ("front", "finish_visual", "ParticleEmitter2DComponent.set_sorting",
             "ARP-MIXED2D-FINISH tick=4 rest=0 layer=0 order=1", 0),
            ("behind", "finish_visual", "ParticleEmitter2DComponent.set_sorting",
             "ARP-MIXED2D-FINISH tick=4 rest=0 layer=0 order=-1", 0),
            ("missing", "setup_visual", "ParticleEmitter2DComponent.configureEffect",
             "ARP-MIXED2D-SETUP setup_visual: ARP-MIXED2D-EFFECT", 1),
            ("loop", "finish_visual", "SpriteAnimationComponent.completed",
             "ARP-MIXED2D-NOT-COMPLETE check loop, speed and clip duration", 1),
        ):
            result = run("release", "--sprites", mode, "--render", expected=expected, code=code)
            cases[mode] = dict(result, function=function, api=api)
        print(json.dumps({"lesson": "mixed2d-sprites/1", "system": system, "status": "passed",
                          "script": "logic.arp", "cases": cases}))
        return

    original = "ARP-GAME-READY mixed value=42 objects=1"
    run("release", expected=original)
    run("release", "--setup", expected="ARP-GAME-SCRIPT-ENTRY logic.arp missing setup", code=1)
    script = project / "logic.arp"
    shutil.copyfile(script, project / "before.arp")
    shutil.copyfile(template / "setup.arp", script)
    subprocess.run([cmake, "--build", project / "build"], check=True)
    subprocess.run([cmake, "--install", project / "build", "--prefix", project / "updated"], check=True)
    run("updated", expected=original)
    run("updated", "--setup", expected="ARP-GAME-READY mixed value=73 objects=2")
    print(json.dumps({"lesson": "mixed-setup/1", "system": system, "status": "passed"}))


def checked_atlas_uuid(atlas_id, reserved):
    try:
        namespace = uuid.UUID(atlas_id)
    except ValueError:
        raise SystemExit("ARP-PROJECT-ATLAS-ID")
    if str(namespace) != atlas_id.lower() or str(namespace) in reserved or not namespace.int:
        raise SystemExit("ARP-PROJECT-ATLAS-ID")
    return namespace


def icon_binding(atlas_id):
    # Menu document, bitmap font and glyph atlas share this ResourceManager.
    checked_atlas_uuid(atlas_id, {"e97f17e8-dc55-4785-bc86-ff44a3fb66be",
                                  "5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee",
                                  "36236de0-5cd5-42b1-a6e1-9f25554dbcc5"})
    return f'#pragma once\n\ninline constexpr auto iconAtlasId = "{atlas_id}";\n'


def sprite_binding(atlas_id, frames, particle, view_ppu):
    # The effect, its sprite and the clip have stable IDs in this template.
    namespace = checked_atlas_uuid(atlas_id, {f"00000000-0000-4000-8000-00000000000{i}" for i in (3, 4, 5)})
    # All integer screen scales up to 2**24 are exactly representable as float.
    if not frames or not view_ppu or not 0 < view_ppu <= 2**24:
        raise SystemExit("ARP-PROJECT-ATLAS-BINDING")

    def literal(name):
        if not name or not name.strip() or any(c in name for c in "\0\r\n/\\"):
            raise SystemExit("ARP-PROJECT-ATLAS-NAME")
        # Keep readable identifiers; never interpolate source tokens from an asset.
        if re.fullmatch(r"[A-Za-z0-9_. -]+", name):
            return f'"{name}"'
        return '"' + ''.join(f"\\x{b:02x}" for b in name.encode("utf-8")) + '"'

    lines = ["#pragma once", "#include <cstdint>", "namespace project {",
             f'inline constexpr auto atlasId = "{atlas_id}";',
             f"inline constexpr float viewPixelsPerUnit = {view_ppu};",
             "inline constexpr float scriptViewPixelsPerUnit = viewPixelsPerUnit;",
             f"inline constexpr auto particleSlice = {literal(particle)};",
             "inline constexpr struct SpriteFrame {",
             "    const char* id; const char* slice; std::uint32_t event; double seconds;",
             "} spriteFrames[] = {"]
    for frame in frames:
        name, event = frame[:2]
        if not re.fullmatch(r"[0-9]{1,10}", event) or int(event) > 0xffffffff:
            raise SystemExit("ARP-PROJECT-ATLAS-EVENT")
        try:
            seconds = float(frame[2]) if len(frame) == 3 else 0.125
        except ValueError:
            raise SystemExit("ARP-PROJECT-ATLAS-SECONDS") from None
        if len(frame) not in (2, 3) or not math.isfinite(seconds) or seconds <= 0:
            raise SystemExit("ARP-PROJECT-ATLAS-SECONDS")
        sprite = uuid.uuid5(namespace, "arp.sprite/1:" + name)
        lines.append(f'    {{"{sprite}", {literal(name)}, {int(event)}u, {seconds!r}}},')
    return "\n".join([*lines, "};", "} // namespace project", ""])


def pilot_binding(scene, clip, scale, foot):
    """The project's author-supplied placement, in imported model coordinates."""
    if (scene is None or clip is None or scale is None or foot is None or len(foot) != 3
            or not 0 <= scene <= 0xffffffff or not clip or not clip.isprintable()):
        raise SystemExit("ARP-DOCK-RIG-BINDING: supply --rig-scene, --rig-clip, --rig-scale, --rig-foot X Y Z")
    try:
        values = [struct.unpack("f", struct.pack("f", x))[0] for x in (scale, *foot)]
    except OverflowError:
        raise SystemExit("ARP-DOCK-RIG-TRANSFORM")
    if (values[0] <= 0 or not all(math.isfinite(x) and (x != 0 or original == 0)
                                  for x, original in zip(values, (scale, *foot)))):
        raise SystemExit("ARP-DOCK-RIG-TRANSFORM")
    # Emit only typed constants. No input filename or SDK path enters the project.
    xyz = ", ".join(f"{v}f" for v in foot)
    return (f'#pragma once\n#include "core/math.h"\n\nnamespace pilot_model {{\n'
            f'inline constexpr unsigned scene = {scene}u;\n'
            f'inline constexpr char clip[] = {json.dumps(clip, ensure_ascii=False)};\n'
            f'inline constexpr float scale = {scale}f;\n'
            f'inline constexpr arp::core::Vec3 foot{{{xyz}}};\n'
            '} // namespace pilot_model\n')


def inspect_rig(command, scene, diagnostic):
    from verify_release import unique_fields

    raw = run_media_check([*command, "--inspect", str(scene)], diagnostic + "-IMPORT")
    try:
        catalog = json.loads(raw, object_pairs_hook=unique_fields)
        if catalog["type"] != "arp.rig/1" or catalog["scene"] != scene:
            raise ValueError("unexpected scene")
        return catalog
    except (KeyError, TypeError, ValueError, RecursionError) as error:
        raise SystemExit(diagnostic + "-CATALOG") from error


def rig_binding(catalog, required, *, sampling):
    from reimport import validate_rig

    validate_rig(catalog, required, "MODEL")
    clips = []
    if sampling:
        for clip in catalog["clips"]:
            if not clip["name"] or clip["name"] in clips or not clip["seconds"] > 0:
                raise SystemExit("ARP-PROJECT-RIG-CLIP: require unique, named clips of positive duration")
            clips.append(clip["name"])
        if not clips:
            raise SystemExit("ARP-PROJECT-RIG-CLIP: expected at least one animation")
    return {"type": "arp.rig-binding/1", "scene": catalog["scene"], "requiredJoints": required,
            "requiredClips": clips, "jointNames": catalog["jointNames"], "bindings": catalog["bindings"],
            "joints": catalog["joints"]}


def check_rig_binding(project, catalog, *, sampling):
    from reimport import compare_rigs, material_sections
    from verify_release import unique_fields

    path = project / "rig.binding.json"
    try:
        if not path.is_file() or path.is_symlink():
            raise ValueError("missing baseline")
        before = json.loads(path.read_bytes(), object_pairs_hook=unique_fields)
        for key in ("requiredJoints", "requiredClips"):
            names = before[key]
            if (not isinstance(names, list) or any(not isinstance(name, str) or not name for name in names)
                    or len(set(names)) != len(names)):
                raise ValueError(key)
        current = rig_binding(catalog, before["requiredJoints"], sampling=sampling)
        if not sampling and before.get("type") == "arp.rig-binding/2":
            required = before["materialSections"]
            if (not isinstance(required, dict) or not required
                    or any(not isinstance(indices, list) or any(type(i) is not int for i in indices)
                           for indices in required.values())):
                raise ValueError("invalid material bindings")
            if material_sections(catalog["surface"], required) != required:
                raise SystemExit("ARP-MODEL-MATERIAL-SECTIONS")
            current.update(type="arp.rig-binding/2", materialSections=required)
        if (set(before) != set(current) or before["type"] != current["type"]
                or type(before["scene"]) is not int or before["scene"] != current["scene"]
                or type(before["joints"]) is not int or bool(before["requiredClips"]) != sampling):
            raise ValueError("invalid baseline")
        for joint in before["bindings"]:
            if type(joint["parent"]) is not int or any(
                    type(v) not in (int, float) or not math.isfinite(v)
                    for key in ("localTRS", "inverseBind") for v in joint[key]):
                raise ValueError("invalid joint")
        compare_rigs(before, catalog, before["requiredJoints"])
        for clip in before["requiredClips"]:
            if clip not in current["requiredClips"]:
                raise SystemExit(f"ARP-PROJECT-RIG-CLIP {clip}")
    except (OSError, ValueError, TypeError, KeyError, IndexError, OverflowError, RecursionError) as error:
        raise SystemExit("ARP-PROJECT-RIG-BINDING: restore rig.binding.json") from error


def checked_pbr_model(skill, source, diagnostic, *, scene=0, clip=None, terrain=False):
    """Validate one snapshot with the same Resource material and clip contracts as the host."""
    material = skill / "tools/arp_mesh_inspect.exe"
    probe = skill / "tools/arp_skinned_sample.exe"
    if not material.is_file() or (clip is not None and not probe.is_file()):
        raise SystemExit(diagnostic + "-TOOL")
    with tempfile.TemporaryDirectory() as temp:
        snapshot = Path(temp) / "model.glb"
        shutil.copyfile(source, snapshot)
        catalog = None
        if clip is not None:
            catalog = inspect_rig([probe, "--input", snapshot], scene, diagnostic)
            matches = [c for c in catalog["clips"] if c["name"] == clip]
            if len(matches) != 1 or not matches[0]["seconds"] > 0:
                raise SystemExit(diagnostic + "-CLIP")
        mode = ["--pbr"] if clip is None else ["--pbr-rig", str(scene)]
        checked = subprocess.run([material, *mode, snapshot], capture_output=True, timeout=45)
        if checked.returncode:
            raise SystemExit(diagnostic + "-MATERIAL " + checked.stderr.decode(errors="replace"))
        report = json.loads(checked.stdout)
        expected = "scene_pbr" if clip is None else "scene_pbr_skinned"
        if report.get("materialContract") != expected:
            raise SystemExit(diagnostic + "-CATALOG")
        if terrain and len(report["materials"]) != 1:
            raise SystemExit(diagnostic + "-TERRAIN-MATERIAL")
        if catalog is not None:
            catalog["surface"] = report
        return snapshot.read_bytes(), catalog


def pbr_project_binding(project):
    from verify_release import unique_fields

    path = project / "model.binding.json"
    try:
        data = json.loads(path.read_text(encoding="utf-8-sig"), object_pairs_hook=unique_fields)
    except (OSError, ValueError, RecursionError) as error:
        raise SystemExit("ARP-PROJECT-PBR-BINDING model.binding.json") from error
    if (not isinstance(data, dict) or set(data) != {"type", "clip", "terrain"}
            or data["type"] != "arp.pbr-model/1" or type(data["terrain"]) is not bool):
        raise SystemExit("ARP-PROJECT-PBR-BINDING model.binding.json")
    clip = data["clip"]
    if clip is not None and (not isinstance(clip, str) or not clip or not clip.isprintable() or data["terrain"]):
        raise SystemExit("ARP-PROJECT-PBR-CLIP")
    return data


def import_atlas(skill, sources, output, *, names=(), retain=None):
    importer = skill / "tools/arp_atlas_import.exe"
    if not importer.is_file():
        raise SystemExit("ARP-PROJECT-ATLAS-TOOL")
    options = ["--retain", retain] if retain else []
    result = subprocess.run([importer, *options, *sources, output, *names], capture_output=True, timeout=45)
    if result.returncode:
        raise SystemExit("ARP-PROJECT-ATLAS-IMPORT " + result.stderr.decode(errors="replace"))
    return json.loads(result.stdout)


def project_atlas(profile, system):
    # File names are fixed by the Windows template's install contract.
    if system == "Windows":
        if profile == "skyrelay":
            return ("relay.atlas.yaml", "relay.png")
        if profile in ("ui", "mixed2d", "sprite2d"):
            return ("atlas.yaml", "atlas.png")
    return ()


def project_media(profile, system):
    if system != "Windows":
        return ()
    if profile == "cooked":
        return ("catalog.arpbin", "payload.arpbin")
    if profile == "levels":
        return ("station.yaml", "garden.yaml")
    if profile == "pbr3d":
        return ("model.glb",)
    if profile == "skinned":
        return ("rig.glb",)
    if profile == "dock3d":
        return ("pilot.glb", "deck.glb")
    if profile == "scene3d":
        return ("plant.glb",)
    files = ()
    if profile in ("ui", "mixed2d", "sprite2d", "skyrelay"):
        files += ("font.yaml", "font.atlas.yaml", "font.png")
    if profile in ("audio", "skyrelay"):
        files += ("music.arpaudio",)
    if profile in ("audio", "mixed2d", "sprite2d", "skyrelay"):
        files += ("cue.arpaudio",)
    if profile in ("mixed2d", "sprite2d"):
        files += ("spark.yaml",)
    elif profile == "skyrelay":
        files += ("relay.trail.yaml",)
    return files


def run_media_check(command, diagnostic):
    try:
        result = subprocess.run(command, capture_output=True, timeout=30)
    except (OSError, subprocess.TimeoutExpired, ValueError) as error:
        raise SystemExit(f"{diagnostic} {error}") from error
    if result.returncode:
        raise SystemExit(diagnostic + " " + result.stderr.decode(errors="replace"))
    return result.stdout


def terrain_binding(data):
    from verify_release import unique_fields

    try:
        binding = json.loads(data, object_pairs_hook=unique_fields)
        if (not isinstance(binding, dict) or set(binding) != {"type", "id"}
                or binding["type"] != "arp.terrain-binding/1" or not isinstance(binding["id"], str)
                or str(uuid.UUID(binding["id"])) != binding["id"].lower()):
            raise ValueError("expected arp.terrain-binding/1 and terrain UUID")
        return binding
    except (ValueError, RecursionError) as error:
        raise SystemExit("ARP-PROJECT-TERRAIN-BINDING terrain.binding.json") from error


def inspect_terrain(skill, package, terrain_id):
    command = [skill / "tools/arp_terrain_asset_tool.exe", "inspect-terrain", package]
    if terrain_id is not None:
        command.append(terrain_id)
    binding = terrain_binding(run_media_check(command, "ARP-PROJECT-TERRAIN"))
    if terrain_id is not None and terrain_id != binding["id"]:
        raise SystemExit("ARP-PROJECT-TERRAIN-BINDING: unexpected terrain UUID")
    return binding


def admit_project_terrain(skill, project, pbr, expected):
    from verify_release import release_hashes

    package = project / "terrain.arpkg"
    path = project / "terrain.binding.json"
    if pbr is not None and not pbr["terrain"]:
        if package.exists() or package.is_symlink() or path.exists() or path.is_symlink():
            raise SystemExit("ARP-PROJECT-PBR-TERRAIN: check model.binding.json and terrain.arpkg")
        return None
    if not (package / "manifest.arpkg.yaml").is_file():
        raise SystemExit("ARP-PROJECT-PBR-TERRAIN" if pbr else "ARP-PROJECT-TERRAIN: missing package")
    if not path.is_file() or path.is_symlink():
        raise SystemExit("ARP-PROJECT-TERRAIN-BINDING: restore terrain.binding.json")
    try:
        terrain_id = terrain_binding(path.read_bytes())["id"]
        files = release_hashes(package)
    except (OSError, ValueError) as error:
        raise SystemExit(f"ARP-PROJECT-TERRAIN {error}") from error
    inspect_terrain(skill, package, terrain_id)
    expected.update(("terrain.arpkg/" + name, digest) for name, digest in files.items())
    return terrain_id


def cooked_binding(raw):
    from verify_release import unique_fields

    try:
        data = json.loads(raw, object_pairs_hook=unique_fields)
        if (not isinstance(data, dict) or set(data) != {"type", "entries"}
                or data["type"] != "arp.cooked-binding/1" or not isinstance(data["entries"], list)
                or not data["entries"]):
            raise ValueError("expected arp.cooked-binding/1")
        for entry in data["entries"]:
            if (not isinstance(entry, dict) or set(entry) != {"resourceId", "resourceType", "schema", "dependencies"}
                    or type(entry["schema"]) is not int or not isinstance(entry["dependencies"], list)):
                raise ValueError("invalid cooked entry")
            entry["dependencies"].sort(key=lambda dep: (dep["resourceId"], dep["expectedType"], dep["usage"]))
        data["entries"].sort(key=lambda entry: entry["resourceId"])
        return data
    except (TypeError, ValueError, KeyError, RecursionError) as error:
        raise SystemExit("ARP-PROJECT-COOKED-BINDING cooked.binding.json") from error


def inspect_cooked(skill, delivery):
    return cooked_binding(run_media_check(
        [skill / "tools/arp_cooked_texture.exe", "--input", delivery, "--check-package"],
        "ARP-PROJECT-COOKED"))


def admit_project_media(skill, profile, project, media, inputs, pbr):
    # Inspect private copies, then compare the installed bytes against those exact inputs.
    from verify_release import release_hashes

    inputs.mkdir()
    for name in media:
        path = project / name
        if not path.is_file() or path.is_symlink():
            raise SystemExit(f"ARP-PROJECT-MEDIA-MISSING {name}")
        if name == "model.glb":
            payload, catalog = checked_pbr_model(skill, path, "ARP-PROJECT-PBR",
                                           clip=pbr["clip"], terrain=pbr["terrain"])
            if catalog is not None:
                check_rig_binding(project, catalog, sampling=False)
            elif (project / "rig.binding.json").exists():
                raise SystemExit("ARP-PROJECT-RIG-BINDING: expected animated model")
            (inputs / name).write_bytes(payload)
        else:
            shutil.copyfile(path, inputs / name)
    if "font.yaml" in media:
        run_media_check([skill / "tools/arp_bitmap_font_check.exe", "--project", profile, inputs],
                        "ARP-PROJECT-FONT")
    if "cue.arpaudio" in media:
        run_media_check([skill / "tools/arp_audio_mix.exe", "--check-package", profile, inputs],
                        "ARP-PROJECT-AUDIO")
    return release_hashes(inputs)


def check_project_text(skill, profile, candidate):
    # These trusted templates expose their current repertoire before opening a window or device.
    raw = run_media_check([candidate / "MyGame.exe", "--font-characters"], "ARP-PROJECT-TEXT-EXPORT")
    try:
        text = raw.decode("utf-8")
    except UnicodeError as error:
        raise SystemExit("ARP-PROJECT-TEXT-EXPORT UTF-8") from error
    if not text or "\0" in text:
        raise SystemExit("ARP-PROJECT-TEXT-EXPORT empty or invalid repertoire")
    run_media_check([skill / "tools/arp_bitmap_font_check.exe", "--project", profile,
                     candidate / "assets", text], "ARP-PROJECT-FONT")


def check_staged_host(skill, profile, candidate, hashes, pbr, terrain_id, cooked, project):
    from verify_release import release_hashes, unique_fields

    if profile in ("ui", "mixed2d", "skyrelay"):
        check_project_text(skill, profile, candidate)
    if profile in ("sprite2d", "mixed2d", "skyrelay"):
        status = run_media_check([candidate / "MyGame.exe", "--check-sprites"], "ARP-PROJECT-SPRITES")
        if status.splitlines() != [b"ARP-SPRITE-PACKAGE-READY"]:
            raise SystemExit("ARP-PROJECT-SPRITES: expected --check-sprites support")
    if profile in ("pbr3d", "dock3d"):
        args = [candidate / "MyGame.exe", "--check-model"]
        mode = b"dock"
        if pbr is not None:
            mode = b"static"
            if pbr["clip"] is not None:
                args.extend(["--clip", pbr["clip"]])
                mode = b"skinned"
            elif terrain_id is not None:
                args.extend(["--terrain-id", terrain_id])
                mode = b"terrain"
        status = run_media_check(args, "ARP-PROJECT-MODEL")
        if status.splitlines() != [b"ARP-MODEL-READY " + mode]:
            raise SystemExit("ARP-PROJECT-MODEL: expected --check-model support")
    if profile == "physics3d":
        status = run_media_check([candidate / "MyGame.exe", "--terrain-id", terrain_id, "--drop", "1"],
                                 "ARP-PROJECT-TERRAIN-DROP")
        try:
            drop = json.loads(status, object_pairs_hook=unique_fields)
            if (not isinstance(drop, dict) or drop.get("contact") is not True or drop.get("cleared") is not True
                    or type(drop.get("grid")) is not int or drop["grid"] < 2
                    or type(drop.get("ticks")) is not int or drop["ticks"] <= 0):
                raise ValueError("expected terrain contact and unbind")
        except (ValueError, RecursionError) as error:
            raise SystemExit(f"ARP-PROJECT-TERRAIN-DROP {error}") from error
    if profile == "scene3d":
        status = run_media_check([candidate / "MyGame.exe", "--scene"], "ARP-PROJECT-MODEL")
        if not any(line.startswith(b"ARP-GAME-READY scene3d ") for line in status.splitlines()):
            raise SystemExit("ARP-PROJECT-MODEL: expected --scene support")
    if profile == "skinned":
        exe = candidate / "MyGame.exe"
        catalog = inspect_rig([exe], 0, "ARP-PROJECT-RIG")
        check_rig_binding(project, catalog, sampling=True)
        for clip in catalog["clips"]:
            raw = run_media_check([exe, "0", clip["name"], "0"], "ARP-PROJECT-RIG-SAMPLE")
            try:
                sample = json.loads(raw, object_pairs_hook=unique_fields)
                if sample["joints"] != catalog["joints"] or not math.isfinite(sample["sampleY"]):
                    raise ValueError("invalid pose")
            except (KeyError, TypeError, ValueError, OverflowError, RecursionError) as error:
                raise SystemExit("ARP-PROJECT-RIG-SAMPLE " + clip["name"]) from error
    if profile == "cooked":
        raw = run_media_check([candidate / "MyGame.exe", "--check-package"], "ARP-PROJECT-COOKED")
        if cooked_binding(raw) != cooked:
            raise SystemExit("ARP-PROJECT-COOKED-BINDING: staged resources differ")
    if profile == "levels":
        status = run_media_check([candidate / "MyGame.exe"], "ARP-PROJECT-LEVELS")
        if not any(line.startswith(b"ARP-LEVELS-READY ") and line.endswith(b" released=2")
                   for line in status.splitlines()):
            raise SystemExit("ARP-PROJECT-LEVELS: expected level switch and release")
    if profile == "levelpack":
        ready = None
        for options in ([], ["--async"]):
            output = run_media_check([candidate / "MyGame.exe", *options], "ARP-PROJECT-LEVELPACK")
            lines = output.splitlines()
            results = [line for line in lines if line.startswith(b"ARP-LEVELPACK-READY entries=2 roughness=")]
            if len(results) != 1 or (ready is not None and results[0] != ready):
                raise SystemExit("ARP-PROJECT-LEVELPACK: expected same scene and material")
            if options and not any(line.startswith(b"ARP-PACK-ASYNC callbacks=1 committed=1 ") for line in lines):
                raise SystemExit("ARP-PROJECT-LEVELPACK: expected async commit")
            ready = results[0]
    try:
        if release_hashes(candidate) != hashes:
            raise SystemExit("ARP-PROJECT-HOST-CHECK modified package")
    except (OSError, ValueError) as error:
        raise SystemExit(f"ARP-PROJECT-HOST-CHECK {error}") from error


def publish_directory(candidate, destination):
    # Windows can hold the staged executable briefly after the host check exits.
    deadline = time.monotonic() + 5
    while True:
        if destination.exists() or destination.is_symlink():
            raise SystemExit("ARP-PROJECT-PUBLISH-OUTPUT: destination already exists")
        try:
            candidate.rename(destination)
            return
        except OSError as error:
            if getattr(error, "winerror", None) not in (5, 32, 33) or time.monotonic() >= deadline:
                raise SystemExit(f"ARP-PROJECT-PUBLISH-OUTPUT: {error}") from error
            time.sleep(0.05)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("project", type=Path, nargs="?")
    parser.add_argument("--profile", choices=PROFILES)
    parser.add_argument("--list-profiles", action="store_true",
                        help="List target-specific project inputs and entry files as JSON without building")
    parser.add_argument("--model", type=Path, help="Five-map GLB for pbr3d; static unless --model-clip is supplied")
    parser.add_argument("--model-clip", help="Check this scene 0 skinned animation; pass the same name to --clip at runtime")
    parser.add_argument("--require-material", action="append", default=[],
                        help="Retain a named material on the same animated pbr3d sections; repeatable")
    parser.add_argument("--terrain", type=Path, help="Cooked terrain.arpkg directory for pbr3d or physics3d")
    parser.add_argument("--terrain-id", help="TerrainAssetResource UUID; required when --terrain contains multiple terrains")
    parser.add_argument("--rig", type=Path, help="Animated GLB for skinned or dock3d")
    parser.add_argument("--atlas", type=Path, nargs=2, metavar=("YAML", "PNG"), help="sprite2d, mixed2d or ui atlas sources")
    parser.add_argument("--tile-room", type=Path, help="tilemap: directory with room, atlas, tile set and map")
    sequence = parser.add_mutually_exclusive_group()
    sequence.add_argument("--frame", nargs=2, action="append", metavar=("SLICE", "EVENT"),
                          help="repeat for a sequence with 0.125 seconds per frame")
    sequence.add_argument("--timed-frame", dest="frame", nargs=3, action="append",
                          metavar=("SLICE", "EVENT", "SECONDS"), help="repeat for per-frame durations")
    parser.add_argument("--particle-slice", help="Sprite for the spark effect in a custom atlas")
    parser.add_argument("--view-ppu", type=int, help="Screen pixels per world unit for sprite2d or mixed2d")
    parser.add_argument("--music-wav", type=Path, help="Replace the looping music in audio or skyrelay")
    parser.add_argument("--music-loop", type=int, nargs=2, metavar=("START", "END"),
                        help="Loop range [START, END) in decoded 48 kHz sample frames")
    parser.add_argument("--cue-wav", type=Path, help="Replace the cue in audio, mixed2d, sprite2d or skyrelay")
    parser.add_argument("--rig-scene", type=int, help="dock3d GLB scene index")
    parser.add_argument("--rig-clip", help="Unique imported dock3d animation name")
    parser.add_argument("--require-joint", action="append", default=[],
                        help="Required unique imported joint in skinned or animated pbr3d; repeatable")
    parser.add_argument("--rig-scale", type=float, help="World units per imported model unit")
    parser.add_argument("--rig-foot", type=float, nargs=3, metavar=("X", "Y", "Z"),
                        help="Contact anchor in imported model space")
    parser.add_argument("--delivery", type=Path, help="Packed resource directory for the cooked profile")
    parser.add_argument("--shaders", type=Path, help="Precompiled scene_2d_sprites, gui_overlay or basic_forward set")
    parser.add_argument("--check", action="store_true", help="Check the SDK and tools; on Windows link the minimal host")
    parser.add_argument("--receipt", action="store_true", help="Emit JSON on success; send build logs to stderr")
    parser.add_argument("--publish", type=Path, metavar="DIR",
                        help="Build existing project sources in a clean tree and install to a new directory")
    parser.add_argument("--lesson", choices=("setup", "sprites"),
                        help="Compare mixed releases (setup) or mixed2d animation and particles (sprites)")
    parser.add_argument("--compile-headers", action="store_true",
                        help="With --check, compile each public include independently using ARP::Game")
    parser.add_argument("--compiler", help="Native C++ compiler (g++ on Windows, clang++ on macOS)")
    parser.add_argument("--macos-arch", choices=("arm64", "x86_64"), help="Darwin target slice, default: current process")
    parser.add_argument("--toolchain", type=Path, help="Path to Emscripten.cmake for the Web SDK")
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--ninja", default="ninja")
    args = parser.parse_args()
    if args.list_profiles:
        if any(value != parser.get_default(key) for key, value in vars(args).items()
               if key not in ("sdk", "profile", "list_profiles")):
            parser.error("ARP-PROJECT-LIST: provide only the SDK and optionally --profile")
        list_profiles(args.sdk.resolve(), args.profile)
        return
    if args.receipt and (args.check or args.lesson):
        parser.error("ARP-PROJECT-RECEIPT: use with creation or --publish")
    if args.publish:
        allowed = {"sdk", "project", "profile", "publish", "receipt", "cmake", "ninja", "compiler",
                   "macos_arch", "toolchain"}
        if any(value != parser.get_default(key) for key, value in vars(args).items() if key not in allowed):
            parser.error("ARP-PROJECT-PUBLISH: use project sources, not template or import options")
    if args.lesson == "setup" and (args.check or args.profile != "mixed"):
        parser.error("ARP-PROJECT-LESSON: --lesson setup requires creating a mixed project")
    if args.lesson == "sprites" and (args.check or args.profile != "mixed2d" or args.atlas):
        parser.error("ARP-PROJECT-LESSON: --lesson sprites requires a new mixed2d project with the default atlas")
    if args.music_wav or args.music_loop or args.cue_wav:
        if args.check or (args.profile not in ("audio", "skyrelay") and
                          (args.profile not in ("sprite2d", "mixed2d") or args.music_wav or args.music_loop)):
            parser.error("ARP-PROJECT-AUDIO-PROFILE: audio or skyrelay, sprite2d and mixed2d support --cue-wav only")
        if bool(args.music_wav) != bool(args.music_loop):
            parser.error("ARP-PROJECT-AUDIO-LOOP: --music-wav and --music-loop must be supplied together")
    if any(v is not None for v in (args.atlas, args.frame, args.particle_slice, args.view_ppu)):
        if args.profile == "ui":
            if args.check or not args.atlas or any(v is not None for v in (args.frame, args.particle_slice, args.view_ppu)):
                parser.error("ARP-PROJECT-ATLAS-BINDING: ui accepts only --atlas YAML PNG; select the slice at runtime with --icon")
        elif (args.profile not in ("sprite2d", "mixed2d") or args.check or not args.atlas or not args.frame
              or not args.particle_slice or not args.view_ppu):
            parser.error("ARP-PROJECT-ATLAS-BINDING: sprite2d or mixed2d needs --atlas, --frame or --timed-frame, --particle-slice and --view-ppu")
    if args.tile_room and (args.profile != "tilemap" or args.check):
        parser.error("ARP-PROJECT-TILE-ROOM: use --tile-room with --profile tilemap")
    if args.compile_headers and not args.check:
        parser.error("--compile-headers requires --check")
    if not args.check and (not args.profile or not args.project):
        parser.error("creating a project requires project and --profile")
    if not args.publish and args.profile == "skinned" and (args.rig is None or not args.rig.is_file()):
        raise SystemExit("ARP-PROJECT-RIG-MISSING")
    if args.rig is not None and args.profile not in ("skinned", "dock3d"):
        parser.error("--rig requires --profile skinned or dock3d")
    if args.require_joint and ((args.profile != "skinned" and not args.model_clip)
                               or len(set(args.require_joint)) != len(args.require_joint)
                               or not all(name and name.isprintable() for name in args.require_joint)):
        parser.error("ARP-PROJECT-RIG-JOINT: use distinct names with skinned or animated pbr3d")
    binding = (args.rig_scene, args.rig_clip, args.rig_scale, args.rig_foot)
    if any(v is not None for v in binding) and (args.profile != "dock3d" or not args.rig):
        parser.error("ARP-DOCK-RIG-BINDING: placement requires --profile dock3d --rig FILE")
    if not args.publish and args.profile == "pbr3d" and (args.model is None or not args.model.is_file()):
        parser.error("ARP-PROJECT-PBR-MODEL: provide --model with a five-map PBR GLB")
    if args.model_clip is not None and (args.profile != "pbr3d" or not args.model_clip
                                        or not args.model_clip.isprintable() or args.terrain):
        parser.error("ARP-PROJECT-PBR-CLIP: use --profile pbr3d without --terrain and a nonempty clip")
    if not args.publish and args.profile == "physics3d" and not args.terrain:
        parser.error("ARP-PROJECT-TERRAIN: physics3d requires --terrain")
    if args.terrain_id is not None and (not args.terrain or not args.terrain_id):
        parser.error("ARP-PROJECT-TERRAIN: --terrain-id requires --terrain and a UUID")
    if args.terrain is not None:
        if args.profile not in ("pbr3d", "physics3d") or not (args.terrain / "manifest.arpkg.yaml").is_file():
            parser.error("ARP-PROJECT-TERRAIN: provide a cooked package directory for pbr3d or physics3d")
        if args.project and args.project.resolve().is_relative_to(args.terrain.resolve()):
            parser.error("ARP-PROJECT-TERRAIN: project cannot be inside the input package")
        from verify_release import release_hashes
        try:
            release_hashes(args.terrain)
        except (OSError, ValueError) as error:
            parser.error(f"ARP-PROJECT-TERRAIN: package must be readable without links: {error}")
    if args.model is not None and args.profile != "pbr3d":
        parser.error("--model requires --profile pbr3d")
    if args.require_material and not args.model_clip:
        parser.error("ARP-MODEL-MATERIAL-NAME: --require-material needs --model-clip")
    delivery = project_media("cooked", "Windows")
    if not args.publish and args.profile == "cooked" and (not args.delivery or not all(
            (args.delivery / name).is_file() and not (args.delivery / name).is_symlink() for name in delivery)):
        raise SystemExit("ARP-PROJECT-DELIVERY-MISSING")
    if args.delivery is not None and args.profile != "cooked":
        parser.error("--delivery requires --profile cooked")
    root = args.sdk.resolve()
    shader_name = {"sprite2d": "scene_2d_sprites", "tilemap": "scene_2d_sprites",
                   "mixed2d": "scene_2d_sprites",
                   "skyrelay": "scene_2d_sprites", "lit3d": "basic_forward",
                   "pbr3d": "scene_pbr", "dock3d": "scene_pbr_skinned", "ui": "gui_overlay"}.get(args.profile)
    if args.shaders is not None and (not shader_name or args.check):
        parser.error("--shaders requires a project with offline shader artifacts")
    skill = Path(__file__).resolve().parents[1]
    inventory = json.loads((skill / "references/public.json").read_text(encoding="utf-8"))
    package, target = sdk_target(root)
    if args.project and not args.check and not args.publish:
        destination = args.project.resolve()
        if destination.is_relative_to(root) or destination.is_relative_to(skill):
            raise SystemExit("ARP-PROJECT-LOCATION: choose a new directory outside the SDK and Skill")
    system = target["system"]
    if args.lesson == "sprites" and system != "Windows":
        raise SystemExit("ARP-PROJECT-LESSON: sprites requires the Windows Vulkan kit")
    if (args.music_wav or args.cue_wav) and system != "Windows":
        raise SystemExit("ARP-PROJECT-AUDIO-TARGET: WAV cooking requires the Windows development kit")
    if args.macos_arch and system != "Darwin":
        raise SystemExit("ARP-PROJECT-MACOS-TARGET")
    macos = macos_options(target, args.macos_arch, root, args.check) if system == "Darwin" else []
    if args.lesson == "setup" and not (skill / "examples/project/setup.arp").is_file():
        raise SystemExit("ARP-PROJECT-TEMPLATE-MISSING setup.arp")
    if args.lesson and system == "Emscripten" and not shutil.which("node"):
        raise SystemExit("ARP-PROJECT-LESSON-NODE")
    if system == "Emscripten":
        if not args.toolchain or not args.toolchain.is_file() or args.compiler:
            raise SystemExit("ARP-PROJECT-WEB-TOOLCHAIN: supply --toolchain Emscripten.cmake without --compiler")
        if not (root / "share/ArpGame/wasm_random_get.js").is_file():
            raise SystemExit("ARP-PROJECT-WEB-RUNTIME")
        if args.profile == "skyrelay" and target.get("webExceptions") != "wasm":
            raise SystemExit("ARP-PROJECT-WEB-EXCEPTIONS: skyrelay requires the Wasm exception SDK")
    elif args.toolchain:
        raise SystemExit("ARP-PROJECT-TOOLCHAIN-TARGET")
    if system != "Windows" and args.profile and args.profile not in PORTABLE_PROFILES:
        raise SystemExit(f"ARP-PROJECT-PROFILE-TARGET {system} {args.profile}")
    # A guarded header can compile as an empty file on other targets.
    only = inventory["targetOnly"]
    if (not isinstance(only, dict) or set(only) - {h for group in inventory["headers"].values() for h in group}
            or any(target_name not in ("Emscripten", "Darwin", "Windows") for target_name in only.values())):
        raise SystemExit("ARP-PROJECT-HEADER-TARGET")
    inventory["headers"] = {module: [h for h in headers if only.get(h, system) == system]
                            for module, headers in inventory["headers"].items()}
    for headers in inventory["headers"].values():
        for header in headers:
            if not (root / "include" / header).is_file():
                raise SystemExit(f"ARP-PROJECT-HEADER-MISSING {header}")
    compiler = args.compiler or ("clang++" if system == "Darwin" else "g++")
    tools = [str(args.toolchain.resolve()) if args.toolchain else shutil.which(compiler),
             shutil.which(args.cmake), shutil.which(args.ninja)]
    if not all(tools):
        raise SystemExit("ARP-PROJECT-TOOLCHAIN")
    compiler, cmake, ninja = tools
    objdump = None
    if system == "Windows":
        check_runtime(root / "bin", target)
        objdump = Path(compiler).resolve().with_name("objdump.exe")
        if not objdump.is_file():
            raise SystemExit(f"ARP-PROJECT-RUNTIME-TOOL {objdump}")
        if not (skill / "scripts/check_release.cmake").is_file():
            raise SystemExit("ARP-PROJECT-RUNTIME-TOOL scripts/check_release.cmake")
    configure = [cmake, "-G", "Ninja", f"-DArpGame_DIR={package.as_posix()}",
                 f"-DCMAKE_MAKE_PROGRAM={ninja}",
                 f"-DCMAKE_TOOLCHAIN_FILE={compiler}" if args.toolchain else f"-DCMAKE_CXX_COMPILER={compiler}",
                 *macos]
    if args.check:
        report = {"status": "ok", "tools": tools, "sdkTarget": target, **inventory}
        check_link = system == "Windows"
        if args.compile_headers or macos or check_link:
            with tempfile.TemporaryDirectory(prefix="ARP public API ") as directory:
                project = Path(directory)
                build = project / "build"
                probes = []
                for headers in inventory["headers"].values() if args.compile_headers else ():
                    for header in headers:
                        probe = project / f"include_{len(probes)}.cpp"
                        probe.write_text(f'#include "{header}"\n', encoding="utf-8")
                        probes.append(probe.name)
                config = ("cmake_minimum_required(VERSION 3.24)\nproject(Headers LANGUAGES CXX)\n"
                          "find_package(ArpGame 1 CONFIG REQUIRED)\n")
                if check_link:
                    source = skill / "examples/project/minimal.cpp"
                    if not source.is_file():
                        raise SystemExit("ARP-PROJECT-TEMPLATE-MISSING minimal.cpp")
                    shutil.copyfile(source, project / source.name)
                    config += ("add_executable(Minimal minimal.cpp)\n"
                               "target_link_libraries(Minimal PRIVATE ARP::Game)\n")
                if probes:
                    config += (f"add_library(Headers OBJECT {' '.join(probes)})\n"
                               "target_link_libraries(Headers PRIVATE ARP::Game)\n")
                (project / "CMakeLists.txt").write_text(config, encoding="utf-8")
                commands = [("ARP-PROJECT-CONFIGURE" if check_link else "ARP-PROJECT-HEADERS-COMPILE",
                             [*configure, "-S", project, "-B", build])]
                if check_link:
                    commands.append(("ARP-PROJECT-CHECK-LINK", [cmake, "--build", build, "--target", "Minimal"]))
                if probes:
                    commands.append(("ARP-PROJECT-HEADERS-COMPILE",
                                     [cmake, "--build", build, "--target", "Headers", "--parallel", "4"]))
                for diagnostic, command in commands:
                    check = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                    if check.returncode:
                        raise SystemExit(diagnostic + "\n" + check.stdout.decode(errors="replace"))
                if check_link:
                    report["linkedProfile"] = "minimal"
                if probes:
                    report["compiledHeaders"] = len(probes)
                if macos:
                    report["macOSArchitecture"] = args.macos_arch or platform.machine()
        print(json.dumps(report))
        return
    project = args.project.resolve()
    atlas_files = project_atlas(args.profile, system)
    baseline = project / "atlas.baseline.yaml"
    if args.publish:
        required = ["CMakeLists.txt", args.profile + ".cpp"]
        if args.profile in SCRIPT_PROFILES:
            required.extend(["logic.arp", "logic.h.in"])
        for name in required:
            if not (project / name).is_file():
                raise SystemExit(f"ARP-PROJECT-SOURCE-MISSING {name}")
        destination = args.publish.resolve()
        if (args.publish.is_symlink() or destination.exists() or destination.is_relative_to(root)
                or destination.is_relative_to(skill)
                or any(destination.is_relative_to(project / name) for name in ("build", "release"))):
            raise SystemExit("ARP-PROJECT-PUBLISH-OUTPUT: choose a new directory outside the SDK and old outputs")
        # Reconfigure from the current SDK. Old CMake caches can refer to another machine.
        destination.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".arp-publish-", dir=destination.parent) as temp:
            from verify_release import release_hashes

            candidate = Path(temp) / "package"
            media = project_media(args.profile, system)
            pbr = pbr_project_binding(project) if args.profile == "pbr3d" else None
            expected = {}
            if atlas_files:
                if not baseline.is_file() or baseline.is_symlink():
                    raise SystemExit("ARP-PROJECT-ATLAS-BASELINE: restore the original atlas.baseline.yaml")
                admitted = Path(temp) / "admitted"
                import_atlas(skill, [project / name for name in atlas_files], admitted, retain=baseline)
                atlas_hashes = release_hashes(admitted)
                expected.update(zip(atlas_files, (atlas_hashes["atlas.yaml"], atlas_hashes["atlas.png"])))
            if media:
                expected.update(admit_project_media(skill, args.profile, project, media, Path(temp) / "media", pbr))
            cooked = None
            if args.profile == "cooked":
                binding = project / "cooked.binding.json"
                if not binding.is_file() or binding.is_symlink():
                    raise SystemExit("ARP-PROJECT-COOKED-BINDING: restore cooked.binding.json")
                cooked = cooked_binding(binding.read_bytes())
                if inspect_cooked(skill, Path(temp) / "media") != cooked:
                    raise SystemExit("ARP-PROJECT-COOKED-BINDING: check resource IDs, types, schemas and dependencies")
            terrain_id = None
            if args.profile in ("pbr3d", "physics3d"):
                terrain_id = admit_project_terrain(skill, project, pbr, expected)
            report = build_project(configure, target, args.profile, project, Path(temp) / "build",
                                   candidate, args.receipt or bool(expected) or args.profile == "levelpack", objdump)
            if expected:
                hashes = report["package"]["sha256"]
                for name, digest in expected.items():
                    path = "assets/" + name
                    if hashes.get(path) != digest:
                        kind = "ATLAS" if name in atlas_files else "MEDIA"
                        raise SystemExit(f"ARP-PROJECT-PUBLISH-{kind} {path}")
                if args.profile in ("pbr3d", "physics3d"):
                    terrain_files = {path for path in hashes if path.startswith("assets/terrain.arpkg/")}
                    if terrain_files != {"assets/" + name for name in expected if name.startswith("terrain.arpkg/")}:
                        raise SystemExit("ARP-PROJECT-PUBLISH-MEDIA assets/terrain.arpkg")
            if atlas_files or args.profile in ("pbr3d", "dock3d", "scene3d", "physics3d", "levels", "levelpack", "cooked", "skinned"):
                check_staged_host(skill, args.profile, candidate, report["package"]["sha256"], pbr, terrain_id, cooked, project)
            publish_directory(candidate, destination)
        if args.receipt:
            print(json.dumps(report))
        return
    if project.exists():
        raise SystemExit("ARP-PROJECT-EXISTS")
    template = skill / "examples/project"
    files = ["CMakeLists.txt", args.profile + ".cpp"]
    if args.profile == "levels":
        files.extend(["station.yaml", "garden.yaml"])
    if args.profile == "levelpack":
        files.extend(["levelpack.h", "pack_level.cpp"])
    if args.profile == "audio":
        files.append("cook_audio.cpp")
    if args.profile in SCRIPT_PROFILES:
        files.extend(["logic.h.in", "logic.arp" if args.profile == "mixed" else args.profile + ".arp"])
    if args.profile in ("sprite2d", "mixed2d"):
        files.extend(["spark.yaml", "sprite_assets.h"])
        if not args.atlas:
            files.extend(["atlas.yaml", "atlas.png", "sprite_binding.h"])
    if args.profile in ("mixed2d", "tilemap"):
        files.append("sprite_view.h")
    if args.profile in ("audio", "skyrelay") and not args.music_wav:
        files.append("music.arpaudio")
    if args.profile in ("audio", "skyrelay", "sprite2d", "mixed2d") and not args.cue_wav:
        files.append("cue.arpaudio")
    if args.profile in ("ui", "skyrelay", "sprite2d", "mixed2d"):
        files.extend(["font.yaml", "font.atlas.yaml", "font.png", "NOTICE.txt", "Apache-2.0.txt"])
    if args.profile == "skyrelay":
        files.extend(["relay.atlas.yaml", "relay.png", "relay.trail.yaml"])
        if system == "Emscripten":
            files.append("skyrelay.html")
    elif args.profile == "network":
        files.append("match.py")
    elif args.profile == "ui":
        files.append("menu.arpui")
        if not args.atlas:
            args.atlas = [template / "relay.atlas.yaml", template / "relay.png"]
    elif args.profile == "tilemap":
        files.extend(["tile_room.cpp", "tile_room.h"])
        room_sources = ("room.yaml", "atlas.yaml", "atlas.png", "tileset.yaml", "map.yaml")
        if not args.tile_room:
            files.extend(room_sources)
    elif args.profile in ("physics2d", "lit3d"):
        files.extend(["atlas.yaml", "atlas.png"])
    if args.profile in ("scene3d", "lit3d"):
        files.append("plant.glb")
    if args.profile == "lit3d":
        files.append("shadow.glb")
    if args.profile in ("pbr3d", "dock3d"):
        files.extend(["scene_materials.h", "pbr_stage.h"])
    if args.profile in ("pbr3d", "skinned", "dock3d"):
        files.append("character_limits.h")
    for name in files:
        if not (template / name).is_file():
            raise SystemExit(f"ARP-PROJECT-TEMPLATE-MISSING {name}")
    if shader_name:
        shader_dir = args.shaders or root / "share/arp/shaders"
        suffixes = ("slang", "spv", "metal", "wgsl", "reflection.yaml", "artifact-set.yaml")
        shader_files = [shader_dir / (shader_name + "." + suffix) for suffix in suffixes]
        if args.profile == "dock3d":
            shader_files.extend(root / "share/arp/shaders" / ("display_transfer." + suffix)
                                for suffix in suffixes)
        if args.profile == "pbr3d":
            shader_files.extend(root / "share/arp/shaders" / (name + "." + suffix)
                                for name in ("scene_pbr_skinned", "display_transfer") for suffix in suffixes)
        if args.profile == "lit3d":
            shader_files.extend(root / "share/arp/shaders" / (name + "." + suffix)
                                for name in ("basic_shadow_depth", "basic_shadow_lit", "fxaa")
                                for suffix in suffixes)
        for path in shader_files:
            if not path.is_file():
                raise SystemExit(f"ARP-PROJECT-SHADER-MISSING {path.name}")
    catalog = None
    if args.profile == "pbr3d":
        model, catalog = checked_pbr_model(skill, args.model, "ARP-PROJECT-PBR",
                                  clip=args.model_clip, terrain=args.terrain is not None)
    elif args.profile == "skinned":
        with tempfile.TemporaryDirectory() as temp:
            snapshot = Path(temp) / "rig.glb"
            shutil.copyfile(args.rig, snapshot)
            catalog = inspect_rig([skill / "tools/arp_skinned_sample.exe", "--input", snapshot],
                                  0, "ARP-PROJECT-RIG")
            rig = snapshot.read_bytes()
    if catalog is not None:
        skeleton = rig_binding(catalog, args.require_joint, sampling=args.profile == "skinned")
        if args.require_material:
            from reimport import material_sections
            skeleton.update(type="arp.rig-binding/2",
                            materialSections=material_sections(catalog["surface"], args.require_material))
    if args.terrain:
        terrain = inspect_terrain(skill, args.terrain, args.terrain_id)
    if args.profile == "cooked":
        cooked = inspect_cooked(skill, args.delivery)
    if args.profile == "dock3d":
        from author_rig import make_rig
        maps = skill / "examples/pbr"
        for index in range(5):
            if not (maps / f"{index}.png").is_file():
                raise SystemExit(f"ARP-DOCK-MAP-MISSING {index}")
        if args.rig:
            header = pilot_binding(*binding)
            if not args.rig.is_file():
                raise SystemExit("ARP-PROJECT-RIG-MISSING")
            pilot, _ = checked_pbr_model(skill, args.rig, "ARP-DOCK-RIG",
                                      scene=args.rig_scene, clip=args.rig_clip)
        else:
            header = pilot_binding(0, "Wave", .56, (0., 0., 0.))
            pilot = make_rig(None, character_maps=maps)
        deck = make_rig(None, character_maps=maps, dock=True)
    if args.tile_room:
        checker = skill / "tools/arp_level_check.exe"
        if not checker.is_file():
            raise SystemExit("ARP-PROJECT-TILE-TOOL")
        # Check the exact five files going into the project; never mix in template assets.
        with tempfile.TemporaryDirectory() as temp:
            snapshot = Path(temp)
            for name in room_sources:
                source = args.tile_room / name
                if not source.is_file() or not source.resolve().is_relative_to(args.tile_room.resolve()):
                    raise SystemExit(f"ARP-PROJECT-TILE-INPUT {name}")
                shutil.copyfile(source, snapshot / name)
            checked = subprocess.run([checker, snapshot], capture_output=True, timeout=45)
            if checked.returncode:
                raise SystemExit("ARP-PROJECT-TILE-IMPORT " + checked.stderr.decode(errors="replace"))
            shutil.copytree(snapshot, project)
    elif args.music_wav or args.cue_wav or args.atlas:
        # Validate every requested input before publishing a project directory.
        with tempfile.TemporaryDirectory() as temp:
            packages = []
            importer = skill / "tools/arp_audio_preview.exe"
            if (args.music_wav or args.cue_wav) and not importer.is_file():
                raise SystemExit("ARP-PROJECT-AUDIO-TOOL")
            for role, source in (("music", args.music_wav), ("cue", args.cue_wav)):
                if source is None:
                    continue
                output = Path(temp) / (role + ".arpaudio")
                command = [importer, "wav", source, "--cook", output]
                if role == "music":
                    command.extend(["--loop", *map(str, args.music_loop)])
                result = subprocess.run(command, capture_output=True, timeout=45)
                if result.returncode:
                    raise SystemExit(f"ARP-PROJECT-AUDIO-IMPORT {role} " + result.stderr.decode(errors="replace"))
                packages.append(output)
            if args.atlas:
                names = () if args.profile == "ui" else list(dict.fromkeys(
                    [frame[0] for frame in args.frame] + [args.particle_slice]))
                admitted = Path(temp) / "atlas"
                receipt = import_atlas(skill, args.atlas, admitted, names=names)
                if args.profile == "ui":
                    binding = "icon_binding.h"
                    header = icon_binding(receipt["resourceId"])
                else:
                    binding = "sprite_binding.h"
                    header = sprite_binding(receipt["resourceId"], args.frame, args.particle_slice, args.view_ppu)
                (admitted / binding).write_text(header, encoding="ascii")
                packages.extend(admitted / name for name in ("atlas.yaml", "atlas.png", binding))
            project.mkdir(parents=True)
            for package in packages:
                shutil.copyfile(package, project / package.name)
    else:
        project.mkdir(parents=True)
    if args.profile == "dock3d":
        (project / "pilot_binding.h").write_text(header, encoding="utf-8")
        (project / "pilot.glb").write_bytes(pilot)
        (project / "deck.glb").write_bytes(deck)
    for name in files:
        shutil.copyfile(template / name, project / ("logic.arp" if name.endswith(".arp") else name))
    if atlas_files:
        # The retained metadata travels with the project, never with the game or an old build.
        if args.atlas:
            shutil.copyfile(project / atlas_files[0], baseline)
        else:
            with tempfile.TemporaryDirectory() as temp:
                admitted = Path(temp) / "atlas"
                import_atlas(skill, [project / name for name in atlas_files], admitted)
                shutil.copyfile(admitted / "atlas.yaml", baseline)
    if catalog is not None:
        (project / "rig.binding.json").write_text(json.dumps(skeleton, indent=2) + "\n", encoding="utf-8")
    if args.profile == "pbr3d":
        (project / "model.glb").write_bytes(model)
        (project / "model.binding.json").write_text(json.dumps({
            "type": "arp.pbr-model/1", "clip": args.model_clip, "terrain": args.terrain is not None
        }) + "\n", encoding="utf-8")
    if args.terrain:
        shutil.copytree(args.terrain, project / "terrain.arpkg")
        (project / "terrain.binding.json").write_text(json.dumps(terrain) + "\n", encoding="utf-8")
    if shader_name:
        (project / "shaders").mkdir()
        for path in shader_files:
            shutil.copyfile(path, project / "shaders" / path.name)
    elif args.profile == "skinned":
        (project / "rig.glb").write_bytes(rig)
    elif args.profile == "cooked":
        for name in delivery:
            shutil.copyfile(args.delivery / name, project / name)
        (project / "cooked.binding.json").write_text(json.dumps(cooked, indent=2) + "\n", encoding="utf-8")
    report = build_project(configure, target, args.profile, project, project / "build",
                           project / "release", args.receipt, objdump)
    if args.receipt:
        print(json.dumps(report))
    if args.lesson:
        run_lesson(args.lesson, project, template, system, cmake)


if __name__ == "__main__":
    main()
