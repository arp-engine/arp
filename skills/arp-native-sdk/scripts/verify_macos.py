"""Inspect a Sky Relay app, then exercise a relocated copy on a trusted Mac."""
import argparse
import json
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile


def inspect_bundle(app):
    contents = app / "Contents"
    if app.suffix != ".app" or not contents.is_dir():
        raise ValueError("ARP-MAC-BUNDLE")
    if any(path.is_symlink() for path in app.rglob("*")):
        raise ValueError("ARP-MAC-LINK")
    with (contents / "Info.plist").open("rb") as stream:
        info = plistlib.load(stream)
    if (not isinstance(info, dict) or info.get("CFBundlePackageType") != "APPL"
            or info.get("CFBundleExecutable") != "MyGame"
            or not isinstance(info.get("CFBundleIdentifier"), str) or not info["CFBundleIdentifier"]):
        raise ValueError("ARP-MAC-PLIST")
    exe = contents / "MacOS/MyGame"
    assets = contents / "Resources/assets"
    shaders = contents / "Resources/shaders"
    required = [exe]
    required.extend(assets / name for name in (
        "relay.atlas.yaml", "relay.png", "relay.trail.yaml", "music.arpaudio", "cue.arpaudio",
        "font.yaml", "font.atlas.yaml", "font.png", "NOTICE.txt", "Apache-2.0.txt"))
    required.extend(shaders / ("scene_2d_sprites." + suffix) for suffix in (
        "slang", "spv", "metal", "wgsl", "reflection.yaml", "artifact-set.yaml"))
    for path in required:
        if not path.is_file() or not path.stat().st_size:
            raise ValueError(f"ARP-MAC-PAYLOAD: {path.relative_to(app)}")
    return exe


def verify(app):
    if sys.platform != "darwin":
        raise ValueError("ARP-MAC-HOST")
    with tempfile.TemporaryDirectory(prefix="ARP Standalone ") as directory:
        root = Path(directory)
        moved = root / "Moved App" / app.name
        shutil.copytree(app, moved, symlinks=True)
        exe = inspect_bundle(moved)
        libraries = subprocess.check_output(["xcrun", "otool", "-L", exe], text=True, timeout=30)
        paths = libraries.splitlines()[1:]
        if not paths or not all(line.strip().startswith(("/usr/lib/", "/System/Library/")) for line in paths):
            raise ValueError(f"ARP-MAC-DEPENDENCY: {libraries}")
        record = root / "saved.yaml"

        def launch(mode, save=record, error=None):
            proc = subprocess.run([exe, "--record", save, "--replay", mode, "--offline"],
                                  cwd=root, text=True, capture_output=True, timeout=105)
            if error:
                if proc.returncode != 1 or error not in proc.stderr:
                    raise ValueError(f"ARP-MAC-EXPECTED: {error}: {proc.stderr}")
                return
            if proc.returncode:
                raise ValueError(f"ARP-MAC-RUN: {proc.returncode}: {proc.stderr}")
            data = json.loads(proc.stdout.splitlines()[-1])
            expected = (2, 8, 0, 846, 0) if mode == "clear" else (3, 2, 3, 558, 8)
            if (tuple(data[k] for k in ("phase", "score", "missed", "frames", "bestBefore")) != expected
                    or data["best"] != 8 or data["draws"] != 2 or data["device"] is not False
                    or data["audioFrames"] != 800 * data["frames"]
                    or data["particles"] != 12 * data["score"] or data["chimes"] != data["score"]):
                raise ValueError(f"ARP-MAC-REPLAY: {data}")
            return data

        launch("clear", moved / "Contents/Resources/record.yaml", "RELAY-APP-READONLY")
        clear = launch("clear")
        saved = record.read_bytes()
        idle = launch("idle")
        if saved != record.read_bytes():
            raise ValueError("ARP-MAC-SAVE")
        record.write_bytes(b"type: SkyRelay\ncontractVersion: 1\nbest: 9\n")
        launch("clear", error="RELAY-SAVE-INVALID")
        return {"status": "replay-passed", "clear": clear, "idle": idle}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path)
    parser.add_argument("--layout-only", action="store_true", help="No execution or Metal validation")
    args = parser.parse_args()
    try:
        app = args.bundle.resolve()
        inspect_bundle(app)
        print(json.dumps({"status": "layout-only"} if args.layout_only else verify(app)))
    except (OSError, ValueError, KeyError, IndexError, plistlib.InvalidFileException,
            subprocess.SubprocessError) as error:
        raise SystemExit(f"ARP-MAC-VERIFY: {error}") from error


if __name__ == "__main__":
    main()
