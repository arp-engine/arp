"""Build and step the packaged scripted example in an isolated workspace."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import uuid


def portal_markers(path):
    import yaml

    scene = yaml.safe_load(path.read_text(encoding="utf-8"))
    if (scene["type"] != "arp.editor-scene" or scene["contractVersion"] != 3
            or scene["runtimeSceneId"] != "8df20518-b4e9-4efc-9b21-8e9b2c420009"):
        raise ValueError("ARP-ROOM-MARKER-SCENE")
    markers = {}
    for obj in scene["objects"]:
        name = obj["name"]
        if (name not in ("Portal", "Arrival") or name in markers or obj["active"] is not True
                or obj["parent"] != 0 or obj["components"]):
            raise ValueError("ARP-ROOM-MARKER-OBJECT")
        t = obj["transform"]
        point = t["translation"]["fields"]
        if (t["translation"]["type"] != "Vec3" or point["z"] != 0
                or t["scale"]["fields"] != {"x": 1, "y": 1, "z": 1}
                or t["rotation"]["fields"] != {"x": 0, "y": 0, "z": 0, "w": 1}
                or any(type(point[k]) not in (int, float) or not math.isfinite(point[k]) for k in ("x", "y"))):
            raise ValueError("ARP-ROOM-MARKER-TRANSFORM")
        markers[name] = {"x": point["x"], "y": point["y"]}
    if set(markers) != {"Portal", "Arrival"}:
        raise ValueError("ARP-ROOM-MARKER-MISSING")
    return markers


def read_room_state(path):
    def unique(pairs):
        obj = dict(pairs)
        if len(obj) != len(pairs):
            raise SystemExit("ARP-ROOM-STATE-DUPLICATE")
        return obj

    state = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique)
    if (not isinstance(state, dict) or set(state) != {"initial", "expectArrival", "expectFinish"}
            or not all(isinstance(row, dict) for row in state.values())):
        raise SystemExit("ARP-ROOM-STATE-CONTRACT")
    initial = state["initial"]
    if not initial or any(row.keys() != initial.keys() for row in state.values()):
        raise SystemExit("ARP-ROOM-STATE-KEYS")
    for name, value in initial.items():
        if (not name.isascii() or not name.isidentifier() or type(value) not in (bool, int)
                or any(type(row[name]) is not type(value) or not -(2**31) <= row[name] < 2**31
                       for row in state.values())):
            raise SystemExit(f"ARP-ROOM-STATE-TYPE {name}")
    return state


def read_room_hud(path, state):
    bindings = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(bindings, list) or not 1 <= len(bindings) <= 4:
        raise SystemExit("ARP-ROOM-HUD-COUNT")
    seen = set()
    for binding in bindings:
        if not isinstance(binding, dict):
            raise SystemExit("ARP-ROOM-HUD-BINDING")
        field = binding.get("field")
        label = binding.get("label")
        if (not isinstance(field, str) or field not in state["initial"] or field in seen
                or not isinstance(label, str) or not label.strip() or not label.isascii()
                or not label.isprintable() or len(label) > 16):
            raise SystemExit("ARP-ROOM-HUD-BINDING")
        seen.add(field)
        if type(state["initial"][field]) is bool:
            if set(binding) != {"field", "label"}:
                raise SystemExit("ARP-ROOM-HUD-TYPE")
        elif (set(binding) != {"field", "label", "max"} or type(binding["max"]) is not int
              or not 0 <= binding["max"] <= 99
              or any(not 0 <= row[field] <= binding["max"] for row in state.values())):
            raise SystemExit("ARP-ROOM-HUD-RANGE")
    return bindings


def validate_portal(portal):
    required = {"destinationId", "sensorRadius", "wallMask"}
    if not isinstance(portal, dict) or set(portal) not in (required, required | {"objective"}):
        raise SystemExit("ARP-ROOM-PORTAL-CONTRACT")
    if "objective" not in portal:
        return
    marker = portal["objective"]
    if (not isinstance(marker, dict) or set(marker) != {"id", "spriteId", "sensorRadius"}
            or not isinstance(marker["id"], str) or not marker["id"].isascii() or not marker["id"].isidentifier()
            or not isinstance(marker["spriteId"], str)
            or type(marker["sensorRadius"]) not in (float, int)
            or not math.isfinite(marker["sensorRadius"]) or marker["sensorRadius"] <= 0):
        raise SystemExit("ARP-ROOM-OBJECTIVE-CONTRACT")


def verify_checkpoint(player, boot, state):
    import yaml

    with tempfile.TemporaryDirectory(prefix="ARP checkpoint ") as directory:
        record = Path(directory).resolve() / "arrival.yaml"
        command = [player, "--smoke-window", boot, "--save-dir", record.parent]

        def launch():
            result = subprocess.run(command, cwd=player.parent, stdout=subprocess.PIPE,
                                    encoding="utf-8", timeout=45)
            print(result.stdout, end="")
            result.check_returncode()
            return result.stdout.splitlines()

        first = launch()
        if not record.is_file() or sum(line.startswith("PLAYER-ROOM-PORTAL event=SensorBegin ") for line in first) != 1:
            raise SystemExit("ARP-ROOM-CHECKPOINT-MISSING")
        original = record.read_bytes()
        data = yaml.safe_load(original)
        moves = data["moves"]
        if f"PLAYER-SAVE-COMMITTED checkpoint=Arrival moves={moves}" not in first:
            raise SystemExit("ARP-ROOM-CHECKPOINT-COMMIT")
        second = launch()
        if (not any(line.startswith(f"PLAYER-SAVE-RESUMED checkpoint=Arrival moves={moves} ") for line in second)
                or f"PLAYER-ROOM-PROGRESS moves={moves}" not in second
                or any("event=SensorBegin" in line for line in second)
                or not record.is_file() or record.read_bytes() != original):
            raise SystemExit("ARP-ROOM-CHECKPOINT-RESTORE")
        report = {"checkpoint": data["checkpoint"], "moves": moves, "resumed": True}
        if state:
            if data["contractVersion"] != 2 or data.get("scriptFields") != state["expectArrival"]:
                raise SystemExit("ARP-ROOM-CHECKPOINT-FIELDS")
            report["scriptFields"] = data["scriptFields"]
            report["objectiveEntries"] = sum(line.startswith("PLAYER-ROOM-OBJECTIVE event=SensorBegin ") for line in first)
        print(json.dumps(report))


def run(install, root, window, smoke, source_path, application_id, room=None, portal=False, state=None, hud=None):
    skill = Path(__file__).resolve().parents[1]
    compiler = skill / "tools/arp_player_script_scene_fixture.exe"
    environment = dict(os.environ, PATH=str(install / "bin") + os.pathsep + os.environ.get("PATH", ""))
    source = root / "demo.arp"
    example = skill / "examples" / ("window2d" if window else "scripted-headless")
    shutil.copyfile(source_path or (room / "walk.arp" if room else example / "demo.arp"), source)
    package = root / "scripted-scene"
    compile_scene = [compiler, source, package]
    if window:
        shutil.copytree(example / "shaders", root / "shaders")
        files = ("atlas.yaml", "atlas.png")
        if room:
            files += ("map.yaml", "tileset.yaml", "room.yaml")
        if portal:
            files += ("next.yaml",)
        for name in files:
            shutil.copyfile((room or example) / name, root / name)
    if state:
        with tempfile.TemporaryDirectory(prefix="ARP authored state ") as staging:
            initial = Path(staging) / "initial.json"
            initial.write_text(json.dumps(state["initial"]), encoding="utf-8")
            subprocess.run([*compile_scene, initial], cwd=root, env=environment, check=True, timeout=30)
    else:
        subprocess.run(compile_scene, cwd=root, env=environment, check=True, timeout=30)
    digest = hashlib.sha256((package / "manifest.arpkg.yaml").read_bytes()).hexdigest()
    boot = root / "boot.arp.yaml"
    boot.write_text(f"""type: arp.player-boot
