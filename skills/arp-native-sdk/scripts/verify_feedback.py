"""Check a pair of Windows Sky Relay releases with fresh saves, optionally at Present."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def check_replay(report, *, edited):
    if not isinstance(report, dict):
        raise ValueError("RELAY-LESSON-REPORT")
    expected = dict(phase=2, score=8, missed=0, frames=846, pausedTicks=30, chimes=8,
                    bestBefore=0, best=8, draws=2, device=False, audioFrames=676800,
                    animationEvents=68 if edited else 136, particles=48 if edited else 96)
    for key, value in expected.items():
        actual = report.get(key)
        if type(actual) is not type(value) or actual != value:
            raise ValueError(f"RELAY-LESSON-METRIC {key} expected={value} actual={actual}")


def capture(command, name, destination, renderdoc):
    scripts = Path(__file__).resolve().parent
    prefix = destination / name
    subprocess.run([renderdoc / "renderdoccmd.exe", "capture", "-w", *command,
                    "--capture", prefix], check=True, timeout=150, stdout=subprocess.DEVNULL)
    file = destination / (name + "_capture.rdc")
    if not file.is_file():
        raise ValueError(f"RELAY-LESSON-CAPTURE {file}")
    env = dict(os.environ, ARP_SPRITE_ANALYZER=str(scripts), ARP_SPRITE_CAPTURE=str(file),
               ARP_SPRITE_EXPECT=name)
    result = subprocess.run([renderdoc / "qrenderdoc.exe", "--python", scripts / "analyze_sprite.py"],
                            env=env, timeout=90, stdout=subprocess.DEVNULL)
    if result.returncode or not file.with_suffix(".json").is_file():
        raise ValueError(f"RELAY-LESSON-FRAME {file}.error.txt")
    return json.loads(file.with_suffix(".json").read_text(encoding="utf-8"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("edited", type=Path)
    parser.add_argument("--renderdoc", type=Path, help="directory with renderdoccmd.exe and qrenderdoc.exe")
    parser.add_argument("--captures", type=Path, help="new evidence directory")
    args = parser.parse_args()
    if bool(args.captures) != bool(args.renderdoc):
        parser.error("--captures and --renderdoc must be used together")
    if args.baseline.resolve() == args.edited.resolve():
        parser.error("RELAY-LESSON-SAME-RELEASE")
    results = {"type": "arp.relay-feedback/1", "replays": {}, "captures": {}}
    try:
        if args.captures:
            args.captures.mkdir()
        with tempfile.TemporaryDirectory(prefix="Relay lesson ") as work:
            for edited, folder in ((False, args.baseline), (True, args.edited)):
                name = "skyrelay-feedback" if edited else "skyrelay"
                command = [folder.resolve() / "MyGame.exe", "--offline", "--replay", "clear",
                           "--record", Path(work) / (name + ".yaml")]
                output = subprocess.check_output(command, cwd=work, timeout=105)
                replay = json.loads(output)
                check_replay(replay, edited=edited)
                results["replays"][name] = replay
                if args.captures:
                    results["captures"][name] = capture(command, name, args.captures.resolve(),
                                                       args.renderdoc.resolve())
        print(json.dumps(results))
        return 0
    except (ValueError, OSError, subprocess.SubprocessError) as exc:
        print(f"RELAY-LESSON: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
