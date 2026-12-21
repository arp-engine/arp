"""Export the active authoring scene and verify the Editor's publication receipt."""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import tempfile
import time


def stage_hud(hud, media, source):
    directory = hud.pop("directory")
    hud["sha256"] = {}
    for filename in ("font.yaml", "font.atlas.yaml", "font.png"):
        shutil.copyfile(source(f"{directory}/{filename}"), media / filename)
        with (media / filename).open("rb") as stream:
            hud["sha256"][filename] = hashlib.file_digest(stream, "sha256").hexdigest()
    notices = hud.pop("notices")
    if not isinstance(notices, list):
        raise SystemExit("ARP-WINDOW-PUBLISH-FONT-NOTICE")
    for name in notices:
        if not isinstance(name, str) or PurePosixPath(name).name != name or not name.endswith(".txt"):
            raise SystemExit("ARP-WINDOW-PUBLISH-FONT-NOTICE")
        shutil.copyfile(source(f"{directory}/{name}"), media / name)


def publish_window(install, project, package, task, modules, descriptor, output):
    if output.exists() or not output.parent.is_dir() or output.is_relative_to(project):
        raise SystemExit("ARP-WINDOW-PUBLISH-OUTPUT")

    def source(value):
        relative = PurePosixPath(value)
        if relative.is_absolute() or not relative.parts or ".." in relative.parts or "\\" in value:
            raise SystemExit("ARP-WINDOW-PUBLISH-SOURCE")
        path = (project / value).resolve(strict=True)
        if not path.is_relative_to(project) or not path.is_file():
            raise SystemExit("ARP-WINDOW-PUBLISH-SOURCE")
        return path

    def digest(path):
        with path.open("rb") as stream:
            return hashlib.file_digest(stream, "sha256").hexdigest()

    skill = Path(__file__).resolve().parents[1]
    window = json.loads(descriptor.read_text(encoding="utf-8"))
    inputs = {key: source(window.pop(key)) for key in ("atlasMetadata", "atlasImage")}
    audio = window.get("audio")
    sound = source(audio.pop("source")) if audio else None
    with tempfile.TemporaryDirectory(prefix="arp publish ", dir=output.parent) as staging:
        release = Path(staging) / "game"
        release.mkdir()
        shutil.copytree(package, release / "scene")
        shutil.copyfile(skill / "tools/arp_player.exe", release / "arp_player.exe")
        shutil.copyfile(install / "bin/libwinpthread-1.dll", release / "libwinpthread-1.dll")
        for index, module in enumerate(modules):
            filename = f"module-{index}.arp"
            shutil.copyfile(source(module["source"]), release / filename)
            if digest(release / filename) != module["sha256"]:
                raise SystemExit("ARP-WINDOW-PUBLISH-SCRIPT-CHANGED")
            module["source"] = filename
        media = release / "media"
        media.mkdir()
        window["mediaSha256"] = {}
        for key, filename in (("atlasMetadata", "atlas.yaml"), ("atlasImage", "atlas.png")):
            shutil.copyfile(inputs[key], media / filename)
            window[key] = f"media/{filename}"
            window["mediaSha256"][key] = digest(media / filename)
        if "hud" in window:
            stage_hud(window["hud"], media, source)
        if audio:
            format_name = audio.pop("format")
            cooker = skill / "tools/arp_audio_preview.exe"
            cooked = media / "cue.arpaudio"
            subprocess.run([cooker, format_name, sound, "--cook", cooked], check=True, timeout=30)
            audio.update(package="media/cue.arpaudio", sha256=digest(cooked))
        shaders = skill / "examples/window2d/shaders"
        shutil.copytree(shaders, release / "shaders")
        window["shader"] = "shaders/scene_2d_sprites.slang"
        boot = {
            "type": "arp.player-boot", "contractVersion": 1,
            "applicationId": task["projectId"], "entryScene": task["resourceId"],
            "engineContract": "arp.scene-asset/2", "presentation": "Window2D",
            "execution": "Interpreter", "scriptModules": modules, "window": window,
            "scenePackage": {"path": "scene", "maxMetadataBytes": 65536,
                             "manifestSha256": digest(release / "scene/manifest.arpkg.yaml")},
            "world": {"fixedStepSeconds": 1 / 60, "maxObjects": 512, "maxComponents": 4096,
                      "maxPackageFiles": 16, "maxPackageFileBytes": 4194304,
                      "maxPackageBytes": 8388608, "maxDecodedBytes": 4194304},
        }
        manifest = release / "boot.arp.yaml"
        # YAML 1.2 accepts the JSON representation without changing scalar types.
        manifest.write_text(json.dumps(boot, indent=2), encoding="utf-8")
        env = dict(os.environ, PATH=str(Path(os.environ["SystemRoot"]) / "System32"))
        subprocess.run([release / "arp_player.exe", "--smoke-window", manifest],
                       cwd=output.parent, env=env, check=True, timeout=45)
        deadline = time.monotonic() + 5
        while True:
            try:
                release.rename(output)
                break
            except PermissionError:
                # Windows may retain a short-lived sharing lock after Player exits.
                if output.exists() or time.monotonic() >= deadline:
                    raise
                time.sleep(0.1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arp_root", type=Path)
    parser.add_argument("destination", type=PurePosixPath)
    parser.add_argument("--headless-boot", type=Path, help="Write a new boot file in the current project root")
    parser.add_argument("--script-module", type=Path,
                        help="Build the boot module record from an explicit JSON descriptor")
    parser.add_argument("--window-config", type=Path, help="Window2D publication descriptor")
    parser.add_argument("--release-dir", type=Path, help="New standalone Window2D directory")
    args = parser.parse_args()
    destination = args.destination
    if destination.is_absolute() or not destination.parts or ".." in destination.parts:
        parser.error("destination must be a new project-relative directory")
    if bool(args.window_config) != bool(args.release_dir) or (args.window_config and args.headless_boot):
        parser.error("pass --window-config and --release-dir together, or --headless-boot")
    if args.script_module and not (args.headless_boot or args.window_config):
        parser.error("--script-module requires a Player publication")
    cli = args.arp_root.resolve() / "bin/arp_editor_cli.exe"

    def call(*arguments):
        output = subprocess.run([cli, *arguments], capture_output=True,
                                text=True, encoding="utf-8", timeout=30)
        if output.returncode:
            print(output.stdout or output.stderr)
            status = subprocess.run([cli, "state"], capture_output=True, text=True,
                                    encoding="utf-8", timeout=30)
            if status.returncode == 0:
                print(json.loads(status.stdout)["snapshot"].get("projectDiagnostic", ""))
            raise SystemExit(output.returncode)
        return json.loads(output.stdout)["snapshot"]

    root = None
    script_modules = []
    if args.headless_boot or args.window_config:
        root = Path(call("state")["projectRoot"]).resolve()
        if args.headless_boot:
            target = args.headless_boot.resolve()
            if target.parent != root or target.exists():
                raise SystemExit("ARP-HEADLESS-BOOT-ROOT-OR-EXISTS")
        if args.script_module:
            with args.script_module.open(encoding="utf-8") as input_file:
                module = json.load(input_file)
            if set(module) != {"id", "resourceId", "schemaVersion", "source", "maxSourceBytes",
                               "maxInstances", "execution"}:
                raise SystemExit("ARP-HEADLESS-BOOT-SCRIPT-DESCRIPTOR")
            source = (root / module["source"]).resolve()
            maximum = module["maxSourceBytes"]
            if not source.is_relative_to(root) or type(maximum) is not int or not 0 < maximum <= 1048576:
                raise SystemExit("ARP-HEADLESS-BOOT-SCRIPT-SOURCE")
            with source.open("rb") as source_file:
                source_bytes = source_file.read(maximum + 1)
            if len(source_bytes) > maximum:
                raise SystemExit("ARP-HEADLESS-BOOT-SCRIPT-BUDGET")
            module["source"] = source.relative_to(root).as_posix()
            module["sha256"] = hashlib.sha256(source_bytes).hexdigest()
            script_modules.append(module)

    task = call("scene.export", str(destination))["sceneExportTask"]
    task_id = task["taskId"]
    deadline = time.monotonic() + 30
    while task["status"] == "pending" and time.monotonic() < deadline:
        time.sleep(0.1)
        task = call("scene.export.task.get", str(task_id))["sceneExportTask"]
    print(json.dumps(task))
    if task["status"] != "exported_unregistered":
        return 1
    if args.window_config:
        if Path(call("state")["projectRoot"]).resolve() != root:
            raise SystemExit("ARP-WINDOW-PUBLISH-PROJECT-CHANGED")
        package = Path(task["outputPath"]).resolve(strict=True)
        if not package.is_relative_to(root):
            raise SystemExit("ARP-WINDOW-PUBLISH-SCENE")
        publish_window(args.arp_root.resolve(), root, package, task, script_modules,
                       args.window_config, args.release_dir.resolve())
    if args.headless_boot:
        if Path(call("state")["projectRoot"]).resolve() != root:
            raise SystemExit("ARP-HEADLESS-BOOT-PROJECT-CHANGED")
        package = Path(task["outputPath"]).resolve()
        if target.parent != root or not package.is_relative_to(root):
            raise SystemExit("ARP-HEADLESS-BOOT-ROOT")
        digest = hashlib.sha256((package / "manifest.arpkg.yaml").read_bytes()).hexdigest()
        with target.open("x", encoding="utf-8", newline="\n") as boot:
            boot.write(f"""type: arp.player-boot
contractVersion: 1
applicationId: {task["projectId"]}
engineContract: arp.scene-asset/2
entryScene: {task["resourceId"]}
presentation: HeadlessValidation
execution: Interpreter
scriptModules: {json.dumps(script_modules, ensure_ascii=False)}
scenePackage:
  path: {json.dumps(package.relative_to(root).as_posix(), ensure_ascii=False)}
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
""")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