contractVersion: 1
applicationId: {application_id}
engineContract: arp.scene-asset/2
entryScene: 53d7c757-565d-4cec-9e76-f0e4e3c3fdfe
presentation: {"Window2D" if window else "HeadlessValidation"}
execution: Interpreter
scriptModules:
  - id: demo
    resourceId: d7b5db04-cca7-444a-8ed7-20c96fff9f6a
    schemaVersion: 1
    source: demo.arp
    sha256: "{hashlib.sha256(source.read_bytes()).hexdigest()}"
    maxSourceBytes: 65536
    maxInstances: 8
    execution:
      instructionLimit: 100000
      recursionLimit: 64
      maxFrameValues: 1024
      maxContainerValues: 1024
      maxCallArguments: 16
      maxContinuationFrames: 64
      maxMemoryBytes: 16777216
scenePackage:
  path: scripted-scene
  manifestSha256: "{digest}"
  maxMetadataBytes: 65536
world:
  fixedStepSeconds: 0.016666666666666666
  maxObjects: 512
  maxComponents: 4096
  maxPackageFiles: 16
  maxPackageFileBytes: 4194304
  maxPackageBytes: 8388608
  maxDecodedBytes: 4194304
""", encoding="utf-8")
    if room:
        level = json.loads((room / ("portal.json" if portal else "play.json")).read_text(encoding="utf-8"))
        fields = {"radius", "steps", "expectX", "expectY", "expectBlocked"}
        if portal:
            fields.add("portal")
        if set(level) != fields:
            raise SystemExit("ARP-ROOM-PLAY-CONTRACT")
        if portal:
            validate_portal(level["portal"])
            level["portal"].update(portal_markers(room / "markers.arp.yaml"))
            if state:
                level["scriptState"] = {k: state[k] for k in ("expectArrival", "expectFinish")}
        level["sha256"] = {}
        for name in files:
            with (root / name).open("rb") as data:
                level["sha256"][name] = hashlib.file_digest(data, "sha256").hexdigest()
        settings = {"tileRoom": level, "width": 768, "height": 576, "pixelsPerUnit": 96,
                    "maxSprites": 257, "keyboardTarget": "Test owner", "stagingMetadataBytes": 65536,
                    "shader": "shaders/scene_2d_sprites.slang"}
        if hud:
            from export_scene import stage_hud
            stock = skill / "examples/pickup2d"
            font = json.loads((stock / "window.json").read_text(encoding="utf-8"))["hud"]
            settings["hud"] = {key: font[key] for key in ("directory", "notices", "fontId", "atlasId", "fontToken")}
            settings["hud"]["bindings"] = hud
            settings["height"] += 64
            media = root / "media"
            media.mkdir()
            stage_hud(settings["hud"], media, lambda name: stock / name)
        with boot.open("a", encoding="utf-8") as stream:
            stream.write("window: " + json.dumps(settings) + "\n")
        (root / "Play.cmd").write_text(
            '@echo off\n"%~dp0arp_player.exe" --run-window "%~dp0boot.arp.yaml"\n',
            encoding="ascii")
        if portal:
            slot = hashlib.sha256(boot.read_bytes()).hexdigest()
            (root / "Continue.cmd").write_text(
                '@echo off\nif not defined LOCALAPPDATA exit /b 2\n'
                '"%~dp0arp_player.exe" --run-window "%~dp0boot.arp.yaml" '
                f'--save-dir "%LOCALAPPDATA%\\ARP\\TileRoom\\{slot}"\n', encoding="ascii")
    elif window:
        with boot.open("a", encoding="utf-8") as stream:
            stream.write("""window:
  width: 640
  height: 480
  pixelsPerUnit: 100.0
  maxSprites: 16
  keyboardTarget: Test owner
  shader: shaders/scene_2d_sprites.slang
  atlasId: "00000000-0000-4000-8000-000000000001"
  atlasMetadata: atlas.yaml
  atlasImage: atlas.png
  atlasBytes: 65536
  stagingMetadataBytes: 65536
  spriteId: "00000000-0000-4000-8000-000000000003"
  slice: left
