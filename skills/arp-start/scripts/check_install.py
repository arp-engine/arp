"""Check the installed ARP game development tools and shipped capability entry point."""
import argparse
import json
from pathlib import Path
import subprocess


EXAMPLES = {
    "tile-room": ("tools/arp_player.exe", "tools/arp_player_script_scene_fixture.exe",
                  "scripts/run_scripted_example.py", "examples/window2d/shaders/scene_2d_sprites.reflection.yaml",
                  *("examples/tile-room/" + name for name in
                    ("atlas.yaml", "atlas.png", "map.yaml", "tileset.yaml", "room.yaml", "play.json",
                     "walk.arp", "next.yaml", "markers.arp.yaml", "project.arp.yaml", "portal.json"))),
    "pickup2d": ("tools/arp_player.exe", "tools/arp_audio_preview.exe", "scripts/author_pickup.py",
                 "examples/pickup2d/window.json", "examples/pickup2d/cue.wav",
                 "examples/pickup2d/hud/font.yaml", "examples/pickup2d/hud/font.atlas.yaml",
                 "examples/pickup2d/hud/font.png",
                 "examples/window2d/shaders/scene_2d_sprites.reflection.yaml"),
    "survivors": ("scripts/survivors_demo.py", "tools/arp_audio_preview.exe",
                  "examples/survivors/release-inputs.json", "examples/survivors/template/arp_survivors.exe",
                  "examples/survivors/template/assets/content.yaml"),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arp_root", type=Path)
    parser.add_argument("--example", choices=EXAMPLES, help="Also check the selected example's entry files")
    args = parser.parse_args()
    root = args.arp_root.resolve()
    manifest = root / "share/ArpGame/target.json"
    if not manifest.is_file():
        print(json.dumps({"status": "failed", "diagnostic": "ARP-INSTALL-MISSING",
                          "paths": ["share/ArpGame/target.json"]}))
        return 1
    try:
        target = json.loads(manifest.read_text(encoding="utf-8"))
        if (not isinstance(target, dict) or type(target.get("contractVersion")) is not int
                or target["contractVersion"] != 1 or target.get("system") not in ("Windows", "Emscripten", "Darwin")
                or not all(isinstance(target.get(k), str) and target[k].strip() for k in ("compiler", "version"))):
            raise ValueError("target")
    except (OSError, ValueError):
        print(json.dumps({"status": "failed", "diagnostic": "ARP-INSTALL-TARGET"}))
        return 1

    windows = target["system"] == "Windows"
    report = {"status": "ok", "profile": "Windows MinGW/Vulkan" if windows else "target-sdk",
              "sdkTarget": target, "authoringTools": windows,
              "capabilityIndex": "skills/arp-start/references/coverage.json",
              "nativeSkill": "skills/arp-native-sdk/SKILL.md",
              "projectTool": "skills/arp-native-sdk/scripts/project.py"}
    required = ["lib/cmake/ArpGame/ArpGameConfig.cmake", "lib/cmake/ArpGame/ArpGameConfigVersion.cmake",
                "lib/cmake/ArpGame/ArpGameTargets.cmake", "include/scene/scene.h",
                report["capabilityIndex"], report["nativeSkill"], report["projectTool"],
                "skills/arp-native-sdk/scripts/verify_release.py", "skills/arp-native-sdk/references/public.json",
                "skills/arp-native-sdk/examples/project/CMakeLists.txt", "skills/arp-native-sdk/examples/project/minimal.cpp"]
    if windows:
        cli, compiler = "bin/arp_editor_cli.exe", "bin/arp_script_aotc.exe"
        report.update(mcpTools="/mcp", example=args.example, coverageIndex=report["capabilityIndex"],
                      capabilityIndex="skills/arp-start/references/capabilities.md")
        required.extend(["bin/arp_editor.exe", cli, compiler, "bin/libwinpthread-1.dll",
                         "share/arp/editor/windows-ui.sources.yaml", "share/arp/shaders/gui_overlay.artifact-set.yaml",
                         "skills/arp-environment/SKILL.md", "skills/arp-environment/scripts/prepare.ps1",
                         "skills/arp-deploy-sdk/SKILL.md", "skills/arp-deploy-sdk/scripts/deploy.ps1",
                         report["capabilityIndex"]])
    elif target["system"] == "Emscripten":
        required.append("share/ArpGame/wasm_random_get.js")
    else:
        if not target.get("architectures") or not target.get("deploymentTarget"):
            print(json.dumps({"status": "failed", "diagnostic": "ARP-INSTALL-MACOS-MANIFEST"}))
            return 1
        required.append("lib/cmake/ArpGame/ArpGameDarwin.cmake")
    if windows and args.example:
        files = EXAMPLES[args.example]
        if args.example != "tile-room":
            files += ("scripts/export_scene.py",)
        required.extend("skills/arp-run-debug-publish/" + path for path in files)
    missing = [path for path in required if not (root / path).is_file()]
    if missing or (not windows and args.example):
        print(json.dumps({"status": "failed", "diagnostic": "ARP-INSTALL-MISSING" if missing
                          else "ARP-INSTALL-EXAMPLE-TARGET", "paths": missing}))
        return 1
    if windows:
        for executable, argument in ((cli, "--help"), (compiler, "--version")):
            try:
                result = subprocess.run([root / executable, argument], capture_output=True, timeout=30)
                if not result.returncode:
                    continue
                detail = (result.stdout + result.stderr).decode(errors="replace")
            except (OSError, subprocess.TimeoutExpired) as error:
                detail = str(error)
            print(json.dumps({"status": "failed", "diagnostic": "ARP-INSTALL-TOOL", "tool": executable,
                              "detail": detail}))
            return 1
    print(json.dumps(report))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