""")
    before = {file: file.read_bytes() for file in package.rglob("*") if file.is_file()}
    player = root / "arp_player.exe"
    shutil.copyfile(skill / "tools/arp_player.exe", player)
    if portal and smoke:
        verify_checkpoint(player, boot, state)
        return
    if window:
        mode = "--smoke-window" if smoke else "--run-window"
        subprocess.run([player, mode, boot], cwd=root, check=True, timeout=45 if smoke else None)
        return
    command = [player, "--run-headless", boot]
    result = subprocess.run(command, cwd=root, capture_output=True, text=True,
                            encoding="utf-8", timeout=30)
    assert result.returncode == 0 and "scene: Script tick validated" in result.stdout, result
    assert all(file.read_bytes() == data for file, data in before.items())
    print(result.stdout.strip())
    source_before = source.read_bytes()
    try:
        source.write_text("def bad(\n", encoding="utf-8")
        result = subprocess.run(command, cwd=root, capture_output=True, text=True,
                                encoding="utf-8", timeout=30)
        assert result.returncode == 1 and "PLAYER-SCRIPT-FINGERPRINT" in result.stderr, result
    finally:
        source.write_bytes(source_before)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arp_root", type=Path)
    parser.add_argument("--output", type=Path, help="Publish a standalone example to an absent directory")
    parser.add_argument("--window", action="store_true")
    parser.add_argument("--room", type=Path, help="Publish the supplied tile-room project with collision")
    parser.add_argument("--portal", action="store_true", help="Load the second room and Editor markers")
    parser.add_argument("--state", type=Path, help="Initial and expected DemoBehaviour fields for --portal")
    parser.add_argument("--hud", type=Path, help="Tile-room HUD bindings for --state")
    parser.add_argument("--smoke", action="store_true")
    parser.add_argument("--source", type=Path, help="Use an edited DemoBehaviour ArpScript source file")
    parser.add_argument("--application-id", type=uuid.UUID,
                        default="633f8fb6-e5a5-48c1-941d-8d399021e6d0")
    args = parser.parse_args()
    if args.portal and not args.room:
        parser.error("--portal requires --room")
    if args.state and not args.portal:
        parser.error("--state requires --portal")
    state = read_room_state(args.state) if args.state else None
    if args.hud and not state:
        parser.error("--hud requires --state")
    hud = read_room_hud(args.hud, state) if args.hud else None
    if args.room:
        args.window = True
        args.room = args.room.resolve()
    install = args.arp_root.resolve()
    if args.output is None:
        with tempfile.TemporaryDirectory(prefix="ARP scripted example ") as path:
            run(install, Path(path).resolve(), args.window, args.smoke, args.source, args.application_id, args.room, args.portal, state, hud)
        return
    output = args.output.resolve()
    if output.exists():
        parser.error("output must be an absent directory")
    with tempfile.TemporaryDirectory(prefix="ARP publish stage ", dir=output.parent) as path:
        candidate = Path(path) / "bundle"
        candidate.mkdir()
        run(install, candidate, args.window, args.smoke or args.window, args.source, args.application_id, args.room, args.portal, state, hud)
        # The Player serves only directories with a boot file. Publish it last
        # after copying the verified payload into an exclusively created directory.
        output.mkdir()
        try:
            shutil.copytree(candidate, output, dirs_exist_ok=True,
                            ignore=shutil.ignore_patterns("boot.arp.yaml"))
            shutil.copyfile(candidate / "boot.arp.yaml", output / "boot.arp.yaml")
        except Exception:
            shutil.rmtree(output)
            raise
    print(output)


if __name__ == "__main__":
    main()
