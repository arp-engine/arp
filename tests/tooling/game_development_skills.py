"""Validate the ARP skill packages and exercise the relocated development kit."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import plistlib
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlsplit
import uuid
import wave
import zlib


def check_wave_contract(script):
    check = runpy.run_path(str(script))["check_opening_wave"]
    report = ("type: arp.survivors-run\ncontractVersion: 1\nmode: VulkanGame\n"
              "ready: true\nframes: 20\nkills: 0\nrejectedSpawns: 0\nenemies: 3\n"
              "renderPath: RenderGraph\nscriptExecution: Interpreter\n"
              "gameplaySource: SealedBundle\ncontentSource: SealedBundle\nshaderSource: SealedBundle\n"
              f"gameplayScriptSha256: sha256:{'a' * 64}\ngameplayConfigSha256: sha256:{'b' * 64}\n")
    assert check(report, 3)["enemies"] == 3
    for old, new, diagnostic in (("enemies: 3", "enemies: 5", "MISMATCH expected=3 actual=5"),
                                 ("enemies: 3", "enemies: 3\nenemies: 3", "REPORT enemies"),
                                 ("VulkanGame", "VulkanStress", "REPORT mode"),
                                 ("gameplaySource: SealedBundle", "", "REPORT gameplaySource"),
                                 ("kills: 0", "kills: 1", "REPORT kills"),
                                 ("b" * 64, "bad", "REPORT gameplayConfigSha256")):
        try:
            check(report.replace(old, new), 3)
        except ValueError as error:
            assert str(error) == "ARP-SURVIVORS-WAVE-" + diagnostic, error
        else:
            raise AssertionError((old, new))


def check_stress_contract(script):
    stress = runpy.run_path(str(script))["CombatStress"]
    run = dict(version=3, release=True, completed=True, width=1920, height=1080, warmupSeconds=30,
               sampleSeconds=180, seed=42, enemies=1000, projectiles=2000, pickups=3000,
               samples=10800, gpuSamples=10799, maxDraws=1, maxInstances=7292, allocations=5000,
               frameP95Ms=16.67, frameP99Ms=33.33, cpuP95Ms=9, gpuP95Ms=2, catchupDebtSeconds=0)

    def casts(steps):
        return dict(version=1, total=steps * 2000, minPerStep=2000, maxPerStep=2000)

    def log(steps=10800, **changes):
        phase = {"visits": 10800, "totalMs": 1234, "allocations": 100,
                 "threadCpu100ns": 8000000, "threadCycles": 123000}
        phases = {name: phase for name in stress.frame_phases}
        for name in stress.packet_phases:
            phases[name] = dict(phase, totalMs=400, allocations=25, threadCpu100ns=1000000,
                                threadCycles=40000)
        phases["gameplayWork"] = dict(phase, totalMs=12000, allocations=900,
                                      threadCpu100ns=60000000, threadCycles=750000)
        for name in stress.step_phases:
            phases[name] = dict(phase, visits=steps)
        return "\n".join(["mode: VulkanStress", "renderPath: RenderGraph", "scriptExecution: Interpreter",
                          "gameplaySource: SealedBundle", "contentSource: SealedBundle",
                          "shaderSource: SealedBundle", "gpuTimingSource: RHI-latest-completed-frame",
                          "threadCpuSource: Win32.GetThreadTimes",
                          "threadCycleSource: Win32.QueryThreadCycleTime",
                          "shapeCastWork: " + json.dumps(casts(steps)),
                          "performanceAcceptance: Passed", "stressRun: " + json.dumps(run | changes),
                          *(name + ": " + json.dumps(data) for name, data in phases.items())])

    assert stress.evaluate(log(), 0)["passed"]
    short = "\n".join(line for line in log().splitlines()
                      if not line.startswith(("stressRun:", "performanceAcceptance:")))
    timing = dict(version=1, width=1920, height=1080, seed=42, warmupSeconds=1, sampleSeconds=7,
                  outside=dict(visits=10800, nanoseconds=1000000),
                  entry=dict(visits=21600, nanoseconds=2000000),
                  bytecode=dict(visits=21600, nanoseconds=1080000000),
                  reflection=dict(visits=10800, nanoseconds=150000000),
                  host=dict(visits=0, nanoseconds=0))

    def diagnostic(**changes):
        return (short + "\nenemies: 1000\nprojectiles: 2000\npickups: 3000\nvmTiming: "
                + json.dumps(timing | changes))

    measured = stress.evaluate(diagnostic(), 0, timing=True)
    assert measured["msPerStep"]["bytecode"] == 0.1 and "passed" not in measured
    assert measured["type"] == "arp.copperlight-vm-timing/1" and "entryMsPerStep" not in measured
    row = dict(id="arp-fn:example/update", **{key: timing[key] for key in
                                             ("entry", "bytecode", "reflection", "host")})
    detailed = stress.evaluate(diagnostic(version=2, entries=[row]), 0, timing=True)
    assert detailed["entryMsPerStep"] == {row["id"]: 1232000000 / 10800 / 1e6}
    origin = dict(detailed, hostSha256="a" * 64, manifestSha256="b" * 64)
    half = dict(origin, hostSha256="c" * 64,
                shapeCastWork=casts(5400),
                fixedSceneWork=dict(origin["fixedSceneWork"], visits=5400),
                vmTiming=dict(origin["vmTiming"], outside=dict(timing["outside"], visits=5400)))
    shorter = stress.timing_metrics(half)
    diff = stress.compare(origin, shorter, timing=True)
    assert diff["type"] == "arp.copperlight-vm-comparison/1" and "passed" not in diff
    assert not diff["callsComparable"] and diff["changedCallsPerStep"] == [row["id"]]
    assert diff["populationMismatches"]["before"] == sorted(stress.population_entries)

    def population_sample(steps, missing=0):
        rows = []
        for name, count in (("Enemy", 1000), ("Projectile", 2000), ("ExperiencePickup", 3000)):
            calls = steps * count - (missing if name == "Projectile" else 0)
            rows.append(dict(row, id=f"arp-fn:survivors/{name}.on_fixed_update",
                             entry=dict(row["entry"], visits=calls)))
        totals = {key: {field: sum(item[key][field] for item in rows) for field in part}
                  for key, part in row.items() if key != "id"}
        return stress.timing_metrics(dict(origin,
            shapeCastWork=casts(steps),
            fixedSceneWork=dict(origin["fixedSceneWork"], visits=steps, totalMs=5000),
            vmTiming=dict(origin["vmTiming"], outside=dict(timing["outside"], visits=steps),
                          entries=rows, **totals)))

    baseline = population_sample(450)
    normal = stress.compare(baseline, population_sample(300), timing=True)
    assert normal["callsComparable"] and not normal["changedCallsPerStep"]
    assert normal["shapeCastsComparable"]
    reduced = population_sample(300, 1)
    lost = stress.compare(baseline, reduced, timing=True)
    projectile = "arp-fn:survivors/Projectile.on_fixed_update"
    assert not lost["callsComparable"] and lost["changedCallsPerStep"] == [projectile]
    assert lost["populationMismatches"] == {"before": [], "after": [projectile]}
    repeated = stress.compare(reduced, reduced, timing=True)
    assert not repeated["callsComparable"] and not repeated["changedCallsPerStep"]
    entry = diff["entries"][row["id"]]
    assert entry["callsPerStep"] == {"before": 2, "after": 4, "delta": 2}
    assert entry["reflectionCallsPerStep"] == {"before": 1, "after": 2, "delta": 1}
    assert entry["reflectionNsPerCall"]["before"] == 150000000 / 10800
    assert entry["reflectionNsPerCall"]["delta"] == 0
    assert entry["msPerCall"]["delta"] == 0 and entry["bytecode"]["delta"] == 0.1
    assert diff["summary"]["allocationsPerStep"]["after"] == 100 / 5400
    assert diff["beforeHostSha256"] != diff["afterHostSha256"]
    other = dict(row, id="arp-fn:example/other")
    replaced = stress.timing_metrics(dict(origin, vmTiming=dict(origin["vmTiming"], entries=[other])))
    split = [dict(id=item["id"], **{k: {field: v // 2 for field, v in timing[k].items()}
                                   for k in ("entry", "bytecode", "reflection", "host")})
             for item in (row, other)]
    reordered = [stress.timing_metrics(dict(origin, vmTiming=dict(origin["vmTiming"], entries=order)))
                 for order in (split, split[::-1])]
    assert stress.compare(*reordered, timing=True)["entries"][row["id"]]["msPerStep"]["delta"] == 0
    quiet_rows = [dict(split[0], reflection={"visits": 0, "nanoseconds": 0}),
                  dict(split[1], reflection=timing["reflection"])]
    quiet = stress.timing_metrics(dict(origin, vmTiming=dict(origin["vmTiming"], entries=quiet_rows)))
    active = reordered[0]
    for left, right in ((quiet, active), (active, quiet), (quiet, quiet)):
        result = stress.compare(left, right, timing=True)["entries"][row["id"]]
        assert result["reflectionNsPerCall"] is None
        assert result["reflectionCallsPerStep"]["before"] == (0.5 if left is active else 0)
    for bad, reason in ((measured | {"hostSha256": "a" * 64, "manifestSha256": "b" * 64}, "VM-RECEIPT"),
                        (replaced, "VM-ENTRY-MISMATCH"), (dict(origin, passed=True), "VM-RECEIPT"),
                        (dict(origin, entryMsPerStep={row["id"]: 0}), "INCONSISTENT"),
                        (dict(origin, msPerStep=dict(origin["msPerStep"], host=False)), "INCONSISTENT"),
                        (dict(origin, manifestSha256="d" * 64), "MANIFEST-MISMATCH"),
                        (dict(origin, fixedSceneWork=dict(origin["fixedSceneWork"], allocations=-1)),
                         "VM-ALLOCATIONS")):
        try:
            stress.compare(origin, bad, timing=True)
        except ValueError as error:
            assert str(error).startswith("ARP-STRESS-" + reason), error
        else:
            raise AssertionError("incompatible VM comparison accepted")
    for bad, enabled in ((diagnostic(outside=dict(visits=1, nanoseconds=1)), True),
                         (diagnostic(entry=dict(visits=True, nanoseconds=1)), True),
                         (diagnostic(bytecode=dict(visits=10, nanoseconds=1234000000)), True),
                         (diagnostic(sampleSeconds=180), True),
                         (diagnostic(version=2), True),
                         (diagnostic(entries=[row]), True),
                         (diagnostic(version=2, entries=[row, row]), True),
                         (diagnostic(version=2, entries=[dict(row, entry=timing["outside"])]), True),
                         (diagnostic(version=2, entries=[dict(row, host={"visits": 0, "nanoseconds": 1})]), True),
                         (diagnostic(version=2, entries=[dict(row, reflection=timing["entry"])]), True),
                         (diagnostic() + "\nperformanceAcceptance: Passed", True),
                         (log() + "\nvmTiming: {}", False)):
        try:
            stress.evaluate(bad, 0, timing=enabled)
        except ValueError as error:
            assert "ARP-STRESS-" in str(error)
        else:
            raise AssertionError("mixed or inconsistent timing evidence accepted")
    assert stress.evaluate(log(steps=5400), 0)["stepsPerUpdate"] == 0.5
    catchup = stress.evaluate(log(steps=43200), 0)
    assert catchup["stepsPerUpdate"] == 4 and catchup["msPerStep"]["fixedSceneWork"] == 1234 / 43200
    first = dict(stress.evaluate(log(), 0),
                 hostSha256="a" * 64, manifestSha256="b" * 64)
    second = dict(first, **stress.evaluate(log(steps=43200, frameP95Ms=18), 0))
    comparison = stress.compare(first, second)
    assert comparison["shapeCastsComparable"]
    for inputs, vm in ((first, False), (origin, True)):
        legacy = dict(inputs)
        legacy.pop("shapeCastWork")
        assert not stress.compare(legacy, inputs, timing=vm)["shapeCastsComparable"]
        for changes in (dict(total=0), dict(minPerStep=1999), dict(maxPerStep=2001),
                        dict(version=True), dict(total=21600000.0)):
            try:
                stress.compare(inputs, dict(inputs, shapeCastWork=casts(10800) | changes), timing=vm)
            except ValueError as exc:
                assert "ARP-STRESS-SHAPE-CAST-WORKLOAD" in str(exc)
            else:
                raise AssertionError("unverified physics workload accepted")
    assert comparison["beforePassed"] and not comparison["afterPassed"]
    assert comparison["summary"]["stepsPerUpdate"]["delta"] == 3
    assert comparison["phases"]["fixedSceneWork"]["allocationsPerVisit"]["after"] == 100 / 43200
    cost = comparison["summary"]
    assert cost["fixedMsPerStep"]["after"] == 5 * 1234 / 43200
    assert cost["fixedMsPerUpdate"]["delta"] == 0
    assert cost["fixedAllocationsPerStep"]["after"] == 500 / 43200
    assert cost["fixedAllocationsPerUpdate"]["after"] == 500 / 10800
    assert comparison["serialComparable"]
    assert cost["nonFixedMsPerUpdate"]["after"] == 4 * 1234 / 10800
    assert cost["oneStepSerialMs"]["after"] == 4 * 1234 / 10800 + 5 * 1234 / 43200
    assert cost["oneStepSerialMs"]["before"] == 4 * 1234 / 10800 + 5 * 1234 / 10800
    split = dict(first, extractWork=dict(first["extractWork"], visits=10801))
    split.update(stress.metrics(split, split["passed"]))
    for before, after in ((split, first), (first, split)):
        uneven = stress.compare(before, after)
        assert not uneven["serialComparable"]
        assert uneven["summary"]["nonFixedMsPerUpdate"] is None
        assert uneven["summary"]["oneStepSerialMs"] is None
        assert uneven["summary"]["fixedMsPerStep"]["delta"] == 0
    assert cost["unattributedGameplayMsPerUpdate"]["after"] == (12000 - 6 * 1234) / 10800
    assert cost["unattributedGameplayAllocationsPerUpdate"]["after"] == 300 / 10800
    assert comparison["phases"]["gameplayWork"]["msPerVisit"]["delta"] == 0
    assert comparison["threadCpuComparable"] and comparison["type"] == "arp.copperlight-stress-comparison/3"
    assert comparison["packetComparable"]
    assert comparison["phases"]["packetPublishWork"]["msPerVisit"]["after"] == 400 / 10800
    assert comparison["phases"]["fixedSceneWork"]["threadCpuMsPerVisit"]["after"] == 800 / 43200
    assert comparison["phases"]["fixedSceneWork"]["threadCyclesPerVisit"]["after"] == 123000 / 43200
    zero_ticks = log().replace('"threadCpu100ns": 8000000', '"threadCpu100ns": 0')
    zero_ticks = zero_ticks.replace('"threadCpu100ns": 1000000', '"threadCpu100ns": 0')
    coarse = dict(first, **stress.evaluate(zero_ticks, 0))
    assert coarse["threadCpuMsPerVisit"]["fixedSceneWork"] is None
    assert stress.compare(first, coarse)["phases"]["fixedSceneWork"]["threadCpuMsPerVisit"] is None
    old = json.loads(json.dumps(first))
    old["type"] = "arp.copperlight-stress/2"
    old["stressRun"]["version"] = 2
    for name in stress.packet_phases:
        del old[name], old["threadCpuMsPerVisit"][name], old["threadCyclesPerVisit"][name]
    partial = stress.compare(old, first)
    assert partial["threadCpuComparable"] and not partial["packetComparable"]
    assert "packetWork" in partial["phases"] and "packetPlanWork" not in partial["phases"]
    old["type"] = "arp.copperlight-stress/1"
    old["stressRun"]["version"] = 1
    del old["threadCpuSource"], old["threadCpuMsPerVisit"]
    del old["threadCycleSource"], old["threadCyclesPerVisit"]
    for name in stress.phases:
        del old[name]["threadCpu100ns"], old[name]["threadCycles"]
    mixed = stress.compare(old, first)
    assert not mixed["threadCpuComparable"] and "threadCpuMsPerVisit" not in mixed["phases"]["fixedSceneWork"]
    for bad in (None, dict(second, passed=True), dict(second, hostSha256=""),
                dict(old, packetPlanWork=first["packetPlanWork"]),
                dict(second, manifestSha256="c" * 64), dict(second, stepsPerUpdate=1),
                dict(second, msPerStep={}), dict(second, variableWork=None),
                dict(second, threadCpuMsPerVisit={}), dict(old, threadCpuSource="Win32.GetThreadTimes"),
                dict(second, stressRun=dict(second["stressRun"], width=1280)),
                dict(second, bodySyncWork=dict(second["bodySyncWork"], visits=1))):
        try:
            stress.compare(first, bad)
        except ValueError as exc:
            assert "ARP-STRESS-" in str(exc), exc
        else:
            raise AssertionError(bad)
    assert not stress.evaluate(log(), 1)["passed"]
    assert not stress.evaluate(log(frameP95Ms=16.671), 0)["passed"]
    assert not stress.evaluate(log(frameP99Ms=33.331), 0)["passed"]
    assert not stress.evaluate(log().replace("Passed", "Failed"), 0)["passed"]
    for bad in (log(version=1), log(version=2), log(release=False), log(completed=False), log(width=1280),
                log(sampleSeconds=1), log().replace("packetPlanWork:", "missing:"),
                log().replace('packetBuildWork: {"visits": 10800', 'packetBuildWork: {"visits": 10801'),
                log().replace('"totalMs": 400', '"totalMs": 500'),
                log().replace('"allocations": 25', '"allocations": 35'),
                log().replace('"threadCycles": 40000', '"threadCycles": 50000'),
                log().replace('"threadCpu100ns": 1000000', '"threadCpu100ns": 3000000'),
                log().replace("Win32.GetThreadTimes", "unavailable"),
                log().replace("Win32.QueryThreadCycleTime", "unavailable"),
                log().replace('"threadCycles": 123000', '"threadCycles": 0'),
                log().replace('"threadCycles": 750000', '"threadCycles": 700000'),
                log().replace('"threadCycles": 123000', '"threadCycles": -1', 1),
                log().replace('"threadCpu100ns": 8000000', '"threadCpu100ns": null', 1),
                log().replace('"threadCpu100ns": 8000000', '"threadCpu100ns": true', 1),
                log().replace('"threadCpu100ns": 60000000', '"threadCpu100ns": 47000000'),
                log(seed=1), log(pickups=2999), log(gpuSamples=0), log(gpuSamples=10801),
                log(cpuP95Ms=float("nan")), log().replace("SealedBundle", "FileSystem"),
                log().replace("Interpreter", "AOT"), log().replace("submitWork:", "other:"),
                log().replace('"visits": 10800', '"visits": 1'), log() + "\nstressRun: {}",
                log() + "\nscriptExecution: AOT", log() + "\nperformanceAcceptance: Failed",
                log().replace("stressRun: {", "stressRun: !"), log(steps=0),
                log().replace("fixedSceneWork:", "missing:"),
                log().replace("shapeCastWork:", "missing:"),
                log().replace('"minPerStep": 2000', '"minPerStep": 1999'),
                log().replace('bodySyncWork: {"visits": 10800', 'bodySyncWork: {"visits": 10799'),
                log().replace('"totalMs": 12000', '"totalMs": 3000'),
                log().replace('"allocations": 900', '"allocations": 400')):
        try:
            stress.evaluate(bad, 0)
        except ValueError as exc:
            assert "ARP-STRESS-" in str(exc), exc
        else:
            raise AssertionError(bad)


def check_panel_uv(author, folder):
    # Check the actual stream values supplied to the GLB writer, independent
    # of any shader, texture filtering or favorable camera orientation.
    def stream(component, shape, values, **metadata):
        width = {"VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}.get(shape, 1)
        if width == 1:
            return values
        return [values[i:i+width] for i in range(0, len(values), width)]

    author["make_dock_maps"](folder, uv_guide=True)
    for dock in (False, True):
        scene = author["character"](stream, folder, dock=dock, signal=dock)
        for primitive in scene["meshes"][0]["primitives"]:
            attrs = primitive["attributes"]
            positions, uv = attrs["POSITION"], attrs["TEXCOORD_0"]
            assert all(0 <= value <= 1 for pair in uv for value in pair)
            indices = iter(primitive["indices"])
            for a, b, c in zip(indices, indices, indices, strict=True):
                du, dv = (uv[b][i] - uv[a][i] for i in range(2))
                su, sv = (uv[c][i] - uv[a][i] for i in range(2))
                determinant = du * sv - dv * su
                assert determinant < 0
                ab = [positions[b][i] - positions[a][i] for i in range(3)]
                ac = [positions[c][i] - positions[a][i] for i in range(3)]
                t = [(ab[i]*sv - ac[i]*dv) / determinant for i in range(3)]
                bitangent = [(ac[i]*du - ab[i]*su) / determinant for i in range(3)]
                for index in (a, b, c):
                    x, y, z = attrs["NORMAL"][index]
                    u, v, w, sign = attrs["TANGENT"][index]
                    assert sign == -1
                    assert math.dist([n / math.hypot(*t) for n in t], (u, v, w)) < 1e-6
                    assert math.dist([n / math.hypot(*bitangent) for n in bitangent],
                                     (z*v-y*w, x*w-z*u, y*u-x*v)) < 1e-6
                    if dock and y == 1:
                        assert (u, v, w) == (1, 0, 0)


def validate_skills(root):
    from unittest.mock import Mock, patch
    author = runpy.run_path(str(root / "arp-animation/scripts/author_rig.py"))
    with tempfile.TemporaryDirectory() as empty:
        try:
            author["author_deck"]("signal", Path(empty), Path(empty))
        except ValueError as error:
            assert str(error) == "ARP-DOCK-MAP-MISSING 0"
        else:
            raise AssertionError("deck must require a complete map set")
        check_panel_uv(author, Path(empty) / "guide")
    root = root.resolve()
    check_wave_contract(root / "arp-run-debug-publish/scripts/survivors_demo.py")
    # The independent map binds only Copperlight's tile visuals, not its gameplay assets.
    import yaml
    dungeon = root / "arp-native-sdk/examples/dungeon"
    source_tree = root == Path(__file__).resolve().parents[2] / "skills"
    originals = (root.parent / "examples/survivors/assets" if source_tree else
                 root / "arp-run-debug-publish/examples/survivors/template/assets")
    room = yaml.safe_load((dungeon / "room.yaml").read_text(encoding="utf-8"))
    content = yaml.safe_load((originals / "content.yaml").read_text(encoding="utf-8"))
    tile_set = yaml.safe_load((originals / "dungeon.tileset.yaml").read_text(encoding="utf-8"))
    assert room["atlasId"] == content["atlasId"] and room["mapId"] == content["tileMapId"]
    assert room["tileSetId"] == content["tileSetId"] == tile_set["resourceId"]
    images = {entry["resourceId"]: entry["name"] for entry in content["sprites"]}
    visuals = {tile["visualId"] for tile in tile_set["tiles"] if not tile["animated"]}
    clips = {tile["visualId"] for tile in tile_set["tiles"] if tile["animated"]}
    assert {item["resourceId"] for item in room["animations"]} == clips
    for clip in room["animations"]:
        original = next(entry for entry in content["animations"] if entry["resourceId"] == clip["resourceId"])
        assert clip["frames"] == original["frames"] and clip["loop"] == original["loop"]
        visuals.update(frame["spriteId"] for frame in clip["frames"])
    assert {s["resourceId"]: s["slice"] for s in room["sprites"]} == {key: images[key] for key in visuals}
    if not source_tree:
        for name, source in (("atlas.yaml", content["atlasMetadata"]), ("atlas.png", content["atlasImage"]),
                             ("tileset.yaml", "dungeon.tileset.yaml"), ("map.yaml", "dungeon.tilemap.yaml")):
            assert (dungeon / name).read_bytes() == (originals / source).read_bytes(), name
    section = runpy.run_path(str(root / "arp-3d/scripts/analyze_pbr.py"))["project_section"]
    points = [(-.5, -.5, .25, 1.), (3., 1., 1., 2.)]
    assert section(points, 800, 480) == dict(vertices=2, inside=1, behind=0, bounds=[200, 1000, 120, 360])
    assert section(points + [(0, 0, 0, 0)], 800, 480) == dict(vertices=3, inside=1, behind=1, bounds=None)
    for invalid in ([], [(math.nan, 1, 2, 3)]):
        try:
            section(invalid, 800, 480)
        except ValueError as error:
            assert str(error) == "ARP-PBR-POSTVS"
        else:
            raise AssertionError("missing or nonfinite vertex accepted")
    rects = runpy.run_path(str(root / "arp-rendering/scripts/analyze_sprite.py"))["sprite_rects"]
    def sprite_uv(x, w):
        return struct.pack("<48x4f32x", x / 480, 274 / 360, w / 480, 7 / 360)
    spark = sprite_uv(350, 7)
    assert rects(spark * 2, 2, 480, 360) == [(350, 274, 7, 7)] * 2
    for raw in (spark[:-1], sprite_uv(479, 7), sprite_uv(350.25, 7), sprite_uv(math.nan, 7)):
        try:
            rects(raw, 1, 480, 360)
        except ValueError as exc:
            assert str(exc) == ("ARP-SPRITE-UV" if len(raw) == 96 else "ARP-SPRITE-INSTANCE-SIZE")
        else:
            raise AssertionError("invalid sprite rectangle accepted")
    check_replay = runpy.run_path(str(root / "arp-native-sdk/scripts/verify_feedback.py"))["check_replay"]
    feedback = dict(phase=2, score=8, missed=0, frames=846, pausedTicks=30, chimes=8, bestBefore=0,
                    best=8, draws=2, device=False, audioFrames=676800, animationEvents=68, particles=48)
    check_replay(feedback, edited=True)
    for field, wrong in (("animationEvents", 136), ("particles", 96), ("chimes", 7), ("bestBefore", False)):
        try:
            check_replay(dict(feedback, **{field: wrong}), edited=True)
        except ValueError as error:
            assert str(error).startswith("RELAY-LESSON-METRIC " + field)
        else:
            raise AssertionError(field)
    check_stress_contract(root / "arp-run-debug-publish/scripts/survivors_demo.py")
    navigator = root / "arp-start/references/capabilities.md"
    index = navigator.read_text(encoding="utf-8")
    registered = set(re.findall(r"\]\(\.\./\.\./([^/]+)/SKILL\.md\)", index))
    categories = re.findall(r"(?m)^\| (\d+)\. [^|]+\| \[([^]]+)]", index)
    assert categories == list(zip(map(str, range(1, 11)), [
        "arp-assets", "arp-resources", "arp-rendering", "arp-gameplay", "arp-audio",
        "arp-vfx", "arp-ui", "arp-animation", "arp-input", "arp-performance",
    ])), categories
    skills = {entry.parent.name: entry for entry in root.glob("*/SKILL.md")}
    assert registered and set(skills) == registered | {"arp-start"}, skills
    coverage = root / "arp-start/scripts/coverage.py"
    rows = runpy.run_path(str(coverage))["Coverage"](root / "arp-start/references/coverage.json").rows
    # The catalog recreates the template's registration, not its gameplay entry signatures.
    relay = (root / "arp-native-sdk/examples/project/skyrelay.cpp").read_text(encoding="utf-8")
    assert "ScriptWorldBindings::install(scope_, scene, scenes_)" in relay
    assert 'session_.build(gameScript, "logic", scope_.modules(), {"arp_scene"}, budget)' in relay
    if root == Path(__file__).resolve().parents[2] / "skills":
        modules = {path.name for path in (root.parent / "src").iterdir() if path.is_dir()}
        assert modules == {row["module"] for row in rows}, modules
    project_tools = runpy.run_path(str(root / "arp-native-sdk/scripts/project.py"))
    with tempfile.TemporaryDirectory() as directory:
        runtime = Path(directory)
        library = runtime / "example-1.dll"
        digest = hashlib.sha256(b"expected").hexdigest()
        check_runtime = project_tools["check_runtime"]
        for files, reason in (({}, "MANIFEST"), ({"../example.dll": digest}, "MANIFEST"),
                              ({library.name: "invalid"}, "MANIFEST"), ({library.name: digest}, "MISSING")):
            try:
                check_runtime(runtime, {"runtimeSha256": files})
            except SystemExit as error:
                assert str(error).startswith("ARP-PROJECT-RUNTIME-" + reason)
            else:
                raise AssertionError(files)
        library.write_bytes(b"expected")
        check_runtime(runtime, {"runtimeSha256": {library.name: digest}})
    replacements = runpy.run_path(str(root / "arp-native-sdk/scripts/reimport.py"))
    compare_rigs = replacements["compare_rigs"]
    sections = replacements["material_sections"]
    painted = dict(materials=[{"name": "Trim"}, {"name": "Arm"}], sections=3, sectionMaterials=[0, 1, 0])
    assert sections(painted, ["Trim"]) == {"Trim": [0, 2]}
    reordered = dict(painted, materials=painted["materials"][::-1], sectionMaterials=[1, 0, 1])
    assert sections(reordered, ["Arm"]) == sections(painted, ["Arm"])
    for change, reason in ((dict(sectionMaterials=[0, 0, 0]), "UNUSED"),
                           (dict(sectionMaterials=[1, 0, 2]), "SLOTS"),
                           (dict(materials=[{"name": "Arm"}] * 2), "NAME")):
        try:
            sections(dict(painted, **change), ["Arm"])
        except SystemExit as error:
            assert str(error).startswith("ARP-MODEL-MATERIAL-" + reason)
        else:
            raise AssertionError(change)
    root_binding = dict(parent=-1, localTRS=[0] * 10, inverseBind=[0] * 16)
    arm_binding = dict(root_binding, parent=0)
    rig = dict(joints=2, jointNames=["Root", "Arm"], bindings=[root_binding, arm_binding])
    assert compare_rigs(rig, rig, ["Arm"]) == {"Arm": 1}
    with patch.object(sys, "path", [str(root / "arp-native-sdk/scripts"), *sys.path]):
        catalog = dict(rig, scene=0, clips=[{"name": "Wave", "seconds": 2}])
        binding = project_tools["rig_binding"](catalog, ["Arm"], sampling=True)
        assert binding["requiredClips"] == ["Wave"] and binding["requiredJoints"] == ["Arm"]
        assert not project_tools["rig_binding"](catalog, [], sampling=False)["requiredClips"]
        for clips in ([], catalog["clips"] * 2, [{"name": "Short", "seconds": 0}]):
            try:
                project_tools["rig_binding"](dict(catalog, clips=clips), [], sampling=True)
            except SystemExit as error:
                assert str(error).startswith("ARP-PROJECT-RIG-CLIP")
            else:
                raise AssertionError(clips)
    for change, reason in ((dict(parent=-1), "PARENT"), (dict(localTRS=[1] * 10), "POSE"),
                           (dict(inverseBind=[1] * 16), "INVERSE-BIND")):
        updated = dict(rig, bindings=[root_binding, dict(arm_binding, **change)])
        try:
            compare_rigs(rig, updated, ["Arm"])
        except SystemExit as error:
            assert str(error) == f"ARP-REIMPORT-JOINT-{reason} 1 Arm"
        else:
            raise AssertionError(reason)
    project_cli = [sys.executable, root / "arp-native-sdk/scripts/project.py", "unused", "unused", "--profile"]
    with tempfile.TemporaryDirectory(prefix="ARP profile contract ") as temp:
        kit = Path(temp)
        package = kit / "lib/cmake/ArpGame"
        package.mkdir(parents=True)
        for name in ("ArpGameConfig", "ArpGameConfigVersion", "ArpGameTargets"):
            (package / (name + ".cmake")).touch()
        manifest = kit / "share/ArpGame/target.json"
        manifest.parent.mkdir(parents=True)
        query = [*project_cli[:2], kit, "--list-profiles"]
        check_install = [sys.executable, root / "arp-start/scripts/check_install.py", kit]
        bad_target = dict(contractVersion=1, system="Windows", compiler="GNU", version="16.1.0")
        for update in ({"contractVersion": True}, {"version": ""}, {"compiler": None}, {"system": "Unknown"}):
            manifest.write_text(json.dumps({**bad_target, **update}), encoding="utf-8")
            rejected = subprocess.run(check_install, cwd=kit, capture_output=True, timeout=15)
            assert rejected.returncode and json.loads(rejected.stdout)["diagnostic"] == "ARP-INSTALL-TARGET"
            rejected = subprocess.run(query, cwd=kit, capture_output=True, timeout=15)
            assert rejected.returncode and b"ARP-PROJECT-SDK-TARGET" in rejected.stderr
        for system, exceptions, entry in (("Windows", "", "MyGame.exe"), ("Darwin", "", "MyGame.app"),
                                           ("Emscripten", "wasm", "MyGame.html"), ("Emscripten", "js", None)):
            manifest.write_text(json.dumps(dict(contractVersion=1, system=system, webExceptions=exceptions,
                                                compiler="GNU" if system == "Windows" else "Clang", version="16.1.0")),
                                encoding="utf-8")
            result = json.loads(subprocess.check_output(query, cwd=kit, timeout=15))
            assert result["type"] == "arp.project-profiles/1" and result["sdkTarget"]["system"] == system
            profiles = result["profiles"]
            if system == "Windows":
                wrong = subprocess.run([*query[:-1], kit / "games/../unexpected", "--profile", "minimal"],
                                       cwd=kit, capture_output=True, timeout=15)
                assert wrong.returncode and b"ARP-PROJECT-LOCATION" in wrong.stderr, wrong
                assert {name: list(p["required"]) for name, p in profiles.items() if p["required"]} == {
                    "skinned": ["--rig"], "cooked": ["--delivery"], "pbr3d": ["--model"], "physics3d": ["--terrain"]}
                assert {name for name, p in profiles.items() if p["script"]} == {
                    "component", "mixed", "mixed2d", "skyrelay"}
                assert all(p["host"] == name + ".cpp" and p["entry"] == "release/MyGame.exe"
                           for name, p in profiles.items())
                assert len(profiles) == 22
            else:
                assert set(profiles) == ({"minimal", "mixed", "skyrelay"} if entry else {"minimal", "mixed"})
            if entry:
                assert profiles["skyrelay"]["entry"] == "release/" + entry
            if system == "Emscripten":
                assert profiles["mixed"]["entry"] == "release/MyGame.js"
                assert all(list(p["required"]) == ["--toolchain"] for p in profiles.values())
        for extra, diagnostic in ((["--profile", "skyrelay"], b"ARP-PROJECT-PROFILE-TARGET"),
                                  (["--check"], b"ARP-PROJECT-LIST"),
                                  (["--profile", "mixed", "--lesson", "setup"], b"ARP-PROJECT-LIST"),
                                  ([kit / "unexpected"], b"ARP-PROJECT-LIST")):
            rejected = subprocess.run([*query, *extra], cwd=kit, capture_output=True, timeout=15)
            assert rejected.returncode and diagnostic in rejected.stderr and not rejected.stdout, rejected
        assert not (kit / "unexpected").exists()
        verify = runpy.run_path(str(root / "arp-native-sdk/scripts/verify_release.py"))["verify"]
        package = kit / "standalone"
        package.mkdir()
        exe = package / "MyGame.exe"
        exe.write_bytes(b"host")
        receipt_file = kit / "build.json"
        digest = hashlib.sha256(b"host").hexdigest()
        baseline = {"entry": exe.name, "files": [exe.name], "sha256": {exe.name: digest}}
        report = {"type": "arp.project-build/1", "profile": "component",
                  "sdkTarget": {"system": "Windows"}, "package": baseline}
        receipt_file.write_text(json.dumps(report), encoding="utf-8-sig")
        assert verify(package, receipt_file) == {"files": 1}
        assert verify(kit / "missing", receipt_file) == {"diagnostic": "ARP-RELEASE-IO"}
        exe.write_bytes(b"edit")
        assert verify(package, receipt_file) == {"diagnostic": "ARP-RELEASE-CONTENT", "extra": [],
                                                  "missing": [], "changed": [exe.name]}
        exe.rename(package / "stale.exe")
        assert verify(package, receipt_file) == {"diagnostic": "ARP-RELEASE-CONTENT", "extra": ["stale.exe"],
                                                  "missing": [exe.name], "changed": []}
        for bad in ({"entry": exe.name, "files": [exe.name]}, dict(baseline, files=[exe.name, exe.name]),
                    dict(baseline, entry="Other.exe"), dict(baseline, sha256={exe.name: "invalid"}),
                    dict(baseline, files=["../x", exe.name], sha256={"../x": digest, exe.name: digest})):
            receipt_file.write_text(json.dumps(dict(report, package=bad)), encoding="utf-8")
            assert verify(package, receipt_file) == {"diagnostic": "ARP-RELEASE-RECEIPT"}
        receipt_file.write_text('{"profile":"other",' + json.dumps(report)[1:], encoding="utf-8")
        assert verify(package, receipt_file) == {"diagnostic": "ARP-RELEASE-RECEIPT"}
    for options, issue in ((["mixed", "--cue-wav", "cue.wav"], "PROFILE"),
                           (["sprite2d", "--music-wav", "music.wav", "--music-loop", "0", "100"], "PROFILE"),
                           (["audio", "--music-wav", "music.wav"], "LOOP"),
                           (["skyrelay", "--music-loop", "0", "100"], "LOOP")):
        failure = subprocess.run([*project_cli, *options], capture_output=True, timeout=20)
        assert failure.returncode == 2 and f"ARP-PROJECT-AUDIO-{issue}".encode() in failure.stderr, failure
    frames = root / "arp-assets/examples/sprite-atlas/frames.json"
    atlas_author = runpy.run_path(str(root / "arp-assets/scripts/author_atlas.py"))["AtlasAuthor"]
    description = json.loads(frames.read_text(encoding="utf-8"))
    assert len(atlas_author(frames).frames) == 4
    with tempfile.TemporaryDirectory() as temp:
        manifest = Path(temp) / "frames.json"
        for frame in description["frames"]:
            shutil.copyfile(frames.parent / frame["file"], manifest.parent / frame["file"])
        for change, expected in (({"pivot": [0, 1.1]}, "GEOMETRY"), ({"pixelsPerUnit": True}, "GEOMETRY"),
                                 ({"name": "ship0"}, "NAME"), ({"file": "../ship0.png"}, "FILE"),
                                 ({"unknown": 1}, "FIELDS")):
            document = dict(description, frames=[*description["frames"][:-1],
                                                 {**description["frames"][-1], **change}])
            manifest.write_text(json.dumps(document), encoding="utf-8")
            try:
                atlas_author(manifest)
            except ValueError as error:
                assert str(error).startswith("ARP-FRAMES-" + expected), error
            else:
                raise AssertionError(change)
    sprite_binding = project_tools["sprite_binding"]
    sample = "15d66a38-f602-4599-87f5-4c9c93b88a10"
    icon_binding = project_tools["icon_binding"]
    for profile in ("ui", "sprite2d", "mixed2d", "skyrelay"):
        atlas = project_tools["project_atlas"](profile, "Windows")
        assert atlas == (("relay.atlas.yaml", "relay.png") if profile == "skyrelay" else ("atlas.yaml", "atlas.png"))
        assert not project_tools["project_atlas"](profile, "Darwin")
        assert not project_tools["project_atlas"](profile, "Emscripten")
    assert not project_tools["project_atlas"]("component", "Windows")
    with tempfile.TemporaryDirectory() as temp:
        target = Path(temp) / "Published"
        publish = project_tools["publish_directory"]
        candidate = Mock()
        held = PermissionError("host still closing")
        held.winerror = 5
        candidate.rename.side_effect = [held, None]
        publish(candidate, target)
        assert candidate.rename.call_count == 2
        candidate.rename.side_effect = held
        with patch("time.monotonic", side_effect=[0, 6]):
            try:
                publish(candidate, target)
            except SystemExit as error:
                assert "ARP-PROJECT-PUBLISH-OUTPUT" in str(error)
            else:
                raise AssertionError("persistent denial accepted")
        with patch("time.sleep", side_effect=lambda _: target.mkdir()):
            try:
                publish(candidate, target)
            except SystemExit as error:
                assert "destination already exists" in str(error)
            else:
                raise AssertionError("racing publisher overwritten")
        assert target.is_dir() and candidate.rename.call_count == 4
    media = project_tools["project_media"]
    assert media("levels", "Windows") == ("station.yaml", "garden.yaml")
    assert media("cooked", "Windows") == ("catalog.arpbin", "payload.arpbin")
    with patch.object(sys, "path", [str(root / "arp-native-sdk/scripts"), *sys.path]):
        parse = project_tools["cooked_binding"]
        for invalid in (b'{"type":"arp.cooked-binding/1","entries":[]}',
                        b'{"type":"arp.cooked-catalog/1","entries":[{}]}',
                        b'{"type":"arp.cooked-binding/1","entries":[{"resourceId":"a"}]}'):
            try:
                parse(invalid)
            except SystemExit as error:
                assert str(error).startswith("ARP-PROJECT-COOKED-BINDING")
            else:
                raise AssertionError(invalid)
    assert media("scene3d", "Windows") == ("plant.glb",)
    assert media("pbr3d", "Windows") == ("model.glb",)
    assert media("dock3d", "Windows") == ("pilot.glb", "deck.glb")
    with tempfile.TemporaryDirectory() as directory:
        project = Path(directory)
        binding = project / "model.binding.json"
        base = {"type": "arp.pbr-model/1", "clip": "Wave", "terrain": False}
        for change in ({"terrain": 1}, {"clip": ""}, {"clip": 1}, {"terrain": True},
                       {"scene": 1}, {"type": "arp.pbr-model/2"}):
            binding.write_text(json.dumps({**base, **change}), encoding="utf-8")
            try:
                with patch.object(sys, "path", [str(root / "arp-native-sdk/scripts"), *sys.path]):
                    project_tools["pbr_project_binding"](project)
            except SystemExit as error:
                assert str(error).startswith("ARP-PROJECT-PBR-")
            else:
                raise AssertionError(change)
        tile = {"type": "arp.terrain-binding/1", "id": "38d2a4fd-41f7-475f-9e23-7f63a96eff3e"}
        with patch.object(sys, "path", [str(root / "arp-native-sdk/scripts"), *sys.path]):
            parse = project_tools["terrain_binding"]
            assert parse(json.dumps(tile).encode()) == tile
            for invalid in ({"type": "arp.terrain-binding/2"}, {"id": ""}, {"id": 1},
                            {"id": tile["id"].replace("-", "")}, {"path": "terrain.arpkg"}):
                try:
                    parse(json.dumps({**tile, **invalid}))
                except SystemExit as error:
                    assert str(error).startswith("ARP-PROJECT-TERRAIN-BINDING")
                else:
                    raise AssertionError(invalid)
    font_files = ("font.yaml", "font.atlas.yaml", "font.png")
    assert media("ui", "Windows") == font_files
    assert media("audio", "Windows") == ("music.arpaudio", "cue.arpaudio")
    assert media("skyrelay", "Windows") == font_files + media("audio", "Windows") + ("relay.trail.yaml",)
    for profile in ("mixed2d", "sprite2d"):
        assert media(profile, "Windows") == font_files + ("cue.arpaudio", "spark.yaml")
    for system in ("Emscripten", "Darwin"):
        assert not media("skyrelay", system)
    assert icon_binding(sample).strip() == (root / "arp-ui/examples/icon_binding.h").read_text().strip()
    for atlas in ("bad", "00000000-0000-0000-0000-000000000000", "e97f17e8-dc55-4785-bc86-ff44a3fb66be",
                  "5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee", "36236DE0-5CD5-42B1-A6E1-9F25554DBCC5"):
        try:
            icon_binding(atlas)
        except SystemExit as error:
            assert str(error) == "ARP-PROJECT-ATLAS-ID"
        else:
            raise AssertionError(atlas)
    frames = [("ship0", "17"), ("ship1", "18"), ("ship0", "19")]
    generated = sprite_binding(sample, frames, "spark", 4)
    assert generated == sprite_binding(sample, frames, "spark", 4)
    ids = re.findall(r'\{"([a-f0-9-]+)", "ship[01]"', generated)
    assert len(ids) == 3 and ids[0] == ids[2] != ids[1]
    timed = sprite_binding(sample, [("ship0", "17", "0.25"), ("ship0", "18", "6.25e-2")], "spark", 4)
    assert timed.count(ids[0]) == 2 and "17u, 0.25}" in timed and "18u, 0.0625}" in timed
    assert generated.count("u, 0.125}") == 3
    for seconds in ("0", "-0.25", "inf", "nan", "1e999", "1e-999", "1/8", "0.25, 1"):
        try:
            sprite_binding(sample, [("ship0", "17", seconds)], "spark", 4)
        except SystemExit as error:
            assert str(error) == "ARP-PROJECT-ATLAS-SECONDS", error
        else:
            raise AssertionError(seconds)
    quoted = sprite_binding(sample, [('blue"frame', "17")], "spark", 4)
    assert 'blue"frame' not in quoted and r"\x22" in quoted
    for atlas, sequence, spark, scale, reason in [
            (sample, [], "spark", 4, "BINDING"), (sample, frames, "spark", -1, "BINDING"),
            (sample, frames, "a/b", 4, "NAME"), (sample, [("ship", "4294967296")], "spark", 4, "EVENT"),
            ("00000000-0000-4000-8000-000000000005", frames, "spark", 4, "ID")]:
        try:
            sprite_binding(atlas, sequence, spark, scale)
        except SystemExit as error:
            assert str(error) == "ARP-PROJECT-ATLAS-" + reason, error
        else:
            raise AssertionError(reason)
    macos_options = project_tools["macos_options"]
    binding = project_tools["pilot_binding"]
    for scale, foot in ((0., [0.] * 3), (-1., [0.] * 3), (1e-90, [0.] * 3),
                        (1., [math.nan, 0., 0.]), (1., [0., math.inf, 0.]), (1e90, [0.] * 3)):
        try:
            binding(0, "Wave", scale, foot)
        except SystemExit as error:
            assert str(error) == "ARP-DOCK-RIG-TRANSFORM"
        else:
            raise AssertionError("invalid pilot transform accepted")
    target = {"compiler": "AppleClang", "architectures": ["arm64"], "deploymentTarget": "13.0"}
    for change, expected in (
            ({}, "ARCH"), ({"compiler": "Clang"}, "MANIFEST"),
            ({"architectures": []}, "MANIFEST"), ({"architectures": ["arm64", "arm64"]}, "MANIFEST"),
            ({"architectures": ["universal"]}, "MANIFEST"), ({"deploymentTarget": "13.0;bad"}, "MANIFEST")):
        try:
            macos_options({**target, **change}, "x86_64", root, False)
        except SystemExit as rejection:
            assert str(rejection).startswith("ARP-PROJECT-MACOS-" + expected), rejection
        else:
            raise AssertionError(change)
    inspect_bundle = runpy.run_path(str(root / "arp-native-sdk/scripts/verify_macos.py"))["inspect_bundle"]
    with tempfile.TemporaryDirectory(prefix="ARP Layout ") as temp:
        app = Path(temp) / "Example.app"
        contents = app / "Contents"
        contents.mkdir(parents=True)
        info = {"CFBundlePackageType": "APPL", "CFBundleExecutable": "MyGame",
                "CFBundleIdentifier": "org.arp.examples.skyrelay"}
        (contents / "Info.plist").write_bytes(plistlib.dumps(info))
        # Layout fixture only. No Mach-O, shader execution or rendering claim.
        for name in ("MacOS/MyGame", *("Resources/assets/" + asset for asset in (
                "relay.atlas.yaml", "relay.png", "relay.trail.yaml", "music.arpaudio", "cue.arpaudio",
                "font.yaml", "font.atlas.yaml", "font.png", "NOTICE.txt", "Apache-2.0.txt")),
                *("Resources/shaders/scene_2d_sprites." + suffix for suffix in (
                    "slang", "spv", "metal", "wgsl", "reflection.yaml", "artifact-set.yaml"))):
            path = contents / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"fixture")
        assert inspect_bundle(app) == contents / "MacOS/MyGame"
        (contents / "Resources/shaders/scene_2d_sprites.metal").unlink()
        try:
            inspect_bundle(app)
        except ValueError as exc:
            assert "ARP-MAC-PAYLOAD" in str(exc) and ".metal" in str(exc)
        else:
            raise AssertionError("missing Metal artifact accepted")
    for row in rows:
        directory = skills[row["skill"]].parent
        if row["scope"] == "project":
            recipe = row["project"]
            native = skills[recipe["skill"]].parent
            guide = native / recipe["guide"]
            assert recipe["section"] in re.findall(r"^#{2,3} (.+)$", guide.read_text(encoding="utf-8"), re.M), row
            assert Path(recipe["edit"]).name == recipe["edit"] and "tools/" not in recipe["run"], row
            if "profile" in recipe:
                assert "--profile " + recipe["profile"] in recipe["create"], row
                # Several templates are installed from their domain's public sample target.
                if root != Path(__file__).resolve().parents[2] / "skills":
                    assert (guide.parent / (recipe["profile"] + ".cpp")).is_file(), row
                    assert (guide.parent / recipe["edit"]).is_file(), row
            else:
                assert (native / "examples/direct-3d" / recipe["edit"]).is_file(), row
        for ref in (row.get("workflow"), row.get("example", {}).get("guide")):
            if ref:
                link = (directory / ref).resolve()
                assert link.is_relative_to(directory) and link.is_file(), row
    with tempfile.TemporaryDirectory() as temp:
        isolated = Path(temp) / "start only"
        shutil.copytree(root / "arp-start", isolated)
        query = [sys.executable, isolated / "scripts/coverage.py", "--module", "physics"]
        report = json.loads(subprocess.check_output([*query, "--summary"]))
        assert report["total"] and report["coverage"]["installed"]["count"] is None
        groups = report["byScope"]
        assert sum(group["total"] for group in groups.values()) == report["total"]
        assert all(group["untested"] == group["total"] and not group["verified"] for group in groups.values())
        entry = [sys.executable, isolated / "scripts/coverage.py"]
        native_inventory = isolated / "references/native-inventory.json"
        native_query = [*entry, "--native-api"]
        public = json.loads((root / "arp-native-sdk/references/public.json").read_text(encoding="utf-8"))
        if (root / "arp-gameplay/references/scene-api.json").is_file():
            assert json.loads(native_inventory.read_text(encoding="utf-8")) == public
        else:
            missing = subprocess.run(native_query, capture_output=True)
            assert missing.returncode == 2 and b"ARP-COVERAGE-NATIVE-INVENTORY" in missing.stdout
            native_inventory.write_text(json.dumps(public), encoding="utf-8")
        expected_headers = {name for group in public["headers"].values() for name in group}
        template = root / "arp-native-sdk/examples/project"
        for source in (*template.glob("*.cpp"), *template.glob("*.h")):
            for header in re.findall(r'^\s*#\s*include\s*"([^"]+)"', source.read_text(encoding="utf-8"), re.M):
                if "/" in header:
                    assert header in expected_headers, (source, header)
        audit = json.loads(subprocess.check_output(native_query))
        assert {row["header"] for row in audit["headers"]} == expected_headers
        assert audit["withVerifiedRecipe"] is None and audit["target"] == "ARP::Game"
        tasks = {row["id"]: row for row in rows}
        linked = {}
        for header in audit["headers"]:
            assert len({p["task"] for p in header["projects"]}) == len(header["projects"])
            for recipe in header["projects"]:
                task = tasks[recipe["task"]]
                for step in recipe.get("sites", []):
                    assert step["header"] == header["header"] and step in recipe["steps"]
                    linked.setdefault(step["header"], set()).add(step["api"])
                    if (root / "arp-gameplay/references/scene-api.json").is_file():
                        source = (template / step["file"]).read_text(encoding="utf-8")
                        assert f'#include "{step["header"]}"' in source, step
                        assert sum(line.strip() == step["anchor"] for line in source.splitlines()) == 1, step
                assert recipe["skill"] == "arp-native-sdk"
                assert recipe.get("requires") == task["project"].get("requires"), recipe
                assert recipe["check"] == {"skill": task["skill"], **task["example"]}, recipe
        assert linked["renderer/ui/gui_renderer.h"] == {"GuiRenderer::declareGraphInputs", "GuiRenderer::recordPass"}
        assert linked["core/hash/sha256.h"] == {"Sha256::hexDigest"}
        assert linked["ui/draw_plan_lowerer.h"] == {"DrawPlanLowerer::lower"}
        assert linked["core/text/utf8.h"] == {"decodeUtf8"}
        assert linked["shader/generated_shader_artifact_set.h"] == {"GeneratedShaderArtifactSet::load"}
        assert linked["core/encoding/json_document.h"] == {"jsonAllocator"}
        assert linked["renderer/materials/texture_upload.h"] == {"packRgba8TextureRows"}
        assert "GenerationPool::get" in linked["core/container/generation_pool.h"]
        assert "core::makeShared" in linked["core/memory/cpu_allocator.h"]
        assert "SharedCallback" in linked["core/concurrency/callback.h"]
        assert "RenderScene::buildDrawPacket" in linked["renderer/scene/render_scene.h"]
        assert "RenderView" in linked["renderer/scene/render_view.h"]
        assert "GpuDevice" in linked["rhi/gpu_device.h"]
        assert "kBasicForwardMaterialContract" in linked["renderer/pipeline/basic_forward_contract.h"]
        assert "FrameTimeStatistics::percentile" in linked["core/diagnostics/frame_time_statistics.h"]
        foreign = json.loads(subprocess.check_output([*native_query, "--gap", "other-platform"]))
        assert foreign["otherPlatform"] == foreign["total"] == audit["otherPlatform"] == 1
        browser, = foreign["headers"]
        assert browser["header"] == "core/io/browser_save_slot.h" and browser["targetOnly"] == "Emscripten"
        assert browser["gaps"] == ["other-platform"] and not browser["projects"]
        domain = json.loads(subprocess.check_output([*native_query, "--module", "resource",
                                                      "--feature", "resource_domain.h"]))
        assert domain["total"] == domain["withProject"] == 1
        assert {"resource.material-binding", "resource.async", "resource.stream"} <= {
            project["task"] for project in domain["headers"][0]["projects"]}
        for header in ("resource/resource_domain.h", "../private.h", "resource/unpublished.h", "ui/unpublished.h"):
            damaged = json.loads(json.dumps(public))
            if header == "resource/unpublished.h":
                damaged["headers"]["resource"].remove("resource/resource_domain.h")
            if header == "ui/unpublished.h":
                damaged["headers"]["ui"].remove("ui/draw_plan_lowerer.h")
            damaged["headers"]["resource"].append(header)
            native_inventory.write_text(json.dumps(damaged), encoding="utf-8")
            bad = subprocess.run(native_query, capture_output=True)
            assert bad.returncode == 2 and b"ARP-COVERAGE-INVALID" in bad.stdout
        inventory = isolated / "references/script-inventory.json"
        script_query = [*entry, "--script-api"]
        if (root / "arp-gameplay/references/scene-api.json").is_file():
            api = json.loads((root / "arp-gameplay/references/scene-api.json").read_text(encoding="utf-8"))
            expected = {f"{module}.{name}": method["kind"] for module, methods in api["modules"].items()
                        for name, method in methods.items() if method["kind"] in ("function", "method")}
            result = json.loads(subprocess.check_output(script_query))
            assert result["withVerifiedRecipe"] is None and result["withProject"] > 0
            assert {item["symbol"]: item["kind"] for item in result["symbols"]} == expected
            for item in result["symbols"]:
                module = item["symbol"].split(".")[0]
                assert item["registeredHosts"] == sorted(host for host, modules in api["hosts"].items()
                    if module in modules and item["symbol"] in modules[module]["callables"])
                for recipe in item["projects"]:
                    target = recipe["entry"]
                    template = root / recipe["skill"] / "examples/project"
                    source = (template / target["scriptTemplate"]).read_bytes()
                    assert recipe["sourceSha256"] == "sha256:" + hashlib.sha256(source).hexdigest()
                    assert recipe["edit"] == "logic.arp" and recipe["run"] and recipe["create"]
                    host = (template / target["hostFile"]).read_text(encoding="utf-8")
                    assert f'int {target["hostFunction"]}(' in host, recipe
                    assert recipe["sites"] and recipe["check"]["success"], recipe
                    for site in recipe["sites"]:
                        assert site["function"] in target["scriptFunctions"]
                        line = source.decode("utf-8").splitlines()[site["line"] - 1]
                        assert item["symbol"].rsplit(".", 1)[1] in line, (item["symbol"], line)
            broken = json.loads(inventory.read_text(encoding="utf-8"))
            backup = inventory.read_bytes()
            del broken["templates"]["mixed2d.arp"]["calls"]["arp_scene2d.PhysicsWorld2D.overlap_into"]
            inventory.write_text(json.dumps(broken), encoding="utf-8")
            rejected = subprocess.run(script_query, capture_output=True)
            assert rejected.returncode == 2 and b"no compiled call site" in rejected.stdout
            inventory.write_bytes(backup)
        else:
            # Source and target-only packages do not carry the Windows registry.
            missing = subprocess.run(script_query, capture_output=True)
            assert missing.returncode == 2 and b"ARP-COVERAGE-SCRIPT-INVENTORY" in missing.stdout
            symbols = {call: {"kind": "method", "registeredHosts": ["mixed2d"] if call.startswith("arp_scene2d.")
                              else ["component", "mixed", "mixed2d"]} for row in rows
                       for call in row.get("project", {}).get("scriptCalls", [])}
            symbols["arp_editor_component_properties.RigidBody2DComponent.initialize_body"] = {
                "kind": "method", "registeredHosts": []}
            # This query fixture tests the join only. Installed kits above must
            # prove the exact line and content digest of every compiled example.
            templates = {}
            for row in rows:
                recipe = row.get("project", {})
                if "scriptCalls" not in recipe:
                    continue
                anchor = recipe["entry"]
                source = templates.setdefault(anchor["scriptTemplate"], dict(
                    host=recipe["profile"], sourceSha256="sha256:" + "0" * 64, calls={}))
                for call in recipe["scriptCalls"]:
                    source["calls"].setdefault(call, []).append(dict(function=anchor["scriptFunctions"][0], line=1))
            inventory.write_text(json.dumps({"type": "arp.script-inventory/1", "platform": "windows",
                                             "hosts": ["component", "mixed", "mixed2d"], "symbols": symbols,
                                             "templates": templates}), encoding="utf-8")
        overlap = [*script_query, "--module", "arp_scene2d", "--feature", "PhysicsWorld2D.overlap_into"]
        negative = json.loads(subprocess.check_output([*overlap, "--host", "mixed", "--gap", "unbound"]))
        assert negative["total"] == 1 and negative["registered"] == negative["withProject"] == 0
        proof = Path(temp) / "script.xml"
        proof.write_text('<testsuite><testcase name="arp_game_diagnostics_smoke" status="run">'
                         '<system-out>ARP-EVIDENCE script.mixed2d/v1</system-out></testcase></testsuite>')
        wrong_host = json.loads(subprocess.check_output([*overlap, "--host", "mixed2d", "--junit", proof]))
        assert wrong_host["withVerifiedRecipe"] == 0
        proof.write_text('<testsuite><testcase name="arp_mixed2d_development_kit_smoke" status="run">'
                         '<system-out>ARP-EVIDENCE script.mixed2d/v1</system-out></testcase></testsuite>')
        matched = json.loads(subprocess.check_output([*overlap, "--host", "mixed2d", "--junit", proof]))
        assert matched["withVerifiedRecipe"] == matched["registered"] == matched["total"] == 1
        assert matched["symbols"][0]["projects"][0]["task"] == "script.mixed2d"
        found = json.loads(subprocess.check_output([*entry, "--feature", "polygon_queries"]))
        assert [r["id"] for r in found["capabilities"]] == ["script.mixed2d-polygon"]
        found = json.loads(subprocess.check_output([*entry, "--feature", "TimerComponent.start_timer"]))
        assert [r["id"] for r in found["capabilities"]] == ["script.mixed2d-clock"]
        contact = json.loads(subprocess.check_output([*script_query, "--host", "mixed2d", "--junit", proof,
                                                      "--feature", "RigidBody2DComponent.initialize_body"]))
        assert contact["withVerifiedRecipe"] == 0 and contact["withProject"] == 1
        by_symbol = {item["symbol"]: item["gaps"] for item in contact["symbols"]}
        assert by_symbol["arp_scene2d.RigidBody2DComponent.initialize_body"] == ["unverified-recipe"]
        assert by_symbol["arp_editor_component_properties.RigidBody2DComponent.initialize_body"] == ["unbound"]
        no_example = json.loads(subprocess.check_output([*script_query, "--host", "mixed2d",
            "--module", "arp_scene", "--feature", "GameObject.set_active", "--gap", "no-project-example"]))
        assert no_example["registered"] == 1 and no_example["withProject"] == 0
        assert subprocess.run([*overlap, "--host", "unknown"], capture_output=True).returncode == 2
        malformed = json.loads(inventory.read_text(encoding="utf-8"))
        malformed["symbols"]["arp_scene2d.PhysicsWorld2D.overlap_into"]["registeredHosts"] = []
        inventory.write_text(json.dumps(malformed), encoding="utf-8")
        rejected = subprocess.run(script_query, capture_output=True)
        assert rejected.returncode == 2 and b"unregistered call" in rejected.stdout
        sprite = json.loads(subprocess.check_output([*entry, "--demo", "skyrelay", "--profile", "sprite2d"]))
        projects = {row["id"]: row["project"] for row in sprite["capabilities"]}
        assert projects["animation.sprites"]["edit"] == "sprite_binding.h"
        assert projects["renderer.emitter"]["edit"] == "spark.yaml"
        custom = projects.pop("assets.atlas-project")
        assert "--atlas examples/project/relay.atlas.yaml examples/project/relay.png" in custom["create"]
        assert "--particle-slice beacon" in custom["create"]
        timed = projects.pop("animation.timed-feedback")
        assert "--timed-frame ship0 25 0.25" in timed["create"]
        assert "--cue-event 26" in timed["run"] and "--burst-event 26" in timed["run"]
        route = timed["steps"]
        keys = [step["api"] for step in route]
        assert keys.index("SpriteAnimator::advance") < keys.index("SpriteAnimator::events")
        assert keys.index("SpriteAnimator::events") < keys.index("AudioCuePresenter::present")
        assert keys.index("ParticleEmitter2DComponent::burst") < keys.index("Scene::fixedUpdate")
        assert keys.index("Scene::fixedUpdate") < keys.index("Scene2DRenderPipeline::renderGraphFrame")
        assert all("line" not in step for step in route)
        sprite_source = root / "arp-native-sdk/examples/project"
        if not (sprite_source / "sprite2d.cpp").exists() and root == Path(__file__).resolve().parents[2] / "skills":
            sprite_source = root / "arp-rendering/examples"
        game = isolated.parent / "User project"
        game.mkdir()
        cooked_source = root / "arp-native-sdk/examples/project/cooked.cpp"
        if root == Path(__file__).resolve().parents[2] / "skills":
            cooked_source = root / "arp-resources/examples/cooked.cpp"
        shutil.copyfile(cooked_source, game / "cooked.cpp")
        cooked = json.loads(subprocess.check_output([*entry, "--profile", "cooked", "--project-dir", game]))
        routes = {r["id"]: [step["api"] for step in r["project"]["steps"]] for r in cooked["capabilities"]}
        stream = routes["resource.stream"]
        assert stream.index("ResourceDomain::collect") < stream.index("ResourceDomain::acquireAsync")
        assert stream.index("ResourceDomain::dispatchFor") < stream.index("ResourceLease::get<TextureResource>")
        assert routes["resource.material-binding"].count("ResourceDomain::acquire") == 2
        assert all(route[-1] == "ResourceDomain::close" for route in routes.values())
        for profile, package in (("controls", "arp-input"), ("gameplay", "arp-gameplay"), ("ui", "arp-ui"),
                                 ("pbr3d", "arp-3d"), ("skinned", "arp-animation"), ("lit3d", "arp-rendering"),
                                 ("scene3d", "arp-native-sdk"), ("audio", "arp-audio"), ("network", "arp-network"),
                                 ("physics2d", "arp-native-sdk"), ("physics3d", "arp-physics"),
                                 ("tilemap", "arp-native-sdk"), ("minimal", "arp-native-sdk"),
                                 ("levels", "arp-native-sdk"), ("levelpack", "arp-native-sdk"),
                                 ("mixed2d", "arp-native-sdk"), ("component", "arp-native-sdk")):
            source = root / "arp-native-sdk/examples/project"
            if root == Path(__file__).resolve().parents[2] / "skills":
                if package != "arp-native-sdk":
                    source = root / package / "examples"
            files = {step["file"] for row in rows if row.get("project", {}).get("profile") == profile
                     for step in row["project"]["steps"]}
            for name in files:
                template = source / name
                if profile == "audio" and package == "arp-audio" and source == root / package / "examples":
                    if name == "cook_audio.cpp":
                        template = root / package / "tools/main.cpp"
                    elif name == "CMakeLists.txt":
                        template = root / "arp-native-sdk/examples/project/CMakeLists.txt"
                if name == "logic.arp":
                    template = source / (profile + ".arp")
                if name == "tile_room.cpp" and root == Path(__file__).resolve().parents[2] / "skills":
                    template = root.parent / "examples/tile_room" / name
                shutil.copyfile(template, game / name)
            located = json.loads(subprocess.check_output([*entry, "--profile", profile, "--project-dir", game]))
            for row in located["capabilities"]:
                assert row["project"]["steps"] and all(step["line"] > 0 for step in row["project"]["steps"])
                routes[row["id"]] = [step["api"] for step in row["project"]["steps"]]
        for task in ("renderer.lights", "renderer.shadows", "renderer.post"):
            paint = routes[task]
            assert paint.index("ResourceManager::load<SpriteAtlasResource>") < paint.index("packRgba8TextureRows")
            assert paint.index("FrameGraph::importTextureRef") < paint.index("PassBuilder::write")
            assert paint.index("PassBuilder::write") < paint.index("TransferPassEncoder::uploadTexture") < paint.index("pipeline.addPass")
        lighting = (game / "lit3d.cpp").read_text(encoding="utf-8")
        assert "uploadTextureRgba8(" not in lighting and ".queue().submit(" not in lighting
        assert 'copy.write(paint, rhi::ResourceState::CopyDst)' in lighting
        actions = routes["input.consume"]
        assert actions.index("InputSystem::beginFrame") < actions.index("Scene::queueEvent")
        assert actions.index("Scene::dispatchEvents") < actions.index("RoundInput::onEvent")
        assert routes["scene.continue"][-2:] == ["VersionedYamlStore::saveIfUnchanged", "AtomicFileResult::committed"]
        pointer = routes["ui.pointer"]
        assert pointer.index("Viewport2DMapping::origin") < pointer.index("Runtime::dispatch")
        assert pointer.index("Runtime::setValue") < pointer.index("buildUiDrawPlan")
        assert pointer.index("GuiRenderer::declareGraphInputs") < pointer.index("GuiRenderer::recordPass")
        rig = routes["3d.character"]
        assert rig.index("admitGlbTextures") < rig.index("mapGltfPbrMaterial")
        assert rig.index("Character::bind") < rig.index("AnimationPoseCapture::capture")
        assert "PreparedClipSampler" not in routes["3d.scene"]
        point = routes["3d.joint-point"]
        assert point.index("SkinnedMeshPlayer::update") < point.index("SkinnedMeshPlayer::modelPose") < point.index("animation::transformPoint")
        assert "TerrainStreamer::generateChunkMesh" in routes["3d.terrain"]
        placed = routes["3d.world-point"]
        assert placed.index("core::multiply") < placed.index("RenderProxy::properties.worldTransform")
        assert placed.index("animation::transformPoint") < placed.index("core::transformPoint")
        assert routes["audio.mixer"].index("AudioSystem::setBusVolume") < routes["audio.mixer"].index("AudioCuePresenter::present")
        assert routes["audio.device"][-2:] == ["AudioSystem::stopDevice", "ResourceManager::unload"]
        assert routes["network.sync"].index("Room::disconnect") < routes["network.sync"].index("Room::sequence")
        lookup = routes["network.http-project"]
        assert lookup.index("http::Server::route") < lookup.index("http::Server::start")
        assert lookup.index("ClientStatus::success") < lookup.index("Response::status") < lookup.index("Response::body")
        assert lookup[-2:] == ["http::Server::stopped", "Room::update"]
        motion = routes["physics.dynamic"]
        assert motion.index("PhysicsWorld2D::step") < motion.index("PhysicsWorld2D::state")
        assert motion[-2:] == ["PhysicsWorld2D::overlap", "PhysicsWorld2D::queryResults"]
        assert routes["assets.atlas-runtime"][-1] == "SpriteAtlasResource::slice"
        assert routes["3d.physics"][-2:] == ["TerrainPhysicsBinding::clear", "PhysicsWorld::raycast"]
        assert routes["2d.tilemap-project"][-2:] == motion[-2:]
        assert routes["2d.animated-map"][-2:] == ["TileMapRuntime::extract", "TileMapRuntime::items"]
        assert routes["renderer.tilemap"][-3:] == ["Scene2DRenderPipeline::renderGraphFrame",
                                                  "RenderGraph::submissionCompletion", "RenderSystem::drainGpuForShutdown"]
        assert routes["engine.sdk"][-2:] == ["Scene::fixedUpdate", "Component::onFixedUpdate"]
        assert routes["scene.structure"][-1] == "SceneTraversalSnapshot::findNode"
        levels = routes["scene.resource-levels"]
        assert levels.index("SceneAssetResource::restoreRuntimeRoot") < levels.index("MainSceneRegistry::request")
        for task in ("scene.resource-levels", "scene.package-update"):
            flow = routes[task]
            assert flow.index("MainSceneRegistry::commit") < flow.index("ResourceManager::unload")
        material = routes["scene.package-material"]
        assert material.index("AssetPackageClosureService::prepareIndex") < material.index("StagedDirectory::publish")
        assert routes["scene.package-async"].index("CancellationSource::cancel") < routes["scene.package-async"].index("LoadCompletion::finish")
        patch = next(item["project"] for item in rows if item["id"] == "scene.package-update")
        assert patch["run"].index("PackLevel.exe") < patch["run"].index("--update")
        for task, first, second in (
                ("mixed2d", "PhysicsWorld2D::createBody", "PhysicsWorld2D.overlap_into"),
                ("mixed2d-contact", "SceneContactBatch::collect", "contact_points"),
                ("mixed2d-hooks", "Scene::dispatchPhysicsEvents", "Listener.on_trigger_enter"),
                ("mixed2d-cast", "GameObject.destroy_self", "PhysicsQueryBuffer.hit"),
                ("mixed2d-sound", "AudioSystem::completionObserved", "ResourceManager::unload"),
                ("mixed2d-clock", "GameClock::advance", "Scene::update"),
                ("mixed2d-joint", "Joint2DComponent.initialize_joint", "PhysicsWorld2D::step"),
                ("mixed2d-polygon", "ShapeDesc.set_points", "PhysicsWorld2D.shape_cast_hits"),
                ("mixed2d-label", "SceneFont::load", "SpriteTextComponent.set_text"),
                ("mixed2d-sprites", "Scene::fixedUpdate", "SpriteView::render"),
                ("mixed2d-finish", "SpriteAnimationComponent.completed", "ParticleEmitter2DComponent.set_sorting"),
                ("mixed2d-steer", "SeededRandom.unit", "vec3_lerp"),
                ("mixed2d-turn", "quat_slerp", "mat4_transform_point"),
                ("mixed2d-atlas", "SpriteAssets::load", "SpriteAnimationComponent.play_resource")):
            flow = routes["script." + task]
            assert second in flow[flow.index(first) + 1:], task
        assert all(row["project"].get("steps") for row in rows if "project" in row)
        events = routes["script.component-events"]
        assert events.index("Scene::queueEvent") < events.index("Mailbox.on_event") < events.index("GameObject.send_event")
        assert "GameObject.set_world_transform" in routes["script.component-hierarchy"]
        pose = routes["script.component-pose"]
        assert pose.index("TransformComponent.set_local_yaw_pitch") < pose.index("TransformComponent.world_transform")
        assert pose.index("TransformComponent.set_local_translation") < pose.index("composeTransforms")
        assert pose.index("deriveLocalTransform") < pose.index("TransformComponent.set_local_transform") < pose.index("GameObject::world_transform")
        assert "GameObject.remove_component" in routes["script.component-motion"]
        drive = routes["input.component-drive"]
        assert drive.index("PlayerInputComponent") < drive.index("CharacterControllerComponent") < drive.index("CameraFollowComponent")
        assert drive.index("InputSystem::beginFrame") < drive.index("PlayerInputComponent::actionState")
        assert drive.index("Scene::queueEvent") < drive.index("DropPin.on_event") < drive.index("GameObject.set_world_transform")
        window = routes["input.component-window"]
        assert window.index("WindowSystem::createWindow") < window.index("Runtime::requestFocus")
        assert window.index("applyWindowInputToInputFrame") < window.index("Runtime::dispatchFrame")
        assert window.index("Runtime::dispatchFrame") < window.index("InputSystem::beginFrame") < window.index("Scene::update")
        assert window.index("Scene::update") < window.index("Scene::queueEvent") < window.index("DropPin.on_event")
        profile = routes["script.component-profile"]
        assert profile.index("SceneRuntimeProfileComponent::initializeRuntime") < profile.index("Scene.get_component")
        assert profile.index("SceneRuntimeProfileComponent.spawn_point_available") < profile.index("Scene.create_object_ref")
        camera = routes["script.component-camera"]
        assert camera.index("CameraTemporalComponent.setPreviousPose") < camera.index("CameraTemporalComponent.poseValid")
        assert camera.index("CameraTemporalComponent.previousAspectRatio") < camera.index("CameraTemporalComponent.previous_position")
        diagnostic = routes["script.component-diagnose"]
        assert diagnostic.index("Component::nativeReflectionObject") < diagnostic.index("Scene::update")
        assert diagnostic.index("ScriptBehaviorComponent.failed") < diagnostic.index("ScriptBehaviorComponent.failure_hook")
        replacement = routes["script.component-identity"]
        assert replacement.index("GameObject.object_id") < replacement.index("GameObject.set_object_name")
        assert replacement.index("Scene.destroy_object_ref") < replacement.index("GameObject::removeComponent")
        visit = routes["script.component-scenes"]
        assert visit.count("Scene.main_scene_generation") == 2 and "Scene.scene_id_value" in visit
        assert visit.index("Scene.request_main_scene") < visit.index("MainSceneRegistry::commit") < visit.index("Scene.destroy_scene")
        hooks = [*entry, "--profile", "component", "--feature", "ARP-SCRIPT-COMPONENT-HOOK-SIGNATURE",
                 "--project-dir", game]
        def hook_site():
            records = json.loads(subprocess.check_output(hooks))["capabilities"]
            assert [record["id"] for record in records] == ["script.component-project"]
            steps = records[0]["project"]["steps"]
            assert {step["file"] for step in steps} == {"component.cpp", "logic.arp"}
            return next(step for step in steps if step["api"] == "Drift.on_fixed_update")

        hook = hook_site()
        script = game / "logic.arp"
        original = script.read_text(encoding="utf-8")
        script.write_text(original.replace("dt: float", "dt: int"), encoding="utf-8")
        mismatch = subprocess.run(hooks, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        assert mismatch.returncode == 2 and b"ARP-COVERAGE-NATIVE-ANCHOR" in mismatch.stdout
        assert b"logic.arp" in mismatch.stdout and b"dt: float" in mismatch.stdout
        script.write_text("# adjusted speed\n" + original.replace("4.0 * dt", "8.0 * dt"), encoding="utf-8")
        assert hook_site() == dict(hook, line=hook["line"] + 1)
        template = root / "arp-native-sdk/examples/project"
        mixed = isolated.parent / "Mixed script host"
        mixed.mkdir()
        for name in ("CMakeLists.txt", "mixed.cpp", "logic.arp"):
            shutil.copyfile(template / name, mixed / name)

        def recipe_steps(folder, recipe):
            response = json.loads(subprocess.check_output([*entry, "--recipe", recipe, "--project-dir", folder]))
            assert [row["id"] for row in response["capabilities"]] == [recipe]
            steps = response["capabilities"][0]["project"]["steps"]
            for step in steps:
                lines = (folder / step["file"]).read_text(encoding="utf-8-sig").splitlines()
                assert lines[step["line"] - 1].strip() == step["anchor"]
            return [step["api"] for step in steps]

        assert "ScriptSession::build" in recipe_steps(mixed, "engine.interpreter")
        assert "ScriptSession::invoke" in recipe_steps(mixed, "script.mixed-entries")
        assert "ScriptSession::typedIr" in recipe_steps(mixed, "script.mixed-usage")
        ambiguous = subprocess.run([*entry, "--profile", "mixed", "--project-dir", mixed], capture_output=True)
        assert ambiguous.returncode == 2 and b"ARP-COVERAGE-NATIVE-VARIANT" in ambiguous.stdout
        wrong = subprocess.run([*entry, "--recipe", "script.mixed-setup", "--project-dir", mixed], capture_output=True)
        assert wrong.returncode == 2 and b"ARP-COVERAGE-NATIVE-ANCHOR" in wrong.stdout and b"logic.arp" in wrong.stdout
        shutil.copyfile(template / "setup.arp", mixed / "logic.arp")
        setup = recipe_steps(mixed, "script.mixed-setup")
        assert setup.index("ScriptSession::invokeProcedure") < setup.index("ScriptSession::call")
        assert "install" in recipe_steps(mixed, "platform.wasm-sdk")
        room = isolated.parent / "Direct project"
        room.mkdir()
        shutil.copyfile(template.parent / "direct-3d/CMakeLists.txt", room / "CMakeLists.txt")
        model = template / "pbr3d.cpp"
        if root == Path(__file__).resolve().parents[2] / "skills":
            model = root / "arp-3d/examples/pbr3d.cpp"
        shutil.copyfile(model, room / "main.cpp")
        direct = recipe_steps(room, "3d.direct-cmake")
        assert direct.index("find_package") < direct.index("ARP::Game") < direct.index("ARP_GAME_SHADER_DIR")
        assert direct[-1] == "PbrStage::run"
        for name in ("sprite2d.cpp", "sprite_assets.h"):
            shutil.copyfile(sprite_source / name, game / name)
        locate = [*entry, "--profile", "sprite2d", "--project-dir", game]
        located = json.loads(subprocess.check_output(locate))
        assert located["total"] == sum(row.get("project", {}).get("profile") == "sprite2d" for row in rows)
        for task in located["capabilities"]:
            for step in task["project"]["steps"]:
                text = (game / step["file"]).read_text(encoding="utf-8").splitlines()
                assert text[step["line"] - 1].strip() == step["anchor"], step
        cue = [*locate, "--feature", "AudioCuePresenter::present"]
        matches = json.loads(subprocess.check_output(cue))["capabilities"]
        assert {row["id"] for row in matches} == {"audio.frame-cue", "animation.timed-feedback"}
        site = next(step for step in matches[0]["project"]["steps"] if step["api"] == "AudioCuePresenter::present")
        main = game / site["file"]
        original = main.read_text(encoding="utf-8")
        main.write_text("\n\n" + original, encoding="utf-8")
        edited = json.loads(subprocess.check_output(cue))["capabilities"][0]["project"]
        assert dict(site, line=site["line"] + 2) in edited["steps"]
        for count in (0, 2):
            main.write_text(original.replace(site["anchor"], (site["anchor"] + "\n") * count), encoding="utf-8")
            failed = subprocess.run(cue, capture_output=True)
            assert failed.returncode == 2 and b"ARP-COVERAGE-NATIVE-ANCHOR" in failed.stdout
            assert f"matches={count}" in json.loads(failed.stdout)["reason"]
        main.unlink()
        failed = subprocess.run(cue, capture_output=True)
        assert failed.returncode == 2 and b"ARP-COVERAGE-NATIVE-FILE" in failed.stdout
        assert {r["create"] for r in projects.values()} == {'python scripts/project.py "$ArpRoot" "$game" --profile sprite2d'}
        assert projects["animation.sprites"]["run"] == '& "$game/release/MyGame.exe" --animation loop'
        queries = json.loads(subprocess.check_output([*entry, "--demo", "copperlight", "--profile", "mixed2d"]))
        paths = {row["id"]: row for row in queries["capabilities"]}
        assert "foundation.arp" in paths["script.mixed2d"]["lessons"]["copperlight"]
        cast = paths["script.mixed2d-cast"]
        assert "combat.arp" in cast["lessons"]["copperlight"]
        assert cast["project"]["run"] == '& "$game/release/MyGame.exe" --cast stale'
        assert "arp_scene2d.PhysicsWorld2D.shape_cast_into" in cast["project"]["scriptCalls"]
        for demo, term, task in (
                ("copperlight", "PhysicsWorld2D.SHAPE_CAST_INTO", "script.mixed2d-cast"),
                ("copperlight", "AudioResourceSourceComponent.play_resource", "script.mixed2d-sound"),
                ("copperlight", "SpriteTextComponent.set_text", "script.mixed2d-label"),
                ("copperlight", "TimerComponent.start_timer", "script.mixed2d-clock"),
                ("copperlight", "Joint2DComponent.initialize_joint", "script.mixed2d-joint"),
                ("copperlight", "ShapeDesc.set_points", "script.mixed2d-polygon"),
                ("copperlight", "scene/script_world_bindings.h", "script.mixed2d-cast"),
                ("copperlight", "dungeon.tilemap.yaml", "2d.tilemap-project"),
                ("copperlight", "spark.yaml", "renderer.emitter"),
                ("skyrelay", "sprite_binding.h", "animation.sprites"),
                ("skyrelay", "audio/audio_cue_presenter.h", "audio.frame-cue"),
                ("dockshift", "Character::bind", "3d.dock-reach")):
            matches = json.loads(subprocess.check_output([*entry, "--demo", demo, "--feature", term]))
            assert task in {row["id"] for row in matches["capabilities"]}, matches
        # Shared recipes must not match text belonging only to the other game.
        unrelated = subprocess.run([*entry, "--demo", "copperlight", "--feature", "Sound::tick"],
                                   capture_output=True)
        assert unrelated.returncode == 1 and json.loads(unrelated.stdout)["total"] == 0
        for demo, dedicated, reusable in (
                ("skyrelay", "2d.feedback", "animation.sprites"),
                ("copperlight", "engine.export", "audio.cue"),
                ("dockshift", "3d.dockshift", "3d.character")):
            lessons = json.loads(subprocess.check_output([*entry, "--demo", demo]))
            assert all(row["lessons"][demo] and row["boundary"] for row in lessons["capabilities"])
            assert any(row["id"] == dedicated and row["scope"] == "sample" for row in lessons["capabilities"])
            recipes = json.loads(subprocess.check_output([*entry, "--demo", demo, "--scope", "project"]))
            assert set(recipes["byScope"]) == {"project"}
            assert {row["id"] for row in recipes["capabilities"]} == {
                row["id"] for row in lessons["capabilities"] if row["scope"] == "project"}
            assert any(row["id"] == reusable for row in recipes["capabilities"])
        assert subprocess.run([*query, "--feature", "nonexistent"], capture_output=True).returncode == 1
        receipt = Path(temp) / "results.xml"
        receipt.write_text('<testsuite><testcase name="arp_tile_room_development_kit_smoke" status="run"/></testsuite>')
        query = [sys.executable, isolated / "scripts/coverage.py", "--feature", "2d.rooms", "--junit", receipt]
        missing = json.loads(subprocess.check_output(query))
        assert missing["verification"] == {"missing-marker": 1}
        assert missing["coverage"]["installed"]["count"] is None
        valid = Path(temp) / "verified.xml"
        valid.write_text('<testsuite><testcase name="arp_tile_room_development_kit_smoke" status="run">'
                         '<system-out>ARP-EVIDENCE 2d.rooms/v1</system-out></testcase></testsuite>')
        passed = json.loads(subprocess.check_output([*query, "--junit", valid]))
        assert passed["verification"] == {"verified": 1}
        assert passed["byScope"] == {"sample": {"total": 1, "verified": 1, "untested": 0}}
        receipt.write_text('<testsuite><testcase name="arp_tile_room_development_kit_smoke" status="run"><failure/></testcase></testsuite>')
        assert json.loads(subprocess.check_output(query))["coverage"]["installed"]["count"] == 0
        conflict = json.loads(subprocess.check_output([*query, "--junit", valid, "--verification", "conflict"]))
        assert conflict["total"] == 1 and not conflict["capabilities"][0]["installed"]
        assert conflict["byScope"]["sample"] == {"total": 1, "verified": 0, "untested": 0}
        receipt.write_text('<testsuite><testcase name="arp_tile_room_development_kit_smoke" status="run">'
                           '<skipped/></testcase></testsuite>')
        assert json.loads(subprocess.check_output(query))["verification"] == {"skipped": 1}
        query = [sys.executable, isolated / "scripts/coverage.py", "--feature", "scene.timers", "--junit", receipt]
        for output, expected in (("", None), ("ARP-EVIDENCE gameplay-project/v1", 1)):
            receipt.write_text('<testsuite><testcase name="arp_native_game_sdk_smoke" status="run">'
                               f'<system-out>{output}</system-out></testcase></testsuite>')
            assert json.loads(subprocess.check_output(query))["coverage"]["installed"]["count"] == expected
        selected = json.loads(subprocess.check_output([*entry, "--scope", "project", "--verification", "verified",
                                                       "--junit", receipt, "--junit", valid]))
        assert selected["byScope"]["project"]["verified"] == selected["total"] > 0
        assert all(row["scope"] == "project" for row in selected["capabilities"])
        path = isolated / "references/coverage.json"
        catalog = json.loads(path.read_text(encoding="utf-8"))
        first = catalog["capabilities"][0]
        for change in ({"scope": "unknown"}, {"boundary": " "}, {"lessons": {"skyrelay": ""}},
                       {"scope": "project", "interfaces": {}}, {"scope": "project", "host": "project", "project": {}}):
            catalog["capabilities"][0] = {**first, **change}
            path.write_text(json.dumps(catalog), encoding="utf-8")
            invalid = subprocess.run(entry, capture_output=True)
            assert invalid.returncode == 2 and json.loads(invalid.stdout)["diagnostic"] == "ARP-COVERAGE-INVALID"
    for name, entry in skills.items():
        text = entry.read_text(encoding="utf-8")
        assert text.startswith(f"---\nname: {name}\ndescription: "), entry
        for document in entry.parent.rglob("*.md"):
            for link in re.findall(r"\]\(([^)]+)\)", document.read_text(encoding="utf-8")):
                path = urlsplit(link)
                if path.scheme or not path.path:
                    continue
                target = (document.parent / path.path).resolve()
                assert target.is_relative_to(root) and target.is_file(), (document, link)
                assert target.is_relative_to(entry.parent) or target.name == "SKILL.md", (document, link)
    for script in root.glob("*/scripts/*.py"):
        compile(script.read_text(encoding="utf-8"), str(script), "exec")
    publish = root / "arp-run-debug-publish"
    recipe = runpy.run_path(str(publish / "scripts/run_scripted_example.py"))
    portal = json.loads((publish / "examples/tile-room/portal.json").read_text(encoding="utf-8"))["portal"]
    recipe["validate_portal"](portal)
    base = dict(portal)
    marker = base.pop("objective")
    recipe["validate_portal"](base)
    for invalid in [None, dict(marker, id=""), dict(marker, sensorRadius=0), dict(marker, spriteId=5)]:
        try:
            recipe["validate_portal"](dict(base, objective=invalid))
        except SystemExit as failure:
            assert str(failure) == "ARP-ROOM-OBJECTIVE-CONTRACT"
        else:
            raise AssertionError(invalid)
    read_state = recipe["read_room_state"]
    state = read_state(publish / "examples/tile-room/quest.json")
    assert state["expectArrival"] == {"has_key": True, "stage": 1, "coins": 15}
    read_hud = recipe["read_room_hud"]
    assert len(read_hud(publish / "examples/tile-room/quest-hud.json", state)) == 3
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / "state.json"
        for row, error in [
            ({"field": "absent", "label": "KEY"}, "ARP-ROOM-HUD-BINDING"),
            ({"field": "has_key", "label": "KEY", "max": 1}, "ARP-ROOM-HUD-TYPE"),
            ({"field": "coins", "label": "COINS", "max": 14}, "ARP-ROOM-HUD-RANGE"),
        ]:
            path.write_text(json.dumps([row]), encoding="utf-8")
            try:
                read_hud(path, state)
            except SystemExit as failure:
                assert str(failure) == error
            else:
                raise AssertionError(row)
        for row, error in [
            ({"stage": 1}, "ARP-ROOM-STATE-KEYS"),
            ({"stage": True, "has_key": True, "coins": 15}, "ARP-ROOM-STATE-TYPE"),
            ({"stage": 2**31, "has_key": True, "coins": 15}, "ARP-ROOM-STATE-TYPE"),
        ]:
            path.write_text(json.dumps(dict(state, expectArrival=row)), encoding="utf-8")
            try:
                read_state(path)
            except SystemExit as failure:
                assert str(failure).startswith(error)
            else:
                raise AssertionError(row)


def check_gameplay_api(skill, workspace):
    isolated = workspace / "gameplay only"
    shutil.copytree(skill, isolated)
    path = isolated / "references/scene-api.json"
    raw = path.read_text(encoding="utf-8")
    # HTTP has a public headers method. Reject source metadata keys, not symbol values.
    def check_metadata(fields):
        assert "headers" not in fields and "sourcePath" not in fields, fields.keys()
        return fields
    catalog = json.loads(raw, object_hook=check_metadata)
    assert set(catalog) == {"contractVersion", "modules", "hosts"} and ":/" not in raw and ":\\" not in raw
    assert catalog["contractVersion"] == 2
    probe = isolated / "tools/arp_script_catalog.exe"
    for host in ("window2d", "mixed", "mixed2d", "component", "survivors", "skyrelay"):
        live = json.loads(subprocess.check_output([probe, host], cwd=workspace, timeout=15))
        assert live == catalog["hosts"][host]
        expected = {"arp_scene"}
        if host in ("mixed2d", "survivors"):
            expected.add("arp_scene2d")
        if host == "component":
            expected.add("arp_core")
        assert set(live) == expected
    unknown = subprocess.run([probe, "unknown"], capture_output=True, timeout=15)
    assert unknown.returncode == 2 and b"ARP-API-UNKNOWN-HOST" in unknown.stderr

    edited = workspace / "Changed project \u6d4b\u8bd5.arp"
    source = ('from arp_scene import GameObject, Component, main_scene\n'
              'from arp_scene2d import GameClock\n'
              '# clock.setPaused(false)\n'
              'def freeze(clock: GameClock):\n'
              '    var label: string = "clock.setPaused(false)"\n'
              '    clock.setPaused(true)\n')
    call = "arp_scene2d.GameClock.setPaused"
    sites = [sys.executable, isolated / "scripts/api.py", "sites", "--script", edited]
    # Scene and GameObject expose identically named members. Only the bound
    # receiver, not the spelling of the method, disambiguates these calls.
    for declaration, receiver in (("from arp_scene import main_scene as world", "world"),
                                  ("import arp_scene as game", "game.main_scene")):
        edited.write_text(f'{declaration}\n'
                          'from arp_scene import GameObject\n'
                          'def inspect_owner(actor: GameObject):\n'
                          f'    {receiver}.get_component("Mailbox")\n'
                          '    actor.get_component("Mailbox")\n', encoding="utf-8")
        report = json.loads(subprocess.check_output([*sites, "--host", "mixed"], cwd=workspace, timeout=40))
        for owner, line in (("Scene", 4), ("GameObject", 5)):
            assert report["calls"][f"arp_scene.{owner}.get_component"] == [
                {"function": "inspect_owner", "line": line}], report
    # A gameplay counter is mutable; unrelated imported functions remain known.
    transforms = ('from arp_scene import Transform, composeTransforms, deriveLocalTransform as local_pose\n'
                  'var ticks: int = 0\n'
                  'def count():\n'
                  '    ticks += 1\n'
                  'def request(a: Transform, b: Transform) -> Transform:\n'
                  '    return local_pose(a, composeTransforms(a, b))\n')
    for rebind in ("", "def change():\n    if ticks > 0:\n        local_pose = composeTransforms\n"):
        edited.write_text(transforms + rebind, encoding="utf-8")
        report = json.loads(subprocess.check_output([*sites, "--host", "mixed"], cwd=workspace, timeout=40))
        expected = {"arp_scene.composeTransforms": [{"function": "request", "line": 6}]}
        if not rebind:
            expected["arp_scene.deriveLocalTransform"] = [{"function": "request", "line": 6}]
        assert report["calls"] == expected, report
    for padding in ("", "\n\n"):
        edited.write_bytes((padding + source).encode())
        reply = subprocess.run([*sites, "--host", "mixed2d", "--symbol", call],
                               cwd=workspace, capture_output=True, timeout=40)
        assert reply.returncode == 0, reply
        output = json.loads(reply.stdout)
        assert output["type"] == "arp.project-sites/1" and output["host"] == "mixed2d"
        assert output["calls"] == {call: [{"function": "freeze", "line": 6 + len(padding)}]}, output
        assert output["sourceSha256"] == "sha256:" + hashlib.sha256(edited.read_bytes()).hexdigest()
    unused = "arp_scene2d.GameClock.ticks"
    result = json.loads(subprocess.check_output([*sites, "--host", "mixed2d", "--symbol", unused],
                                                cwd=workspace, timeout=40))
    assert result["calls"] == {unused: []}, result
    unavailable = subprocess.run([*sites, "--host", "component", "--symbol", call],
                                 cwd=workspace, capture_output=True, timeout=40)
    assert unavailable.returncode == 1 and b"ARP-API-SYMBOL-NOT-REGISTERED" in unavailable.stdout
    edited.write_bytes(b"def broken(\n")
    invalid = subprocess.run([*sites, "--host", "mixed2d"], cwd=workspace, capture_output=True, timeout=40)
    assert invalid.returncode == 1 and b"ARP-API-PROJECT-BUILD" in invalid.stdout
    print("ARP-EVIDENCE script.project-sites/v1", flush=True)

    def query(host, module, symbol, code=0):
        reply = subprocess.run([sys.executable, isolated / "scripts/api.py", "query", module,
                                symbol, "--host", host], cwd=workspace, capture_output=True, timeout=15)
        assert reply.returncode == code, reply
        return json.loads(reply.stdout)

    vector = query("component", "arp_core", "Vec3")
    assert vector["availability"] == "registered-export" and vector["fields"] == ["x", "y", "z"]
    assert vector["registration"]["requiredServices"] == {}
    assert query("mixed", "arp_core", "Vec3", 1)["diagnostic"] == "ARP-API-MODULE-NOT-IMPORTED"
    method = query("window2d", "arp_scene", "GameObject.add_component")
    assert [p["name"] for p in method["parameters"]] == ["type"]
    for host in ("window2d", "survivors", "skyrelay"):
        pose = query(host, "arp_scene", "GameObject.local_transform")
        assert pose["kind"] == "field" and pose["cppType"] == "Transform" and "binding" not in pose
        write = query(host, "arp_scene", "GameObject.set_local_transform")
        assert write["kind"] == "method" and write["binding"]["arity"] == 1
        assert write["parameters"][0]["cppType"] == "const Transform&"
        xy = query(host, "arp_scene", "GameObject.set_local_xy")
        assert xy["availability"] == "registered-callable"
        assert xy["kind"] == "method" and xy["binding"]["arity"] == 2 and xy["returnType"] == "void"
        assert [(p["name"], p["cppType"]) for p in xy["parameters"]] == [("x", "float"), ("y", "float")]
    assert query("skyrelay", "arp_scene2d", "PhysicsQueryBuffer", 1)["diagnostic"] == "ARP-API-MODULE-NOT-IMPORTED"
    print("ARP-EVIDENCE reflection.skyrelay/v1", flush=True)
    body = "RigidBody2DComponent.add_collider"
    method = query("survivors", "arp_scene2d", body)
    assert method["nullableReturn"] and method["parameters"][0]["cppType"] == "const ShapeDesc&"
    position = query("survivors", "arp_scene2d", "RigidBody2DComponent.position_into")
    assert position["returnType"] == "void" and position["binding"]["arity"] == 1
    output, = position["parameters"]
    assert output["name"] == "output" and output["referenceKind"] == "lvalue"
    assert output["cppType"] == "core::Vec2&", output
    assert query("window2d", "arp_scene2d", "RigidBody2DComponent.position_into", 1)["diagnostic"] == "ARP-API-MODULE-NOT-IMPORTED"
    assert query("survivors", "arp_scene2d", "PhysicsQueryBuffer")["defaultConstruct"]
    for name, arity in (("overlap_into", 5), ("shape_cast_into", 6), ("raycast_into", 4)):
        write = query("survivors", "arp_scene2d", "PhysicsWorld2D." + name)
        assert write["returnType"] == "void" and write["binding"]["arity"] == arity
        output = write["parameters"][-1]
        assert output["cppType"] == "PhysicsQueryBuffer&" and output["referenceKind"] == "lvalue"
    assert query("survivors", "arp_scene2d", "PhysicsQueryBuffer.hit")["returnType"] == "PhysicsQueryHit"
    assert query("mixed", "arp_scene2d", "PhysicsQueryBuffer", 1)["diagnostic"] == "ARP-API-MODULE-NOT-IMPORTED"
    assert query("mixed2d", "arp_scene2d", "PhysicsWorld2D.overlap_into")["availability"] == "registered-callable"
    assert query("mixed2d", "arp_scene2d", "ParticleEmitter2DComponent.configureEffect")["availability"] == "registered-callable"
    assert "Dynamic" in query("reflection", "arp_scene2d", "BodyType")["values"]
    assert query("window2d", "arp_scene2d", body, 1)["diagnostic"] == "ARP-API-MODULE-NOT-IMPORTED"
    for module, name in (("arp_network", "NetworkResult"), ("arp_scene3d", "Bounds3D"),
                         ("arp_resources", "ResourceAliasResult"),
                         ("arp_editor_component_properties", "AudioSourceEditorProperties")):
        assert query("reflection", module, name)["symbol"] == name
        assert query("survivors", module, name, 1)["diagnostic"] == "ARP-API-MODULE-NOT-IMPORTED"
        print(f"ARP-EVIDENCE reflection.{module}/v1", flush=True)
    assert query("mixed", "arp_scene2d", body, 1)["diagnostic"] == "ARP-API-MODULE-NOT-IMPORTED"
    assert query("mixed", "arp_scene", "GameObject")["availability"] == "registered-export"
    assert query("mixed", "arp_scene", "Bounds2D.center")["availability"] == "reflection"
    method = query("mixed", "arp_scene", "Scene.create_object_ref")
    assert method["availability"] == "registered-callable" and method["binding"]["arity"] == 1
    assert method["registration"]["requiredServices"]["arp.scene.main-scene"] == 1
    assert "binding" not in query("reflection", "arp_scene", "Scene.create_object_ref")
    assert query("window2d", "arp_scene", "GameObject.invalid", 1)["diagnostic"] == "ARP-API-SYMBOL-NOT-FOUND"
    assert method["kind"] == "method"
    print("ARP-EVIDENCE reflection.scene-api/v1", flush=True)
    catalog["hosts"]["mixed"]["arp_scene"]["callables"]["arp_scene.Scene.create_object_ref"]["arity"] = 2
    path.write_text(json.dumps(catalog), encoding="utf-8")
    assert query("mixed", "arp_scene", "Scene.create_object_ref", 1)["diagnostic"] == "ARP-API-CATALOG-INVALID"
    path.unlink()
    assert query("window2d", "arp_scene", "GameObject", 1)["diagnostic"] == "ARP-API-CATALOG-INVALID"
    print("ARP-EVIDENCE script.bindings/v1", flush=True)


def check_tile_room(skill, workspace):
    isolated = workspace / "tile room only"
    shutil.copytree(skill, isolated)
    room = isolated / "examples/tile-room"

    def probe(error=None):
        result = subprocess.run([isolated / "tools/arp_level_check.exe", room], cwd=workspace,
                                capture_output=True, encoding="utf-8", timeout=20)
        if error:
            assert result.returncode == 1 and error in result.stderr, result
        else:
            assert result.returncode == 0, result
            return json.loads(result.stdout)

    assert probe() == {"chunks": 1, "cells": 2, "colliders": 1, "probes": 2}
    level = room / "map.yaml"
    original = level.read_text(encoding="utf-8")
    level.write_text(original.replace("tileId: 2", "tileId: 99"), encoding="utf-8")
    probe("ARP-2D-TILEMAP-CELL")
    level.write_text(original.replace("tileId: 2", "tileId: 1"), encoding="utf-8")
    probe("ARP-ROOM-HITS probe=1 expected=1 actual=0")
    config = room / "room.yaml"
    inputs = config.read_text(encoding="utf-8")
    config.write_text(inputs.replace("hits: 1", "hits: 0"), encoding="utf-8")
    assert probe()["colliders"] == 0
    config.write_text(inputs.replace("radius: 0.2", "radius: -1"), encoding="utf-8")
    probe("ARP-ROOM-PROBE-BOUNDS")
    print("ARP-EVIDENCE physics.tile-probes/v1", flush=True)


def check_playable_room(install, workspace, environment, output):
    editor_type = runpy.run_path(str(install / "skills/arp-project-scene/scripts/project_roundtrip.py"))["EditorSession"]
    skill = workspace / "publish skill"
    shutil.copytree(install / "skills/arp-run-debug-publish", skill)
    (install / "skills").rename(install / "unused skills")
    source = skill / "examples/tile-room"
    def publish(name, error=None, portal=False, quest=False, hud=False):
        dest = workspace / name
        options = ["--source", source / "quest.arp", "--state", source / "quest.json"] if quest else []
        if hud:
            options += ["--hud", source / "quest-hud.json"]
        result = subprocess.run([sys.executable, skill / "scripts/run_scripted_example.py",
                                 install, "--room", source, "--output", dest, *(["--portal"] if portal else []), *options], cwd=workspace,
                                capture_output=True, text=True, env=environment, timeout=70)
        if error:
            assert result.returncode and error in result.stderr and not dest.exists(), result
        else:
            assert result.returncode == 0, result
            if portal:
                reports = [json.loads(line) for line in result.stdout.splitlines() if line.startswith('{"checkpoint":')]
                expected = {"checkpoint": "Arrival", "moves": 1, "resumed": True}
                if quest:
                    expected["scriptFields"] = json.loads((source / "quest.json").read_text(encoding="utf-8"))["expectArrival"]
                    expected["objectiveEntries"] = 1
                assert reports == [expected], result
                assert not list(dest.rglob("arrival.yaml"))
        return dest

    with (workspace / "markers.log").open("w+", encoding="utf-8") as log:
        editor = editor_type(install, workspace, log, environment=environment, source_writes=True)
        try:
            editor.wait_for_mcp()
            editor.command("project.open", str(source))
            editor.command("activate", "workspace_3D")
            editor.wait_scene(editor.command("scene.load", "markers.arp.yaml"))
            entries = editor.command("scene.hierarchy.get")["sceneHierarchy"]["entries"]
            landing = next(item["objectId"] for item in entries if item["name"] == "Arrival")
            editor.command("scene.select", str(landing))
            editor.command("scene.selection.transform", "move", "world", "active", "0", "-1")
            editor.wait_scene(editor.command("scene.save", "markers.arp.yaml", "overwrite"))
            editor.command("project.close")
            editor.command("project.open", str(source))
            editor.wait_scene(editor.command("scene.load", "markers.arp.yaml"))
            editor.wait_scene(editor.command("scene.save", "reopened.arp.yaml"))
        finally:
            editor.close()
    markers = runpy.run_path(str(skill / "scripts/run_scripted_example.py"))["portal_markers"]
    assert markers(source / "reopened.arp.yaml")["Arrival"] == {"x": 4.5, "y": 2.5}
    portal_config = source / "portal.json"
    plan = json.loads(portal_config.read_text(encoding="utf-8"))
    plan["expectX"] = 5.5
    portal_config.write_text(json.dumps(plan), encoding="utf-8")
    portal = publish("Portal", portal=True)
    # Walk right without entering the goal, hit the east wall, then enter from below.
    plan.update(steps=["down", "right", "down", "right", "right", "up"], expectX=6.5, expectBlocked=1)
    portal_config.write_text(json.dumps(plan), encoding="utf-8")
    quest = publish("Quest", portal=True, quest=True, hud=True)
    assert (quest / "media/NOTICE.txt").is_file() and (quest / "media/Apache-2.0.txt").is_file()
    config = source / "quest.json"
    state = json.loads(config.read_text(encoding="utf-8"))
    import yaml
    next_map = source / "next.yaml"
    original_map = next_map.read_bytes()
    layout = yaml.safe_load(original_map)
    cells = {(c["x"], c["y"]): c for c in layout["chunks"][0]["layers"][0]["cells"]}
    for goal_cells, diagnostic in [
        ([], "ARP-ROOM-OBJECTIVE-MISSING"),
        ([(6, 2), (5, 2)], "ARP-ROOM-OBJECTIVE-AMBIGUOUS"),
        ([(4, 2)], "PLAYER-ROOM-OBJECTIVE-AT-SPAWN"),
        ([(6, 3)], "PLAYER-ROOM-STATE-FINISH"),
    ]:
        for point in [(4, 2), (5, 2), (6, 2), (6, 3)]:
            cells[point]["tileId"] = 5 if point in goal_cells else 1
        next_map.write_text(yaml.safe_dump(layout, sort_keys=False), encoding="utf-8")
        publish("Invalid objective", diagnostic, portal=True, quest=True)
    plan["steps"].append("up")
    plan["expectY"] = 3.5
    portal_config.write_text(json.dumps(plan), encoding="utf-8")
    publish("Moved Objective", portal=True, quest=True)
    next_map.write_bytes(original_map)
    plan["steps"].pop()
    plan["expectY"] = 2.5
    portal_config.write_text(json.dumps(plan), encoding="utf-8")
    script = source / "quest.arp"
    extended = script.read_text(encoding="utf-8").replace("    stage: int", "    stage: int\n    bonus: int")
    extended = extended.replace("            self.stage = 1", "            self.stage = 1\n            self.bonus += 5")
    script.write_text(extended, encoding="utf-8")
    for phase, fields in state.items():
        fields["bonus"] = 10 if phase == "initial" else 15
    config.write_text(json.dumps(state), encoding="utf-8")
    publish("Custom Bonus", portal=True, quest=True)
    state["expectFinish"]["stage"] = 3
    config.write_text(json.dumps(state), encoding="utf-8")
    publish("Wrong stage", "PLAYER-ROOM-STATE-FINISH", portal=True, quest=True)
    for row in state.values():
        row["unknown"] = 0
    config.write_text(json.dumps(state), encoding="utf-8")
    publish("Wrong schema", "ARP-ROOM-STATE-INITIAL", portal=True, quest=True)
    wall = publish("Wall")
    level = source / "map.yaml"
    text = level.read_text(encoding="utf-8")
    assert text.count("x: 3, y: 2, tileId: 2") == 1
    level.write_text(text.replace("x: 3, y: 2, tileId: 2", "x: 3, y: 2, tileId: 1"), encoding="utf-8")
    publish("Wrong expectation", "PLAYER-ROOM-EXPECTATION")
    config = source / "play.json"
    play = json.loads(config.read_text(encoding="utf-8"))
    play.update(expectBlocked=0, expectX=3.5)
    config.write_text(json.dumps(play), encoding="utf-8")
    opened = publish("Passage")
    shutil.rmtree(skill)
    moved_quest = workspace / "Moved Quest"
    quest.rename(moved_quest)
    quest_slot = workspace / "Quest Slot"
    quest_command = [moved_quest / "arp_player.exe", "--smoke-window", moved_quest / "boot.arp.yaml",
                     "--save-dir", quest_slot]
    for phase in ("expectFinish", "expectArrival"):
        check = subprocess.run(quest_command, env=environment, cwd=workspace, capture_output=True,
                               text=True, timeout=40)
        assert check.returncode == 0 and f"PLAYER-ROOM-STATE {phase}" in check.stdout, check
        if phase == "expectFinish":
            expected = [(10, 0, 0)] + [(15, 1, 1)] * 5 + [(15, 0, 2)]
            assert "PLAYER-ROOM x=6.5 y=2.5 blocked=1" in check.stdout, check
            assert check.stdout.count("PLAYER-ROOM-OBJECTIVE event=SensorBegin id=Exit x=6.5 y=2.5") == 1, check
        else:
            expected = [(15, 1, 1)] * 7
        for frame, values in enumerate(expected):
            for field, value in zip(("coins", "has_key", "stage"), values):
                assert f"PLAYER-ROOM-HUD frame={frame} {field}={value}" in check.stdout.splitlines(), check
    assert "PLAYER-SAVE-RESUMED" in check.stdout and "event=SensorBegin" not in check.stdout
    record = quest_slot / "arrival.yaml"
    original = record.read_bytes()
    damaged = original.replace(b"stage: 1", b"stage: 2")
    assert damaged != original
    record.write_bytes(damaged)
    check = subprocess.run(quest_command, env=environment, cwd=workspace, capture_output=True,
                           text=True, timeout=40)
    assert check.returncode == 1 and "PLAYER-SAVE-CORRUPT" in check.stderr and record.read_bytes() == damaged, check
    font = moved_quest / "media/font.png"
    font.write_bytes(font.read_bytes() + b" ")
    check = subprocess.run(quest_command[:3], env=environment, cwd=workspace, capture_output=True,
                           text=True, timeout=40)
    assert check.returncode == 1 and "PLAYER-WINDOW2D-FONT-FINGERPRINT" in check.stderr, check
    print("ARP-EVIDENCE ui.quest/v1", flush=True)
    for package, expected in [(wall, "x=2.5 y=2.5 blocked=1"), (opened, "x=3.5 y=2.5 blocked=0"),
                              (portal, "x=5.5 y=2.5 blocked=0")]:
        moved = workspace / ("Moved " + package.name)
        shutil.copytree(package, moved)
        shutil.rmtree(package)
        command = [moved / "arp_player.exe", "--smoke-window", moved / "boot.arp.yaml"]
        env = dict(environment, PATH=str(Path(os.environ["SystemRoot"]) / "System32"))
        result = subprocess.run(command, env=env, cwd=workspace, capture_output=True, text=True, timeout=40)
        assert result.returncode == 0 and expected + " cells=48 sprites=49" in result.stdout, result
        if output:
            shutil.copytree(moved, output / package.name)
        assert "--save-dir" not in (moved / "Play.cmd").read_text(encoding="ascii")
        assert (moved / "Continue.cmd").exists() == (package == portal)
        if package == portal:
            slot_id = hashlib.sha256(command[-1].read_bytes()).hexdigest()
            assert rf'--save-dir "%LOCALAPPDATA%\ARP\TileRoom\{slot_id}"' in (
                moved / "Continue.cmd").read_text(encoding="ascii")
            assert result.stdout.count("event=SensorBegin arrival=4.5,2.5") == 1
            save_dir = workspace / "User Checkpoint"
            saved_game = [*command, "--save-dir", save_dir]
            first = subprocess.run(saved_game, env=env, cwd=workspace, capture_output=True, text=True, timeout=40)
            assert first.returncode == 0 and "PLAYER-SAVE-COMMITTED checkpoint=Arrival moves=1" in first.stdout, first
            assert "PLAYER-ROOM-PROGRESS moves=2" in first.stdout, first
            record = save_dir / "arrival.yaml"
            original = record.read_bytes()
            restored = subprocess.run(saved_game, env=env, cwd=workspace, capture_output=True, text=True, timeout=40)
            assert restored.returncode == 0 and "PLAYER-SAVE-RESUMED checkpoint=Arrival moves=1 x=4.5 y=2.5" in restored.stdout, restored
            assert "event=SensorBegin" not in restored.stdout and "PLAYER-ROOM-PROGRESS moves=1" in restored.stdout
            assert "PLAYER-ROOM x=4.5 y=2.5" in restored.stdout and record.read_bytes() == original
            other = moved / "other.arp.yaml"
            other.write_bytes(command[-1].read_bytes() + b"\n")
            mismatch = subprocess.run([command[0], command[1], other, "--save-dir", save_dir],
                                      env=env, cwd=workspace, capture_output=True, text=True, timeout=40)
            assert mismatch.returncode == 1 and "PLAYER-SAVE-RELEASE-MISMATCH" in mismatch.stderr, mismatch
            assert record.read_bytes() == original
            for damaged, diagnostic in [
                (original[:len(original) // 2], "PLAYER-SAVE-CORRUPT"),
                (original.replace(b"moves: 1", b"moves: 2"), "PLAYER-SAVE-CORRUPT"),
                (original.replace(b"contractVersion: 1", b"contractVersion: 2"), "PLAYER-SAVE-CONTRACT"),
            ]:
                assert damaged != original
                record.write_bytes(damaged)
                failed = subprocess.run(saved_game, env=env, cwd=workspace, capture_output=True, text=True, timeout=40)
                assert failed.returncode == 1 and diagnostic in failed.stderr, failed
                assert record.read_bytes() == damaged
            print("ARP-EVIDENCE scene.checkpoint/v1", flush=True)
            for field, value, diagnostic in [
                ('"steps": ["down", "right"]', '"steps": ["right"]', "PLAYER-ROOM-PORTAL-NOT-ENTERED"),
                ('"Arrival": {"x": 4.5', '"Arrival": {"x": 0.5', "PLAYER-ROOM-SPAWN"),
            ]:
                contents = command[-1].read_text(encoding="utf-8")
                assert contents.count(field) == 1
                invalid = moved / "invalid.arp.yaml"
                invalid.write_text(contents.replace(field, value), encoding="utf-8")
                bad = subprocess.run([*command[:-1], invalid], env=env, cwd=workspace,
                                     capture_output=True, text=True, timeout=40)
                assert bad.returncode == 1 and diagnostic in bad.stderr, bad
        level = moved / ("next.yaml" if package == portal else "map.yaml")
        level.write_bytes(level.read_bytes() + b" ")
        result = subprocess.run(command, env=env, cwd=workspace, capture_output=True, text=True, timeout=40)
        assert result.returncode == 1 and "ARP-ROOM-FINGERPRINT" in result.stderr, result
    print("ARP-EVIDENCE 2d.rooms/v1", flush=True)


def remove_test_kit(path, *, relocate_to=None):
    # Isolation requires the original location to be gone, by deletion or relocation.
    deadline = None
    while True:
        try:
            if relocate_to is None:
                shutil.rmtree(path)
            else:
                path.rename(relocate_to)
            return
        except PermissionError as exc:
            # Windows can also return ACCESS_DENIED for a transiently held
            # executable. A persistent denial must still fail isolation.
            if getattr(exc, "winerror", None) not in (5, 32, 33):
                raise
            if deadline is None:
                deadline = time.monotonic() + 5.0
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.05)


def smoke(cmake, build, survivors_only=False, pickup_only=False, pickup_output=None,
          survivors_output=None, room_only=False, room_output=None, stress=False, profile=False):
    started = time.monotonic()

    def checkpoint(phase):
        print(f"ARP-INSTALL {phase} elapsed={time.monotonic() - started:.2f}s", flush=True)

    # Neither the project working directory nor the relocated kit should inherit
    # the build tree as a parent when resolving relative paths.
    with tempfile.TemporaryDirectory(prefix="arp game workspace ") as directory, \
            tempfile.TemporaryDirectory(prefix="arp game installation ") as installed:
        workspace = Path(directory)
        install = Path(installed) / "relocated game kit"
        for path in (workspace, install):
            if path.resolve().is_relative_to(build):
                raise RuntimeError("ARP-INSTALL-ISOLATION: set TEMP outside the engine build tree")
        staged = workspace / "install stage"
        subprocess.run([cmake, "--install", build, "--prefix", staged, "--component", "GameDevelopment"],
                       check=True, stdout=subprocess.DEVNULL, timeout=150)
        shutil.copytree(staged, install)
        remove_test_kit(staged)
        skills = install / "skills"
        validate_skills(skills)
        # The editor enumerates its project root. Keep the intentionally broken
        # script and the isolated gameplay tool out of the editor's input.
        with tempfile.TemporaryDirectory(prefix="arp script project ", dir=workspace) as scripts:
            check_gameplay_api(skills / "arp-gameplay", Path(scripts))
        check_tile_room(skills / "arp-project-scene", workspace)
        check = [sys.executable, skills / "arp-start/scripts/check_install.py", install, "--example"]
        for example in ("pickup2d", "survivors", "tile-room"):
            result = subprocess.run([*check, example], capture_output=True, check=True, timeout=70)
            report = json.loads(result.stdout)
            assert report["example"] == example and (install / report["capabilityIndex"]).is_file()
        example_player = skills / "arp-run-debug-publish/tools/arp_player.exe"
        assert example_player.is_file()
        assert not (install / "bin/arp_player.exe").exists()
        environment = dict(os.environ)
        environment["TEMP"] = environment["TMP"] = str(workspace)
        environment["PATH"] = os.pathsep.join((str(install / "bin"),
                                               str(Path(os.environ["SystemRoot"]) / "System32")))
        if room_only:
            check_playable_room(install, workspace, environment, room_output)
            return
        if survivors_only:
            environment["PATH"] = str(Path(os.environ["SystemRoot"]) / "System32")
            check_survivors(skills, workspace, environment)
            check_survivors_publish(install, workspace, environment, survivors_output, stress, profile)
            return
        if pickup_only:
            check_pickup(install, skills, workspace, environment, pickup_output)
            return
        checkpoint("relocated")
        assert report["authoringTools"] and report["sdkTarget"]["system"] == "Windows"
        assert (install / report["nativeSkill"]).is_file() and (install / report["coverageIndex"]).is_file()
        listed = json.loads(subprocess.check_output([sys.executable, install / report["projectTool"], install,
                                                    "--list-profiles", "--profile", "skyrelay"],
                                                   cwd=workspace, env=environment, timeout=15))
        assert listed["sdkTarget"] == report["sdkTarget"]
        assert listed["profiles"]["skyrelay"]["entry"] == "release/MyGame.exe"
        for relative in ("share/ArpGame/target.json", "lib/cmake/ArpGame/ArpGameConfig.cmake",
                         report["projectTool"], "skills/arp-native-sdk/scripts/verify_release.py"):
            original = install / relative
            held = original.rename(workspace / "missing-sdk-input")
            broken = subprocess.run(check[:-1], env=environment, cwd=workspace, capture_output=True, timeout=15)
            held.rename(original)
            assert broken.returncode == 1 and json.loads(broken.stdout) == {
                "status": "failed", "diagnostic": "ARP-INSTALL-MISSING", "paths": [relative]}, broken
        for skill, script in (
            ("arp-start", "check_install.py"),
            ("arp-gameplay", "validate_example.py"),
            ("arp-run-debug-publish", "run_scripted_example.py"),
        ):
            subprocess.run([sys.executable, skills / skill / "scripts" / script, install],
                           env=environment, cwd=workspace, check=True, timeout=100)
            if skill == "arp-gameplay":
                print("ARP-EVIDENCE script.validate/v1", flush=True)
        absent = subprocess.run([sys.executable, skills / "arp-start/scripts/check_install.py",
                                 workspace / "Missing Kit"], env=environment, cwd=workspace,
                                capture_output=True, timeout=15)
        assert absent.returncode == 1 and json.loads(absent.stdout)["diagnostic"] == "ARP-INSTALL-MISSING"
        print("ARP-EVIDENCE platform.install/v1", flush=True)
        # The asset example needs only its own package and the system runtime.
        isolated_assets = workspace / "standalone asset skill"
        shutil.copytree(skills / "arp-assets", isolated_assets)
        asset_environment = dict(environment, PATH=str(Path(os.environ["SystemRoot"]) / "System32"))
        check_domain_tools(skills, workspace, environment)
        checkpoint("domain-tools")
        terrain_package = workspace / "relocated terrain package"
        subprocess.run([sys.executable, isolated_assets / "scripts/check_terrain_catalog.py",
                        "--output", terrain_package],
                       env=asset_environment, cwd=workspace, check=True, timeout=60)
        inspection = subprocess.run([
            workspace / "independent skill tests/arp-resources/tools/arp_package_inspect.exe",
            terrain_package, "3f6fbcca-17d2-46a6-9817-2af357399301",
        ], env=environment, cwd=workspace, check=True, capture_output=True, timeout=30)
        terrain_resource = json.loads(inspection.stdout)
        assert terrain_resource["dependencyCount"] >= 1, terrain_resource
        assert terrain_resource["reloadedGeneration"] > terrain_resource["initialGeneration"]
        print("ARP-EVIDENCE assets.terrain/v1", flush=True)
        subprocess.run([sys.executable,
                        skills / "arp-run-debug-publish/scripts/run_scripted_example.py",
                        install, "--window", "--smoke"],
                       env=environment, cwd=workspace, check=True, timeout=100)
        project_example = runpy.run_path(str(skills / "arp-project-scene/scripts/project_roundtrip.py"))
        checkpoint("window")

        def check_scene_packages(session, project):
            assets = skills / "arp-assets/scripts/check_registration.py"
            export = skills / "arp-run-debug-publish/scripts/export_scene.py"
            temp_copy = workspace / "Broken Package Project"
            shutil.copytree(project, temp_copy)
            manifest = temp_copy / "project.arp.yaml"
            data = manifest.read_text(encoding="utf-8")
            assert "assets/main" in data
            manifest.write_text(data.replace("assets/main", "assets/unavailable"), encoding="utf-8")
            subprocess.run([sys.executable, assets, install, temp_copy, "--expect-rejected"],
                           env=session.environment, cwd=workspace, check=True, timeout=60)
            session.command("scene.new")
            session.wait_scene(session.command("scene.save", "publishable.arp.yaml"))
            boot = project / "boot.arp.yaml"
            exported = subprocess.run([sys.executable, export, install, "published-scene",
                                       "--headless-boot", boot],
                                     env=session.environment, cwd=workspace, check=True, timeout=60,
                                     capture_output=True, text=True, encoding="utf-8")
            receipt = json.loads(exported.stdout)
            assert (project / "published-scene").is_dir()
            check_player_boot(example_player, boot, receipt, environment)
            result = subprocess.run([sys.executable, export, install, "published-scene"],
                                    env=session.environment, cwd=workspace, timeout=60)
            assert result.returncode != 0

        project_example["run"](install.resolve(), workspace, check_scene_packages, environment)
        checkpoint("scene")
        three_d = workspace / "3D template workspace"
        three_d.mkdir()

        def check_terrain_registration(session, project):
            session.command("project.close")
            shutil.copytree(terrain_package, project / "assets/terrain.arpkg")
            manifest = project / "project.arp.yaml"
            data = manifest.read_text(encoding="utf-8")
            packages = 'assetPackages:\n  - "assets/main"\n'
            assert data.count(packages) == 1, data
            manifest.write_text(data.replace(packages, packages + '  - "assets/terrain.arpkg"\n'),
                                encoding="utf-8")
            session.command("project.open", str(project))
            assert session.command("state")["snapshot"]["hasProject"]
            session.wait_scene(session.command("scene.load", "roundtrip.arp.yaml"))
            entries = session.command("scene.hierarchy.get")["sceneHierarchy"]["entries"]
            assert any(item["name"] == "Game Camera" for item in entries), entries

        published_catalog = workspace / "editor catalog.json"
        project_example["run"](install.resolve(), three_d, check_terrain_registration,
                               environment=environment, template="3d", catalog_output=published_catalog)
        raw_catalog = published_catalog.read_text(encoding="utf-8")
        public = json.loads(raw_catalog)
        assert "manifestYaml" in public["tools"]["project.create"]["inputSchema"]["required"]
        assert any(item["typeName"] == "MeshComponent" for item in public["components"])
        assert "ARP_EDITOR_REMOTE_TOKEN" not in raw_catalog and str(workspace).replace("\\", "/") not in raw_catalog.replace("\\\\", "/")
        for option, existing, diagnostic in (("--catalog", published_catalog, b"ARP-EDITOR-CATALOG-EXISTS"),
                                             ("--output", three_d, b"ARP-EDITOR-PROJECT-EXISTS")):
            refused = subprocess.run([sys.executable, skills / "arp-project-scene/scripts/project_roundtrip.py",
                                      install, option, existing], cwd=workspace, env=environment,
                                     capture_output=True, timeout=15)
            assert refused.returncode == 2 and diagnostic in refused.stderr, refused
        assert published_catalog.read_text(encoding="utf-8") == raw_catalog
        print("ARP-EVIDENCE scene.project/v1", flush=True)
        print("ARP-EVIDENCE scene.catalog/v1", flush=True)
        check_editor_player(install.resolve(), workspace, project_example["EditorSession"], environment)
        authoring = workspace / "script authoring"
        checkpoint("editor-play")
        gameplay = skills / "arp-gameplay"
        shutil.copytree(gameplay / "examples/attach-component", authoring / "workspace")
        with (authoring / "editor.log").open("w+", encoding="utf-8") as log:
            session = project_example["EditorSession"](install.resolve(), authoring.resolve(), log,
                                                        source_writes=True, environment=environment)
            try:
                session.wait_for_mcp()
                subprocess.run([sys.executable, gameplay / "scripts/attach_example.py", install],
                               env=session.environment, cwd=authoring, check=True, timeout=90)
                session.command("project.close")
                session.command("project.open", str(authoring / "workspace"))
                session.wait_scene(session.command("scene.load", "saved-counter.arp.yaml"))
                export = skills / "arp-run-debug-publish/scripts/export_scene.py"
                descriptor = authoring / "module.json"
                descriptor.write_text(json.dumps({
                    "id": "counter", "resourceId": "d8fd5119-0c0b-42ac-b3f9-d5c52feb4e70",
                    "schemaVersion": 1, "source": "counter.arp", "maxSourceBytes": 65536,
                    "maxInstances": 8,
                    "execution": {"instructionLimit": 100000, "recursionLimit": 8,
                                  "maxFrameValues": 1024, "maxContainerValues": 4096,
                                  "maxCallArguments": 128, "maxContinuationFrames": 128,
                                  "maxMemoryBytes": 1048576},
                }), encoding="utf-8")
                boot = authoring / "workspace/boot.arp.yaml"
                subprocess.run([sys.executable, export, install, "export-scripted-scene",
                                "--headless-boot", boot, "--script-module", descriptor],
                               env=session.environment, cwd=authoring, check=True, timeout=55)
                package = authoring / "workspace/export-scripted-scene"
                assert "arp.script-component/1" in (package / "scene.yaml").read_text(encoding="utf-8")
                released = authoring / "Standalone Scripted Game"
                released.mkdir()
                shutil.copytree(package, released / package.name)
                shutil.copyfile(boot, released / boot.name)
                shutil.copyfile(boot.parent / "counter.arp", released / "counter.arp")
                shutil.copyfile(example_player, released / "arp_player.exe")
                played = subprocess.run([released / "arp_player.exe", "--run-headless",
                                         (released / boot.name).resolve()], cwd=released, env=environment,
                                        capture_output=True, text=True, encoding="utf-8", timeout=30)
                assert played.returncode == 0 and "scene: Counter Tick" in played.stdout, played
                check_player_performance(skills, released / boot.name, environment)
            except Exception:
                log.seek(0)
                print(log.read())
                raise
            finally:
                session.close()
        checkpoint("script-export")
        tools = (
            ("arp-ui", "arp_ui_control_events_example.exe", ["examples/control_events.arpui"], ["missing.arpui"]),
            ("arp-rendering", "arp_platform_capabilities.exe", [], ["--invalid-option"]),
            ("arp-network", "arp_network_http_server_loopback_smoke.exe", [], None),
        )
        for skill, tool, arguments, invalid in tools:
            package = skills / skill
            executable = package / "tools" / tool
            subprocess.run([executable, *arguments], env=environment, cwd=package, check=True, timeout=30)
            if invalid is not None:
                result = subprocess.run([executable, *invalid], env=environment, cwd=package, timeout=30)
                assert result.returncode != 0, tool
                if skill == "arp-ui":
                    print("ARP-EVIDENCE ui.controls/v1", flush=True)
                elif skill == "arp-rendering":
                    print("ARP-EVIDENCE rhi.capabilities/v1", flush=True)


def check_pickup(install, skills, workspace, environment, output=None):
    repo = runpy.run_path(str(skills / "arp-project-scene/scripts/project_roundtrip.py"))
    authoring = workspace / "standalone publish skill"
    shutil.copytree(skills / "arp-run-debug-publish", authoring)
    skills.rename(skills.with_name("unused installed skills"))
    project = workspace / "Pickup Source"
    release = workspace / "Pickup Release"
    with (workspace / "editor.log").open("w+", encoding="utf-8") as log:
        session = repo["EditorSession"](install, workspace, log, source_writes=True,
                                        environment=environment)
        try:
            session.wait_for_mcp()
            example = authoring / "examples/pickup2d"
            assert (example / "cue.wav").is_file()
            manifest = (example / "project.arp.yaml").read_text(encoding="utf-8")
            empty = manifest.split("scriptModules:", 1)[0] + "scriptModules: []\n"
            session.command("project.create", str(project), empty, "empty")
            session.command("project.close")
            for filename in ("project.arp.yaml", "pickup.arp.yaml", "pickup.arp", "module.json",
                             "window.json"):
                shutil.copyfile(example / filename, project / filename)
            shutil.copyfile(authoring / "examples/window2d/atlas.yaml", project / "atlas.yaml")
            shutil.copytree(example / "hud", project / "hud")
            # A project-owned texture and WAV exercise the same path as user inputs.
            def png_chunk(kind, data):
                return (struct.pack(">I", len(data)) + kind + data
                        + struct.pack(">I", zlib.crc32(kind + data)))

            rows = bytes((0,)) + bytes((38, 224, 175, 255)) * 8 + bytes((255, 170, 44, 255)) * 8
            image = (bytes.fromhex("89504e470d0a1a0a")
                     + png_chunk(b"IHDR", struct.pack(">IIBBBBB", 16, 8, 8, 6, 0, 0, 0))
                     + png_chunk(b"IDAT", zlib.compress(rows * 8)) + png_chunk(b"IEND", b""))
            (project / "atlas.png").write_bytes(image)
            with wave.open(str(project / "cue.wav"), "wb") as sound:
                sound.setparams((1, 2, 48000, 4800, "NONE", "not compressed"))
                sound.writeframes(struct.pack("<4800h", *([
                    4000 if frame % 100 < 50 else -4000 for frame in range(4800)
                ])))
            author = [sys.executable, authoring / "scripts/author_pickup.py", install, project.name]
            subprocess.run(author, cwd=workspace, env=session.environment, check=True, timeout=60)
            session.command("project.close")
            session.command("project.open", str(project))
            session.wait_scene(session.command("scene.load", "saved-pickup.arp.yaml"))
            publish = [sys.executable, authoring / "scripts/export_scene.py", install, "output-scene",
                       "--script-module", project / "module.json", "--window-config",
                       project / "window.json", "--release-dir", release]
            subprocess.run(publish, cwd=workspace, env=session.environment, check=True, timeout=80)
        except Exception:
            log.seek(0)
            print(log.read())
            raise
        finally:
            session.close()
    moved = workspace / "Relocated Pickup"
    shutil.copytree(release, moved)
    shutil.rmtree(project)
    assert not list(moved.rglob("*.wav"))
    system = dict(environment, PATH=str(Path(os.environ["SystemRoot"]) / "System32"))
    play = [moved / "arp_player.exe", "--smoke-window", moved / "boot.arp.yaml"]
    played = subprocess.run(play, cwd=workspace, env=system, capture_output=True,
                            encoding="utf-8", timeout=40)
    assert played.returncode == 0 and "scene=Pickup score 1 audio=played" in played.stdout, played
    assert "frame=12 sprites=8 particles=6 sprite=7396d609-680f-40ab-97a8-78129e7ab718" in played.stdout, played
    assert "hud=inactive glyphs=7" in played.stdout
    assert (moved / "media/NOTICE.txt").is_file() and not list(moved.rglob("font.authoring.yaml"))
    if output:
        shutil.copytree(moved, output)
    bad_boot = moved / "miss.arp.yaml"
    boot = json.loads((moved / "boot.arp.yaml").read_text(encoding="utf-8"))
    window = boot["window"]

    def probe(code, marker):
        bad_boot.write_text(json.dumps(boot), encoding="utf-8")
        result = subprocess.run([*play[:-1], bad_boot], cwd=workspace, env=system,
                                capture_output=True, encoding="utf-8", timeout=40)
        assert result.returncode == code and marker in result.stdout + result.stderr, result

    hud = window["hud"]
    hud["activeText"] = "未"
    probe(1, "GUI-BITMAP-TEXT-GLYPH-MISSING")
    hud["activeText"] = "SCORE 0"
    hud["fontToken"] = "wrong"
    probe(1, "GUI-BITMAP-TEXT-FONT-MISMATCH")
    hud["fontToken"] = "ui.hud"
    sha = hud["sha256"]["font.png"]
    hud["sha256"]["font.png"] = "0" * 64
    probe(1, "PLAYER-WINDOW2D-FONT-FINGERPRINT")
    print("ARP-EVIDENCE renderer.pickup/v1", flush=True)
    hud["sha256"]["font.png"] = sha
    clicks = window["smoke"].pop("clicks")
    window["smoke"]["key"] = "Space"
    probe(0, "scene=Pickup score 1 audio=played")
    window["collectKey"] = "Enter"
    probe(1, "PLAYER-WINDOW2D-SMOKE-EXPECTATION")
    window["smoke"]["key"] = "Enter"
    probe(0, "hud=inactive glyphs=7")
    window["collectKey"] = "Unknown"
    probe(1, "PLAYER-WINDOW2D-COLLECT-KEY")
    del window["smoke"]["key"]
    window["smoke"]["clicks"] = clicks
    window["collectKey"] = "Space"
    window["smoke"]["frames"] = 1
    probe(0, "frame=1 sprites=8 particles=6 sprite=" + window["spriteId"])
    window["smoke"]["frames"] = 40
    probe(0, "frame=40 sprites=2 particles=0 sprite=" + window["spriteId"])
    animation = window.pop("animation")
    burst = window.pop("burst")
    extras = window.pop("extraSprites")
    del window["hud"], window["collectKey"]
    probe(0, "frame=40 sprites=2 particles=0 sprite=none")
    window.update(animation=animation, burst=burst, extraSprites=extras)
    animation["frames"][1]["spriteId"] = animation["resourceId"]
    probe(1, "ARP-2D-ANIMATION-FRAME-INVALID")
    animation["frames"][1]["spriteId"] = extras[0]["resourceId"]
    animation["object"] = "Absent"
    probe(1, "PLAYER-WINDOW2D-ANIMATION-BINDING")
    animation["object"] = "Score bar"
    burst["count"] = window["maxSprites"] + 1
    probe(1, "PLAYER-WINDOW2D-BURST-BUDGET")
    burst["count"] = 6
    burst["spriteId"] = animation["resourceId"]
    probe(1, "PLAYER-WINDOW2D-BURST-BINDING")
    burst["spriteId"] = extras[0]["resourceId"]
    boot["window"]["smoke"]["clicks"] = [{"x": 320, "y": 240}]
    bad_boot.write_text(json.dumps(boot), encoding="utf-8")
    missed = subprocess.run([*play[:-1], bad_boot], cwd=workspace, env=system,
                            capture_output=True, encoding="utf-8", timeout=40)
    assert missed.returncode == 1 and "PLAYER-WINDOW2D-SMOKE-EXPECTATION" in missed.stderr, missed
    atlas = moved / "media/atlas.png"
    atlas.write_bytes(atlas.read_bytes() + b"changed")
    rejected = subprocess.run(play, cwd=workspace, env=system, capture_output=True,
                              encoding="utf-8", timeout=20)
    assert rejected.returncode == 1 and "PLAYER-WINDOW2D-MEDIA-FINGERPRINT" in rejected.stderr


def check_survivors(skills, workspace, environment):
    runner = skills / "arp-run-debug-publish/scripts/survivors_demo.py"
    created = workspace / "editable Copperlight"
    project = workspace / "relocated Copperlight"

    def run(*arguments):
        return subprocess.run([sys.executable, runner, *arguments], cwd=workspace,
                              env=environment, capture_output=True, text=True,
                              encoding="utf-8", errors="replace", timeout=60)

    event = run("create", created)
    assert event.returncode == 0, event.stderr
    created.rename(project)
    before = run("smoke", project)
    assert before.returncode == 0, before.stdout + before.stderr
    for marker in ("scriptExecution: Interpreter", "contentReads: 10", "shaderReads: 6",
                   "shaderIoRetired: true", "renderPath: RenderGraph", "ready: true", "frames: 20"):
        assert marker in before.stdout, before.stdout
    config = project / "assets/game.yaml"
    data = config.read_text(encoding="utf-8")
    assert data.count("playerSpeed: 3.6") == 1, data
    config.write_text(data.replace("playerSpeed: 3.6", "playerSpeed: 4.2"), encoding="utf-8")
    after = run("smoke", project)
    assert after.returncode == 0, after.stdout + after.stderr
    digests = [re.search(r"gameplayConfigSha256: (sha256:[a-f0-9]{64})", result.stdout)[1]
               for result in (before, after)]
    assert digests[0] != digests[1], digests
    shader = project / "shaders/scene_2d_sprites.reflection.yaml"
    shader.rename(shader.with_suffix(".missing"))
    rejected = run("smoke", project)
    assert rejected.returncode == 1 and "ARP-SURVIVORS-SHADER" in rejected.stderr, rejected
    assert "ready: true" not in rejected.stdout, rejected


def check_survivors_publish(install, workspace, environment, output, stress, profile):
    skills = install / "skills"
    repo = runpy.run_path(str(skills / "arp-project-scene/scripts/project_roundtrip.py"))
    isolated = workspace / "independent publish"
    shutil.copytree(skills / "arp-run-debug-publish", isolated)
    skills.rename(skills.with_name("retired skills"))
    runner = isolated / "scripts/survivors_demo.py"
    authoring = workspace / "Copperlight Project"
    release = workspace / "Copperlight Release"
    variant = workspace / "Wave Five"
    sound_release = workspace / "New Menu Cue"
    cooked = workspace / "expected menu.arpaudio"
    with (workspace / "survivors-editor.log").open("w+", encoding="utf-8") as log:
        editor = repo["EditorSession"](install, workspace, log, environment=environment, source_writes=True)
        try:
            editor.wait_for_mcp()
            subprocess.run([sys.executable, runner, "create-project", authoring,
                            "--arp-root", install], env=editor.environment, cwd=workspace,
                           check=True, timeout=50)
            editor.command("project.close")
            editor.command("project.open", str(authoring))
            editor.wait_scene(editor.command("scene.load", "copperlight.arp.yaml"))
            entries = editor.command("scene.hierarchy.get")["sceneHierarchy"]["entries"]
            camera = next(item for item in entries if item["name"] == "Camera2D")
            editor.command("scene.rename", str(camera["objectId"]), "Copperlight View")
            editor.wait_scene(editor.command("scene.save", "copperlight.arp.yaml"))
            publish = [sys.executable, runner, "publish", authoring, "--arp-root", install, "--output"]
            subprocess.run([*publish, release], env=editor.environment, cwd=workspace, check=True, timeout=100)
            config = authoring / "assets/game.yaml"
            data = config.read_text(encoding="utf-8")
            assert data.count("spawnPerSecond: 3") == 1
            config.write_text(data.replace("spawnPerSecond: 3", "spawnPerSecond: 5"), encoding="utf-8")
            subprocess.run([*publish, variant], env=editor.environment, cwd=workspace, check=True, timeout=100)
            if not profile and not stress:
                audio = isolated / "tools/arp_audio_preview.exe"
                rejected = subprocess.run([audio, "wav", config], cwd=workspace, env=environment,
                                          capture_output=True, timeout=20)
                assert rejected.returncode and b"ARP-AUDIO-PREVIEW-DECODE" in rejected.stderr, rejected
                menu = authoring / "assets/menu.wav"
                shutil.copyfile(authoring / "assets/upgrade.wav", menu)
                subprocess.run([audio, "wav", menu, "--cook", cooked], cwd=workspace, env=environment,
                               check=True, timeout=20)
                subprocess.run([*publish, sound_release], env=editor.environment, cwd=workspace,
                               check=True, timeout=100)
        finally:
            editor.close()
    moved = workspace / "Moved Copperlight"
    release.rename(moved)
    shutil.rmtree(authoring)

    def wave(folder, expected):
        return subprocess.run([sys.executable, runner, "smoke", folder, "--expect-wave", str(expected)],
                              cwd=workspace, env=environment, capture_output=True, text=True,
                              encoding="utf-8", timeout=55)

    original, changed, stale = wave(moved, 3), wave(variant, 5), wave(moved, 5)
    assert original.returncode == changed.returncode == 0, (original, changed)
    before, after = json.loads(original.stdout), json.loads(changed.stdout)
    assert before["type"] == after["type"] == "arp.copperlight-wave/1"
    assert (before["enemies"], after["enemies"]) == (3, 5)
    assert before["gameplayConfigSha256"] != after["gameplayConfigSha256"]
    assert before["gameplayScriptSha256"] == after["gameplayScriptSha256"]
    assert stale.returncode == 1 and "ARP-SURVIVORS-WAVE-MISMATCH expected=5 actual=3" in stale.stderr
    assert not any((path / "user-data").exists() for path in (moved, variant))
    print("ARP-EVIDENCE copperlight-wave/v1", flush=True)
    if not profile and not stress:
        expected = hashlib.sha256(cooked.read_bytes()).hexdigest()
        relative = "assets/menu.arpaudio"
        assert hashlib.sha256((variant / "bundle" / relative).read_bytes()).hexdigest() != expected
        bundle = sound_release / "bundle"
        entries = json.loads((bundle / "asset-sources.json").read_text(encoding="utf-8"))["files"]
        assert [entry["sha256"] for entry in entries if entry["path"] == relative] == [expected]
        assert (bundle / relative).read_bytes() == cooked.read_bytes()
        assert not list(bundle.rglob("*.wav"))
        replay = wave(sound_release, 5)
        assert replay.returncode == 0 and json.loads(replay.stdout) == after, replay
        print("ARP-EVIDENCE copperlight-menu/v1", flush=True)
    assert not list(moved.rglob("*.wav")) and len(list(moved.rglob("*.arpaudio"))) == 4
    play = [moved / "arp_survivors.exe", "--asset-bundle", moved / "bundle", "--hidden", "--mute",
            "--autoplay", "--seed", "42", "--save-dir", workspace / "verified user data"]

    def run(*options):
        return subprocess.run([*play, *options], env=environment, cwd=workspace, capture_output=True,
                              text=True, encoding="utf-8", errors="replace", timeout=55)

    verified = run("--fixed-step", "--frames", "20")
    assert verified.returncode == 0, verified.stdout + verified.stderr
    for marker in ("authoredScene:", "authoredSceneObjects: 1", "gameplaySource: SealedBundle",
                   "contentSource: SealedBundle", "shaderSource: SealedBundle", "ready: true"):
        assert marker in verified.stdout, verified.stdout
    assert b"Copperlight View" in (moved / "bundle/scene/scene.yaml").read_bytes()
    if output:
        shutil.copytree(moved, output)
    if profile:
        check_survivors_profile(run, runner, workspace, environment, moved, output)
        return
    if stress:
        report = workspace / "stress.json"
        result = subprocess.run([sys.executable, runner, "stress", moved, "--output", report],
                                cwd=workspace, env=environment, timeout=360)
        assert report.is_file(), result
        receipt = json.loads(report.read_text(encoding="utf-8"))
        assert receipt["type"] == "arp.copperlight-stress/3"
        assert receipt["threadCyclesPerVisit"]["fixedSceneWork"] > 0
        for key, path in (("hostSha256", moved / "arp_survivors.exe"),
                          ("manifestSha256", moved / "bundle/asset-sources.json")):
            assert receipt[key] == hashlib.sha256(path.read_bytes()).hexdigest()
        assert result.returncode == 0 and receipt["passed"] is True, receipt
        print("ARP-EVIDENCE copperlight-stress/v3", flush=True)
    atlas = moved / "bundle/assets/dungeon.png"
    image = atlas.read_bytes()
    atlas.write_bytes(image + b"changed")
    rejected = run("--fixed-step", "--frames", "20")
    assert rejected.returncode == 1 and "ARP-ASSET-SOURCES-FINGERPRINT assets/dungeon.png" in rejected.stderr, rejected
    atlas.write_bytes(image)
    shader = moved / "bundle/shaders/scene_2d_sprites.reflection.yaml"
    shader.rename(shader.with_suffix(".missing"))
    missing = run("--fixed-step", "--frames", "20")
    assert missing.returncode == 1 and "ready: true" not in missing.stdout, missing
    assert "ARP-ASSET-SOURCES-READ shaders/scene_2d_sprites.reflection.yaml" in missing.stderr, missing
    print("ARP-EVIDENCE copperlight-combat/v1", flush=True)


def check_survivors_profile(run, runner, workspace, environment, moved, output):
    profiled = run("--profile", "--seconds", "8")
    assert profiled.returncode == 0, profiled.stdout + profiled.stderr
    metrics = {}
    for key in ("samples", "gpuSamples", "kills", "physicsBodies", "maxInstances", "maxDraws",
                "corePeakBytes", "gpuAllocatedBytes", "frameP95Ms", "frameP99Ms", "cpuP95Ms", "gpuP95Ms"):
        values = re.findall(rf"^{key}: ([0-9]+(?:\.[0-9]+)?)$", profiled.stdout, re.MULTILINE)
        assert len(values) == 1, (key, profiled.stdout)
        metrics[key] = float(values[0])
    assert all(value > 0 for value in metrics.values()), metrics
    assert metrics["frameP95Ms"] <= metrics["frameP99Ms"], metrics
    stress_contract = runpy.run_path(str(runner))["CombatStress"]
    phases = {key: json.loads(re.search(rf"^{key}: (.+)$", profiled.stdout, re.MULTILINE)[1])
              for key in stress_contract.phases + stress_contract.packet_phases}
    for key in stress_contract.frame_phases + stress_contract.packet_phases:
        phase = phases[key]
        assert phase["visits"] >= metrics["samples"] and phase["totalMs"] > 0, phase
        assert phase["allocations"] >= 0, phase
    visits = set()
    for key in stress_contract.step_phases:
        phase = phases[key]
        assert phase["visits"] > 0 and phase["totalMs"] > 0 and phase["allocations"] >= 0, phase
        visits.add(phase["visits"])
    assert len(visits) == 1, visits
    for key, source in stress_contract.thread_sources.items():
        assert re.findall(rf"^{key}: (.+)$", profiled.stdout, re.MULTILINE) == [source], profiled.stdout
    counters = stress_contract.thread_metrics(phases | stress_contract.thread_sources, 3)
    for key in stress_contract.packet_phases:
        assert phases[key]["visits"] == phases["packetWork"]["visits"]
        metrics[key + "MsPerVisit"] = phases[key]["totalMs"] / phases[key]["visits"]
    metrics["fixedSceneThreadCpuMsPerStep"] = counters["threadCpuMsPerVisit"]["fixedSceneWork"]
    metrics["fixedSceneThreadCyclesPerStep"] = counters["threadCyclesPerVisit"]["fixedSceneWork"]
    print("ARP-COPPERLIGHT-PROFILE", json.dumps(metrics), flush=True)
    timing_file = workspace / "script-time.json"
    subprocess.run([sys.executable, runner, "time-script", moved, "--output", timing_file],
                   cwd=workspace, env=environment, check=True, timeout=90)
    timing = json.loads(timing_file.read_text(encoding="utf-8"))
    assert timing["type"] == "arp.copperlight-vm-timing/2" and "passed" not in timing
    assert timing["shapeCastWork"] == dict(version=1, total=2000 * timing["fixedSceneWork"]["visits"],
                                         minPerStep=2000, maxPerStep=2000)
    assert any(name.endswith("/Projectile.on_fixed_update") for name in timing["entryMsPerStep"])
    assert timing["msPerStep"]["bytecode"] > 0 and timing["msPerStep"]["reflection"] > 0
    assert timing["hostSha256"] == hashlib.sha256((moved / "arp_survivors.exe").read_bytes()).hexdigest()
    assert timing["manifestSha256"] == hashlib.sha256((moved / "bundle/asset-sources.json").read_bytes()).hexdigest()
    print("ARP-EVIDENCE copperlight-vm-timing/v1", flush=True)
    print("ARP-EVIDENCE copperlight-vm-timing/v2", flush=True)
    repeat = workspace / "script-repeat.json"
    delta = workspace / "script-change.json"
    subprocess.run([sys.executable, runner, "time-script", moved, "--output", repeat],
                   cwd=workspace, env=environment, check=True, timeout=90, stdout=subprocess.PIPE)
    compare = [sys.executable, runner, "compare-script", timing_file, "--after", repeat]
    subprocess.run([*compare, "--output", delta], cwd=workspace, env=environment,
                   check=True, timeout=20, stdout=subprocess.PIPE)
    diff = json.loads(delta.read_text(encoding="utf-8"))
    assert diff["type"] == "arp.copperlight-vm-comparison/1" and "passed" not in diff
    assert diff["manifestSha256"] == timing["manifestSha256"]
    assert diff["shapeCastsComparable"]
    assert diff["beforeHostSha256"] == diff["afterHostSha256"] == timing["hostSha256"]
    assert diff["entries"]["arp-fn:survivors/Projectile.on_fixed_update"]["callsPerStep"] == {
        "before": 2000, "after": 2000, "delta": 0}
    projectile = diff["entries"]["arp-fn:survivors/Projectile.on_fixed_update"]
    assert projectile["reflectionCallsPerStep"] == {"before": 4000, "after": 4000, "delta": 0}
    assert projectile["reflectionNsPerCall"]["before"] > 0
    assert projectile["reflectionNsPerCall"]["after"] > 0
    rejected = subprocess.run([*compare[:-1], delta], cwd=workspace, env=environment, timeout=20,
                              capture_output=True, text=True)
    assert rejected.returncode == 1 and "ARP-STRESS-VM-RECEIPT" in rejected.stderr
    print("ARP-EVIDENCE copperlight-vm-comparison/v1", flush=True)
    if output:
        output.with_suffix(".profile.log").write_text(profiled.stdout, encoding="utf-8")


TEXTURE_ID = "b142bd69-8598-4cc5-921d-29745064eb4e"
STREAM_IDS = (TEXTURE_ID, "b142bd69-8598-4cc5-921d-29745064eb4f", "3c1346f6-4836-45b6-b9a1-823295449887")


def cook_texture(skill, workspace, environment):
    source = workspace / "Texture Source.png"
    loose = workspace / "Loose Texture"
    packed = workspace / "Packed Texture"
    shutil.copyfile(skill / "examples/atlas.png", source)
    args = [skill / "tools/arp_texture_cook.exe", source, loose, TEXTURE_ID, "srgb", "alpha"]
    for resource_id in STREAM_IDS[1:]:
        args.extend([source, resource_id, "srgb", "alpha"])
    result = subprocess.check_output(args, cwd=workspace, env=environment, timeout=30)
    assert json.loads(result) == {"count": 3, "type": "TextureResource"}
    inventory = {p.relative_to(loose): p.read_bytes() for p in loose.rglob("*") if p.is_file()}
    assert Path("catalog.arpbin") in inventory
    assert subprocess.check_output(args, cwd=workspace, env=environment, timeout=30) == result
    assert inventory == {p.relative_to(loose): p.read_bytes() for p in loose.rglob("*") if p.is_file()}
    source.unlink()
    subprocess.run([skill / "tools/arp_resource_cook.exe", "--pack", loose, packed],
                   cwd=workspace, env=environment, check=True, timeout=30)
    shutil.rmtree(loose)
    return packed


def verify_match(script, exe, workspace, environment):
    for mode, issue in (("room", None), ("missing", "ARP-NET-HTTP-NOT-FOUND"),
                        ("disconnect", "ARP-NET-HTTP-TRANSPORT"), ("truncated", "ARP-NET-SIZE"),
                        ("other", "ARP-NET-HTTP-MODE")):
        response = subprocess.run([exe, "--http", mode], cwd=workspace, env=environment,
                                  capture_output=True, text=True, timeout=20)
        if issue:
            assert response.returncode == 1 and response.stderr.strip() == issue and not response.stdout, response
        else:
            assert response.returncode == 0 and json.loads(response.stdout) == {
                "revision": 1, "online": 1, "sequence": [0, 0], "x": [25, 75]}, response
    def invoke(command):
        result = subprocess.run(command, cwd=workspace, env=environment, capture_output=True,
                                text=True, timeout=45)
        assert result.returncode == 0, result
        return result.stdout.strip()
    assert invoke([exe, "--check"]) == "ARP-NET-CONTRACT room/v1"
    report = json.loads(invoke([sys.executable, script, "--exe", exe]))
    assert report == {"players": 2, "x": [27, 74], "revision": 9, "online": 0, "hostLoss": True,
                      "sequence": [2, 1], "reconnected": True, "duplicate": "ARP-NET-SEQUENCE"}, report
    traced = json.loads(invoke([sys.executable, script, "--exe", exe, "--trace"]))
    timeline = traced.pop("timeline")
    assert traced == report
    steps = {item.pop("stage"): item for item in timeline}
    assert list(steps) == ["move", "duplicate", "after-rejection", "shared", "disconnected",
                           "rejoined", "stale-after-rejoin", "before-resume", "resumed", "closed", "host-lost"]
    assert steps["duplicate"] == steps["stale-after-rejoin"] == {"rejected": "ARP-NET-SEQUENCE"}
    assert steps["move"] == steps["after-rejection"] and steps["rejoined"] == steps["before-resume"]
    assert (steps["disconnected"]["online"], steps["rejoined"]["online"]) == (2, 3)
    assert steps["resumed"]["sequence"] == [2, 1] and steps["resumed"]["x"] == [27, 74]
    assert steps["host-lost"]["diagnostic"] in ("ARP-NET-DISCONNECTED", "ARP-NET-SEND")
    print(report, flush=True)


def verify_menu(exe, workspace, environment, *, font_skill=None):
    def call(*args, error=None):
        result = subprocess.run([exe, *args], cwd=workspace, env=environment, timeout=30,
                                capture_output=True, text=True)
        if error:
            assert result.returncode == 1 and error in result.stderr, result
        else:
            assert result.returncode == 0, result
            return json.loads(result.stdout)

    normal = call("--score", "73")
    assert normal["score"] == 73 and normal["action"] == "continue" and normal["focus"] == "resume", normal
    assert normal["scale"] == 1 and normal["x"] == normal["y"] == 0, normal
    reset = call("--score", "73", "--next", "--size", "960", "600")
    assert reset["score"] == 0 and reset["action"] == "reset" and reset["focus"] == "restart", reset
    assert reset["scale"] == 1.5 and reset["y"] == 30 and reset["x"] == 0, reset
    assert call("--score", "73", "--click", "100", "416", "--size", "960", "600") == reset
    assert call("--score", "73", "--click", "70", "140") == normal
    for x, y in (("100", "140"), ("223", "140"), ("500", "200")):
        missed = call("--size", "960", "360", "--score", "73", "--click", x, y)
        assert missed["score"] == 73 and missed["action"] == "none", missed
    assert call("--size", "960", "360", "--click", "224", "140")["action"] == "continue"
    call("--click", "640", "140", error="ARP-MENU-CLICK-BOUNDS")
    call("--click", "10", "360", error="ARP-MENU-CLICK-BOUNDS")
    call("--click", "10", "10", "--next", error="ARP-MENU-CLICK-MODE")
    call("--click", "10", "10", "--show", error="ARP-MENU-CLICK-MODE")
    assert normal["quads"] == reset["quads"] + 1 and reset["quads"] > 3
    assert call("--score", "0", "--update-score", "73") == normal
    for camera, x in (("0", 70), ("1", 30)):
        projected = call("--camera-x", camera, "--score", "73")
        assert projected == dict(normal, anchorX=x, anchorY=40), projected
    call("--camera-x", "nan", error="ARP-MENU-CAMERA")
    call("--camera-x", "2", error="ARP-MENU-ANCHOR-BOUNDS")
    assert call("--score", "1", "--update-score", "73", "--next", "--size", "960", "600") == reset
    call("--update-score", "1000000", error="ARP-MENU-SCORE")
    call("--update-score", "1", "--show", error="ARP-MENU-UPDATE-MODE")
    wide = call("--size", "960", "360", "--score", "999999")
    assert wide["scale"] == 1 and wide["x"] == 160 and wide["y"] == 0, wide
    assert wide["quads"] == normal["quads"] + 4
    call("--score", "1000000", error="ARP-MENU-SCORE")
    call("--size", "0", "360", error="ARP-MENU-EXTENT")
    assets = exe.parent / "assets"
    source = assets / "menu.arpui"
    initial = source.read_bytes()
    try:
        assert initial.count(b"x: 64, y: 126") == 1
        source.write_bytes(initial.replace(b"x: 64, y: 126", b"x: 80, y: 126"))
        assert call("--size", "960", "360", "--click", "224", "140")["action"] == "none"
        assert call("--size", "960", "360", "--click", "240", "140")["action"] == "continue"
        for before, after, diagnostic in [
                (b"id: score", b"id: other", "ARP-MENU-BINDING"),
                (b"Score {score}", b"Score 0", "ARP-MENU-SCORE-TEMPLATE"),
                (b"Score {score}", b"Score {score} {score}", "ARP-MENU-SCORE-TEMPLATE"),
                (b"event: reset", b"event: open", "ARP-MENU-ROLE"),
                (b"ui.menu", b"ui.wrong", "GUI-BITMAP-TEXT-FONT-MISMATCH"),
                (b"text: PAUSED", "text: \u754c".encode(), "GUI-BITMAP-TEXT-GLYPH-MISSING")]:
            assert before in initial
            source.write_bytes(initial.replace(before, after, 1))
            call(error=diagnostic)
    finally:
        source.write_bytes(initial)
    image = assets / "font.png"
    missing = image.rename(assets / "font-absent.png")
    try:
        call(error="ARP-MENU-ATLAS")
    finally:
        missing.rename(image)
    if font_skill is not None:
        # The installed UI package was moved here and the SDK removed. A
        # title outside Basic Latin must fail before the new font is bound.
        title = "MEN\u00da"
        source.write_bytes(initial.replace(b"text: PAUSED", b"text: " + title.encode()))
        call("--score", "73", error="GUI-BITMAP-TEXT-GLYPH-MISSING")
        cooked = workspace / "menu font"
        cook = [sys.executable, font_skill / "scripts/rasterize_ui_bitmap_font.py",
                "--source", font_skill / "examples/bitmap-font/DroidSans.ttf", "--output", cooked,
                "--token", "ui.menu", "--size", "24", "--atlas-id", "36236de0-5cd5-42b1-a6e1-9f25554dbcc5",
                "--font-id", "5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee", "--characters"]
        rejected = subprocess.run([*cook, "\u4e2d"], env=environment, cwd=workspace, timeout=30,
                                  capture_output=True)
        assert rejected.returncode and b"UI-BITMAP-FONT-SOURCE-MISSING U+4E2D" in rejected.stderr
        assert not cooked.exists()
        text = title + "Score 0123456789ResumeRestart"
        actual = subprocess.check_output([exe, "--font-characters"], env=environment, cwd=workspace, timeout=30)
        assert actual.decode("utf-8") == text, actual
        # A second trusted menu has a different title. Share the actual font,
        # not an English alphabet or a handwritten list of glyphs.
        second = workspace / "Other menu"
        second.mkdir()
        for path in exe.parent.iterdir():
            if path == exe or path.suffix.lower() == ".dll":
                shutil.copyfile(path, second / path.name)
        (second / "assets").mkdir()
        (second / "assets/menu.arpui").write_bytes(initial)
        combined = [*cook[:6], "--binding", assets / "font.yaml", "--menu-exe", exe, "--text-exe", second / exe.name]
        rejected = subprocess.run([*combined, "--size", "30"], env=environment, cwd=workspace,
                                  capture_output=True, timeout=30)
        assert rejected.returncode == 2 and b"UI-BITMAP-FONT-BINDING" in rejected.stderr and not cooked.exists()
        receipt = json.loads(subprocess.check_output(combined, env=environment, cwd=workspace, timeout=30))
        text += "PAUSED"
        assert receipt["type"] == "arp.ui-font-receipt/1" and receipt["glyphs"] == len(set(text))
        assert (receipt["width"], receipt["height"]) == (768, 96)
        for name in ("font.yaml", "font.atlas.yaml", "font.png"):
            shutil.copyfile(cooked / name, assets / name)
        remove_test_kit(cooked)
        preview = subprocess.check_output([exe.parent / "arp_bitmap_font_check.exe", assets, text],
                                          cwd=workspace, env=environment, timeout=20)
        assert f"glyphs={len(text)} token=ui.menu sizePx=24".encode() in preview, preview
        assert call("--score", "73") == dict(normal, quads=normal["quads"] - 2)
        assert call("--score", "999999")["quads"] == normal["quads"] + 2
        source.write_bytes(initial)
        assert call("--score", "73") == normal
        print("ARP-EVIDENCE ui.font-repertoire/v1", flush=True)


def verify_audio(exe, workspace, environment):
    def run(*args, error=None):
        result = subprocess.run([exe, *args], cwd=workspace, env=environment,
                                capture_output=True, text=True, timeout=20)
        if error:
            assert result.returncode == 1 and error in result.stderr, result
            return
        assert result.returncode == 0, result
        return json.loads(result.stdout)

    base = run()
    assert base["device"] is False and base["active"] == 0 and base["event"] == 1
    assert (base["loopStart"], base["loopEnd"]) == (24000, 120000)
    assert base["left"] == 0 and base["right"] == .03125 and 0 < base["musicPeak"] <= .0625, base
    assert run("--music-volume", "0") == dict(base, musicPeak=0)
    assert run("--master-volume", "0") == dict(base, musicPeak=0, right=0)
    assert run("--sfx-volume", "0") == dict(base, right=0)
    assert run("--ui-volume", "0") == base
    assert run("--event", "2", "--ui-volume", "0") == dict(base, event=2, right=0)
    assert run("--event", "2", "--sfx-volume", "0", "--ui-volume", "1") == dict(
        base, event=2, left=.125, right=.125)
    assert run("--master-volume", "1", "--music-volume", ".25", "--sfx-volume", ".25") == base
    for bus in ("master", "music", "sfx", "ui"):
        run(f"--{bus}-volume", "nan", error="ARP-SOUND-VOLUME")
    assert run("--x", "-2") == dict(base, left=.03125, right=0)
    assert run("--x", "3") == dict(base, left=0, right=0)
    assert run("--event", "2") == dict(base, left=.03125, right=.03125, event=2)
    run("--event", "99", error="ARP-SOUND-EVENT")
    run("--x", "nan", error="ARP-SOUND-POSITION")
    run("--music-volume", "2", error="ARP-SOUND-VOLUME")
    music, cue = (exe.parent / "assets" / name for name in ("music.arpaudio", "cue.arpaudio"))
    original = music.read_bytes()
    try:
        music.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
        run(error="ARP-SOUND-MUSIC")
        music.write_bytes(cue.read_bytes())
        run(error="ARP-SOUND-MUSIC-LOOP")
    finally:
        music.write_bytes(original)


def verify_particles(exe, workspace, environment):
    def run(*args, error=None):
        result = subprocess.run([exe, "--particles", *args], cwd=workspace, env=environment,
                                capture_output=True, text=True, timeout=35)
        if error:
            assert result.returncode == 1 and error in result.stderr, result
            return
        assert result.returncode == 0 and "OWNERS-RETAINED" not in result.stderr, result
        return json.loads(result.stdout.splitlines()[-1])

    expected = {"pass":"Scene2D", "spawned":1, "retired":1, "alive":0, "dropped":0,
                "layer":1, "middleX":.5}
    assert run("1") == expected
    assert run("1", "--world") == dict(expected, middleX=0)
    assert run("1", "--behind") == dict(expected, layer=-1)
    assert run("300") == dict(expected, spawned=256, retired=256, dropped=44)
    run("0", error="ARP-SPRITE-BURST")
    run("1", "--clear", error="ARP-SPRITE-EFFECT-MODE")
    combo = ("--animation", "loop", "--burst-event", "102")
    assert run("1", *combo) == dict(expected, alive=1, retired=0, triggers=1, spriteFrame=0)
    fast = run("2", *combo, "--frame-seconds", "0.03125")
    assert (fast["triggers"], fast["spawned"], fast["alive"]) == (4, 8, 8), fast
    run("1", "--animation", "loop", error="ARP-SPRITE-EFFECT-MODE")
    run("1", "--animation", "once", "--burst-event", "101", error="ARP-SPRITE-BURST-EVENT")
    run("1", *combo, "--event-budget", "1", error="ARP-2D-ANIMATION-EVENT-CAPACITY")
    run("4294967295", *combo, "--frame-seconds", "0.03125", error="ARP-SPRITE-BURST")
    path = exe.parent / "assets/spark.yaml"
    original = path.read_bytes()
    try:
        for data, diagnostic in ((original.replace(b"contractVersion: 1", b"contractVersion: 2"), "ARP-2D-EFFECT-CONTRACT"),
                                 (original.replace(b"lifetimeSeconds: 0.25", b"lifetimeSeconds: 0"), "ARP-2D-EFFECT-PROPERTIES"),
                                 (original + b"\nextra: 0\n", "ARP-2D-EFFECT-YAML")):
            path.write_bytes(data)
            run("1", error=diagnostic)
    finally:
        path.write_bytes(original)


def verify_sequence(exe, workspace, environment):
    def run(*args, diagnostic=None):
        result = subprocess.run([exe, "--animation", *args], cwd=workspace, env=environment,
                                capture_output=True, text=True, timeout=30)
        if diagnostic:
            assert result.returncode == 1 and diagnostic in result.stderr, result
            return
        assert result.returncode == 0 and "OWNERS-RETAINED" not in result.stderr, result
        return json.loads(result.stdout.splitlines()[-1])

    loop = {"pass":"Scene2D", "frames":3, "spriteFrame":0, "frameEvents":2,
            "lastEventId":101, "loops":1, "completed":False, "completionEvents":0}
    assert run("loop") == loop
    right = dict(loop, spriteFrame=1, frameEvents=1, loops=0, lastEventId=102)
    assert run("once") == dict(right, completed=True, completionEvents=1)
    assert run("loop", "--frame-seconds", ".25") == right
    assert run("loop", "--cue-event", "102") == dict(loop, cues=1, firstCueFrame=6000,
                                                     device=False, audioFrames=18000, cuePeak=.25)
    assert run("loop", "--cue-event", "102", "--frame-seconds", ".03125")["cues"] == 4
    for event in ("0", "101", "unknown"):
        run("once", "--cue-event", event, diagnostic="ARP-SPRITE-CUE-EVENT")
    run("loop", "--device", diagnostic="ARP-SPRITE-CUE-MODE")
    run("loop", "--event-budget", "1", diagnostic="ARP-2D-ANIMATION-EVENT-CAPACITY")
    run("once", "--frame-seconds", "0", diagnostic="ARP-2D-ANIMATION-FRAME-INVALID")
    run("unknown", diagnostic="ARP-SPRITE-ANIMATION-MODE")


def verify_sprite(exe, workspace, environment):
    def run(*args, diagnostic=None):
        result = subprocess.run([exe, *args], cwd=workspace, env=environment,
                                capture_output=True, text=True, timeout=30)
        if diagnostic:
            assert result.returncode == 1 and diagnostic in result.stderr, result
            return
        assert result.returncode == 0 and "OWNERS-RETAINED" not in result.stderr, result
        return json.loads(result.stdout.splitlines()[-1])

    original = run()
    assert original == {"pass": "Scene2D", "frames": 3, "draws": 1, "screenX": 320, "screenY": 180}
    assert run("--camera-x", "0.5") == dict(original, screenX=256)
    assert run("--clear") == {**original, "pass": "ProjectClear", "draws": 0}
    run("--camera-x", "nan", diagnostic="ARP-SPRITE-CAMERA")
    for name, error in (("assets/atlas.png", "ARP-SPRITE-ATLAS"),
                        ("shaders/scene_2d_sprites.spv", "ARP-SPRITE-PIPELINE")):
        path = exe.parent / name
        moved = path.rename(path.with_suffix(".omitted"))
        try:
            run(diagnostic=error)
        finally:
            moved.rename(path)
    spirv = exe.parent / "shaders/scene_2d_sprites.spv"
    data = spirv.read_bytes()
    try:
        # Mutate the SPIR-V generator word without changing the entry points or instructions.
        spirv.write_bytes(data[:8] + bytes([data[8] ^ 1]) + data[9:])
        run(diagnostic="ARP-SPRITE-PIPELINE")
    finally:
        spirv.write_bytes(data)


def verify_lighting(exe, workspace, environment):
    def run(*args, error=None):
        result = subprocess.run([exe, *args], cwd=workspace, env=environment,
                                capture_output=True, text=True, timeout=35)
        if error:
            assert result.returncode == 1 and error in result.stderr, result
            return
        assert result.returncode == 0 and "OWNERS-RETAINED" not in result.stderr, result
        return json.loads(result.stdout.splitlines()[-1])

    original = run()
    assert original == {"pass":"BasicForwardLambert", "frames":3, "sections":1, "intensity":.75, "red":1}
    run("--capture-upload", error="ARP-LIT-ARGS")
    run("--capture-upload", "init", "--capture", "second", error="ARP-LIT-ARGS")
    assert run("--intensity", "0") == dict(original, intensity=0)
    assert run("--light-view", "world") == dict(original, visibleLights=1)
    assert run("--light-view", "map") == dict(original, visibleLights=0, intensity=0)
    run("--light-view", "stale", error="ARP-LIT-REVISION")
    run("--light-view", "other", error="ARP-LIT-VIEW")
    run("--light-view", "map", "--shadow", "left", error="ARP-LIT-VIEW-FIXTURE")
    assert run("--red", ".5") == dict(original, red=.5)
    run("--intensity", "nan", error="ARP-LIT-INTENSITY")
    run("--intensity", "1", error="BASIC-FORWARD-LDR-IRRADIANCE-RANGE")
    run("--red", "-1", error="BASIC-FORWARD-MATERIAL-COLOR")
    for mode in ("off", "left", "right"):
        assert run("--shadow", mode) == {"pass":"BasicForwardLambert", "frames":3,
                                        "shadowPasses":int(mode != "off"),
                                        "directionX":-.75 if mode == "right" else .75}
    run("--shadow", "unknown", error="ARP-LIT-SHADOW-MODE")
    post = {"pass":"Fxaa", "frames":3, "shadowPasses":0, "threshold":.125}
    assert run("--fxaa") == post
    assert run("--shadow", "left", "--fxaa", "--fxaa-threshold", ".25") == dict(
        post, shadowPasses=1, threshold=.25)
    for value in ("-.1", "1.1", "nan"):
        run("--fxaa", "--fxaa-threshold", value, error="ARP-LIT-FXAA-THRESHOLD")
    run("--fxaa-threshold", ".25", error="ARP-LIT-FXAA-DISABLED")
    path = exe.parent / "shaders/fxaa.spv"
    omitted = path.rename(path.with_suffix(".omitted"))
    try:
        run("--fxaa", error="ARP-LIT-FXAA-SHADER")
        assert run() == original
    finally:
        omitted.rename(path)
    for name, error in (("assets/shadow.glb", "ARP-LIT-MESH"),
                        ("shaders/basic_shadow_depth.spv", "BASIC-FORWARD-SHADOW-SOURCE"),
                        ("shaders/basic_shadow_lit.spv", "BASIC-FORWARD-SOURCE-IDENTITY")):
        path = exe.parent / name
        omitted = path.rename(path.with_suffix(".omitted"))
        try:
            run("--shadow", "left", error=error)
        finally:
            omitted.rename(path)
    for name, error in (("assets/plant.glb", "ARP-LIT-MESH"), ("assets/atlas.yaml", "ARP-LIT-TEXTURE"),
                        ("shaders/basic_forward.spv", "ARP-LIT-PIPELINE")):
        path = exe.parent / name
        omitted = path.rename(path.with_suffix(".omitted"))
        try:
            run(error=error)
        finally:
            omitted.rename(path)


def verify_controls(exe, workspace, environment):
    def run(mode):
        return json.loads(subprocess.check_output([exe, mode], cwd=workspace, env=environment, timeout=30))

    routed = run("--route")
    assert routed == {"menu": 0, "down": 1, "held": 1, "up": 1}, routed
    result = run("--check")
    assert result == {"walk": 1, "stick": -0.5, "x": 0.1, "y": -0.05, "uiConsumed": True,
                      "contactsAfterCancel": 0, "disconnected": True}, result
    devices = run("--devices")
    assert devices["window"] and devices["slots"] == 4 and 0 <= devices["connected"] <= 4
    assert devices["touchCapacity"] >= 0
    for mode, diagnostic in (("--route-full", "ARP-INPUT-SCENE-QUEUE"),
                             ("--bad-binding", "INPUT-BINDING-KIND"), ("--bad-axis", "INPUT-GAMEPAD-AXIS"),
                             ("--bad-touch", "INPUT-TOUCH-CAPACITY"), ("--bad-routing", "INPUT-CONSUMPTION-COUNT-MISMATCH")):
        rejected = subprocess.run([exe, mode], cwd=workspace, env=environment, capture_output=True,
                                  text=True, timeout=30)
        assert rejected.returncode == 1 and diagnostic in rejected.stderr, rejected
    return devices


def verify_gameplay(exe, workspace, environment):
    path = workspace / "Round Score.yaml"
    def launch(*args, diagnostic=None):
        result = subprocess.run([exe, *args], cwd=workspace, env=environment,
                                capture_output=True, text=True, timeout=20)
        if diagnostic:
            assert result.returncode and diagnostic in result.stderr, result
        else:
            assert result.returncode == 0, result
            return [json.loads(line) for line in result.stdout.splitlines()]

    verified, = launch("--check")
    assert verified == {"starts": 1, "enables": 2, "disables": 2, "destroys": 1,
                        "uiTicks": 2, "liveTimers": 0, "points": 12, "phase": "Cleared"}
    for mode, points in (("deliver", 12), ("replace", 0), ("expired", 0)):
        receipt, = launch("--pending", mode)
        assert receipt == {"delivered": int(bool(points)), "original": points, "replacement": 0}, receipt
    launch("--pending", "full", diagnostic="CORE-POOL-CAPACITY")
    launch("--pending", "unknown", diagnostic="ARP-PENDING-ARGS")
    launch("--resume", path, diagnostic="ARP-FILE-MISSING")
    launch("--continue", path, "5", diagnostic="ARP-FILE-MISSING")
    launch("--save", path, "0", diagnostic="ARP-ROUND-POINTS")
    assert not path.exists()
    for score in (37, 83):
        play, receipt = launch("--save", path, str(score))
        assert play == dict(verified, points=score) and receipt == {"committed": True, "points": score}
        assert launch("--resume", path) == [{"scene": "Results", "points": score}]
    for award in (14, 9902):
        restored, play, receipt = launch("--continue", path, str(award))
        assert restored == {"scene": "Results", "points": score}
        score += award
        assert play == dict(verified, points=score)
        assert receipt == {"committed": True, "points": score}
        assert launch("--resume", path) == [{"scene": "Results", "points": score}]
    assert score == 9999
    original = path.read_bytes()
    launch("--continue", path, "1", diagnostic="ARP-ROUND-TOTAL-LIMIT")
    assert path.read_bytes() == original
    for content, diagnostic in (("type: RoundScore\ncontractVersion: 2\n", "ARP-SAVE-UNSUPPORTED-CONTRACT"),
                                ("type: RoundScore\ncontractVersion: 1\ndestination: Unknown\npoints: 3\n",
                                 "ARP-ROUND-SCORE-INVALID"),
                                ("type: [", "ARP-SAVE-CORRUPT-YAML")):
        path.write_bytes(content.encode())
        launch("--resume", path, diagnostic=diagnostic)
        launch("--save", path, "47", diagnostic=diagnostic)
        launch("--continue", path, "47", diagnostic=diagnostic)
        assert path.read_bytes() == content.encode()


def check_domain_tools(skills, workspace, environment):
    isolated_root = workspace / "independent skill tests"
    isolated_root.mkdir()
    inputs = workspace / "sample inputs"
    inputs.mkdir()
    gameplay = isolated_root / "arp-gameplay"
    shutil.copytree(skills / "arp-gameplay", gameplay)
    verify_gameplay(gameplay / "tools/arp_gameplay_flow.exe", inputs, environment)
    controls = isolated_root / "arp-input"
    shutil.copytree(skills / "arp-input", controls)
    verify_controls(controls / "tools/arp_input_controls.exe", inputs, environment)
    renderer = isolated_root / "arp-rendering"
    shutil.copytree(skills / "arp-rendering", renderer)
    verify_sprite(renderer / "tools/arp_sprite_frame.exe", inputs, environment)

    def call(skill, name, arguments, diagnostic=None):
        package = isolated_root / skill
        if not package.exists():
            shutil.copytree(skills / skill, package)
        assert not list((package / "tools").glob("*.cpp")), package
        result = subprocess.run([package / "tools" / name, *arguments], cwd=package,
                                env=environment, capture_output=True, text=True,
                                encoding="utf-8", errors="replace", timeout=25)
        if diagnostic:
            assert result.returncode != 0 and diagnostic in result.stderr, result
            return
        assert result.returncode == 0, result
        return json.loads(result.stdout.splitlines()[-1] if skill == "arp-3d" else result.stdout)

    resources = "arp-resources"
    call(resources, "arp_texture_cook.exe",
         ["examples/atlas.png", inputs / "Bad", TEXTURE_ID, "guess", "alpha"], "ARP-TEXTURE-METADATA")
    call(resources, "arp_texture_cook.exe",
         ["SKILL.md", inputs / "Bad", TEXTURE_ID, "linear", "opaque"], "ARP-TEXTURE-COOK")
    assert not (inputs / "Bad").exists()
    packed = cook_texture(isolated_root / resources, inputs, environment)
    receipt = call(resources, "arp_cooked_texture.exe", ["--input", packed, TEXTURE_ID])
    assert receipt["width"] == 16 and receipt["height"] == 8 and receipt["rgbaBytes"] == 512
    assert receipt["srgb"] and receipt["alpha"] and receipt["released"] and receipt["version"]
    stream = ["--input", packed, "--stream"]
    result = call(resources, "arp_cooked_texture.exe", [*stream, "2", *STREAM_IDS])
    assert (result["loads"], result["keeps"], result["unloads"], result["peak"]) == (4, 2, 4, 2), result
    assert result["released"] and result["version"] == receipt["version"]
    call(resources, "arp_cooked_texture.exe", [*stream, "1", *STREAM_IDS], "ARP-STREAM-PLAN")
    call(resources, "arp_cooked_texture.exe", [*stream, "0", *STREAM_IDS], "ARP-STREAM-BUDGET")
    call(resources, "arp_cooked_texture.exe", [*stream, "2", *STREAM_IDS[:2], TEXTURE_ID], "ARP-STREAM-DUPLICATE")
    call(resources, "arp_cooked_texture.exe", ["--input", packed, str(uuid.uuid4())],
         "ARP-TEXTURE-NOT-FOUND")
    call(resources, "arp_cooked_texture.exe", ["--input", packed, "broken"], "ARP-TEXTURE-UUID")
    tool_root = isolated_root / resources
    linear = inputs / "Linear"
    call(resources, "arp_texture_cook.exe",
         ["examples/atlas.png", linear, TEXTURE_ID, "linear", "opaque"])
    changed = call(resources, "arp_cooked_texture.exe", ["--input", linear, TEXTURE_ID])
    assert not changed["srgb"] and not changed["alpha"] and changed["version"] != receipt["version"]
    print("ARP-EVIDENCE assets.png/v1", flush=True)
    generic = tool_root / "tools/arp_resource_cook.exe"
    material = inputs / "Material Cook"
    material_delivery = inputs / "Material Delivery"
    for args in (["--package", "examples/minimal-package", material], ["--pack", material, material_delivery]):
        message = subprocess.check_output([generic, *args], cwd=tool_root, env=environment, timeout=30)
        assert b"cooked resources published" in message
    assert (material_delivery / "catalog.arpbin").is_file()
    conflict = subprocess.run([generic, "--pack", material, material_delivery], cwd=tool_root,
                              env=environment, timeout=30, capture_output=True)
    assert conflict.returncode != 0 and b"ARP-DIRECTORY" in conflict.stderr, conflict
    print("ARP-EVIDENCE resource.cook/v1", flush=True)
    atlas = inputs / "My Atlas"
    source = ["examples/sprite-atlas/atlas.yaml", "examples/sprite-atlas/atlas.png"]
    receipt = call("arp-assets", "arp_atlas_import.exe", [*source, atlas])
    assert receipt["slices"] == 2 and receipt["decodedBytes"] == 16 * 8 * 4, receipt
    call("arp-assets", "arp_atlas_import.exe", [*source, atlas], "ARP-ATLAS-OUTPUT")
    invalid = inputs / "Invalid Atlas"
    call("arp-assets", "arp_atlas_import.exe", [source[0], "SKILL.md", invalid], "ARP-ATLAS-REJECTED")
    assert not invalid.exists()
    actual = call("arp-assets", "arp_atlas_import.exe", [atlas / "atlas.yaml", atlas / "atlas.png", inputs / "Reopened"])
    assert actual == receipt
    print("ARP-EVIDENCE assets.atlas/v1", flush=True)
    assert call("arp-3d", "arp_mesh_inspect.exe", ["examples/plant.glb"]) == {
        "vertices": 3, "indices": 3, "identities": 1}
    call("arp-3d", "arp_mesh_inspect.exe", ["SKILL.md"], "ARP-MESH-REJECTED")
    call("arp-3d", "arp_mesh_inspect.exe", ["missing.glb"], "ARP-MESH-SOURCE")
    print("ARP-EVIDENCE 3d.static-glb/v1", flush=True)
    probe = "arp_skinned_sample.exe"
    call("arp-animation", probe, [], "ARP-RIG-ARGS")
    for height in (2, 4, 6):
        rig = inputs / f"Rise {height}.glb"
        author = [sys.executable, isolated_root / "arp-animation/scripts/author_rig.py",
                  rig, "--height", str(height)]
        receipt = json.loads(subprocess.check_output(author, cwd=inputs, env=environment, timeout=30))
        assert receipt["vertices"] == 3 and receipt["clips"] == 1 and receipt["joints"] >= 1
        assert receipt["decodedBytes"] > 0 and receipt["sampleY"] == height / 2
        for seconds in (0, 0.5, 1):
            pose = call("arp-animation", probe, ["--input", rig, "0", "Rise", str(seconds)])
            assert pose["sampleY"] == height * seconds, pose
        call("arp-animation", probe, ["--input", rig, "0", "Absent", "0"], "ARP-RIG-SAMPLE")
        call("arp-animation", probe, ["--input", rig, "1", "Rise", "0"], "ARP-RIG-IMPORT")
        call("arp-animation", probe, ["--input", rig, "0", "Rise", "nan"], "ARP-RIG-ARGS")
        call("arp-3d", "arp_mesh_inspect.exe", ["--scene", rig], "ARP-MESH-REJECTED")
    bad_height = subprocess.run([*author[:-1], "0"], cwd=inputs, env=environment,
                                capture_output=True, timeout=30)
    assert bad_height.returncode and b"ARP-RIG-HEIGHT" in bad_height.stderr, bad_height
    print("ARP-EVIDENCE assets.animation/v1", flush=True)
    print("ARP-EVIDENCE animation.skeleton/v1", flush=True)
    original = inputs / "Rise 2.glb"
    for candidate, outcome, delta in ((original, "unchanged", 0), (inputs / "Rise 6.glb", "committed", 1)):
        pose = call("arp-animation", probe, ["--input", original, "--reload", candidate, "0", "Rise", "0.5"])
        assert pose["reload"] == outcome and pose["generation"] == pose["previousGeneration"] + delta, pose
        assert pose["initialY"] == 1 and pose["sampleY"] == (3 if delta else 1), pose
    model = inputs / "Two Nodes.glb"
    author = [sys.executable, isolated_root / "arp-3d/scripts/author_material.py", model,
              "--metallic", "0.25", "--roughness", "0.75"]
    report = json.loads(subprocess.check_output(author, cwd=inputs, env=environment, timeout=30))
    assert report == call("arp-3d", "arp_mesh_inspect.exe", ["--scene", model])
    assert report["vertices"] == report["indices"] == 6 and report["sections"] == 2
    assert report["materials"] == [{"metallic": 0.25, "roughness": 0.75, "baseColorTexture": 0}]
    assert report["images"] == len(report["textures"]) == 1 and report["textures"][0]["sourceImage"] == 0
    assert uuid.UUID(report["textures"][0]["resourceId"])
    call("arp-3d", "arp_mesh_inspect.exe", [model], "ARP-MESH-REJECTED")
    for command, diagnostic in ((author, b"ARP-PBR-OUTPUT-EXISTS"), (author[:-1] + ["nan"], b"ARP-PBR-FACTOR")):
        failed = subprocess.run(command, cwd=inputs, env=environment, capture_output=True, timeout=30)
        assert failed.returncode and diagnostic in failed.stderr, failed
    print("ARP-EVIDENCE assets.material/v1", flush=True)
    for x, count in [("0", 1), ("2", 0)]:
        assert call("arp-physics", "arp_physics_probe.exe", [x]) == {"overlaps": count, "sweepHits": 1}
    call("arp-physics", "arp_physics_probe.exe", ["nan"], "ARP-PROBE-POSITION")
    assert call("arp-physics", "arp_physics_probe.exe", ["--position", "live"]) == {
        "x": 3, "y": -2, "readAllocations": 0}
    call("arp-physics", "arp_physics_probe.exe", ["--position", "stale"], "ARP-PHYSICS2D-BODY-STALE")
    snapshot = call("arp-physics", "arp_physics_probe.exe", ["--snapshot", "0"])
    peak = snapshot["peakBytes"]
    assert type(peak) is int and peak > 1
    assert snapshot == {"snapshotHits": 1, "nextHits": 0, "peakBytes": peak, "released": True}
    assert call("arp-physics", "arp_physics_probe.exe", ["--snapshot", str(peak)]) == snapshot
    call("arp-physics", "arp_physics_probe.exe", ["--snapshot", str(peak - 1)], "ARP-PROBE-QUOTA")
    call("arp-physics", "arp_physics_probe.exe", ["--snapshot", "-1"], "ARP-PROBE-BYTES")
    buffered = call("arp-physics", "arp_physics_probe.exe", ["--buffer", "0"])
    warm_peak = buffered["peakBytes"]
    assert type(warm_peak) is int and 1 < warm_peak < peak
    assert buffered == dict(snapshot, peakBytes=warm_peak, warmedAllocations=0)
    assert call("arp-physics", "arp_physics_probe.exe", ["--buffer", str(warm_peak)]) == buffered
    call("arp-physics", "arp_physics_probe.exe", ["--buffer", str(warm_peak - 1)], "ARP-PROBE-QUOTA")
    print("ARP-EVIDENCE physics.queries/v1", flush=True)

    audio = call("arp-audio", "arp_audio_preview.exe", ["wav", "examples/pulse.wav"])
    assert audio == {"sampleRate": 48000, "decodedChannels": 2, "frames": 480, "peak": 0.25}, audio
    call("arp-audio", "arp_audio_preview.exe", ["mp3", "examples/pulse.wav"],
         "ARP-AUDIO-PREVIEW-DECODE")
    print("ARP-EVIDENCE audio.cook/v1", flush=True)

    package = call("arp-resources", "arp_package_inspect.exe", [
        "examples/minimal-package", "33c5dcdf-4f06-482a-94eb-26baf7c937fb",
    ])
    assert package["state"] == "Ready" and package["dependencyCount"] == 0, package
    assert package["reloadedGeneration"] > package["initialGeneration"], package
    call("arp-resources", "arp_package_inspect.exe", [
        "examples/minimal-package", "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa",
    ], "ARP-PACKAGE-RESOURCE-NOT-READY")
    print("ARP-EVIDENCE resource.package/v1", flush=True)

    for skill, name, sample, source_text, bad_text, expected, diagnostic in [
        ("arp-vfx", "arp_vfx_preview.exe", "burst.yaml", "burstCount: 8", "burstCount: 17",
         {"spawned": 8, "retired": 8, "alive": 0}, "ARP-VFX-PREVIEW"),
        ("arp-animation", "arp_animation_preview.exe", "translation.yaml", "seconds: 1.0",
         "seconds: 0.0", {"timeSeconds": 0.25, "joint": 0, "translationX": 1},
         "ARP-ANIMATION-PREVIEW"),
    ]:
        assert call(skill, name, [f"examples/{sample}"]) == expected, skill
        document = (skills / skill / "examples" / sample).read_text(encoding="utf-8")
        assert document.count(source_text) == 1, document
        invalid = inputs / sample
        invalid.write_text(document.replace(source_text, bad_text), encoding="utf-8")
        call(skill, name, [invalid], diagnostic)
        if skill == "arp-vfx":
            print("ARP-EVIDENCE renderer.burst/v1", flush=True)
        elif skill == "arp-animation":
            print("ARP-EVIDENCE animation.clip/v1", flush=True)

    for binding, step, expected in [
        ("arrows", "press", (1, True, True, False)),
        ("wasd", "hold", (1, False, True, False)),
        ("wasd", "release", (0, False, False, True)),
        ("arrows", "focus-lost", (0, False, False, True)),
        ("arrows", "consumed", (0, False, False, False)),
    ]:
        state = call("arp-input", "arp_input_preview.exe", [binding, step])
        assert state == dict(zip(("moveX", "pressed", "held", "released"), expected)), state
    call("arp-input", "arp_input_preview.exe", ["gamepad", "press"], "ARP-INPUT-PREVIEW-ARGUMENT")
    print("ARP-EVIDENCE input.action-map/v1", flush=True)

    ui = isolated_root / "arp-ui"
    shutil.copytree(skills / "arp-ui", ui)
    cooked = inputs / "cooked font"
    subprocess.run([sys.executable, ui / "scripts/rasterize_ui_bitmap_font.py",
                    "--source", ui / "examples/bitmap-font/DroidSans.ttf", "--output", cooked,
                    "--token", "ui.hud", "--size", "24",
                    "--atlas-id", "36236de0-5cd5-42b1-a6e1-9f25554dbcc5",
                    "--font-id", "5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee"],
                   cwd=ui, env=environment, check=True, timeout=30)
    relocated = inputs / "relocated font"
    relocated.mkdir()
    for name in ("font.yaml", "font.atlas.yaml", "font.png"):
        shutil.move(cooked / name, relocated / name)
    report = subprocess.run([ui / "tools/arp_bitmap_font_check.exe", relocated, "SCORE 0123"],
                            cwd=ui, env=environment, check=True, capture_output=True, text=True,
                            encoding="utf-8", timeout=20)
    assert "ARP-UI-FONT-READY glyphs=10 token=ui.hud sizePx=24" in report.stdout, report
    call("arp-ui", "arp_bitmap_font_check.exe", [relocated, "SCORE 中"],
         "GUI-BITMAP-TEXT-GLYPH-MISSING")
    font = relocated / "font.yaml"
    original = font.read_text(encoding="utf-8")
    altered, replacements = re.subn(r"(?m)^rgba8Sha256: .*", "rgba8Sha256: '" + "0" * 64 + "'", original)
    assert replacements == 1
    font.write_text(altered, encoding="utf-8")
    call("arp-ui", "arp_bitmap_font_check.exe", [relocated, "SCORE 0123"],
         "UI-BITMAP-FONT-PIXEL-IDENTITY")


def check_player_performance(skills, boot, environment):
    package = boot.parent / "standalone performance skill"
    shutil.copytree(skills / "arp-performance", package)
    command = [sys.executable, package / "scripts/measure_player.py", boot, "--runs", "3"]
    for arguments, code in [([], 0), (["--max-p95-ms", "0.000001"], 1)]:
        result = subprocess.run([*command, *arguments], cwd=package, env=environment,
                                capture_output=True, text=True, encoding="utf-8", timeout=30)
        assert result.returncode == code, result
        report = json.loads(result.stdout)
        assert len(report["samplesMs"]) == 3 and report["p95Ms"] == max(report["samplesMs"]), report
        assert report["metric"] == "playerProcessWallMs" and report["exceeded"] is bool(code), report
        if code:
            assert "ARP-PERF-P95-BUDGET" in result.stderr, result
    print("ARP-EVIDENCE core.startup/v1", flush=True)


def check_player_boot(player, boot, receipt, environment):
    content = boot.read_text(encoding="utf-8")
    digest = re.search(r'manifestSha256: "([0-9a-f]{64})"', content)[1]
    cases = (
        (content, 0, "PLAYER-BOOT-PREFLIGHT-PASSED"),
        (content.replace("contractVersion: 1", "contractVersion: 2"), 1, "PLAYER-BOOT-VERSION"),
        (content.replace(digest, "0" * 64), 1, "PLAYER-BOOT-PACKAGE-FINGERPRINT"),
        (content.replace(receipt["path"], "../outside"), 1, "PLAYER-BOOT-PACKAGE-PATH"),
        (content.replace(receipt["resourceId"], str(uuid.uuid4())), 1, "PLAYER-BOOT-ENTRY-SCENE"),
        (content.replace("HeadlessValidation", "Window"), 1, "PLAYER-BOOT-PROFILE-UNSUPPORTED"),
    )
    for source, expected_code, diagnostic in cases:
        boot.write_text(source, encoding="utf-8")
        result = subprocess.run([player, "--check-boot", boot.resolve()], env=environment,
                                capture_output=True, text=True, encoding="utf-8", timeout=20)
        assert result.returncode == expected_code and diagnostic in result.stdout + result.stderr, result
    boot.write_text(content, encoding="utf-8")
    result = subprocess.run([player, "--run-headless", boot.resolve()], env=environment,
                            capture_output=True, text=True, encoding="utf-8", timeout=20)
    assert result.returncode == 0 and "PLAYER-HEADLESS-VALIDATED ticks=1" in result.stdout, result
    boot.write_text(content.replace("maxObjects: 512", "maxObjects: 0"), encoding="utf-8")
    result = subprocess.run([player, "--run-headless", boot.resolve()], env=environment,
                            capture_output=True, text=True, encoding="utf-8", timeout=20)
    assert result.returncode == 1 and "PLAYER-WORLD-BUDGET" in result.stderr, result
    boot.write_text(content, encoding="utf-8")


def check_editor_player(install, workspace, session_class, environment):
    project = workspace / "Editor Play Project"
    export = project / "Published"
    boot = export / "boot.arp.yaml"
    environment = dict(environment, ARP_PLAYER_EXECUTABLE=str(export / "arp_player.exe"),
                       ARP_PLAYER_BOOT=str(boot))
    log_path = workspace / "editor-play.log"
    with log_path.open("w+", encoding="utf-8") as log:
        session = session_class(install, workspace.resolve(), log, environment=environment)
        try:
            session.wait_for_mcp()
            manifest = """type: arp.project
contractVersion: 1
id: 633f8fb6-e5a5-48c1-941d-8d399021e6d0
name: Editor Play Project
engineContract: arp.scene-asset/2
entryScene: 53d7c757-565d-4cec-9e76-f0e4e3c3fdfe
editorMetadata: null
physics2d: null
execution: Interpreter
scriptModules: []
assetPackages: []
"""
            session.command("project.create", str(project), manifest, "2d")
            subprocess.run([sys.executable,
                            install / "skills/arp-run-debug-publish/scripts/run_scripted_example.py",
                            install, "--window", "--output", export],
                           cwd=workspace, env=environment, check=True, timeout=45)
            initial = (project / "project.arp.yaml").read_bytes()

            def activate(command, marker):
                offset = log_path.stat().st_size
                session.command("activate", command)
                deadline = time.monotonic() + 35
                output = ""
                while time.monotonic() < deadline and session.process.poll() is None:
                    output = log_path.read_bytes()[offset:].decode("utf-8", errors="replace")
                    # Only accept a complete state line from this command. READY-TIMEOUT
                    # and a previous session's READY are not a successful handshake.
                    for line in output.split("\n")[:-1]:
                        state = line.rstrip("\r")
                        if state == marker:
                            return output
                        if state.startswith("EDITOR-PLAYER-"):
                            raise AssertionError(f"expected {marker}, got {state}\n{output}")
                    time.sleep(0.1)
                raise AssertionError(marker + "\n" + output)

            inventory = export / "scripted-scene/manifest.arpkg.yaml"
            published = inventory.read_bytes()
            try:
                inventory.write_bytes(published + b"\n")
                failure = activate("run_play", "EDITOR-PLAYER-EXIT-ERROR 1")
                assert "PLAYER-BOOT-PACKAGE-FINGERPRINT" in failure, failure
            finally:
                inventory.write_bytes(published)
            for _ in range(2):
                activate("run_play", "EDITOR-PLAYER-READY")
                stopped = activate("run_stop", "EDITOR-PLAYER-EXITED 0")
                assert "PLAYER-BOOT-PACKAGE-FINGERPRINT" not in stopped, stopped
            assert (project / "project.arp.yaml").read_bytes() == initial
            print("ARP-EVIDENCE editor-play-repair/v1")
        finally:
            session.close()


def verify_pbr_frame(command, root, env):
    played = subprocess.run(command, cwd=root, env=env, capture_output=True, timeout=35)
    assert played.returncode == 0, played
    receipt = json.loads(played.stdout.splitlines()[-1])
    assert receipt == {"pass": "ScenePbr.Static", "frames": 4, "sections": 2, "textures": 5,
                       "intensity": 0.75}, receipt
    invalid = subprocess.run([*command, "--intensity", "nan"], cwd=root, env=env,
                             capture_output=True, timeout=15)
    assert invalid.returncode == 1 and b"ARP-PBR-INTENSITY" in invalid.stderr, invalid


def make_terrain(skill, root, env):
    source = root / "Ridge Input"
    data = subprocess.check_output([sys.executable, skill / "scripts/author_terrain.py", source],
                                   cwd=root, env=env, timeout=30)
    terrain = json.loads(data)
    assert terrain["samplesPerEdge"] == 33 and terrain["height"] > 0, terrain
    assert not terrain["hasVegetation"] and not terrain["hasSurfaceWeights"], terrain
    return source / "terrain.arpkg", terrain["id"]


def verify_drop(command, terrain_id, root, env):
    args = [*command, "--terrain-id", terrain_id]
    times = []
    for height in (1, 3):
        run = subprocess.run([*args, "--drop", str(height)], capture_output=True, cwd=root, env=env, timeout=30)
        assert run.returncode == 0, run
        report = json.loads(run.stdout.splitlines()[-1])
        assert report["grid"] == 33 and report["contact"] and report["cleared"], report
        # Same centre sample and vertical tolerance as the native terrain collider contract.
        assert abs(report["rayY"] - report["surfaceY"]) < .002 and report["surfaceY"] > 0, report
        assert report["ballY"] < report["surfaceY"] + height, report
        times.append(report["ticks"])
    assert 0 < times[0] < times[1] <= 120, times
    for params, diagnostic in ((["--drop", "nan"], b"ARP-DROP-HEIGHT"),
                               (["--drop", "5"], b"ARP-DROP-HEIGHT"),
                               (["--terrain-id", "missing"], b"ARP-DROP-TERRAIN-ID")):
        run = subprocess.run([*args, *params], capture_output=True, cwd=root, env=env, timeout=15)
        assert run.returncode == 1 and diagnostic in run.stderr, run


def verify_terrain(command, terrain_id, root, env):
    args = [*command, "--terrain-id", terrain_id]
    result = subprocess.run(args, cwd=root, env=env, capture_output=True, timeout=35)
    assert result.returncode == 0, result
    report = json.loads(result.stdout.splitlines()[-1])
    assert report == {"pass": "ScenePbr.Terrain", "frames": 4, "vertices": 1089,
                      "indices": 6144, "textures": 5}, report
    for invalid, expected in (([*args, "--clip", "Wave"], b"ARP-PBR-TERRAIN-PROFILE"),
                              ([*command, "--terrain-id", "dd543b6c-a07c-4ade-a271-8a4f1750f53f"],
                               b"ARP-PBR-TERRAIN-ID")):
        rejected = subprocess.run(invalid, cwd=root, env=env, capture_output=True, timeout=30)
        assert rejected.returncode == 1 and expected in rejected.stderr, rejected


# Change only the GLB JSON chunk; retain the original binary vertex and skin payload.
def revise_glb(source, destination, edit):
    original = source.read_bytes()
    length, = struct.unpack_from("<I", original, 12)
    document = json.loads(original[20:20 + length])
    edit(document)
    chunk = json.dumps(document, separators=(",", ":")).encode()
    chunk += b" " * (-len(chunk) % 4)
    binary = original[20 + length:]
    destination.write_bytes(struct.pack("<4sIII4s", b"glTF", 2, 20 + len(chunk) + len(binary),
                                        len(chunk), b"JSON") + chunk + binary)


def make_character(skill, root, env):
    model = root / "Articulated Wave.glb"
    data = subprocess.check_output([sys.executable, skill / "scripts/author_rig.py",
                                    model, "--character"], cwd=root, env=env, timeout=30)
    rig = json.loads(data)
    assert (rig["vertices"], rig["clips"], rig["joints"]) == (1200, 1, 5), rig
    return model


def verify_character(command, root, env):
    played = subprocess.run([*command, "--clip", "Wave"], cwd=root, env=env, capture_output=True, timeout=35)
    assert played.returncode == 0, played
    report = json.loads(played.stdout.splitlines()[-1])
    assert report == {"frames": 4, "sections": 5, "textures": 5, "intensity": 0.75,
                      "pass": "ScenePbr.Skinned"}, report
    for args, expected in ((["--clip", "Absent"], b"ARP-PBR-CLIP"),
                           (["--clip", "Wave", "--unload-before-publish"], b"SCENE-PBR-WINDOW-SHADER-STALE"),
                           (["--clip", "Wave", "--time", "3"], b"ARP-PBR-TIME"),
                           ([], b"ARP-PBR-MESH")):
        rejected = subprocess.run([*command, *args], cwd=root, env=env, capture_output=True, timeout=30)
        assert rejected.returncode == 1 and expected in rejected.stderr, rejected


def verify_joint_point(exe, root, env, *, reach=False):
    # Wave's shoulder is (0.60, 1.46, 0) in the authored GLB. Import mirrors X.
    args = [exe, "--clip", "Wave"]
    half, middle = (0, -42) if reach else (56, 26)
    for seconds, degrees, length in ((0, -50, 1), (0.5, half, 1), (0.5, half, 0.5),
                                     (1, middle, 1), (2, -50, 1)):
        run = subprocess.run([*args, "--time", str(seconds), "--joint-point", "Arm", str(-length), "0", "0"],
                             cwd=root, env=env, capture_output=True, timeout=35)
        assert run.returncode == 0, run
        report = json.loads(run.stdout.splitlines()[-1])
        assert report["pass"] == "ScenePbr.Skinned" and report["time"] == seconds, report
        angle = math.radians(degrees)
        point = (-0.60 - length * math.cos(angle), 1.46 + length * math.sin(angle), 0)
        assert math.dist(report["modelPoint"], point) < 1e-5, report
        assert report["worldPoint"] == report["modelPoint"], report
    fixed = [*args, "--time", "0.5", "--joint-point", "Arm", "-1", "0", "0.25"]
    arm = math.radians(half)
    x, y, z = -0.60 - math.cos(arm), 1.46 + math.sin(arm), 0.25
    for yaw, size in ((30, 0.8), (-90, 0.5)):
        run = subprocess.run([*fixed, "--place", "0.35", "0.2", "-0.25", str(yaw), str(size)],
                             cwd=root, env=env, capture_output=True, timeout=35)
        assert run.returncode == 0, run
        report = json.loads(run.stdout.splitlines()[-1])
        assert math.dist(report["modelPoint"], (x, y, z)) < 1e-5, report
        c, s = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
        world = (0.35 + size * (c*x + s*z), 0.2 + size*y, -0.25 + size * (c*z - s*x))
        assert math.dist(report["worldPoint"], world) < 1e-5, report
    for invalid in (["0", "0", "0", "0", "0"], ["0", "0", "0", "nan", "1"], ["1", "2"]):
        run = subprocess.run([*fixed, "--place", *invalid], cwd=root, env=env, capture_output=True, timeout=20)
        assert run.returncode == 1 and b"ARP-PBR-PLACEMENT" in run.stderr and b"worldPoint" not in run.stdout, run
    for options, diagnostic in ((["--joint-point", "Arm", "-1", "0", "0"], b"ARP-PBR-JOINT-TIME"),
                                (["--time", "0", "--joint-point", "Absent", "0", "0", "0"], b"ARP-PBR-JOINT-MISSING"),
                                (["--time", "0", "--joint-point", "Arm", "0", "nan", "0"], b"ARP-PBR-JOINT-POINT")):
        run = subprocess.run([*args, *options], cwd=root, env=env, capture_output=True, timeout=30)
        assert run.returncode == 1 and diagnostic in run.stderr and b"modelPoint" not in run.stdout, run


def verify_glb_textures(skill, root, env):
    model = root / "Two Nodes.glb"
    output = subprocess.check_output(
        [sys.executable, skill / "scripts/author_material.py", model,
         "--metallic", "0.25", "--roughness", "0.75"], cwd=root, env=env, timeout=30)
    metadata = json.loads(output)
    inspect = [skill / "tools/arp_mesh_inspect.exe", "--textures", model]
    result = json.loads(subprocess.check_output(inspect, cwd=root, env=env, timeout=30))
    assert result["textures"] == [dict(metadata["textures"][0], width=16, height=8,
                                       rgbaBytes=512, srgb=True)], result
    assert result["materials"] == metadata["materials"]
    pbr = [inspect[0], "--pbr", model]
    rejected = subprocess.run(pbr, cwd=root, env=env, capture_output=True, timeout=30)
    assert rejected.returncode == 1 and not rejected.stdout, rejected
    assert b"SCENE-PBR-TEXTURE-COUNT material=0 missing=normal,metallicRoughness,occlusion,emissive" in rejected.stderr, rejected
    full = root / "Five Slots.glb"
    receipt = json.loads(subprocess.check_output(
        [sys.executable, skill / "scripts/author_material.py", full, "--scene-pbr",
         "--metallic", "0.25", "--roughness", "0.75"], cwd=root, env=env, timeout=30))
    assert receipt == json.loads(subprocess.check_output(pbr[:2] + [full], cwd=root, env=env, timeout=30))
    assert receipt["materialContract"] == "scene_pbr" and receipt["images"] == 5, receipt
    slots = {"baseColor": 0, "normal": 1, "metallicRoughness": 2, "occlusion": 3, "emissive": 4}
    assert receipt["materials"][0]["slots"] == slots
    assert [slot["srgb"] for slot in receipt["textures"]] == [True, False, False, False, True]
    assert all(slot["rgbaBytes"] == 4 for slot in receipt["textures"])
    assert len({slot["resourceId"] for slot in receipt["textures"]}) == 5
    frame = skill / "tools/arp_pbr_frame.exe"
    stale = subprocess.run([frame, "--model", full, "--unload-before-publish"],
                           cwd=root, env=env, capture_output=True, timeout=30)
    assert stale.returncode == 1 and b"SCENE-PBR-WINDOW-SHADER-STALE" in stale.stderr, stale
    package, terrain_id = make_terrain(skill, root, env)
    verify_terrain([frame, "--model", full, "--terrain", package], terrain_id, root, env)
    print("ARP-EVIDENCE terrain-frame/v1", flush=True)
    character = make_character(skill, root, env)
    check_rig = [inspect[0], "--pbr-rig", "0", character]
    rig = json.loads(subprocess.check_output(check_rig, cwd=root, env=env, timeout=30))
    assert rig["materialContract"] == "scene_pbr_skinned" and rig["sections"] == 5
    assert len(rig["materials"]) == 5 and all(m["slots"] == slots for m in rig["materials"])
    assert [t["srgb"] for t in rig["textures"]] == [True, False, False, False, True]


    variant = root / "Material variant.glb"
    revise_glb(character, variant, lambda doc: doc["materials"][4].pop("occlusionTexture"))
    rejected = subprocess.run([*check_rig[:-1], variant], cwd=root, env=env, capture_output=True, timeout=30)
    assert rejected.returncode == 1 and not rejected.stdout, rejected
    assert b"SCENE-PBR-TEXTURE-COUNT material=4 missing=occlusion" in rejected.stderr, rejected

    def swap_sources(document):
        textures = document["textures"]
        textures[0], textures[1] = textures[1], textures[0]
        for material in document["materials"]:
            material["pbrMetallicRoughness"]["baseColorTexture"]["index"] = 1
            material["normalTexture"]["index"] = 0

    revise_glb(character, variant, swap_sources)
    reordered = json.loads(subprocess.check_output([*check_rig[:-1], variant], cwd=root, env=env, timeout=30))
    assert all(m["slots"] == dict(slots, baseColor=1, normal=0) for m in reordered["materials"])
    assert [(t["sourceImage"], t["srgb"]) for t in reordered["textures"][:2]] == [(1, False), (0, True)]
    print("ARP-EVIDENCE 3d.materials-preflight/v1", flush=True)
    verify_character([frame, "--model", character], root, env)
    print("ARP-EVIDENCE character-frame/v1", flush=True)
    verify_pbr_frame([frame, "--model", full], root, env)
    partial = subprocess.run([frame, "--model", model], cwd=root, env=env,
                             capture_output=True, timeout=30)
    assert partial.returncode == 1 and b"SCENE-PBR-TEXTURE-COUNT" in partial.stderr, partial
    print("ARP-EVIDENCE pbr-frame/v1", flush=True)
    (skill / "tools/shaders/scene_pbr.spv").rename(root / "omitted.spv")
    missing = subprocess.run(pbr[:2] + [full], cwd=root, env=env, capture_output=True, timeout=30)
    assert missing.returncode == 1 and b"ARP-PBR-SHADER" in missing.stderr, missing
    print("ARP-EVIDENCE glb-pbr-material/v1", flush=True)
    for failure in ("COLORSPACE-CONFLICT", "DECODE-FAILED"):
        if failure == "COLORSPACE-CONFLICT":
            revise_glb(model, variant, lambda doc: doc["materials"][0].update(normalTexture={"index": 0}))
        else:
            revise_glb(model, variant, lambda doc: doc["images"][0].update(uri="data:image/png;base64,AQIDBA=="))
        rejected = subprocess.run([*inspect[:-1], variant], cwd=root, env=env, capture_output=True, timeout=30)
        assert rejected.returncode == 1 and not rejected.stdout and (
            "ARP-EDITOR-VIEWPORT-TEXTURE-" + failure).encode() in rejected.stderr, rejected
    print("ARP-EVIDENCE glb-textures/v1", flush=True)


def verify_sprite_profile(skill, root, env, host=None):
    command = [sys.executable, skill / "scripts/profile_sprites.py", "--frames", "30",
               "--instances", "1024", "--max-draws", "1"]
    if host:
        command.extend(["--host", host])
    measured = subprocess.run(command, cwd=root, env=env, capture_output=True, timeout=60)
    assert measured.returncode == 0, measured
    report = json.loads(measured.stdout)
    assert not report["exceeded"] and report["delta"]["maxDraws"] == 0, report
    assert report["before"]["maxDraws"] == report["after"]["maxDraws"] == 1, report
    limited = subprocess.run([*command, "--max-core-bytes", "1", "--max-gpu-bytes", "1"],
                             cwd=root, env=env, capture_output=True, timeout=60)
    assert limited.returncode == 1 and b"ARP-PERF-BUDGET" in limited.stderr, limited
    assert set(json.loads(limited.stdout)["exceeded"]) == {"corePeakBytes", "gpuPeakBytes"}
    for bad, marker in ((["--instances", "1025"], b"ARP-PERF-INSTANCES"),
                        (["--profile", "1"], b"ARP-PERF-FRAMES"),
                        (["--profile", "30"], b"ARP-PERF-WORKLOAD")):
        result = subprocess.run([host or skill / "tools/arp_sprite_frame.exe", *bad], cwd=root,
                                env=env, capture_output=True, timeout=10)
        assert result.returncode == 1 and marker in result.stderr, result


def verify_hotspots(skill, root, env, nm):
    executable = skill / "tools/arp_sprite_frame.exe"
    output = root / "native sample"
    command = [sys.executable, skill / "scripts/profile_native_windows.py", "--nm", nm,
               "--output", output, "--", executable, "--instances", "1024", "--profile", "120"]
    measured = subprocess.run(command, cwd=executable.parent, env=env, capture_output=True, timeout=80)
    assert measured.returncode == 0, measured
    report = json.loads((output / "profile.json").read_text(encoding="utf-8"))
    assert report["type"] == "arp.native-hotspots/1" and report["exit_code"] == 0
    assert report["imageSha256"] == hashlib.sha256(executable.read_bytes()).hexdigest()
    assert json.loads((output / "stdout.txt").read_bytes().splitlines()[-1])["samples"] == 120
    primary = report["primary_thread_id"]
    active = {entry["thread_id"] for entry in report["raw"]}
    cycles = report["thread_cycles"]
    assert cycles[str(primary)] == max(cycles[str(t)] for t in active) > 0
    assert sum(item["samples"] for item in report["hotspots"]) == report["total_samples"] > 0
    assert sum(item["samples"] for item in report["raw"] if item["thread_id"] == primary) == report["total_samples"]
    for invalid, marker in ((command, b"ARP-PERF-OUTPUT"),
                            ([*command[:7], skill / "SKILL.md"], b"ARP-PERF-PE")):
        bad = subprocess.run(invalid, cwd=root, env=env, capture_output=True, timeout=30)
        assert bad.returncode == 1 and marker in bad.stderr, bad
    assert json.loads((output / "profile.json").read_text(encoding="utf-8")) == report
    print("ARP-NATIVE-SAMPLES", report["total_samples"], flush=True)
    print("ARP-EVIDENCE native-hotspots/v1", flush=True)


def verify_frame_atlas(skill, root, env):
    import yaml
    from PIL import Image

    source = root / "Artist frames"
    shutil.copytree(skill / "examples/sprite-atlas", source)
    manifest = source / "frames.json"
    document = json.loads(manifest.read_text(encoding="utf-8"))

    def author(output, error=None):
        result = subprocess.run([sys.executable, skill / "scripts/author_atlas.py", manifest, output],
                                cwd=root, env=env, capture_output=True, timeout=45)
        if error:
            assert result.returncode and error.encode() in result.stderr, result
        else:
            assert not result.returncode, result
            return json.loads(result.stdout)

    def verify(output, size, origins):
        receipt = author(output)
        assert receipt == {"resourceId": document["resourceId"], "slices": 4, "decodedBytes": size[0] * size[1] * 4}
        meta = yaml.safe_load((output / "atlas.yaml").read_text(encoding="utf-8"))
        assert (meta["width"], meta["height"]) == size and len(meta["slices"]) == 4
        with Image.open(output / "atlas.png") as atlas:
            assert atlas.size == size and atlas.mode == "RGBA"
            for frame, actual, (x, y) in zip(document["frames"], meta["slices"], origins):
                with Image.open(source / frame["file"]) as image:
                    assert actual == dict(name=frame["name"], x=x, y=y, width=image.width, height=image.height,
                                          pivotX=frame["pivot"][0], pivotY=frame["pivot"][1],
                                          pixelsPerUnit=frame["pixelsPerUnit"])
                    assert atlas.crop((x, y, x + image.width, y + image.height)).tobytes() == image.tobytes()
            assert atlas.getpixel((size[0] - 1, size[1] - 1)) == (0, 0, 0, 0)

    output = root / "New atlas"
    verify(output, (88, 60), [(0, 0), (44, 0), (0, 30), (44, 30)])
    original = (output / "atlas.png").read_bytes()
    author(output, "ARP-ATLAS-OUTPUT")
    assert (output / "atlas.png").read_bytes() == original
    document["columns"] = 3
    document["frames"][0].update(pivot=[0, 1], pixelsPerUnit=2)
    manifest.write_text(json.dumps(document), encoding="utf-8")
    verify(root / "Reflow", (132, 53), [(0, 0), (44, 0), (88, 0), (0, 30)])
    rejected = root / "Rejected"
    frame = source / "ship0.png"
    frame.rename(source / "saved.png")
    author(rejected, "ARP-FRAMES-FILE")
    assert not rejected.exists()
    Image.new("RGB", (4, 4)).save(frame)
    author(rejected, "ARP-FRAMES-RGBA8")
    assert not rejected.exists()
    print("ARP-EVIDENCE assets.frame-atlas/v1", flush=True)


def runtime_skill(args):
    with tempfile.TemporaryDirectory(prefix="ARP isolated runtime ") as folder:
        root = Path(folder)
        stage = root / "install"
        subprocess.run([args.cmake, "--install", args.build, "--component", "GameDevelopment",
                        "--prefix", stage], check=True, stdout=subprocess.DEVNULL, timeout=150)
        skill = root / "relocated package"
        shutil.copytree(stage / "skills" / ("arp-" + args.runtime_skill), skill)
        remove_test_kit(stage)
        env = dict(os.environ, PATH=str(Path(os.environ["SystemRoot"]) / "System32"))
        for key in ("VULKAN_SDK", "SLANG_PATH", "PYTHONPATH"):
            env.pop(key, None)
        if args.runtime_skill == "assets":
            verify_frame_atlas(skill, root, env)
            return
        if args.runtime_skill == "3d":
            verify_glb_textures(skill, root, env)
            return
        if args.runtime_skill == "performance":
            verify_sprite_profile(skill, root, env)
            print("ARP-EVIDENCE sprite-profile/v1", flush=True)
            verify_hotspots(skill, root, env, args.nm)
            return
        if args.runtime_skill == "physics":
            package, terrain_id = make_terrain(skill, root, env)
            verify_drop([skill / "tools/arp_terrain_drop.exe", "--terrain", package], terrain_id, root, env)
            print("ARP-EVIDENCE physics3d-tool/v1", flush=True)
            return
        if args.runtime_skill == "network":
            subprocess.run([skill / "tools/arp_network_http_server_loopback_smoke.exe"],
                           cwd=root, env=env, check=True, timeout=20)
            routes = subprocess.check_output(
                [sys.executable, skill / "scripts/http_routes.py", skill / "tools/arp_http_server_example.exe"],
                cwd=root, env=env, timeout=15)
            assert json.loads(routes) == {"statuses": [200, 200, 200, 404, 405]}
            print("ARP-EVIDENCE network-http/v1", flush=True)
            verify_match(skill / "scripts/match.py", skill / "tools/arp_room_sync.exe", root, env)
            return
        if args.runtime_skill == "ui":
            verify_menu(skill / "tools/arp_ui_menu.exe", root, env, font_skill=skill)
            return
        if args.runtime_skill == "audio":
            preview = skill / "tools/arp_audio_preview.exe"
            source = root / "music source.wav"
            manifest = json.loads(subprocess.check_output(
                [sys.executable, skill / "scripts/author_music.py", source], cwd=root, env=env))
            assert manifest == {"sampleRate":48000, "loopStart":24000, "loopEnd":120000}
            output = root / "cooked music.arpaudio"
            cook = [preview, "wav", source, "--cook", output, "--loop"]
            for args_pair in (("0", "0"), ("10", "1"), ("0", "120001"), ("-1", "2")):
                error = subprocess.run([*cook, *args_pair], cwd=root, env=env, capture_output=True, timeout=20)
                assert error.returncode and b"ARP-AUDIO-COOK-LOOP" in error.stderr and not output.exists()
            subprocess.run([*cook, "24000", "120000"], cwd=root, env=env, check=True, timeout=20)
            assert output.read_bytes() == (skill / "tools/assets/music.arpaudio").read_bytes()
            verify_audio(skill / "tools/arp_audio_mix.exe", root, env)
            return
        verify = {"animation": verify_sequence, "vfx": verify_particles}[args.runtime_skill]
        verify(skill / "tools/arp_sprite_frame.exe", root, env)


def project_shader(args):
    with tempfile.TemporaryDirectory(prefix="ARP Slang project ") as folder:
        root = Path(folder)
        stage, skill = root / "install", root / "rendering only"
        subprocess.run([args.cmake, "--install", args.build, "--component", "GameDevelopment",
                        "--prefix", stage], check=True, stdout=subprocess.DEVNULL, timeout=150)
        shutil.copytree(stage / "skills/arp-rendering", skill)
        tool = skill / "scripts/shader.py"
        shader_set = runpy.run_path(str(tool))["ShaderSet"]
        manifests = list(stage.rglob("*.artifact-set.yaml"))
        assert len(manifests) >= 8
        for path in manifests:
            shader_set(path).report()
        remove_test_kit(stage)
        env = dict(os.environ, PATH=str(Path(os.environ["SystemRoot"]) / "System32"))
        for key in ("VULKAN_SDK", "SLANG_PATH", "PYTHONPATH"):
            env.pop(key, None)
        verify_lighting(skill / "tools/arp_lit_frame.exe", root, env)
        author = [sys.executable, skill / "scripts/author_shadow.py", root / "raised.glb", "--height"]
        assert subprocess.check_output([*author, "0.5"], cwd=root, env=env)
        assert (root / "raised.glb").read_bytes() == (skill / "tools/assets/shadow.glb").read_bytes()
        bad = subprocess.run([*author, "0"], cwd=root, env=env, capture_output=True)
        assert bad.returncode and b"ARP-SHADOW-HEIGHT" in bad.stderr, bad

        def execute(*command, error=None):
            proc = subprocess.run([sys.executable, "-B", tool, *command], cwd=root, env=env,
                                  capture_output=True, timeout=60)
            if error:
                assert proc.returncode == 1 and error.encode() in proc.stderr, proc
                return
            assert proc.returncode == 0, proc
            return json.loads(proc.stdout)

        shaders = skill / "tools/shaders"
        source = root / "scene_2d_sprites.slang"
        original = (shaders / source.name).read_bytes()
        assert original.count(b"sampled.rgb*sampled.a") == 1
        source.write_bytes(original.replace(b"sampled.rgb*sampled.a", b"sampled.bgr*sampled.a"))
        output = root / "custom shader set"
        command = ["compile", source, output, "--sdk", args.shader_sdk, "--profile", "graphics"]
        report = execute(*command)
        assert report["module"] == "Scene2DSprites"
        assert report["sourceSha256"] == hashlib.sha256(source.read_bytes()).hexdigest()
        assert [e["name"] for e in report["entries"]] == ["vertexMain", "fragmentMain"]
        assert {b["name"] for b in report["bindings"]} == {"SpriteAtlas", "SpriteSampler"}
        assert set(report["targets"]) == {"spirv", "metal", "wgsl"}
        execute(*command, error="ARP-SHADER-OUTPUT-EXISTS")
        source.unlink()
        assert (output / "scene_2d_sprites.spv").read_bytes() != (shaders / "scene_2d_sprites.spv").read_bytes()
        remove_test_kit(shaders)
        output.rename(shaders)
        manifest = shaders / "scene_2d_sprites.artifact-set.yaml"
        assert execute("verify", manifest) == report
        verify_sprite(skill / "tools/arp_sprite_frame.exe", root, env)
        (shaders / "scene_2d_sprites.wgsl").write_bytes(b"altered")
        execute("verify", manifest, error="ARP-SHADER-HASH wgsl")
        source.write_bytes(b"[shader(")
        execute(*command, error="ARP-SHADER-COMPILE")
        assert not output.exists()
        compute = root / "WriteIndex.slang"
        compute.write_text('[[vk::binding(0, 0)]] RWStructuredBuffer<uint> Output;\n'
                           '[shader("compute")] [numthreads(1,1,1)]\n'
                           'void computeMain(uint3 id : SV_DispatchThreadID) { Output[id.x] = id.x; }\n',
                           encoding="utf-8")
        report = execute("compile", compute, output, "--sdk", args.shader_sdk, "--profile", "compute")
        assert report["module"] == "WriteIndex" and [e["name"] for e in report["entries"]] == ["computeMain"]
        assert report == execute("verify", output / "WriteIndex.artifact-set.yaml")
        print("ARP-EVIDENCE project-shader/v1", flush=True)


def diagnostic_smoke(args):
    with tempfile.TemporaryDirectory(prefix="ARP diagnostics ") as folder:
        root = Path(folder)
        stage = root / "Installed Kit"
        subprocess.run([args.cmake, "--install", args.build, "--component", "GameDevelopment",
                        "--prefix", stage], check=True, stdout=subprocess.DEVNULL, timeout=150)
        skill = root / "publish only"
        gameplay = root / "gameplay only"
        sdk = root / "SDK"
        native = root / "native only"
        for name, destination in (("arp-run-debug-publish", skill), ("arp-gameplay", gameplay),
                                  ("arp-native-sdk", native)):
            shutil.copytree(stage / "skills" / name, destination)
        shutil.copytree(stage, sdk, ignore=shutil.ignore_patterns("skills"))
        remove_test_kit(stage)
        system = Path(os.environ["SystemRoot"]) / "System32"
        env = dict(os.environ, PATH=os.pathsep.join((str(args.compiler.parent), str(system))))
        for key in ("CMAKE_PREFIX_PATH", "ArpGame_DIR", "CPLUS_INCLUDE_PATH", "CPATH", "LIBRARY_PATH",
                    "PYTHONPATH", "VULKAN_SDK"):
            env.pop(key, None)
        clean = dict(env, PATH=str(system))
        unsupported = subprocess.run([gameplay / "tools/arp_check_mixed.exe",
                                      native / "examples/project/mixed2d.arp", "--describe"],
                                     cwd=root, env=clean, capture_output=True, timeout=20)
        assert unsupported.returncode == 1 and b"ARP-GAME-SCRIPT-BUILD" in unsupported.stderr, unsupported
        project = root / "Mixed project"
        lesson = subprocess.check_output([sys.executable, native / "scripts/project.py", sdk, project,
                                          "--profile", "mixed", "--lesson", "setup", "--cmake", args.cmake,
                                          "--compiler", args.compiler, "--ninja", args.ninja],
                                         cwd=root, env=env, timeout=150)
        assert json.loads(lesson.splitlines()[-1]) == {
            "lesson": "mixed-setup/1", "system": "Windows", "status": "passed"}
        assert (project / "before.arp").read_bytes() == (native / "examples/project/logic.arp").read_bytes()
        changed = subprocess.check_output([project / "updated/MyGame.exe", "--setup"], cwd=root, env=clean, timeout=20)
        assert b"ARP-GAME-READY mixed value=73 objects=2" in changed
        print("ARP-EVIDENCE Windows-mixed-setup/v1", flush=True)
        check = gameplay / "tools/arp_check_mixed.exe"
        original_host = project / "release/MyGame.exe"
        def describe(*arguments):
            data = json.loads(subprocess.check_output([*arguments, "--describe"], cwd=root, env=clean, timeout=20))
            assert data["type"] == "arp.mixed-entries/1" and data["module"] == "logic", data
            assert data["sceneContract"] and data["sourceSha256"], data
            return data
        script = gameplay / "examples/logic.arp"
        before = describe(check, script)
        assert before == describe(original_host)
        usage = [sys.executable, gameplay / "scripts/api.py", "usage"]
        def inspect_usage(*args, report=None, error=None):
            proc = subprocess.run([*usage, *args], cwd=root, env=clean, timeout=30,
                                  input=json.dumps(report).encode() if report else None, capture_output=True)
            assert proc.returncode == (1 if error else 0), proc
            result = json.loads(proc.stdout)
            if error:
                assert result["diagnostic"] == error, result
            return result
        projected = inspect_usage("--script", script)
        assert projected == inspect_usage("--report", "-", report=before)
        assert projected["registeredModules"] == projected["imports"] == ["arp_scene"]
        assert [(site["symbol"], site["line"], len(site["parameters"])) for site in
                projected["sceneReferences"]] == [("arp_scene.Scene.create_object_ref", 4, 1),
                                                  ("arp_scene.GameObject.set_active", 5, 1)], projected
        no_scene = inspect_usage("--script", gameplay / "examples/division.arp")
        assert no_scene["registeredModules"] == ["arp_scene"]
        assert no_scene["imports"] == [] and no_scene["sceneReferences"] == []
        startup = root / "Startup scene.arp"
        startup.write_text('from arp_scene import GameObject, main_scene\n'
                           'var actor: GameObject = main_scene.create_object_ref("Actor")\n',
                           encoding="utf-8")
        initial = describe(check, startup)
        assert initial["functions"] == []
        site, = inspect_usage("--report", "-", report=initial)["sceneReferences"]
        assert site["function"] == initial["initializer"] and site["line"] == 2, site
        inspect_usage("--report", "-", report=dict(initial, initializer="unknown"),
                      error="ARP-API-PROJECT-REPORT")
        inspect_usage("--script", gameplay / "examples/invalid.arp", error="ARP-API-PROJECT-BUILD")
        inspect_usage("--report", "-", report=dict(before, sceneContract="changed"),
                      error="ARP-API-PROJECT-REGISTRATION")
        stale = dict(before, sceneReferences=[dict(before["sceneReferences"][0], signatureHash="old")])
        inspect_usage("--report", "-", report=stale, error="ARP-API-PROJECT-BINDING")
        inspect_usage("--report", "-", report=dict(before, host="survivors"), error="ARP-API-PROJECT-REPORT")
        missing = dict(before, sceneReferences=[dict(before["sceneReferences"][0], line=-1)])
        inspect_usage("--report", "-", report=missing, error="ARP-API-PROJECT-REPORT")
        print("ARP-EVIDENCE script.mixed-usage/v1", flush=True)
        assert before["sourceSha256"] != describe(project / "updated/MyGame.exe")["sourceSha256"]
        reward = next(f for f in before["functions"] if f["id"] == "arp-fn:logic/reward")
        integer = {"kind":"int", "nullable":False}
        assert reward["parameters"] == [integer, integer] and reward["result"] == integer, reward
        assert reward["resolved"] and not reward["generator"] and not reward["variadic"]
        for options, code, marker in ((["42","2"], 0, b"ARP-GAME-REWARD value=21"),
                                      (["42","0"], 1, b"ARP-GAME-SCRIPT-REWARD"),
                                      (["42","x"], 2, b"ARP-GAME-SCRIPT-ARGS")):
            for command in ([check, script], [original_host]):
                process = subprocess.run([*command, "--reward", *options], cwd=root, env=clean,
                                         capture_output=True, timeout=20)
                assert process.returncode == code and marker in process.stdout + process.stderr, process
        broken = root / "Changed signature.arp"
        broken.write_text("def reward(points: int) -> int:\n    return points\n", encoding="utf-8")
        assert describe(check, broken)["functions"][0]["parameters"] == [integer]
        missing_entry = subprocess.run([check, broken], cwd=root, env=clean, capture_output=True, timeout=20)
        assert missing_entry.returncode == 1 and b"ARP-GAME-SCRIPT-BUILD" in missing_entry.stderr
        rejected = subprocess.run([check, broken, "--reward", "1", "1"], cwd=root, env=clean,
                                  capture_output=True, timeout=20)
        assert rejected.returncode == 1 and b"ARP-GAME-SCRIPT-SIGNATURE" in rejected.stderr, rejected
        broken.write_text("def reward(points: int, bonus: int) -> int:\n    return points + bonus\n",
                          encoding="utf-8")
        assert b"value=43" in subprocess.check_output([check, broken, "--reward", "42", "1"],
                                                      cwd=root, env=clean, timeout=20)
        print("ARP-EVIDENCE script.mixed-entries/v1", flush=True)
        ready = b"ARP-GAME-READY mixed value=42 objects=1"
        rules = (gameplay / "examples/rules.arp").read_text(encoding="utf-8")
        actions = "[2, 1, 0, 0, 2]"
        for original, replacement, code, expected in (
                ("pair_bonus: int = 2", "pair_bonus: int = 3", 0, b"value=10 objects=0"),
                (actions, "[2, 1, 0, 0]", 1, b"ARP-RULES-INCOMPLETE"),
                (actions, "[2, 1, 0, 0, 2, 2]", 1, b"ARP-RULES-FINISHED"),
                (actions, "[2, 1, 3, 0, 2]", 1, b"ARP-RULES-HITS")):
            assert rules.count(original) == 1
            variant = root / "Modified rules.arp"
            variant.write_text(rules.replace(original, replacement), encoding="utf-8")
            result = subprocess.run([check, variant], cwd=root, env=clean, capture_output=True, timeout=20)
            assert result.returncode == code and expected in result.stdout + result.stderr, result
            if code:
                assert b"ARP-GAME-SCRIPT-CALL" in result.stderr, result
        cases = {
            "rules.arp": (([], 0, b"ARP-GAME-READY mixed value=8 objects=0"),),
            "invalid.arp": (([], 1, b"ARP-GAME-SCRIPT-BUILD logic.arp", b"missing_score (2:12)"),),
            "division.arp": (
                ([], 1, b"ARP-GAME-SCRIPT-CALL logic.arp", b"reward(logic.arp:2)", b"create(logic.arp:5)"),
                (["--setup"], 1, b"ARP-GAME-SCRIPT-SETUP logic.arp", b"reward(logic.arp:2)", b"setup(logic.arp:8)")),
            "setup.arp": (([], 1, b"ARP-EXAMPLE-SETUP-REQUIRED"), (["--setup"], 0, ready)),
            "logic.arp": ((["--setup"], 1, b"ARP-GAME-SCRIPT-ENTRY logic.arp missing setup"), ([], 0, ready)),
        }
        for filename, checks in cases.items():
            source = gameplay / "examples" / filename
            shutil.copyfile(source, project / "logic.arp")
            subprocess.run([args.cmake, "--build", project / "build"], check=True, cwd=root,
                           env=env, timeout=90, stdout=subprocess.DEVNULL)
            subprocess.run([args.cmake, "--install", project / "build", "--prefix", project / "release"],
                           check=True, cwd=root, env=env, timeout=30, stdout=subprocess.DEVNULL)
            for options, code, *markers in checks:
                result = subprocess.run([check, source, *options], cwd=root, env=clean,
                                        capture_output=True, timeout=20)
                assert result.returncode == code and all(
                    mark in result.stdout + result.stderr for mark in markers), result
                game = subprocess.run([project / "release/MyGame.exe", *options], cwd=root, env=clean,
                                      capture_output=True, timeout=20)
                assert (game.returncode, game.stdout, game.stderr) == (
                    result.returncode, result.stdout, result.stderr), (game, result)
        print("ARP-EVIDENCE mixed-diagnostics/v1", flush=True)
        print("ARP-EVIDENCE mixed-procedure/v1", flush=True)
        print("ARP-EVIDENCE script.rules/v1", flush=True)
        release = root / "Final Release"
        shutil.copytree(project / "release", release)
        for item in (project, sdk, native, gameplay):
            remove_test_kit(item)
        probe = release / "check.exe"
        subprocess.run([args.compiler, "-std=c++20", "-g", "-O0", "-static-libgcc", "-static-libstdc++",
                        skill / "examples/diagnostic.cpp", "-o", probe], cwd=root, env=env, check=True, timeout=60)
        for exe in (probe, release / "MyGame.exe"):
            cmd = [args.cmake, f"-DEXE={exe}", "-DEMBEDDED_ARPSCRIPT=ON", "-P",
                   skill / "scripts/check_release.cmake"]
            result = subprocess.run(cmd, cwd=root, env=env, capture_output=True, timeout=45)
            assert result.returncode == 0 and b"ARP-RELEASE-IMPORTS-OK" in result.stdout, result
            assert b"ARP-RELEASE-NO-LOOSE-SCRIPTS" in result.stdout
            subprocess.run([exe], check=True, cwd=root, env=clean, timeout=20, stdout=subprocess.DEVNULL)
        leaked = release / "assets/old/level.arp"
        leaked.parent.mkdir(parents=True)
        leaked.write_text("def create() -> int:\n    return 2\n", encoding="utf-8")
        result = subprocess.run(cmd, cwd=root, env=env, capture_output=True, timeout=45)
        assert result.returncode and b"ARP-RELEASE-LOOSE-SCRIPT" in result.stderr, result
        assert b"assets/old/level.arp" in result.stderr, result
        leaked.unlink()
        print("ARP-EVIDENCE release-embedded-script/v1", flush=True)
        dll = release / "libwinpthread-1.dll"
        moved = dll.rename(root / dll.name)
        result = subprocess.run([args.cmake, f"-DEXE={probe}", "-P", skill / "scripts/check_release.cmake"],
                                cwd=root, env=env, capture_output=True, timeout=45)
        assert result.returncode and b"ARP-RELEASE-MISSING" in result.stderr and dll.name.encode() in result.stderr, result
        moved.rename(dll)
        print("ARP-EVIDENCE release-imports/v1", flush=True)
        for mode in ("normal", "trap"):
            log = root / (mode + ".log")
            command = [sys.executable, skill / "scripts/trace_release.py", "--output", log, probe]
            result = subprocess.run(command + (["--diagnostic-trap"] if mode == "trap" else []),
                                    cwd=root, env=env, capture_output=True, timeout=110)
            trace = log.read_text(errors="replace") if log.is_file() else ""
            assert result.returncode == int(mode == "trap"), (result, trace[-1200:])
            if mode == "trap":
                assert json.loads(result.stdout)["signal"] == "SIGILL", result
                assert "diagnosticStop" in trace and "diagnostic.cpp:" in trace, trace[-1000:]
        print("ARP-EVIDENCE release-trace/v1", flush=True)


def verify_dock(exe, root, env, variants, guide, reach, aligned):
    def run(mode, error=None, *, game=exe, sections=29):
        proc = subprocess.run([game, "--replay", mode], env=env, cwd=root,
                              text=True, capture_output=True, timeout=90)
        if error:
            assert proc.returncode == 1 and error in proc.stderr, proc
            return
        assert proc.returncode == 0, proc
        result = json.loads(proc.stdout)
        print(result, flush=True)
        assert result["frames"] == 270 and result["sections"] == sections
        if mode == "cross":
            assert result["visited"] == 7 and result["result"] == "docked"
            assert 3.55 <= result["x"] <= 4.45 and abs(result["z"] + 2) < .45
            assert abs(result["y"] - .32) <= .03
        else:
            assert result["visited"] == 3 and result["result"] == "fell" and result["y"] < -1.8
        return result

    original = {mode: run(mode) for mode in ("cross", "fall")}
    run("teleport", "DOCK-REPLAY")
    for name, diagnostic in (("deck.glb", "DOCK-DECK"), ("pilot.glb", "DOCK-PILOT")):
        asset = exe.parent / "assets" / name
        missing = asset.rename(root / name)
        run("cross", diagnostic)
        missing.rename(asset)
    print("ARP-EVIDENCE dock3d/v1", flush=True)
    for game in variants:
        for mode, outcome in original.items():
            assert run(mode, game=game, sections=37) == dict(outcome, sections=37)
    print("ARP-EVIDENCE dock3d-replacement/v1", flush=True)
    for mode, outcome in original.items():
        assert run(mode, game=guide) == outcome
    print("ARP-EVIDENCE dock3d-uv/v1", flush=True)
    for mode, outcome in original.items():
        assert run(mode, game=reach) == outcome
    shutil.copyfile(exe.parent / "assets/pilot.glb", reach.parent / "assets/pilot.glb")
    run("cross", "ARP-PBR-CLIP", game=reach)
    print("ARP-EVIDENCE dock3d-reach/v1", flush=True)
    for mode, outcome in original.items():
        assert run(mode, game=aligned) == outcome
    print("ARP-EVIDENCE dock3d-alignment/v1", flush=True)


def mixed2d_smoke(args, root, sdk, native, env, clean):
    physics = root / "Physics script"
    lesson = subprocess.run([sys.executable, native / "scripts/project.py", sdk, physics,
                             "--profile", "mixed2d", "--lesson", "sprites", "--cmake", args.cmake,
                             "--compiler", args.compiler, "--ninja", args.ninja], cwd=root, env=env,
                            stdout=subprocess.PIPE, timeout=150)
    assert lesson.returncode == 0, lesson.stdout[-2000:]
    report = json.loads(lesson.stdout.splitlines()[-1])
    assert report["lesson"] == "mixed2d-sprites/1" and report["status"] == "passed", report
    cases = report["cases"]
    assert set(cases) == {"local", "world", "paused", "front", "behind", "missing", "loop"}
    assert cases["local"]["result"].endswith("particle=-0.25") and cases["world"]["result"].endswith("particle=-1.25")
    assert cases["missing"]["exit"] == cases["loop"]["exit"] == 1
    assert cases["front"]["api"] == cases["behind"]["api"] == "ParticleEmitter2DComponent.set_sorting"
    script2d = physics / "logic.arp"
    original = script2d.read_text(encoding="utf-8")
    assert all(f'def {case["function"]}(' in original for case in cases.values())
    supplied = root / "User artwork"
    supplied.mkdir()
    for name in ("relay.atlas.yaml", "relay.png"):
        shutil.copyfile(native / "examples/project" / name, supplied / name)
    artwork = root / "Custom actor"
    cue = supplied / "Beacon.wav"
    subprocess.run([sys.executable, native / "scripts/author_music.py", cue, "--cue"],
                   cwd=root, env=env, check=True, timeout=20)
    with wave.open(str(cue), "rb") as pcm:
        assert pcm.getsampwidth() == 2 and pcm.getnchannels() == 1
        cue_peak = max(abs(x) for x, in struct.iter_unpack("<h", pcm.readframes(pcm.getnframes()))) / 32768
    command = [sys.executable, native / "scripts/project.py", sdk, artwork,
               "--profile", "mixed2d", "--cmake", args.cmake, "--compiler", args.compiler,
               "--cue-wav", cue,
               "--ninja", args.ninja, "--atlas", supplied / "relay.atlas.yaml", supplied / "relay.png",
               "--timed-frame", "ship0", "25", "0.0625", "--timed-frame", "ship1", "26", "0.125",
               "--timed-frame", "ship0", "27", "0.125", "--view-ppu", "4", "--particle-slice"]
    invalid = subprocess.run([*command, "unknown"], cwd=root, env=env, capture_output=True, timeout=45)
    assert invalid.returncode and b"ARP-ATLAS-SLICE-MISSING unknown" in invalid.stderr and not artwork.exists()
    invalid = subprocess.run([*command, "beacon", "--lesson", "sprites"], cwd=root, env=env,
                             capture_output=True, timeout=45)
    assert invalid.returncode == 2 and b"ARP-PROJECT-LESSON" in invalid.stderr and not artwork.exists()
    subprocess.run([*command, "beacon"], cwd=root, env=env, check=True, timeout=150)
    assert (artwork / "atlas.png").read_bytes() == (supplied / "relay.png").read_bytes()
    binding = (artwork / "sprite_binding.h").read_text(encoding="utf-8")
    assert binding.count('"ship0"') == 2 and 'particleSlice = "beacon"' in binding
    assert (artwork / "logic.arp").read_text(encoding="utf-8") == original
    (artwork / "logic.arp").write_text(original.replace("offset.x = -1.25", "offset.x = -40.0").replace(
        "actor.set_local_xy(1.0, 0.0)", "actor.set_local_xy(32.0, 0.0)"), encoding="utf-8")
    for command in ([args.cmake, "--build", artwork / "build"],
                    [args.cmake, "--install", artwork / "build", "--prefix", root / "Art release"]):
        subprocess.run(command, cwd=root, env=env, check=True, timeout=150)
    for directory in (supplied, artwork):
        remove_test_kit(directory)
    assert original.count("filter.mask = 2") == 1
    assert original.count("return 7") == 1
    assert original.count("reverse.x = -4.0") == 1
    assert original.count("probe.radius = 0.5") == 1
    assert original.count("actor.set_local_xy(1.0, 0.0)") == 1
    assert original.count("tip_pose.set_translation(0.0, 0.0, 2.0)") == 1
    assert original.count("set_bus_volume(bus, 0.5)") == 1
    assert original.count('return "SCORE "') == 1
    assert original.count("var interval: float = 0.25") == 1
    assert original.count("desc.upperLimit = 0.5") == 1
    assert original.count("probe.radius = 0.375") == 1
    script2d.write_text(original.replace("filter.mask = 2", "filter.mask = 4").replace(
        "return 7", "return 11").replace("reverse.x = -4.0", "reverse.x = -1.0").replace(
        "probe.radius = 0.5", "probe.radius = 0.1").replace(
        "set_bus_volume(bus, 0.5)", "set_bus_volume(bus, 0.25)").replace(
        "var interval: float = 0.25", "var interval: float = 0.5").replace(
        "desc.upperLimit = 0.5", "desc.upperLimit = 0.25").replace(
        "probe.radius = 0.375", "probe.radius = 0.125").replace(
        'return "SCORE "', 'return "\u5f97\u5206 "').replace(
        "actor.set_local_xy(1.0, 0.0)", "actor.set_local_xy(0.5, 0.0)").replace(
        "var order: int = 1", "var order: int = 3").replace(
        "tip_pose.set_translation(0.0, 0.0, 2.0)", "tip_pose.set_translation(0.0, 0.0, 4.0)"), encoding="utf-8")
    subprocess.run([args.cmake, "--build", physics / "build"], cwd=root, env=env, check=True, timeout=90)
    subprocess.run([args.cmake, "--install", physics / "build", "--prefix", physics / "filtered"],
                   cwd=root, env=env, check=True, timeout=30)
    for release in ("release", "filtered"):
        shutil.copytree(physics / release, root / release)
    for folder in (physics, native, sdk):
        remove_test_kit(folder)
    for release, x, code, marker in (("release", "0", 0, "x=0 hits=1"),
                                     ("release", "0.5", 0, "x=0.5 hits=1"),
                                     ("release", "2", 0, "x=2 hits=0"),
                                     ("release", "nan", 2, "ARP-MIXED2D-POSITION"),
                                     ("filtered", "0", 0, "x=0 hits=0")):
        result = subprocess.run([root / release / "MyGame.exe", x], cwd=root, env=clean,
                                capture_output=True, text=True, timeout=20)
        assert result.returncode == code and marker in result.stdout + result.stderr, result
    print("ARP-EVIDENCE script.mixed2d/v1", flush=True)
    def contact(release, speed, points):
        result = subprocess.run([root / release / "MyGame.exe", "--contact", speed],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=20)
        if points is None:
            assert result.returncode == 2 and "ARP-MIXED2D-SPEED" in result.stderr, result
            return
        assert result.returncode == 0 and result.stdout.startswith("ARP-GAME-READY mixed2d "), result
        values = dict(item.split("=") for item in result.stdout.split()[2:])
        assert int(values["points"]) == points, result
        if points:
            assert -1 < float(values["x"]) < 0, result
        else:
            assert abs(float(values["x"]) + 4) < 0.001, result
        return int(values["contactTick"])
    fast = contact("release", "4", 7)
    assert 0 < fast <= 30 < contact("release", "2", 3) <= 60
    assert contact("release", "-2", 0) == 0
    assert contact("filtered", "4", 11) == fast
    contact("release", "11", None)
    print("ARP-EVIDENCE script.mixed2d-contact/v1", flush=True)
    for release, mode in (("release", "collision"), ("filtered", "collision"),
                          ("release", "trigger"), ("release", "unknown")):
        result = subprocess.run([root / release / "MyGame.exe", "--hooks", mode],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=20)
        if mode == "unknown":
            assert result.returncode == 2 and "ARP-MIXED2D-MODE" in result.stderr, result
            continue
        assert result.returncode == 0 and result.stdout.startswith("ARP-GAME-READY mixed2d "), result
        values = dict(item.split("=") for item in result.stdout.split()[2:])
        assert values["mover"] == values["target"] == f"{mode}+{mode}-", result
        x = float(values["x"])
        if mode == "trigger":
            assert abs(x - 2) < 0.001, result
        elif release == "filtered":
            assert -2 < x < -1, result
        else:
            assert x < -2, result
    print("ARP-EVIDENCE script.mixed2d-hooks/v1", flush=True)
    for release, mode, names in (("release", "ray", "Far"), ("release", "sweep", "Near,Far"),
                                 ("release", "miss", "none"), ("release", "stale", "missing,Far"),
                                 ("filtered", "sweep", "Far")):
        result = subprocess.run([root / release / "MyGame.exe", "--cast", mode],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=20)
        assert result.returncode == 0 and result.stdout.strip() == f"ARP-MIXED2D-CAST targets={names}", result
    for release, index, code, expected in (
            ("release", "0", 0, "ARP-MIXED2D-CAST targets=Near"),
            ("release", "1", 0, "ARP-MIXED2D-CAST targets=Far"),
            ("release", "2", 1, "ARP-MIXED2D-INDEX"),
            ("release", "-1", 1, "ARP-MIXED2D-INDEX"),
            ("release", "1x", 2, "ARP-MIXED2D-MODE"),
            ("filtered", "1", 1, "ARP-MIXED2D-INDEX")):
        result = subprocess.run([root / release / "MyGame.exe", "--cast", "pick", index],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=20)
        assert result.returncode == code, result
        if code:
            assert expected in result.stderr and not result.stdout, result
        else:
            assert result.stdout.strip() == expected, result
    print("ARP-EVIDENCE script.mixed2d-cast/v1", flush=True)
    for package, mode, peak in (("release", "stop", .125), ("release", "destroy", .125),
                                ("release", "unload", .125), ("filtered", "stop", .0625),
                                ("Art release", "destroy", cue_peak * .5)):
        result = subprocess.run([root / package / "MyGame.exe", "--sound", mode],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=20)
        assert result.returncode == 0 and result.stdout.strip() == (
            f"ARP-MIXED2D-SOUND mode={mode} peak={peak:.9g} active=0 unloaded=1"), result
    result = subprocess.run([root / "release/MyGame.exe", "--sound", "missing"], cwd=root,
                            env=clean, capture_output=True, text=True, timeout=20)
    assert result.returncode == 1 and "ARP-MIXED2D-PLAY" in result.stderr and "logic.arp:" in result.stderr, result
    (root / "Art release/assets/cue.arpaudio").unlink()
    missing = subprocess.run([root / "Art release/MyGame.exe", "--sound", "stop"], cwd=root,
                             env=clean, capture_output=True, timeout=20)
    assert missing.returncode == 1 and b"ARP-MIXED2D-CUE" in missing.stderr, missing
    print("ARP-EVIDENCE script.mixed2d-sound/v1", flush=True)
    for package, prefix in (("release", "SCORE "), ("filtered", "\u5f97\u5206 ")):
        chars = subprocess.check_output([root / package / "MyGame.exe", "--font-characters"],
                                        cwd=root, env=clean, timeout=20)
        assert chars.decode("utf-8") == prefix + "0123456789", chars
    for score, count, tint in (("0", 7, "1,1,1"), ("17", 8, "1,0.75,0.25")):
        result = subprocess.run([root / "release/MyGame.exe", "--label", score, "--render"],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=45)
        assert result.returncode == 0 and result.stdout.splitlines()[-1] == (
            f"ARP-MIXED2D-LABEL score={score} glyphs={count} layer=3 tint={tint}"), result
    for package, score, code, diagnostic in (
            ("release", "-1", 2, b"ARP-MIXED2D-MODE"),
            ("release", "missing", 1, b"ARP-MIXED2D-TEXT"),
            ("filtered", "17", 1, b"ARP-SIGN-GLYPH-MISSING U+5F97")):
        result = subprocess.run([root / package / "MyGame.exe", "--label", score],
                                cwd=root, env=clean, capture_output=True, timeout=20)
        assert result.returncode == code and diagnostic in result.stderr, result
    print("ARP-EVIDENCE script.mixed2d-label/v1", flush=True)
    for package, mode, ticks, pulses, paused in (
            ("release", "run", (2, 4, 6, 8), (1, 2, 3, 4), ()),
            ("release", "once", (2, 4, 6, 8), (1, 1, 1, 1), ()),
            ("release", "slow", (1, 2, 3, 4), (0, 1, 1, 2), ()),
            ("release", "pause", (2, 2, 2, 4), (1, 1, 1, 2), (1, 2)),
            ("release", "interrupt", (1, 1, 1, 4), (1, 1, 1, 4), (0, 1, 2)),
            ("filtered", "run", (2, 4, 6, 8), (0, 1, 1, 2), ())):
        result = subprocess.run([root / package / "MyGame.exe", "--clock", mode],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=20)
        assert result.returncode == 0 and len(result.stdout.splitlines()) == 4, result
        for frame, line in enumerate(result.stdout.splitlines()):
            state = "paused" if frame in paused else "running"
            debt = "0.125" if mode == "interrupt" and frame in paused else "0"
            done = "none" if frame < 3 else "both" if ticks[frame] == 8 else "ui"
            assert line == (f"ARP-MIXED2D-CLOCK frame={frame} {state} ticks={ticks[frame]} "
                            f"pulses={pulses[frame]} game={ticks[frame] * 100 // 8} "
                            f"ui={(frame + 1) * 25} done={done} debt={debt}"), result
    failure = subprocess.run([root / "release/MyGame.exe", "--clock", "invalid"],
                             cwd=root, env=clean, capture_output=True, timeout=20)
    assert failure.returncode == 1 and b"ARP-MIXED2D-TIMER" in failure.stderr and b"logic.arp:" in failure.stderr, failure
    for mode, reason in (("auto-timer", b"ARP-CLOCK-AUTO-TIMER"), ("auto-tween", b"ARP-CLOCK-AUTO-TWEEN")):
        failure = subprocess.run([root / "release/MyGame.exe", "--clock", mode],
                                 cwd=root, env=clean, capture_output=True, timeout=20)
        assert failure.returncode == 1 and reason in failure.stderr and not failure.stdout, failure
    print("ARP-EVIDENCE script.mixed2d-clock/v1", flush=True)
    for package, mode, x, angle in (("release", "free", 2, 0), ("release", "distance", 1, 0),
                                    ("release", "hinge", 1, 1), ("release", "slider", 1.5, 0),
                                    ("filtered", "slider", 1.25, 0)):
        result = subprocess.run([root / package / "MyGame.exe", "--joint", mode, "--render"],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=45)
        assert result.returncode == 0, result
        fields = result.stdout.splitlines()[-1].split()
        assert fields[:3] == ["ARP-MIXED2D-JOINT", f"mode={mode}", f"joints={int(mode != 'free')}"], result
        values = dict(field.split("=") for field in fields[3:])
        for field, target in (("x", x), ("y", 0), ("angle", angle), ("vx", int(mode == "free"))):
            assert math.isclose(float(values[field]), target, abs_tol=1e-4), result
    refused = subprocess.run([root / "release/MyGame.exe", "--joint", "invalid"],
                            cwd=root, env=clean, capture_output=True, timeout=20)
    assert refused.returncode == 1 and b"ARP-PHYSICS2D-JOINT-AXIS" in refused.stderr, refused
    assert b"ARP-MIXED2D-JOINT-INIT" in refused.stderr and b"logic.arp:" in refused.stderr, refused
    print("ARP-EVIDENCE script.mixed2d-joint/v1", flush=True)
    for package, mode, targets in (
            ("release", "compare", "overlap=Ramp ray=Gate sweep=Ramp,Gate"),
            ("release", "filtered", "overlap=none ray=Gate sweep=Gate"),
            ("release", "miss", "overlap=none ray=none sweep=none"),
            ("filtered", "compare", "overlap=none ray=Gate sweep=Gate")):
        result = subprocess.run([root / package / "MyGame.exe", "--polygon", mode], cwd=root,
                                env=clean, capture_output=True, text=True, timeout=20)
        assert result.returncode == 0 and result.stdout.strip() == f"ARP-MIXED2D-POLYGON {targets}", result
    for mode, diagnostic in (("winding", "CONVEX-WINDING"), ("short", "CONVEX-COUNT"),
                             ("zero", "QUERY-CONFIG")):
        result = subprocess.run([root / "release/MyGame.exe", "--polygon", mode], cwd=root,
                                env=clean, capture_output=True, text=True, timeout=20)
        assert result.returncode == 1 and f"ARP-PHYSICS2D-{diagnostic}" in result.stderr, result
        assert "logic.arp:" in result.stderr and "overlap=" not in result.stdout, result
    print("ARP-EVIDENCE script.mixed2d-polygon/v1", flush=True)
    def steer(seed, radius, travel):
        return subprocess.run([root / "release/MyGame.exe", "--steer", str(seed), str(radius), str(travel)],
                              cwd=root, env=clean, capture_output=True, text=True, timeout=20)

    first = steer(42, 5, 2)
    replay = steer(42, 5, 2)
    assert first.returncode == replay.returncode == 0 and first.stdout == replay.stdout, (first, replay)
    # The public fixed-stream PCG sequence and radians in the XY plane.
    for seed, travel, heading in ((42, 2, -1.49817349), (42, 12, -1.49817349), (0, 2, -0.58563232)):
        run = steer(seed, 5, travel)
        assert run.returncode == 0, run
        point = json.loads(run.stdout)
        assert abs(point["radians"] - heading) < 1e-6, point
        length = min(5, travel)
        assert math.dist((point["x"], point["y"]), (length*math.cos(heading), length*math.sin(heading))) < 1e-5, point
    for args, code, reason in (((42, 0, 2), 1, "ARP-STEER-COINCIDENT"),
                               ((42, 1e-9, 2), 1, "ARP-STEER-DIRECTION"),
                               ((-1, 5, 2), 2, "ARP-STEER-ARGS"), ((42, 5, "nan"), 2, "ARP-STEER-ARGS")):
        outcome = steer(*args)
        assert outcome.returncode == code and reason in outcome.stderr and not outcome.stdout, outcome
    print("ARP-EVIDENCE script.mixed2d-steer/v1", flush=True)
    for ppu, dx, dy, option, pixels in (
            (100, 120, 160, [], (60, 80)), (50, 120, 160, [], (60, 80)),
            (50, -30, 40, [], (-30, 40)), (100, 0, 0, [], (0, 0)),
            (100, 120, 160, ["rotate"], (-80, 60))):
        command = [root / "release/MyGame.exe", "--canvas", str(ppu), str(dx), str(dy), *option]
        sample = json.loads(subprocess.check_output(command, cwd=root, env=clean, timeout=20))
        assert math.dist(sample["pixels"], pixels) < 1e-4, sample
        offset = [n / ppu for n in pixels]
        assert math.dist(sample["before"], offset) < 1e-5, sample
        assert math.dist(sample["after"], (offset[0] + 3, offset[1] - 2)) < 1e-5, sample
    for params, code, diagnostic in ((["0", "20", "10"], 1, "ARP-CANVAS-PPU"),
                                     (["100", "nan", "2"], 2, "ARP-CANVAS-ARGS"),
                                     (["100", "1", "2", "tilt"], 2, "ARP-CANVAS-ARGS")):
        run = subprocess.run([root / "release/MyGame.exe", "--canvas", *params], cwd=root,
                             env=clean, capture_output=True, text=True, timeout=20)
        assert run.returncode == code and diagnostic in run.stderr and not run.stdout, run
    print("ARP-EVIDENCE script.mixed2d-canvas/v1", flush=True)
    for package, radius, progress in (("release", 2, 0), ("release", 2, 0.25), ("release", 2, 0.5),
                                      ("release", 2, 1), ("filtered", 4, 0.5)):
        run = subprocess.run([root / package / "MyGame.exe", "--turn", str(progress)], cwd=root,
                             env=clean, capture_output=True, text=True, timeout=20)
        assert run.returncode == 0, run
        pose = json.loads(run.stdout)
        angle = math.pi * progress / 2
        target = (3 + radius * math.cos(angle), 4 + radius * math.sin(angle), 0)
        assert pose["progress"] == progress and math.dist(pose["tip"], target) < 1e-5, pose
    for params, code, reason in ((["0.5", "reverse"], 1, "ARP-TURN-ORDER scene="),
                                 (["1.1"], 2, "ARP-TURN-ARGS"), (["nan"], 2, "ARP-TURN-ARGS")):
        run = subprocess.run([root / "release/MyGame.exe", "--turn", *params], cwd=root, env=clean,
                             capture_output=True, text=True, timeout=20)
        assert run.returncode == code and reason in run.stderr and not run.stdout, run
    print("ARP-EVIDENCE script.mixed2d-turn/v1", flush=True)
    for package, mode, frame, actor, particle in (
            ("release", "local", 1, 1, -0.25), ("release", "world", 1, 1, -1.25),
            ("release", "paused", 0, 1, -0.25), ("filtered", "local", 1, 0.5, -0.75),
            ("filtered", "world", 1, 0.5, -1.25)):
        result = subprocess.run([root / package / "MyGame.exe", "--sprites", mode, "--render"],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=45)
        assert result.returncode == 0, result
        assert result.stdout.splitlines()[-1] == (
            f"ARP-MIXED2D-SPRITES frame={frame} actor={actor} particle={particle}"), result
    for flags in ([], ["--show"]):
        result = subprocess.run([root / "release/MyGame.exe", "--sprites", "missing", *flags],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=20)
        assert result.returncode == 1 and "ARP-MIXED2D-EFFECT" in result.stderr, result
    result = subprocess.run([root / "release/MyGame.exe", "--sprites", "local", "--show", "--render"],
                            cwd=root, env=clean, capture_output=True, text=True, timeout=20)
    assert result.returncode == 2 and "ARP-MIXED2D-MODE" in result.stderr, result
    for mode, code, expected in (("tune", 0, "ARP-MIXED2D-TUNE size=0.5 lifetime=1"),
                                 ("bad-life", 1, "ARP-MIXED2D-PARAMETERS")):
        tuned = subprocess.run([root / "release/MyGame.exe", "--sprites", mode], cwd=root, env=clean,
                               capture_output=True, text=True, timeout=20)
        assert tuned.returncode == code and expected in (tuned.stderr if code else tuned.stdout), tuned
    print("ARP-EVIDENCE script.mixed2d-sprites/v1", flush=True)
    for package, mode, order in (("release", "front", 1), ("release", "behind", -1), ("filtered", "front", 3)):
        result = subprocess.run([root / package / "MyGame.exe", "--sprites", mode, "--render"],
                                cwd=root, env=clean, capture_output=True, text=True, timeout=45)
        assert result.returncode == 0 and result.stdout.splitlines()[-1] == (
            f"ARP-MIXED2D-FINISH tick=4 rest=0 layer=0 order={order}"), result
    loop = subprocess.run([root / "release/MyGame.exe", "--sprites", "loop"], cwd=root,
                          env=clean, capture_output=True, text=True, timeout=20)
    assert loop.returncode == 1 and "ARP-MIXED2D-NOT-COMPLETE" in loop.stderr and not loop.stdout, loop
    print("ARP-EVIDENCE script.mixed2d-finish/v1", flush=True)
    actor_exe = root / "Art release/MyGame.exe"
    assert subprocess.check_output([actor_exe, "--check-sprites"], cwd=root, env=clean,
                                   timeout=30).splitlines() == [b"ARP-SPRITE-PACKAGE-READY"]
    for mode, frame, x in (("local", 1, -8), ("world", 1, -40), ("paused", 0, -8)):
        result = subprocess.run([actor_exe, "--sprites", mode, "--render"], cwd=root, env=clean,
                                capture_output=True, text=True, timeout=45)
        assert result.returncode == 0 and result.stdout.splitlines()[-1] == (
            f"ARP-MIXED2D-SPRITES frame={frame} actor=32 particle={x}"), result
    (actor_exe.parent / "assets/spark.yaml").unlink()
    failed = subprocess.run([actor_exe, "--check-sprites"], cwd=root, env=clean, capture_output=True, timeout=30)
    assert failed.returncode and b"ARP-SPRITE-EFFECT" in failed.stderr, failed
    missing = subprocess.run([actor_exe, "--sprites", "local"], cwd=root, env=clean,
                             capture_output=True, timeout=20)
    assert missing.returncode == 1 and b"ARP-SPRITE-EFFECT" in missing.stderr, missing
    print("ARP-EVIDENCE script.mixed2d-atlas/v1", flush=True)


def whole_game_smoke(args):
    if args.game == "ui" and not os.environ.get("ARP_GAME_CJK_FONT"):
        print("ARP-GAME-CJK-FONT: set ARP_GAME_CJK_FONT to a licensed Chinese TTF/OTF")
        raise SystemExit(77)
    with tempfile.TemporaryDirectory(prefix="ARP Whole Game ") as folder:
        root = Path(folder)
        stage, sdk, skill = root / "stage", root / "relocated kit", root / "native only"
        subprocess.run([args.cmake, "--install", args.build, "--component", "GameDevelopment",
                        "--prefix", stage], check=True, stdout=subprocess.DEVNULL, timeout=150)
        remove_test_kit(stage / "skills/arp-native-sdk", relocate_to=skill)
        if args.game == "cooked":
            (stage / "skills/arp-resources").rename(root / "Resource tools")
        remove_test_kit(stage / "skills")
        remove_test_kit(stage, relocate_to=sdk)
        system = Path(os.environ["SystemRoot"]) / "System32"
        env = dict(os.environ, PATH=os.pathsep.join((str(args.compiler.parent), str(system))))
        for key in ("CMAKE_PREFIX_PATH", "ArpGame_DIR", "CPLUS_INCLUDE_PATH", "CPATH", "LIBRARY_PATH", "VULKAN_SDK"):
            env.pop(key, None)
        project = root / "My Game"
        release = root / "Standalone release"
        exe = release / "MyGame.exe"
        record = root / "Pilot record.yaml"

        def build(*command):
            proc = subprocess.run(command, cwd=root, env=env, timeout=150,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            if proc.returncode:
                sys.stderr.buffer.write(proc.stdout)
                proc.check_returncode()

        if args.game == "mixed2d":
            env.pop("PYTHONPATH", None)
            return mixed2d_smoke(args, root, sdk, skill, env, dict(env, PATH=str(system)))
        if args.game == "direct3d":
            # Existing game target: no profile selection or project generator in this path.
            project.mkdir()
            template = skill / "examples/project"
            shutil.copyfile(skill / "examples/direct-3d/CMakeLists.txt", project / "CMakeLists.txt")
            shutil.copyfile(template / "pbr3d.cpp", project / "main.cpp")
            for name in ("pbr_stage.h", "scene_materials.h", "character_limits.h"):
                shutil.copyfile(template / name, project / name)
            build(sys.executable, skill / "scripts/author_rig.py", project / "model.glb", "--character")
            remove_test_kit(skill)
            configure = [args.cmake, "-S", project, "-B", project / "build", "-G", "Ninja",
                         f"-DCMAKE_PREFIX_PATH={sdk}", f"-DCMAKE_MAKE_PROGRAM={args.ninja}",
                         f"-DCMAKE_CXX_COMPILER={args.compiler}", "-DCMAKE_BUILD_TYPE=Release"]
            artifact = sdk / "share/arp/shaders/scene_pbr_skinned.reflection.yaml"
            missing = artifact.rename(root / artifact.name)
            failure = subprocess.run(configure, cwd=root, env=env, capture_output=True, timeout=60)
            assert failure.returncode and b"MODEL-ROOM-SHADER" in failure.stderr, failure
            missing.rename(artifact)
            build(*configure)
            build(args.cmake, "--build", project / "build")
            build(args.cmake, "--install", project / "build", "--prefix", release)
            for path in (project, sdk):
                remove_test_kit(path)
            verify_character([release / "ModelRoom.exe"], root, dict(env, PATH=str(system)))
            print("ARP-EVIDENCE 3d.direct-cmake/v1", flush=True)
            return
        create = [sys.executable, skill / "scripts/project.py", sdk, project, "--profile", args.game,
                  "--cmake", args.cmake, "--ninja", args.ninja, "--compiler", args.compiler]
        listed = json.loads(subprocess.check_output([*create[:3], "--list-profiles", "--profile", args.game],
                                                    cwd=root, env=env, timeout=20))["profiles"]
        assert list(listed) == [args.game] and not project.exists()
        template = listed[args.game]

        def build_receipt(command, package, diagnostic=None):
            run = subprocess.run([*command, "--receipt"], cwd=root, env=env,
                                 capture_output=True, timeout=150)
            if diagnostic:
                assert run.returncode and diagnostic in run.stderr and not run.stdout, run
                return
            assert run.returncode == 0, run.stderr[-2000:]
            report = json.loads(run.stdout)
            assert report["type"] == "arp.project-build/1" and report["profile"] == args.game
            assert report["sdkTarget"]["system"] == "Windows"
            assert report["host"] == template["host"] and report["script"] == template["script"]
            hashes = {path.relative_to(package).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
                      for path in package.rglob("*") if path.is_file()}
            assert report["package"] == {"entry": "MyGame.exe", "files": sorted(hashes), "sha256": hashes}
            assert b".arp-publish-" not in run.stdout and b"CMakeFiles" not in run.stdout
            return report

        if args.game == "skinned":
            author = [sys.executable, skill / "scripts/author_rig.py"]
            original, revised = root / "Rise.glb", root / "Higher.glb"
            build(*author, original, "--height", "4", "--lift", "8")
            build(*author, revised, "--height", "6", "--lift", "8")
            build_receipt([*create, "--rig", original, "--require-joint", "Missing"], None,
                          b"ARP-REIMPORT-MODEL-JOINT")
            assert not project.exists()
            build(*create, "--rig", original)
            baseline = project / "rig.binding.json"
            assert json.loads(baseline.read_bytes())["requiredClips"] == ["Rise", "Lift"]
            publish = [*create, "--publish", release]
            incomplete = root / "Without lift.glb"
            build(*author, incomplete, "--height", "4")
            shutil.copyfile(incomplete, project / "rig.glb")
            build_receipt(publish, None, b"ARP-PROJECT-RIG-CLIP Lift")
            assert not release.exists()
            shutil.copyfile(revised, project / "rig.glb")
            build_receipt(publish, release)
            assert not list(release.rglob("rig.binding.json"))
            assert (release / "assets/rig.glb").read_bytes() == revised.read_bytes()
            for path in (original, revised, incomplete):
                path.unlink()
            for path in (project, sdk, skill):
                remove_test_kit(path)
            clean = dict(env, PATH=str(system))
            for clip, expected in (("Rise", 3), ("Lift", 2)):
                pose = json.loads(subprocess.check_output([exe, "0", clip, "0.5"], cwd=root,
                                                          env=clean, timeout=30))
                assert pose["sampleY"] == expected, pose
            print("ARP-EVIDENCE animation.skinned-publish/v1", flush=True)
            return
        if args.game == "pbr3d":
            terrain, terrain_id = make_terrain(skill, root, env)
            static, incomplete = root / "Five maps.glb", root / "One map.glb"
            for model, extra in ((static, ["--scene-pbr"]), (incomplete, [])):
                build(sys.executable, skill / "scripts/author_material.py", model,
                      "--metallic", "0.25", "--roughness", "0.75", *extra)
            swatch = json.loads(subprocess.check_output([skill / "tools/arp_mesh_inspect.exe", "--pbr", static],
                                                        cwd=root, env=env, timeout=30))
            assert len(swatch["textures"]) == 5 and all(tex["rgbaBytes"] == 4 for tex in swatch["textures"])
            wrong_id = "dd543b6c-a07c-4ade-a271-8a4f1750f53f"
            animated = make_character(skill, root, env)
            rig = json.loads(subprocess.check_output([skill / "tools/arp_skinned_sample.exe", "--input",
                                                       animated, "--inspect", "0"], cwd=root, env=env, timeout=30))
            assert len(rig["jointNames"]) == rig["joints"] and rig["jointNames"].count("Arm") == 1, rig
            arm = rig["jointNames"].index("Arm")
            bindings = rig["bindings"]
            assert len(bindings) == rig["joints"] and bindings[arm]["parent"] == rig["jointNames"].index("Root")
            assert all(len(j["localTRS"]) == 10 and len(j["inverseBind"]) == 16 for j in bindings)
            for options, error in ((["--model", incomplete], b"SCENE-PBR-TEXTURE-COUNT"),
                                   (["--model", static, "--terrain", terrain, "--terrain-id", wrong_id],
                                    b"ARP-TERRAIN-ID-NOT-FOUND"),
                                   (["--model", static, "--model-clip", "Wave"], b"ARP-PROJECT-PBR-IMPORT"),
                                   (["--model", animated, "--model-clip", "Missing"], b"ARP-PROJECT-PBR-CLIP"),
                                   (["--model", animated, "--model-clip", "Wave", "--terrain", terrain],
                                    b"ARP-PROJECT-PBR-CLIP")):
                rejected = subprocess.run([*create, *options], cwd=root, env=env, capture_output=True, timeout=75)
                assert rejected.returncode and error in rejected.stderr and not project.exists(), rejected
            build(*create, "--model", static, "--terrain", terrain)
            tile = project / "terrain.binding.json"
            selected = {"type": "arp.terrain-binding/1", "id": terrain_id}
            assert json.loads(tile.read_bytes()) == selected
            binding = project / "model.binding.json"
            assert json.loads(binding.read_bytes()) == {"type": "arp.pbr-model/1", "clip": None, "terrain": True}
            publish = [*create, "--publish", release]
            shutil.copyfile(incomplete, project / "model.glb")
            build_receipt(publish, None, b"SCENE-PBR-TEXTURE-COUNT")
            shutil.copyfile(static, project / "model.glb")
            held = (project / "terrain.arpkg").rename(project / "held.arpkg")
            build_receipt(publish, None, b"ARP-PROJECT-PBR-TERRAIN")
            assert not release.exists()
            held.rename(project / "terrain.arpkg")
            tile.unlink()
            build_receipt(publish, None, b"ARP-PROJECT-TERRAIN-BINDING")
            tile.write_text(json.dumps({**selected, "id": wrong_id}), encoding="utf-8")
            build_receipt(publish, None, b"ARP-TERRAIN-ID-NOT-FOUND")
            assert not release.exists()
            tile.write_text(json.dumps(selected), encoding="utf-8")
            build_receipt(publish, release)
            assert not list(release.rglob(tile.name))
            drop = root / "Physics host"
            landed = root / "Published physics"
            physics = [*create[:3], drop, "--profile", "physics3d", *create[6:]]
            build(*physics, "--terrain", terrain, "--terrain-id", terrain_id)
            assert json.loads((drop / tile.name).read_bytes()) == selected
            manifest = drop / "terrain.arpkg/manifest.arpkg.yaml"
            original = manifest.read_bytes()
            manifest.write_bytes(b"broken: [")
            build_receipt([*physics, "--publish", landed], None, b"ARP-PROJECT-TERRAIN")
            assert not landed.exists()
            manifest.write_bytes(original)
            build(*physics, "--publish", landed)
            assert not list(landed.rglob(tile.name))
            for item in terrain.rglob("*"):
                if item.is_file():
                    for output in (release, landed):
                        assert (output / "assets/terrain.arpkg" / item.relative_to(terrain)).read_bytes() == item.read_bytes()
            assert (release / "assets/model.glb").read_bytes() == static.read_bytes()
            changed = root / "New material"
            update = [sys.executable, skill / "scripts/reimport.py", release, changed, "--model"]
            result = subprocess.run([*update, incomplete], cwd=root, env=env, capture_output=True, timeout=45)
            assert result.returncode and b"SCENE-PBR-TEXTURE-COUNT" in result.stderr and not changed.exists()
            build(*update, static)
            assert (changed / "assets/model.glb").read_bytes() == static.read_bytes()
            assert (changed / "assets/terrain.arpkg/manifest.arpkg.yaml").is_file()
            remove_test_kit(project)
            build(*create, "--model", animated, "--model-clip", "Wave", "--require-joint", "Arm",
                  "--require-material", "Arm")
            character = root / "Published character"
            assert json.loads(binding.read_bytes()) == {"type": "arp.pbr-model/1", "clip": "Wave", "terrain": False}
            publish = [*create, "--publish", character]
            previous = binding.read_bytes()
            binding.unlink()
            build_receipt(publish, None, b"ARP-PROJECT-PBR-BINDING")
            binding.write_bytes(previous.replace(b'"Wave"', b'"Missing"'))
            build_receipt(publish, None, b"ARP-PROJECT-PBR-CLIP")
            assert not character.exists()
            binding.write_bytes(previous)
            skeleton = project / "rig.binding.json"
            baseline = json.loads(skeleton.read_bytes())
            assert baseline["requiredJoints"] == ["Arm"] and not baseline["requiredClips"]
            assert baseline["type"] == "arp.rig-binding/2" and baseline["materialSections"] == {"Arm": [4]}
            def switch_materials(doc):
                materials = doc["materials"]
                materials[3]["name"], materials[4]["name"] = materials[4]["name"], materials[3]["name"]
            wrong_slot = root / "Wrong section.glb"
            revise_glb(animated, wrong_slot, switch_materials)
            shutil.copyfile(wrong_slot, project / "model.glb")
            build_receipt(publish, None, b"ARP-MODEL-MATERIAL-SECTIONS")
            offset = root / "Incompatible pose.glb"
            build(sys.executable, skill / "scripts/author_rig.py", offset, "--character", "--offset-rig")
            shutil.copyfile(offset, project / "model.glb")
            build_receipt(publish, None, b"ARP-REIMPORT-JOINT-")
            assert not character.exists()
            shutil.copyfile(animated, project / "model.glb")
            character_receipt = build_receipt(publish, character)
            original_receipt = root / "Original character.json"
            original_receipt.write_text(json.dumps(character_receipt), encoding="utf-8-sig")
            assert not list(character.rglob("rig.binding.json"))
            assert not (character / "assets/model.binding.json").exists()
            assert (character / "assets/model.glb").read_bytes() == animated.read_bytes()
            painted = root / "Blue arm.glb"
            paint = [sys.executable, skill / "scripts/author_rig.py", painted, "--character", "--paint"]
            factors = ["0", "0.25", "1", "0", "0.125", "1"]
            for values, issue in ((["Missing", *factors], b"ARP-RIG-PAINT-MATERIAL"),
                                  (["Arm", "nan", *factors[1:]], b"ARP-RIG-PAINT-FACTOR")):
                failure = subprocess.run([*paint, *values], cwd=root, env=env, capture_output=True, timeout=30)
                assert failure.returncode and issue in failure.stderr and not painted.exists(), failure
            build(*paint, "Arm", *factors)
            surface = json.loads(subprocess.check_output([skill / "tools/arp_mesh_inspect.exe",
                                "--pbr-rig", "0", painted], cwd=root, env=env, timeout=30))
            part = surface["materials"][surface["sectionMaterials"][4]]
            assert part["name"] == "Arm" and part["baseColorFactor"] == [0, .25, 1, 1]
            assert part["emissiveFactor"] == [0, .125, 1]
            blue = root / "Blue character"
            swap = [sys.executable, skill / "scripts/reimport.py", character, blue, "--model-clip", "Wave",
                    "--require-joint", "Arm", "--require-material", "Arm", "--model"]
            failure = subprocess.run([*swap, wrong_slot], cwd=root, env=env, capture_output=True, timeout=45)
            assert failure.returncode and b"ARP-MODEL-MATERIAL-SECTIONS" in failure.stderr and not blue.exists()
            checked_swap = [*swap, painted, "--base-receipt", original_receipt]
            stale = character / "unrelated.txt"
            stale.write_bytes(b"not part of the release")
            failure = subprocess.run(checked_swap, cwd=root, env=env, capture_output=True, timeout=45)
            assert failure.returncode and b"ARP-RELEASE-CONTENT" in failure.stderr and b"unrelated.txt" in failure.stderr
            assert not failure.stdout and not blue.exists()
            stale.unlink()
            updated_receipt = subprocess.check_output(checked_swap, cwd=root, env=env, timeout=45)
            swapped = json.loads(updated_receipt)["reimport"]
            final_receipt = root / "Blue release.json"
            final_receipt.write_bytes(updated_receipt)
            checker = shutil.copyfile(skill / "scripts/verify_release.py", root / "check.py")
            assert json.loads(original_receipt.read_bytes()) == character_receipt
            assert json.loads(updated_receipt)["package"]["files"] == character_receipt["package"]["files"]
            assert swapped["materialSections"] == {"Arm": [4]} and swapped["jointIndices"] == {"Arm": arm}
            assert (blue / "assets/model.glb").read_bytes() == painted.read_bytes()
            wrong_clip = root / "Missing clip"
            result = subprocess.run([sys.executable, skill / "scripts/reimport.py", character, wrong_clip,
                                     "--model", animated, "--model-clip", "Missing"],
                                    cwd=root, env=env, capture_output=True, timeout=45)
            assert result.returncode and b"ARP-REIMPORT-BASE-CLIP" in result.stderr and not wrong_clip.exists()
            changed_rig = root / "Changed character"
            new_model = root / "New wave.glb"
            replace_rig = [sys.executable, skill / "scripts/reimport.py", character, changed_rig,
                           "--model", new_model, "--model-clip", "Wave", "--require-joint", "Arm"]
            for edit, diagnostic in (
                    (lambda d: d["nodes"][1].update(name="Other"), b"ARP-REIMPORT-MODEL-JOINT Arm"),
                    (lambda d: d["nodes"][1].update(translation=[0.6, 1.5, 0]), b"ARP-REIMPORT-JOINT-POSE"),
                    (lambda d: d["nodes"][0].update(name="Base"), b"ARP-REIMPORT-JOINT-ORDER")):
                revise_glb(animated, new_model, edit)
                result = subprocess.run(replace_rig, cwd=root, env=env, capture_output=True, timeout=45)
                assert result.returncode and diagnostic in result.stderr and not changed_rig.exists(), result
            new_model.unlink()
            author = [sys.executable, skill / "scripts/author_rig.py", new_model,
                      "--character", "--motion", "Reach", "--clip-name"]
            invalid = subprocess.run([*author, " "], cwd=root, env=env, capture_output=True, timeout=45)
            assert invalid.returncode and b"ARP-RIG-CLIP-NAME" in invalid.stderr and not new_model.exists()
            build(*author, "Wave")
            report = json.loads(subprocess.check_output(replace_rig, cwd=root, env=env, timeout=45))
            assert report["jointIndices"] == {"Arm": arm} and report["joints"] == rig["joints"]
            assert (changed_rig / "assets/model.glb").read_bytes() == new_model.read_bytes()
            assert (character / "assets/model.glb").read_bytes() == animated.read_bytes()
            for model in (static, incomplete, animated):
                model.unlink()
            for path in (terrain.parent, project, drop, sdk, skill):
                remove_test_kit(path)
            clean = dict(env, PATH=str(system))
            for binary, options, mode in ((exe, [], b"static"), (exe, ["--terrain-id", terrain_id], b"terrain"),
                                          (character / "MyGame.exe", ["--clip", "Wave"], b"skinned")):
                assert subprocess.check_output([binary, "--check-model", *options], cwd=root, env=clean,
                                               timeout=30).strip() == b"ARP-MODEL-READY " + mode
            rejected = subprocess.run([character / "MyGame.exe", "--check-model", "--clip", "Missing"],
                                      cwd=root, env=clean, capture_output=True, timeout=30)
            assert rejected.returncode and b"ARP-PBR-CLIP" in rejected.stderr
            print("ARP-EVIDENCE pbr.publish/v1", flush=True)
            print("ARP-EVIDENCE animation.pbr-bindings/v1", flush=True)
            verify_pbr_frame([exe], root, clean)
            verify_terrain([exe], terrain_id, root, clean)
            verify_drop([landed / "MyGame.exe"], terrain_id, root, clean)
            print("ARP-EVIDENCE terrain.publish/v1", flush=True)
            verify_character([character / "MyGame.exe"], root, clean)
            verify_joint_point(character / "MyGame.exe", root, clean)
            relocated = root / "Moved character"
            remove_test_kit(blue, relocate_to=relocated)
            blue = relocated
            for delivery, trusted in ((character, original_receipt), (blue, final_receipt)):
                checked = subprocess.check_output([sys.executable, checker, delivery, trusted],
                                                  cwd=root, env=clean, timeout=30)
                assert json.loads(checked)["status"] == "ok"
            wrong = subprocess.run([sys.executable, checker, blue, original_receipt],
                                   cwd=root, env=clean, capture_output=True, timeout=30)
            assert wrong.returncode and json.loads(wrong.stdout)["changed"] == ["assets/model.glb"]
            verify_joint_point(blue / "MyGame.exe", root, clean)
            print("ARP-EVIDENCE release.model-receipt/v1", flush=True)
            print("ARP-EVIDENCE animation.appearance/v1", flush=True)
            verify_joint_point(changed_rig / "MyGame.exe", root, clean, reach=True)
            print("ARP-EVIDENCE character-joint-point/v1", flush=True)
            print("ARP-EVIDENCE character-world-point/v1", flush=True)
            print("ARP-EVIDENCE pbr-project/v2", flush=True)
            print("ARP-EVIDENCE terrain-project/v2", flush=True)
            print("ARP-EVIDENCE character-project/v2", flush=True)
            return
        if args.game == "component":
            check = [*create[:3], "--check", *create[6:]]
            runtime = sdk / "bin/libwinpthread-1.dll"
            original_runtime = runtime.read_bytes()
            runtime.write_bytes(b"wrong runtime")
            altered = subprocess.run(check, cwd=root, env=env, capture_output=True, timeout=45)
            assert altered.returncode and not altered.stdout and b"ARP-PROJECT-RUNTIME-CONTENT" in altered.stderr
            runtime.write_bytes(original_runtime)
            package = sdk / "lib/cmake/ArpGame/ArpGameConfig.cmake"
            config = package.read_bytes()
            sdk_version = json.loads((sdk / "share/ArpGame/target.json").read_bytes())["version"]
            version_test = f'CMAKE_CXX_COMPILER_VERSION VERSION_EQUAL "{sdk_version}"'.encode()
            assert config.count(version_test) == 1
            # Exercise the installed package's actual ABI rejection, before creating a user project.
            package.write_bytes(config.replace(version_test, b'CMAKE_CXX_COMPILER_VERSION VERSION_EQUAL "0.0.0"'))
            mismatch = subprocess.run(check, cwd=root, env=env, capture_output=True, timeout=45)
            assert mismatch.returncode and not mismatch.stdout and b"ARP-SDK-BINARY-ABI-MISMATCH" in mismatch.stderr
            package.write_bytes(config)
            ready = json.loads(subprocess.check_output(check, cwd=root, env=env, timeout=90))
            assert ready["linkedProfile"] == "minimal" and not project.exists()
            print("ARP-EVIDENCE sdk.windows-preflight/v1", flush=True)
            created = build_receipt(create, project / "release")
            assert created["sdkTarget"]["runtimeSha256"][runtime.name] == hashlib.sha256(original_runtime).hexdigest()
            rules = project / "CMakeLists.txt"
            normal = rules.read_bytes()
            install_runtime = b"install(FILES ${ARP_GAME_RUNTIME_FILES} DESTINATION .)"
            assert normal.count(install_runtime) == 1
            rules.write_bytes(normal.replace(install_runtime, b""))
            rejected = root / "Omitted runtime"
            build_receipt([*create, "--publish", rejected], None, b"ARP-PROJECT-RUNTIME-MISSING")
            assert not rejected.exists()
            rules.write_bytes(normal)
            print("ARP-EVIDENCE sdk.runtime-imports/v1", flush=True)
            shutil.copytree(project / "release", release)
            script = project / created["script"]
            original = script.read_text(encoding="utf-8")
            faster, broken = root / "Double speed", root / "Wrong argument"
            moved = root / "Moved sign"
            retargeted = root / "Retargeted marker"
            changed = root / "Host changes"
            for output, old, new in ((moved, "offset.set_translation(2.0,", "offset.set_translation(5.0,"),
                                     (retargeted, "target.set_translation(16.0,", "target.set_translation(19.0,"),
                                     (broken, "on_fixed_update(self, dt: float)", "on_fixed_update(self, dt: int)")):
                assert original.count(old) == 1
                script.write_text(original.replace(old, new), encoding="utf-8")
                build(args.cmake, "--build", project / "build")
                build(args.cmake, "--install", project / "build", "--prefix", output)
            script.write_text(original, encoding="utf-8")
            host = project / "component.cpp"
            source = host.read_text(encoding="utf-8")
            for old, new in (("facts.spawnPoint = {2, 3, -4}", "facts.spawnPoint = {8, 3, -4}"),
                             ("walkSpeed = 4.0f", "walkSpeed = 8.0f"),
                             ("view.set_local_xy(5, 4)", "view.set_local_xy(9, 4)")):
                assert source.count(old) == 1
                source = source.replace(old, new)
            host.write_text(source, encoding="utf-8")
            build(args.cmake, "--build", project / "build")
            build(args.cmake, "--install", project / "build", "--prefix", changed)
            # Only edited sources survive. The previous SDK path and build cache are unavailable.
            host.write_text((skill / "examples/project/component.cpp").read_text(encoding="utf-8"), encoding="utf-8")
            new_source = root / "Moved game sources"
            shutil.copytree(project, new_source, ignore=shutil.ignore_patterns("build", "release"))
            remove_test_kit(project)
            sdk = sdk.rename(root / "Moved SDK")
            publish = [*create[:2], sdk, new_source, *create[4:], "--publish", faster]
            edited = new_source / created["script"]
            edited.write_text(')ARP_SCRIPT"', encoding="utf-8")
            build_receipt(publish, faster, b"ARP-PROJECT-CONFIGURE")
            assert not faster.exists() and not list(root.glob(".arp-publish-*"))
            assert original.count("4.0 * dt") == 1
            edited.write_text(original.replace("4.0 * dt", "8.0 * dt"), encoding="utf-8")
            published = build_receipt(publish, faster)
            assert published["package"]["files"] == created["package"]["files"]
            assert published["package"]["sha256"]["MyGame.exe"] != created["package"]["sha256"]["MyGame.exe"]
            build_receipt(publish, faster, b"ARP-PROJECT-PUBLISH-OUTPUT")
            assert not (new_source / "build").exists()
            probe = shutil.copyfile(skill / "scripts/verify_window.py", root / "verify_window.py")
            for directory in (skill, new_source, sdk):
                remove_test_kit(directory)
            clean = dict(env, PATH=str(system))
            for package, positions in ((release, "1,1,2"), (faster, "2,2,4")):
                result = subprocess.run([package / "MyGame.exe"], cwd=root, env=clean,
                                        capture_output=True, text=True, timeout=20)
                assert result.returncode == 0 and result.stdout.splitlines() == [
                    f"ARP-GAME-READY component positions={positions} live=0",
                    "create enable start fixed update late disable enable fixed update late disable destroy"], result
            failure = subprocess.run([broken / "MyGame.exe"], cwd=root, env=clean,
                                     capture_output=True, text=True, timeout=20)
            assert failure.returncode == 1 and "ARP-SCRIPT-COMPONENT-HOOK-SIGNATURE" in failure.stderr, failure
            print("ARP-EVIDENCE script.component-project/v1", flush=True)
            for mode in ("self", "scene"):
                identity = subprocess.run([exe, "--identity", mode], cwd=root, env=clean,
                                          capture_output=True, text=True, timeout=20)
                assert identity.returncode == 0 and identity.stdout.strip() == (
                    "ARP-COMPONENT-IDENTITY points=7 live=0"), identity
            stale = subprocess.run([exe, "--identity", "stale"], cwd=root, env=clean,
                                   capture_output=True, text=True, timeout=20)
            assert stale.returncode == 1 and "ARP-IDENTITY-STALE" in stale.stderr and not stale.stdout, stale
            print("ARP-EVIDENCE script.component-identity/v2", flush=True)
            for package, mode, local_z, world_x in ((release, "local", 2, 12), (release, "world", 6, 16),
                                                    (retargeted, "world", 9, 19)):
                pose = subprocess.run([package / "MyGame.exe", "--pose", mode], cwd=root, env=clean,
                                      capture_output=True, text=True, timeout=20)
                assert pose.returncode == 0 and pose.stdout.strip() == (
                    f"ARP-COMPONENT-POSE localZ={local_z} worldX={world_x}"), pose
            for mode, point in (("ride", (10 + math.sqrt(2), 2 + math.sqrt(2), 0)),
                                ("ride-local", (0, 0, 2))):
                result = subprocess.check_output([exe, "--pose", mode], cwd=root, env=clean, timeout=20)
                assert math.dist(json.loads(result)["point"], point) < 1e-5, result
            for mode, code, diagnostic in (("wrong-space", 1, "ARP-POSE-SPACE expectedX=16 actualX=10"),
                                           ("empty", 1, "ARP-RAIL-EMPTY"), ("outside", 1, "ARP-RAIL-OUTSIDE"),
                                           ("bad", 2, "ARP-COMPONENT-ARGS")):
                pose = subprocess.run([exe, "--pose", mode], cwd=root, env=clean,
                                      capture_output=True, text=True, timeout=20)
                assert pose.returncode == code and diagnostic in pose.stderr and not pose.stdout, pose
            print("ARP-EVIDENCE script.component-pose/v1", flush=True)
            failed = subprocess.run([exe, "--diagnose", "invalid"], cwd=root, env=clean,
                                    capture_output=True, text=True, timeout=20)
            assert failed.returncode == 1 and not failed.stdout, failed
            assert all(label in failed.stderr for label in ("ARP-ROUND-FAILED hook=on_update",
                       "ARP-ROUND-DURATION", "RoundLimit.on_update", "logic.arp:")), failed
            repaired = subprocess.run([exe, "--diagnose", "valid"], cwd=root, env=clean,
                                      capture_output=True, text=True, timeout=20)
            assert repaired.returncode == 0 and repaired.stdout.strip() == "ARP-COMPONENT-ROUND state=ok", repaired
            print("ARP-EVIDENCE script.component-diagnose/v1", flush=True)
            for package, mode, created, guard, x in ((release, "local", 1, 0, 2), (release, "server", 2, 1, 2),
                                                     (changed, "local", 1, 0, 8)):
                profile = subprocess.run([package / "MyGame.exe", "--world", mode], cwd=root, env=clean,
                                         capture_output=True, text=True, timeout=20)
                assert profile.returncode == 0 and profile.stdout.strip() == (
                    f"ARP-COMPONENT-PROFILE created={created} guard={guard} spawn={x},3,-4"), profile
            zone = subprocess.run([exe, "--world", "zone"], cwd=root, env=clean,
                                  capture_output=True, text=True, timeout=20)
            assert zone.returncode == 0 and zone.stdout.splitlines() == [
                "ARP-PROFILE-ZONE seed=73", "ARP-COMPONENT-PROFILE created=1 guard=0 spawn=2,3,-4"], zone
            for mode, reason in (("missing", "MISSING"), ("no-spawn", "SPAWN"), ("no-player", "ROSTER"),
                                 ("physics", "PHYSICS"), ("shadows", "SHADOWS"), ("prototype", "PROTOTYPE"),
                                 ("baseline", "BASELINE"), ("direction", "DIRECTION"), ("energy", "ENERGY"),
                                 ("color", "COLOR"), ("paused", "PAUSED")):
                failed = subprocess.run([exe, "--world", mode], cwd=root, env=clean,
                                        capture_output=True, text=True, timeout=20)
                assert failed.returncode == 1 and f"ARP-PROFILE-{reason}" in failed.stderr and not failed.stdout, failed
            print("ARP-EVIDENCE script.component-profile/v1", flush=True)
            for package, mode, state, valid, current in (
                    (release, "still", "still", 1, 2), (release, "move", "moved", 1, 5),
                    (release, "pan", "panned", 1, 2), (release, "cut", "reset", 0, 2),
                    (release, "paused", "paused", 1, 2),
                    (release, "resize", "projection", 0, 2), (changed, "move", "moved", 1, 9)):
                history = subprocess.run([package / "MyGame.exe", "--history", mode], cwd=root, env=clean,
                                         capture_output=True, text=True, timeout=20)
                assert history.returncode == 0 and history.stdout.strip() == (
                    f"ARP-COMPONENT-HISTORY state={state} valid={valid} previous=2 current={current}"), history
            for mode, reason in (("missing", "MISSING"), ("invalid", "PROJECTION")):
                failed = subprocess.run([exe, "--history", mode], cwd=root, env=clean,
                                        capture_output=True, text=True, timeout=20)
                assert failed.returncode == 1 and f"ARP-CAMERA-{reason}" in failed.stderr and not failed.stdout, failed
            print("ARP-EVIDENCE script.component-camera/v1", flush=True)
            for package, mode, player, camera, pin in (
                    (release, "right", "1,2,2", "2,2,2", 1),
                    (release, "left", "-1,-2,-2", "0,-2,-2", -1),
                    (release, "focus", "1,1,1", "2,1,1", 1),
                    (changed, "right", "2,4,4", "3,4,4", 2)):
                motion = subprocess.run([package / "MyGame.exe", "--drive", mode], cwd=root, env=clean,
                                        capture_output=True, text=True, timeout=20)
                assert motion.returncode == 0 and motion.stdout.strip() == (
                    f"ARP-COMPONENT-DRIVE player={player} camera={camera} pin={pin}"), motion
            rejected = subprocess.run([exe, "--drive", "wrong-map"], cwd=root, env=clean,
                                      capture_output=True, text=True, timeout=20)
            assert rejected.returncode == 1 and "INPUT-ACTION-MAP-MISMATCH" in rejected.stderr
            assert not rejected.stdout, rejected
            print("ARP-EVIDENCE input.component-drive/v1", flush=True)
            for package, step in ((release, 1), (changed, 2)):
                window = [sys.executable, probe, "--component", "--exe", package / "MyGame.exe",
                          "--step", str(step)]
                report = json.loads(subprocess.check_output(window, cwd=root, env=clean, timeout=35))
                assert report["type"] == "arp.window-pilot/1"
                frames = report["frames"]
                assert all(frames[t]["consumed"] == 1 and not frames[t]["mark"]
                           for t in ("resume", "repeat", "release"))
                assert frames["held"]["pin"] == step and frames["held"]["player"] == 2 * step
                assert frames["lost"]["lost"] == 1 and frames["newPress"]["pin"] == 2 * step
                bad = subprocess.run([*window, "--wrong-key"], cwd=root, env=clean, capture_output=True, timeout=35)
                assert bad.returncode and b"ARP-INPUT-PROBE-STATE mark" in bad.stderr and not bad.stdout, bad
            print("ARP-EVIDENCE input.component-window/v1", flush=True)
            for amount in ("5", "19"):
                result = subprocess.run([exe, "--events", amount], cwd=root, env=clean,
                                        capture_output=True, text=True, timeout=20)
                assert result.returncode == 0 and result.stdout.strip() == (
                    f"ARP-COMPONENT-EVENTS first=0 second={amount} sender=0 replacement=0 live=0"), result
            for amount, code, reason in (("0", 1, "ARP-MAIL-AMOUNT"), ("one", 2, "ARP-COMPONENT-ARGS")):
                result = subprocess.run([exe, "--events", amount], cwd=root, env=clean,
                                        capture_output=True, text=True, timeout=20)
                assert result.returncode == code and reason in result.stderr, result
            print("ARP-EVIDENCE script.component-events/v1", flush=True)
            for package, mode, world, local in ((release, "local", "12,32,32,37", 2),
                                                 (release, "world", "12,12,12,17", -18),
                                                 (moved, "local", "15,35,35,40", 5),
                                                 (moved, "world", "15,15,15,20", -15)):
                result = subprocess.run([package / "MyGame.exe", "--hierarchy", mode],
                                        cwd=root, env=clean, capture_output=True, text=True, timeout=20)
                assert result.returncode == 0 and result.stdout.strip() == (
                    f"ARP-COMPONENT-HIERARCHY world={world} local={local} trace=ESUUDEU"), result
            for mode, code, reason in (("cycle", 1, "ARP-HIERARCHY-CYCLE"), ("bad", 2, "ARP-COMPONENT-ARGS")):
                result = subprocess.run([exe, "--hierarchy", mode], cwd=root, env=clean,
                                        capture_output=True, text=True, timeout=20)
                assert result.returncode == code and reason in result.stderr, result
            print("ARP-EVIDENCE script.component-hierarchy/v1", flush=True)
            for package, mode, positions in ((release, "replace", "1,1,2,1"), (faster, "replace", "2,2,4,2"),
                                              (release, "behavior", "1,1,2,1"), (release, "pose-only", "1,2,3,1")):
                result = subprocess.run([package / "MyGame.exe", "--motion", mode],
                                        cwd=root, env=clean, capture_output=True, text=True, timeout=20)
                pause = "fixed update late" if mode == "pose-only" else "disable enable"
                assert result.returncode == 0 and result.stdout.splitlines() == [
                    f"ARP-GAME-READY component positions={positions} live=0",
                    f"create enable start fixed update late {pause} fixed update late disable destroy "
                    "create enable start fixed update late disable destroy"], result
            result = subprocess.run([exe, "--motion", "transform"], cwd=root, env=clean,
                                    capture_output=True, text=True, timeout=20)
            assert result.returncode == 1 and "ARP-MOTION-REQUIRED" in result.stderr, result
            print("ARP-EVIDENCE script.component-motion/v1", flush=True)
            print("ARP-EVIDENCE engine.republish/v1", flush=True)
            for package, mode, generations, home, visit in (
                (release, "roundtrip", "1,2,3", 2, 1),
                (release, "cancel", "1,1,1", 2, 0),
                (faster, "roundtrip", "1,2,3", 4, 2),
            ):
                result = subprocess.run([package / "MyGame.exe", "--scenes", mode], cwd=root,
                                        env=clean, capture_output=True, text=True, timeout=20)
                assert result.returncode == 0 and result.stdout.strip() == (
                    f"ARP-COMPONENT-VISIT generations={generations} origin={home} visit={visit} live=0"), result
            result = subprocess.run([exe, "--scenes", "missing"], cwd=root, env=clean,
                                    capture_output=True, text=True, timeout=20)
            assert result.returncode == 1 and "ARP-VISIT-FACTORY" in result.stderr, result
            print("ARP-EVIDENCE script.component-scenes/v2", flush=True)
            return
        if args.game == "levelpack":
            import yaml
            build(*create)
            shutil.copytree(project / "release", release)
            packer = project / "build/PackLevel.exe"
            patch = root / "Updated material.arpkg"
            clean = dict(env, PATH=str(system))
            for invalid in ("-0.1", "1.01", "nan", "inf", "0.5x", ""):
                bad = subprocess.run([packer, patch, "--roughness", invalid], cwd=root, env=clean,
                                     capture_output=True, text=True, timeout=20)
                assert bad.returncode == 2 and "ARP-PACK-ROUGHNESS" in bad.stderr and not patch.exists(), bad
            build(packer, patch, "--roughness", "0.75")
            overwrite = subprocess.run([packer, patch, "--roughness", "0.5"], cwd=root, env=clean,
                                       capture_output=True, text=True, timeout=20)
            assert overwrite.returncode == 1 and "ARP-PACK-OUTPUT" in overwrite.stderr, overwrite
            author = project / "pack_level.cpp"
            original = author.read_text(encoding="utf-8")
            assert original.count("finish.roughnessFactor = 0.25f") == 1
            author.write_text(original.replace("finish.roughnessFactor = 0.25f",
                                               "finish.roughnessFactor = 0.75f"), encoding="utf-8")
            edited = root / "Updated gallery"
            build_receipt([*create, "--publish", edited], edited)
            incompatible = root / "Different scene layout"
            assert original.count('createObject("Pedestal")') == 1
            author.write_text(original.replace('createObject("Pedestal")', 'createObject("Stand")'),
                              encoding="utf-8")
            build(args.cmake, "--build", project / "build")
            build(args.cmake, "--install", project / "build", "--prefix", incompatible)
            refused = root / "Incompatible release"
            build_receipt([*create, "--publish", refused], None, b"ARP-PACK-BINDING")
            assert not refused.exists()
            for directory in (skill, project, sdk):
                remove_test_kit(directory)
            def launch(path, code, expected, *options):
                result = subprocess.run([path / "MyGame.exe", *options], cwd=root, env=clean,
                                        capture_output=True, text=True, timeout=20)
                assert result.returncode == code and expected in result.stdout + result.stderr, result
                if code:
                    assert "ARP-LEVELPACK-READY" not in result.stdout, result
                if code and options == ("--async",):
                    assert "ARP-PACK-ASYNC-FAILED callbacks=1 committed=0 records=0" in result.stderr, result
                if options and not code:
                    assert "ARP-PACK-ASYNC callbacks=1 committed=1 reads=" in result.stdout, result
                return result
            assert not (release / "PackLevel.exe").exists()
            launch(release, 0, "ARP-LEVELPACK-READY entries=2 roughness=0.25")
            launch(release, 0, "ARP-PACK-UPDATED from=0.25 to=0.75 generation=2 released=2",
                   "--update", patch)
            launch(edited, 0, "ARP-LEVELPACK-READY entries=2 roughness=0.75")
            launch(release, 0, "roughness=0.25", "--async")
            launch(edited, 0, "roughness=0.75", "--async")
            retried = launch(release, 0, "roughness=0.25", "--cancel-retry")
            assert retried.stdout.splitlines()[0] == "ARP-PACK-CANCELLED callbacks=1 committed=0 records=0", retried
            rejected = launch(release, 1, "ARP-PACK-REJECTED", "--reject")
            assert "callbacks=0" in rejected.stderr, rejected
            package = edited / "Gallery.arpkg"
            launch(release, 0, "ARP-PACK-UPDATED from=0.25 to=0.75 generation=2 released=2",
                   "--update", package)
            launch(edited, 0, "ARP-PACK-UPDATED from=0.75 to=0.25 generation=2 released=2",
                   "--update", release / "Gallery.arpkg")
            refused = launch(release, 2, "ARP-PACK-RETAINED roughness=0.25 generation=1",
                             "--update", incompatible / "Gallery.arpkg")
            assert "ARP-PACK-BINDING" in refused.stderr and "committed=1" in refused.stdout, refused
            assert "ARP-PACK-UPDATED" not in refused.stdout, refused
            meta = package / "resources/scene.arpres.yaml"
            material = package / "resources/material.arpres.yaml"
            scene = yaml.safe_load(meta.read_text(encoding="utf-8"))
            finish = yaml.safe_load(material.read_text(encoding="utf-8"))
            assert scene["dependencies"] == [{"id": finish["resourceId"],
                                               "usage": "scene/resource/MaterialResource"}]
            backup = material.read_bytes()
            material.unlink()
            launch(edited, 1, "ARP-PACK-CLOSURE")
            launch(edited, 1, "ARP-PACK-ASYNC-FAILED", "--async")
            refused = launch(release, 2, "ARP-PACK-RETAINED roughness=0.25 generation=1",
                             "--update", package)
            assert "committed=0 records=0" in refused.stderr and "ARP-PACK-UPDATED" not in refused.stdout, refused
            material.write_bytes(backup)
            document = package / "scene.yaml"
            saved = document.read_bytes()
            document.write_bytes(saved + b"\n")
            launch(edited, 1, "ARP-PACK-CLOSURE")
            launch(edited, 1, "ARP-PACK-ASYNC-FAILED", "--async")
            document.write_bytes(saved)
            manifest = package / "manifest.arpkg.yaml"
            original_manifest = manifest.read_bytes()
            mapping = yaml.safe_load(original_manifest)
            mapping.pop("closure")
            manifest.write_text(yaml.safe_dump(mapping, sort_keys=False), encoding="utf-8")
            launch(edited, 1, "PACKAGE-IO-CLOSURE-REQUIRED", "--async")
            manifest.write_bytes(original_manifest)
            launch(edited, 0, "roughness=0.75", "--async")
            launch(edited, 0, "ARP-LEVELPACK-READY entries=2 roughness=0.75")
            print("ARP-EVIDENCE scene.package-async/v1", flush=True)
            print("ARP-EVIDENCE scene.package-update/v2", flush=True)
            print("ARP-EVIDENCE scene.package-material/v1", flush=True)
            print("ARP-EVIDENCE scene.levelpack-publish/v1", flush=True)
            return
        if args.game == "levels":
            import yaml
            build(*create)
            shutil.copytree(project / "release", release)
            garden = project / "garden.yaml"
            document = yaml.safe_load(garden.read_text(encoding="utf-8"))
            document["objects"][0]["transform"]["translation"]["fields"]["x"] = 9.0
            garden.write_text(yaml.safe_dump(document, sort_keys=False), encoding="utf-8")
            edited = root / "New destination"
            publish = [*create, "--publish", edited]
            updated = garden.read_bytes()
            garden.write_bytes((project / "station.yaml").read_bytes())
            build_receipt(publish, None, b"ARP-SCENE-ASSET-CONTRACT")
            assert not edited.exists()
            garden.write_bytes(updated)
            build_receipt(publish, edited)
            for directory in (skill, project, sdk):
                remove_test_kit(directory)
            def launch(path, code, expected):
                result = subprocess.run([path / "MyGame.exe"], cwd=root, env=dict(env, PATH=str(system)),
                                        capture_output=True, text=True, timeout=20)
                assert result.returncode == code and expected in result.stdout + result.stderr, result
                if code == 2:
                    assert "ARP-LEVEL-RETAINED active=Station x=-3 generation=1" in result.stderr, result
                    assert "ARP-LEVELS-READY" not in result.stdout, result
            launch(release, 0, "ARP-LEVELS-READY from=-3 to=6 generation=2 released=2")
            launch(edited, 0, "ARP-LEVELS-READY from=-3 to=9 generation=2 released=2")
            target = edited / "assets/garden.yaml"
            target.unlink()
            launch(edited, 2, "ARP-LEVEL-LOAD garden.yaml")
            shutil.copyfile(edited / "assets/station.yaml", target)
            launch(edited, 2, "ARP-SCENE-ASSET-CONTRACT")
            target.write_text("objects: [", encoding="utf-8")
            launch(edited, 2, "ARP-SCENE-ASSET-YAML")
            document["name"] = "Spawn"
            target.write_text(yaml.safe_dump(document, sort_keys=False), encoding="utf-8")
            launch(edited, 2, "ARP-LEVEL-SPAWN garden.yaml")
            document["name"] = "Garden"
            document["objects"][0]["properties"]["active"] = False
            target.write_text(yaml.safe_dump(document, sort_keys=False), encoding="utf-8")
            launch(edited, 2, "ARP-LEVEL-SPAWN garden.yaml")
            document["objects"][0]["properties"]["active"] = True
            document["objects"][0]["properties"]["name"] = "Missing"
            target.write_text(yaml.safe_dump(document, sort_keys=False), encoding="utf-8")
            launch(edited, 2, "ARP-LEVEL-SPAWN garden.yaml")
            shutil.copyfile(release / "assets/garden.yaml", target)
            launch(edited, 0, "ARP-LEVELS-READY from=-3 to=6 generation=2 released=2")
            print("ARP-EVIDENCE scene.resource-levels/v1", flush=True)
            print("ARP-EVIDENCE scene.levels-publish/v1", flush=True)
            return
        if args.game == "tilemap":
            import yaml
            build(*create)
            shutil.copytree(project / "release", release)
            level = project / "map.yaml"
            layout = yaml.safe_load(level.read_text(encoding="utf-8"))
            cells = layout["chunks"][0]["layers"][0]["cells"]
            assert [cell["tileId"] for cell in cells] == [1, 2]
            cells[1]["tileId"] = 1
            level.write_text(yaml.safe_dump(layout, sort_keys=False), encoding="utf-8")
            stale = root / "Old probes"
            build(args.cmake, "--install", project / "build", "--prefix", stale)
            description = project / "room.yaml"
            room = yaml.safe_load(description.read_text(encoding="utf-8"))
            room["probes"][1]["hits"] = 0
            description.write_text(yaml.safe_dump(room, sort_keys=False), encoding="utf-8")
            changed = root / "Open route"
            build(args.cmake, "--install", project / "build", "--prefix", changed)
            dungeon = root / "Dungeon inputs"
            shutil.copytree(skill / "examples/dungeon", dungeon)
            author = root / "Map project"
            generate = [author if arg == project else arg for arg in create] + ["--tile-room", dungeon]
            spec = dungeon / "room.yaml"
            full = yaml.safe_load(spec.read_text(encoding="utf-8"))
            clip = full["animations"][0]
            frame = clip["frames"][0]
            first_id = frame["spriteId"]
            second_id = clip["frames"][1]["spriteId"]
            for record, key, bad, issue in (
                    (frame, "spriteId", full["mapId"], b"ARP-2D-ANIMATION-FRAME-INVALID"),
                    (clip, "loop", False, b"ARP-2D-TILEMAP-ANIMATION-CONTRACT"),
                    (clip, "resourceId", full["sprites"][0]["resourceId"], b"ARP-ROOM-ANIMATION-ID"),
                    (full, "contractVersion", 1, b"ARP-ROOM-CONTRACT")):
                original, record[key] = record[key], bad
                spec.write_text(yaml.safe_dump(full, sort_keys=False), encoding="utf-8")
                failed = subprocess.run(generate, cwd=root, env=env, capture_output=True, timeout=30)
                assert failed.returncode and issue in failed.stderr and not author.exists(), failed
                record[key] = original
            spec.write_text(yaml.safe_dump(full, sort_keys=False), encoding="utf-8")
            build(*generate)
            full_map = root / "Standalone dungeon"
            shutil.copytree(author / "release", full_map)
            frame["seconds"] = 0.32
            (author / "room.yaml").write_text(yaml.safe_dump(full, sort_keys=False), encoding="utf-8")
            slower = root / "Slower loop"
            build(args.cmake, "--install", author / "build", "--prefix", slower)
            for directory in (skill, project, sdk, dungeon, author):
                remove_test_kit(directory)

            def run_map(directory, *arguments, error=None):
                result = subprocess.run([directory / "MyGame.exe", *arguments], cwd=root,
                                        env=dict(env, PATH=str(system)), timeout=20, capture_output=True)
                if error:
                    assert result.returncode != 0 and error in result.stderr, result
                    return
                assert result.returncode == 0, result
                return json.loads(result.stdout)

            wall = ["--probe", "1.5", "0.5", "0.2"]
            view = ["--view", "0", "0", "4", "4"]
            assert run_map(release, *wall) == {"hits": 1}
            assert run_map(release, "--probe", "0.5", "0.5", "0.2") == {"hits": 0}
            assert run_map(release, *view) == {"chunks": 1, "cells": 2, "colliders": 1}
            assert run_map(release, "--view", "8", "0", "4", "4") == {"chunks": 0, "cells": 0, "colliders": 0}
            run_map(release, "--view", "0", "0", "0", "4", error=b"ARP-2D-TILEMAP-VIEWPORT")
            run_map(release, "--probe", "0", "0", "0.2", error=b"ARP-ROOM-PROBE-BOUNDS")
            run_map(release, "--probe", "nan", "0", "0.2", error=b"ARP-TILE-ARGS")
            run_map(stale, *wall, error=b"ARP-ROOM-HITS probe=1 expected=1 actual=0")
            assert run_map(changed, *wall) == {"hits": 0}
            assert run_map(changed, *view) == {"chunks": 1, "cells": 2, "colliders": 0}
            for package, colliders in ((release, 1), (changed, 0)):
                assert run_map(package, "--render") == {
                    "frames": 3, "cells": 2, "draws": 1, "colliders": colliders}
            shader = release / "shaders/scene_2d_sprites.spv"
            shader.rename(release / "missing.spv")
            run_map(release, "--render", error=b"ARP-TILE-PIPELINE")
            assert run_map(release, *wall) == {"hits": 1}
            print("ARP-EVIDENCE renderer.tilemap/v1", flush=True)
            (changed / "assets/atlas.png").rename(changed / "missing.png")
            run_map(changed, *wall, error=b"ARP-ROOM-READ")
            print("ARP-EVIDENCE 2d.tilemap-project/v1", flush=True)
            assert run_map(full_map, "--view", "-16", "-16", "32", "32") == {
                "chunks": 16, "cells": 1156, "colliders": 128}
            assert run_map(full_map, "--probe", "-15.5", "-15.5", "0.2") == {"hits": 1}
            assert run_map(full_map, "--probe", "0.5", "0.5", "0.2") == {"hits": 0}
            for directory, seconds, expected in (
                    (full_map, "0", 4), (full_map, "0.16", 0), (full_map, "0.20", 0),
                    (full_map, "0.32", 4), (slower, "0.20", 4), (slower, "0.35", 0)):
                assert run_map(directory, "--sample", seconds, first_id) == {"instances": expected}
                assert run_map(directory, "--sample", seconds, second_id) == {"instances": 4 - expected}
            run_map(full_map, "--sample", "-1", first_id, error=b"ARP-2D-TILEMAP-TIME")
            run_map(full_map, "--sample", "0", full["mapId"], error=b"ARP-TILE-SPRITE-ID")
            for directory in (full_map, slower):
                assert run_map(directory, "--render", "0.20") == {
                    "frames": 3, "cells": 1156, "draws": 1, "colliders": 128}
            print("ARP-EVIDENCE 2d.animated-map/v1", flush=True)
            return
        if args.game == "cooked":
            # Use a new logical asset, not the IDs in the documented streaming fixture.
            package = root / "Resource tools"
            tools = package / "tools"
            source = package / "examples/atlas.png"
            loose, packed = root / "Source cook", root / "Delivery"
            identity = str(uuid.uuid4())
            clean = dict(env, PATH=str(system))
            build(tools / "arp_texture_cook.exe", source, loose, identity, "linear", "opaque")
            build(tools / "arp_resource_cook.exe", "--pack", loose, packed)
            inspect = [tools / "arp_cooked_texture.exe", "--input"]
            catalog = json.loads(subprocess.check_output([*inspect, packed, "--catalog"], cwd=root,
                                                         env=clean, timeout=30))
            assert catalog["type"] == "arp.cooked-catalog/1" and len(catalog["entries"]) == 1
            entry = catalog["entries"][0]
            assert entry["resourceId"] == identity and entry["resourceType"] == "TextureResource", entry
            assert entry["dependencies"] == [] and entry["payloadBytes"] > 0 and entry["contentVersion"]
            # Map columns explicitly. The first and last have different metadata
            # so a catalog-order or filename-based selection cannot pass both runs.
            left, middle, right = [str(uuid.uuid4()) for _ in range(3)]
            grid_source, grid = root / "Grid cook", root / "Grid delivery"
            build(tools / "arp_texture_cook.exe", source, grid_source, middle, "linear", "alpha",
                  source, right, "srgb", "alpha", source, left, "linear", "opaque")
            build(tools / "arp_resource_cook.exe", "--pack", grid_source, grid)
            remove_test_kit(grid_source)
            material = root / "Material Cook"
            build(tools / "arp_resource_cook.exe", "--package", package / "examples/minimal-package", material)
            materials = json.loads(subprocess.check_output([*inspect, material, "--catalog"],
                                                           cwd=root, env=clean, timeout=30))
            other = materials["entries"][0]
            assert other["resourceType"] == "MaterialResource", other
            failure = subprocess.run([*inspect, material, other["resourceId"]], cwd=root, env=clean,
                                     capture_output=True, timeout=30)
            assert failure.returncode and b"ARP-TEXTURE-NOT-FOUND" in failure.stderr, failure
            paint, base, unused = [str(uuid.uuid4()) for _ in range(3)]
            bound = root / "Bound material"
            palette = root / "Palette"
            cook = [tools / "arp_texture_cook.exe", source, bound, unused, "linear", "opaque",
                    source, base, "srgb", "alpha", "--material", paint]
            for target, error in ((paint, b"ARP-MATERIAL-IDENTITY"), (str(uuid.uuid4()), b"COOKED-MISSING-DEPENDENCY")):
                missing = subprocess.run([*cook, target], cwd=root, env=clean, capture_output=True, timeout=30)
                assert missing.returncode and error in missing.stderr and not bound.exists(), missing
            build(*cook, base)
            build(tools / "arp_resource_cook.exe", "--pack", bound, palette)
            edges = json.loads(subprocess.check_output([*inspect, palette, "--catalog"], cwd=root,
                                                       env=clean, timeout=30))
            by_id = {item["resourceId"]: item for item in edges["entries"]}
            assert set(by_id) == {paint, base, unused} and by_id[paint]["resourceType"] == "MaterialResource"
            assert by_id[paint]["dependencies"] == [{"resourceId": base, "expectedType": "TextureResource",
                                                      "usage": "texture/baseColor"}], edges
            expected = {"materialId": paint, "baseColorTextureId": base, "rgbaBytes": 512,
                        "srgb": True, "retained": True, "released": True}
            preview = subprocess.check_output([*inspect, palette, "--material", paint], cwd=root,
                                               env=clean, timeout=30)
            assert json.loads(preview) == expected
            # Keep input order and resource identities fixed. Only change the material binding.
            rebound = root / "Rebound palette"
            build(*cook, unused)
            build(tools / "arp_resource_cook.exe", "--pack", bound, rebound)
            changed = json.loads(subprocess.check_output([*inspect, rebound, "--catalog"], cwd=root,
                                                         env=clean, timeout=30))
            revised = {item["resourceId"]: item for item in changed["entries"]}
            assert revised[paint]["contentVersion"] != by_id[paint]["contentVersion"]
            assert revised[base] == by_id[base] and revised[unused] == by_id[unused]
            second = json.loads(subprocess.check_output([*inspect, rebound, "--material", paint], cwd=root,
                                                        env=clean, timeout=30))
            assert second == dict(expected, baseColorTextureId=unused, srgb=False), second
            for path in (package, loose, material, bound):
                remove_test_kit(path)
            build(*create, "--delivery", palette)
            binding_file = project / "cooked.binding.json"
            initial = json.loads(binding_file.read_bytes())
            assert initial["type"] == "arp.cooked-binding/1"
            assert {e["resourceId"] for e in initial["entries"]} == set(by_id)
            publish = [*create, "--publish", release]
            for name in ("catalog.arpbin", "payload.arpbin"):
                shutil.copyfile(rebound / name, project / name)
            build_receipt(publish, None, b"ARP-PROJECT-COOKED-BINDING")
            assert not release.exists()
            # Admit a new selection only with a reviewed binding from the same isolated skill.
            for name in ("catalog.arpbin", "payload.arpbin"):
                shutil.copyfile(packed / name, project / name)
            payload = project / "payload.arpbin"
            valid = payload.read_bytes()
            payload.write_bytes(bytes([valid[0] ^ 1]) + valid[1:])
            probe = [skill / "tools/arp_cooked_texture.exe", "--input", project]
            assert json.loads(subprocess.check_output([*probe, "--catalog"], cwd=root, env=clean)) == catalog
            build_receipt(publish, None, b"ARP-COOKED-LOAD")
            assert not release.exists()
            payload.write_bytes(valid)
            approved = subprocess.check_output([*probe, "--check-package"], cwd=root, env=clean, timeout=30)
            assert json.loads(approved)["entries"][0]["resourceId"] == identity
            binding_file.write_bytes(approved)
            build_receipt(publish, release)
            assert not list(release.rglob("cooked.binding.json"))
            for path in (rebound, packed, project, sdk, skill):
                remove_test_kit(path)
            assert json.loads(subprocess.check_output([exe, "--check-package"], cwd=root, env=clean,
                                                      timeout=30)) == json.loads(approved)
            installed = json.loads(subprocess.check_output([exe, "--catalog"], cwd=root, env=clean, timeout=30))
            assert installed == catalog
            selected = installed["entries"][0]["resourceId"]
            receipt = json.loads(subprocess.check_output([exe, selected], cwd=root, env=clean, timeout=30))
            assert receipt["released"] and not receipt["srgb"] and not receipt["alpha"], receipt
            assert receipt["version"] == entry["contentVersion"] and receipt["rgbaBytes"] == 512
            unknown = subprocess.run([exe, TEXTURE_ID], cwd=root, env=clean, capture_output=True, timeout=30)
            assert unknown.returncode and b"ARP-TEXTURE-NOT-FOUND" in unknown.stderr, unknown
            (release / "assets").rename(root / "Original single texture")
            grid.rename(release / "assets")
            columns = json.loads(subprocess.check_output([exe, "--catalog"], cwd=root, env=clean, timeout=30))
            versions = {e["resourceId"]: e["contentVersion"] for e in columns["entries"]}
            assert set(versions) == {left, middle, right}
            for first, last in ((left, right), (right, left)):
                path = [exe, "--stream", "2", first, middle, last]
                run = json.loads(subprocess.check_output(path, cwd=root, env=clean, timeout=30))
                assert run["srgb"] == run["alpha"] == (first == right), run
                assert run["version"] == versions[first] and run["released"], run
                assert (run["loads"], run["keeps"], run["unloads"], run["peak"]) == (4, 2, 4, 2), run
            for params, error in ((["2", left, middle, left], b"ARP-STREAM-DUPLICATE"),
                                  (["1", left, middle, right], b"ARP-STREAM-PLAN"),
                                  (["2", left, middle, identity], b"ARP-TEXTURE-NOT-FOUND")):
                failure = subprocess.run([exe, "--stream", *params], cwd=root, env=clean,
                                         capture_output=True, timeout=30)
                assert failure.returncode and error in failure.stderr, failure
            print("ARP-EVIDENCE resource.stream/v2", flush=True)
            (release / "assets").rename(grid)
            palette.rename(release / "assets")
            assert json.loads(subprocess.check_output([exe, "--catalog"], cwd=root, env=clean, timeout=30)) == edges
            assert json.loads(subprocess.check_output([exe, "--material", paint], cwd=root,
                                                       env=clean, timeout=30)) == expected
            wrong = subprocess.run([exe, "--material", base], cwd=root, env=clean, capture_output=True, timeout=30)
            assert wrong.returncode and b"ARP-MATERIAL-NOT-FOUND" in wrong.stderr, wrong
            print("ARP-EVIDENCE resource.material-binding/v1", flush=True)
            (release / "assets/catalog.arpbin").write_bytes(b"invalid")
            bad = subprocess.run([exe, "--catalog"], cwd=root, env=clean, capture_output=True, timeout=30)
            assert bad.returncode and b"ARP-TEXTURE-CATALOG" in bad.stderr, bad
            print("ARP-EVIDENCE resource.catalog-project/v1", flush=True)
            print("ARP-EVIDENCE resource.cooked-publish/v1", flush=True)
            return
        if args.game == "controls":
            build(*create)
            (project / "release").rename(release)
            controls = project / "controls.cpp"
            original = controls.read_text(encoding="utf-8")
            assert original.count("level.configureEventCapacity(1);") == 1
            controls.write_text(original.replace("level.configureEventCapacity(1);", "level.configureEventCapacity(2);"),
                                encoding="utf-8")
            expanded = root / "Two event slots"
            build(args.cmake, "--build", project / "build")
            build(args.cmake, "--install", project / "build", "--prefix", expanded)
            probe = root / "verify_window.py"
            shutil.copyfile(skill / "scripts/verify_window.py", probe)
            for path in (project, sdk, skill):
                remove_test_kit(path)
            clean = dict(env, PATH=str(system))
            verify_controls(exe, root, clean)
            repaired = subprocess.check_output([expanded / "MyGame.exe", "--route-full"],
                                               cwd=root, env=clean, timeout=30)
            assert json.loads(repaired) == {"menu": 0, "down": 1, "held": 1, "up": 1}
            print("ARP-EVIDENCE input.consume/v2", flush=True)
            command = [sys.executable, probe, "--exe", exe]
            result = json.loads(subprocess.check_output(command, cwd=root, env=clean, timeout=35))
            assert result["type"] == "arp.window-input/1"
            states = result["frames"]
            assert states["lost"]["released"] == 1 and states["lost"]["cancelled"] == 1
            assert states["regained"]["focusGained"] == 1 and states["regained"]["held"] == 0
            assert states["newPress"]["pressed"] == 1
            failure = subprocess.run([*command, "--wrong-key"], cwd=root, env=clean,
                                     capture_output=True, timeout=35)
            assert failure.returncode and b"ARP-INPUT-PROBE-STATE pressed" in failure.stderr, failure
            print("ARP-EVIDENCE input.window-focus/v1", flush=True)
            return
        if args.game == "lit3d":
            build(*create)
            assert not template["required"] and (project / template["host"]).is_file()
            assert template["script"] is None and (project / template["entry"]).is_file()
            (project / "release").rename(release)
            for path in (project, sdk, skill):
                remove_test_kit(path)
            verify_lighting(exe, root, dict(env, PATH=str(system)))
            print("ARP-EVIDENCE renderer.light-view/v1", flush=True)
            return
        if args.game == "gameplay":
            build(*create)
            (project / "release").rename(release)
            for path in (project, sdk, skill):
                remove_test_kit(path)
            verify_gameplay(exe, root, dict(env, PATH=str(system)))
            print("ARP-EVIDENCE scene.pending/v1", flush=True)
            print("ARP-EVIDENCE gameplay-continue/v1", flush=True)
            return
        if args.game == "network":
            build(*create)
            (project / "release").rename(release)
            script = root / "match.py"
            shutil.copyfile(project / "match.py", script)
            for path in (project, sdk, skill):
                remove_test_kit(path)
            verify_match(script, exe, root, dict(env, PATH=str(system)))
            print("ARP-EVIDENCE network.http-project/v1", flush=True)
            print("ARP-EVIDENCE room-network/v2", flush=True)
            return
        if args.game == "audio":
            source = root / "Sound design"
            source.mkdir()
            music, cue = source / "Bar.wav", source / "Confirm.wav"
            author = skill / "scripts/author_music.py"
            build(sys.executable, author, music, "--bar-only")
            build(sys.executable, author, cue, "--cue")
            # Read the quantized samples independently of the runtime importer.
            with wave.open(str(cue), "rb") as source_wav:
                assert source_wav.getparams()[:4] == (1, 2, 48000, 12000)
                samples = struct.iter_unpack("<h", source_wav.readframes(source_wav.getnframes()))
                peak = max(abs(value) for value, in samples)
                assert peak > 0
                expected_cue = float(format(peak / 32768 * .5 * .25, ".9g"))
            command = [*create, "--music-wav", music, "--music-loop", "0"]
            for options, error in ((["96001"], b"ARP-AUDIO-COOK-LOOP"),
                                   (["96000", "--cue-wav", author], b"ARP-AUDIO-PREVIEW-DECODE")):
                failure = subprocess.run([*command, *options], cwd=root, env=env, capture_output=True, timeout=45)
                assert failure.returncode and error in failure.stderr and not project.exists(), failure
            build(*command, "96000", "--cue-wav", cue)
            approved = root / "Checked audio"
            publish = [*create, "--publish", approved]
            music_file, cue_file = project / "music.arpaudio", project / "cue.arpaudio"
            track, pulse = music_file.read_bytes(), cue_file.read_bytes()
            for file, payload, marker in ((music_file, pulse, b"ARP-SOUND-MUSIC-LOOP"),
                                          (cue_file, track, b"ARP-SOUND-CUE-LOOP"),
                                          (cue_file, pulse[:12], b"ARP-SOUND-CUE")):
                file.write_bytes(payload)
                build_receipt(publish, None, marker)
                assert not approved.exists()
                file.write_bytes(track if file == music_file else pulse)
            config = project / "CMakeLists.txt"
            original_rules = config.read_bytes()
            config.write_bytes(original_rules.replace(b"install(FILES music.arpaudio DESTINATION assets)", b""))
            build_receipt(publish, None, b"ARP-PROJECT-PUBLISH-MEDIA assets/music.arpaudio")
            assert not approved.exists()
            config.write_bytes(original_rules)
            build_receipt(publish, approved)
            assert (approved / "assets/music.arpaudio").read_bytes() == track
            assert (approved / "assets/cue.arpaudio").read_bytes() == pulse
            print("ARP-EVIDENCE audio.publish/v1", flush=True)
            (project / "release").rename(release)
            for name in ("music.arpaudio", "cue.arpaudio"):
                payload = (release / "assets" / name).read_bytes()
                assert payload == (project / name).read_bytes()
                assert payload != (skill / "examples/project" / name).read_bytes()
            assert not list(release.rglob("*.wav"))
            clean = dict(env, PATH=str(system))
            cooker = project / "build/CookAudio.exe"
            cooked = project / "New cue.arpaudio"
            looped = project / "New music.arpaudio"
            subprocess.run([cooker, "wav", music, "--cook", looped, "--loop", "0", "96000"],
                           cwd=root, env=clean, check=True, timeout=30)
            assert looped.read_bytes() == (release / "assets/music.arpaudio").read_bytes()
            for arguments, issue in ((["wav", cue, "--cook-encoded", cooked, "--loop", "0", "12000"],
                                      b"ARP-AUDIO-ENCODED-LOOP"),
                                     (["wav", author, "--cook-encoded", cooked], b"ARP-AUDIO-COOK-ENCODED")):
                bad = subprocess.run([cooker, *arguments], cwd=root, env=clean, capture_output=True, timeout=30)
                assert bad.returncode and issue in bad.stderr and not cooked.exists(), bad
            subprocess.run([cooker, "wav", cue, "--cook-encoded", cooked], cwd=root, env=clean, check=True, timeout=30)
            assert cooked.read_bytes().endswith(cue.read_bytes())
            blocked = subprocess.run([cooker, "wav", cue, "--cook", cooked], cwd=root, env=clean,
                                     capture_output=True, timeout=30)
            assert blocked.returncode == 2 and b"ARP-AUDIO-COOK-EXISTS" in blocked.stderr, blocked
            encoded = root / "Encoded release"
            build(args.cmake, "-S", project, "-B", project / "build", f"-DARP_AUDIO_CUE={cooked}")
            build(args.cmake, "--install", project / "build", "--prefix", encoded)
            delivered = encoded / "assets/cue.arpaudio"
            assert delivered.read_bytes() == cooked.read_bytes() and delivered.read_bytes().endswith(cue.read_bytes())
            for folder in (release, encoded):
                assert not list(folder.rglob("*.wav")) and not list(folder.rglob("CookAudio.exe"))
            for path in (source, project, sdk, skill):
                remove_test_kit(path)
            for event, left in ((1, 0), (2, expected_cue)):
                result = subprocess.run([exe, "--event", str(event)], cwd=root, env=clean,
                                        capture_output=True, timeout=30, check=True)
                observed = json.loads(result.stdout)
                assert observed == {"device": False, "event": event, "loopStart": 0, "loopEnd": 96000,
                                    "musicPeak": 0.0625, "left": left, "right": expected_cue, "active": 0}, observed
                replay = subprocess.check_output([encoded / "MyGame.exe", "--event", str(event)],
                                                 cwd=root, env=clean, timeout=30)
                assert json.loads(replay) == observed, replay
                for bus in ("music", "master", "sfx", "ui"):
                    muted = json.loads(subprocess.check_output([exe, "--event", str(event), f"--{bus}-volume", "0"],
                                                                cwd=root, env=clean, timeout=30))
                    expected = observed.copy()
                    if bus in ("master", "music"):
                        expected["musicPeak"] = 0
                    if bus in ("master", "sfx" if event == 1 else "ui"):
                        expected.update(left=0, right=0)
                    assert muted == expected, (event, bus, muted)
            bad_gain = subprocess.run([exe, "--ui-volume", "1.01"], cwd=root, env=clean,
                                      capture_output=True, timeout=30)
            assert bad_gain.returncode == 1 and b"ARP-SOUND-VOLUME" in bad_gain.stderr
            print("ARP-EVIDENCE audio.mixer/v2", flush=True)
            damaged = bytearray(delivered.read_bytes())
            damaged[-1] ^= 1
            delivered.write_bytes(damaged)
            refusal = subprocess.run([encoded / "MyGame.exe"], cwd=root, env=clean, capture_output=True, timeout=30)
            assert refusal.returncode and b"ARP-SOUND-CUE" in refusal.stderr, refusal
            (release / "assets/cue.arpaudio").rename(root / "missing.arpaudio")
            missing = subprocess.run([exe], cwd=root, env=clean, capture_output=True, timeout=30)
            assert missing.returncode and b"ARP-SOUND-CUE" in missing.stderr, missing
            print("ARP-EVIDENCE audio.wav-project/v2", flush=True)
            return
        if args.game == "sprite2d":
            source = root / "Artist input"
            source.mkdir()
            cue = source / "Frame cue.wav"
            build(sys.executable, skill / "scripts/author_music.py", cue, "--cue")
            with wave.open(str(cue), "rb") as pcm:
                assert pcm.getparams()[:4] == (1, 2, 48000, 12000)
                peak = max(abs(value) for value, in struct.iter_unpack("<h", pcm.readframes(12000)))
                expected_peak = float(format(peak / 32768, ".9g"))
                assert expected_peak > 0
            for name in ("relay.atlas.yaml", "relay.png"):
                shutil.copyfile(skill / "examples/project" / name, source / name)
            command = [*create, "--atlas", source / "relay.atlas.yaml", source / "relay.png",
                       "--frame", "ship0", "25", "--frame", "ship1", "26", "--frame", "ship2", "27",
                       "--frame", "ship1", "28", "--view-ppu", "4", "--particle-slice"]
            invalid = subprocess.run([*command, "beacon", "--cue-wav", source / "relay.png"],
                                     cwd=root, env=env, capture_output=True, timeout=45)
            assert invalid.returncode and b"ARP-PROJECT-AUDIO-IMPORT cue" in invalid.stderr, invalid
            assert not project.exists()
            missing = subprocess.run([*command, "missing", "--cue-wav", cue], cwd=root, env=env,
                                     capture_output=True, timeout=45)
            assert missing.returncode and b"ARP-ATLAS-SLICE-MISSING missing" in missing.stderr, missing
            assert not project.exists()
            build(*command, "beacon", "--cue-wav", cue)
            (project / "release").rename(release)
            approved = root / "Checked sprites"
            publish_sprites = [*create, "--publish", approved]
            effect = project / "spark.yaml"
            original_effect = effect.read_bytes()
            effect.unlink()
            build_receipt(publish_sprites, None, b"ARP-PROJECT-MEDIA-MISSING spark.yaml")
            effect.write_bytes(original_effect.replace(b"spriteId: 00000000", b"spriteId: 10000000"))
            build_receipt(publish_sprites, None, b"ARP-2D-EFFECT-CONTRACT")
            effect.write_bytes(original_effect)
            header = project / "sprite_binding.h"
            valid_binding = header.read_bytes()
            assert valid_binding.count(b'"beacon"') == 1
            header.write_bytes(valid_binding.replace(b'"beacon"', b'"not-in-atlas"'))
            build_receipt(publish_sprites, None, b"ARP-SPRITE-SLICE not-in-atlas")
            assert not approved.exists() and not list(root.glob(".arp-publish-*"))
            header.write_bytes(valid_binding)
            sprite_receipt = build_receipt(publish_sprites, approved)
            assert (approved / "assets/spark.yaml").read_bytes() == original_effect
            checked_sprites = approved / "MyGame.exe"
            for before, after, marker in ((b"lifetimeSeconds: 0.25", b"lifetimeSeconds: 0", b"ARP-2D-EFFECT-PROPERTIES"),
                                          (b"velocitySpread: [0, 0]", b"velocitySpread: [", b"ARP-2D-EFFECT-YAML")):
                assert before in original_effect
                (approved / "assets/spark.yaml").write_bytes(original_effect.replace(before, after))
                invalid = subprocess.run([checked_sprites, "--check-sprites"], cwd=root, capture_output=True, timeout=30)
                assert invalid.returncode and marker in invalid.stderr, invalid
            (approved / "assets/spark.yaml").write_bytes(original_effect)
            assert subprocess.check_output([checked_sprites, "--check-sprites"], cwd=root,
                                           timeout=30).splitlines() == [b"ARP-SPRITE-PACKAGE-READY"]
            print("ARP-EVIDENCE vfx.publish/v1", flush=True)
            package = release / "assets/cue.arpaudio"
            assert package.read_bytes() == (project / "cue.arpaudio").read_bytes()
            assert package.read_bytes() != (skill / "examples/project/cue.arpaudio").read_bytes()
            assert all((release / "assets" / file).is_file() for file in ("font.png", "font.yaml", "font.atlas.yaml"))
            assert not list(release.rglob("*.wav"))
            music = root / "loop.arpaudio"
            shutil.copyfile(skill / "examples/project/music.arpaudio", music)
            for origin, target in (("relay.atlas.yaml", "atlas.yaml"), ("relay.png", "atlas.png")):
                assert (source / origin).read_bytes() == (release / "assets" / target).read_bytes()
            candidate = root / "Art revision"
            baseline = (source / "relay.atlas.yaml").read_bytes()
            revision = source / "changed.yaml"
            replace = [sys.executable, skill / "scripts/reimport.py", release, candidate,
                       "--atlas", revision, source / "relay.png"]
            for old, new, reason in ((b"15d66a38", b"25d66a38", b"ARP-ATLAS-ID-CHANGED"),
                                     (b"name: beacon", b"name: renamed", b"ARP-ATLAS-SLICE-MISSING beacon")):
                revision.write_bytes(baseline.replace(old, new))
                result = subprocess.run(replace, cwd=root, env=env, capture_output=True, timeout=45)
                assert result.returncode and reason in result.stderr and not candidate.exists(), result
            revision.write_bytes(baseline.replace(b"name: ship1", b"name: tmp").replace(
                b"name: ship3", b"name: ship1").replace(b"name: tmp", b"name: ship3"))
            report = json.loads(subprocess.check_output(replace, cwd=root, env=env, timeout=45))
            assert report["type"] == "arp.reimport/1"
            assert report["files"]["atlas.yaml"]["before"] != report["files"]["atlas.yaml"]["after"]
            assert (candidate / "assets/atlas.yaml").read_bytes() == revision.read_bytes()
            assert (release / "assets/atlas.yaml").read_bytes() == baseline
            assert (candidate / "MyGame.exe").read_bytes() == exe.read_bytes()
            prior = root / "Sprites.json"
            revised = root / "Revision.json"
            new_art = root / "Verified art"
            verified_replace = [*replace[:2], approved, new_art, *replace[4:], "--base-receipt", prior]
            for doc, code in (({}, b"ARP-REIMPORT-RECEIPT"),
                              (dict(sprite_receipt, profile="pbr3d"), b"ARP-REIMPORT-PROFILE")):
                prior.write_text(json.dumps(doc), encoding="utf-8")
                refused = subprocess.run(verified_replace, cwd=root, env=env, capture_output=True, timeout=45)
                assert refused.returncode and code in refused.stderr and not new_art.exists(), refused
            prior.write_text(json.dumps(sprite_receipt), encoding="utf-8")
            (approved / "assets/spark.yaml").write_bytes(b"modified")
            refused = subprocess.run(verified_replace, cwd=root, env=env, capture_output=True, timeout=45)
            assert refused.returncode and b"assets/spark.yaml" in refused.stderr and not new_art.exists()
            (approved / "assets/spark.yaml").write_bytes(original_effect)
            revised.write_bytes(subprocess.check_output(verified_replace, cwd=root, env=env, timeout=45))
            check = [sys.executable, skill / "scripts/verify_release.py", new_art]
            build(*check, revised)
            old = subprocess.run([*check, prior], cwd=root, env=env, capture_output=True, timeout=30)
            assert old.returncode and json.loads(old.stdout)["changed"] == ["assets/atlas.yaml"]
            assert subprocess.check_output([new_art / "MyGame.exe", "--check-sprites"], cwd=root,
                                           timeout=30).splitlines() == [b"ARP-SPRITE-PACKAGE-READY"]
            print("ARP-EVIDENCE release.atlas-receipt/v1", flush=True)
            result = subprocess.run(replace, cwd=root, env=env, capture_output=True, timeout=45)
            assert result.returncode and b"ARP-REIMPORT-OUTPUT" in result.stderr, result
            timed_project = root / "Timed sprite"
            timing = [timed_project if part == project else part for part in create]
            timing.extend(["--atlas", source / "relay.atlas.yaml", source / "relay.png",
                           "--timed-frame", "ship0", "25", "0.25",
                           "--timed-frame", "ship1", "26", "0.0625",
                           "--timed-frame", "ship2", "27", "0.125",
                           "--particle-slice", "beacon", "--view-ppu", "4", "--cue-wav", cue])
            bad = subprocess.run([*timing, "--timed-frame", "ship1", "28", "0"], cwd=root,
                                 env=env, capture_output=True, timeout=45)
            assert bad.returncode and b"ARP-PROJECT-ATLAS-SECONDS" in bad.stderr and not timed_project.exists()
            build(*timing)
            timed = root / "Timed release"
            (timed_project / "release").rename(timed)
            # Change the event binding, not the texture or the playback order.
            binding = timed_project / "sprite_binding.h"
            before = binding.read_text(encoding="utf-8")
            assert before.count('"ship1", 26u, 0.0625') == 1
            binding.write_text(before.replace('"ship1", 26u, 0.0625', '"ship1", 126u, 0.0625'), encoding="utf-8")
            rebound = root / "Changed event"
            build(args.cmake, "--build", timed_project / "build")
            build(args.cmake, "--install", timed_project / "build", "--prefix", rebound)
            remove_test_kit(timed_project)
            for path in (source, project, sdk, skill):
                remove_test_kit(path)
            clean = dict(env, PATH=str(system))
            effects = ["--animation", "loop", "--cue-event", "26", "--particles", "1", "--burst-event", "26"]
            replay = subprocess.check_output([candidate / "MyGame.exe", *effects], cwd=root, env=clean, timeout=45)
            assert json.loads(replay.splitlines()[-1])["firstCueFrame"] == 6000
            for override, frame, audio_frame in (([], 1, 12000), (["--frame-seconds", "0.125"], 2, 6000)):
                output = subprocess.check_output([timed / "MyGame.exe", *effects, *override, "--trace-events"],
                                                 cwd=root, env=clean, timeout=45)
                receipt = json.loads(output.splitlines()[-1])
                assert receipt["spriteFrame"] == frame and receipt["firstCueFrame"] == audio_frame, receipt
                assert receipt["cues"] == receipt["triggers"] == receipt["spawned"] == 1, receipt
                assert receipt["cuePeak"] > 0, receipt
                trace = receipt["steps"]
                assert [s["spriteFrame"] for s in trace] == ([0, 1, 2] if override else [0, 0, 1]), trace
                assert [s["events"] for s in trace] == (
                    [[], [["Frame", 1, 26]], [["Frame", 2, 27]]] if override
                    else [[], [], [["Frame", 1, 26]]]), trace
                for i, step in enumerate(trace):
                    assert step["step"] == i and step["seconds"] == i * 0.125
                    assert step["cues"] == step["bursts"] == step["spawned"] == int(i == audio_frame // 6000)
            for options, reason in ((["--trace-events"], b"ARP-SPRITE-TRACE-MODE"),
                                    (["--animation", "loop", "--trace-events", "--show"], b"ARP-SPRITE-TRACE-MODE"),
                                    (["--animation", "loop", "--capture-step", "2"], b"ARP-SPRITE-CAPTURE-STEP"),
                                    (["--capture", "ignored", "--capture-step", "3"], b"ARP-SPRITE-CAPTURE-STEP")):
                invalid = subprocess.run([timed / "MyGame.exe", *options], cwd=root, env=clean,
                                         capture_output=True, timeout=15)
                assert invalid.returncode and reason in invalid.stderr, invalid
            fast = subprocess.check_output([timed / "MyGame.exe", "--animation", "loop", "--trace-events",
                                            "--frame-seconds", "0.0625"], env=clean, cwd=root, timeout=45)
            assert json.loads(fast.splitlines()[-1])["steps"][2]["events"] == [
                ["Loop", 0, 0], ["Frame", 0, 25], ["Frame", 1, 26]]
            for cue_id, burst_id, diagnostic in (("26", "26", b"ARP-SPRITE-BURST-EVENT"),
                                                  ("26", "126", b"ARP-SPRITE-CUE-EVENT"),
                                                  ("126", "126", None)):
                result = subprocess.run([rebound / "MyGame.exe", "--animation", "loop", "--cue-event", cue_id,
                                         "--particles", "1", "--burst-event", burst_id],
                                        cwd=root, env=clean, capture_output=True, timeout=45)
                if diagnostic:
                    assert result.returncode and diagnostic in result.stderr, result
                else:
                    assert result.returncode == 0, result
                    changed = json.loads(result.stdout.splitlines()[-1])
                    assert changed["spriteFrame"] == 1 and changed["firstCueFrame"] == 12000, changed
                    assert changed["cues"] == changed["triggers"] == changed["spawned"] == 1, changed
                    assert changed["cuePeak"] > 0, changed
            print("ARP-EVIDENCE animation.timed-feedback/v2", flush=True)
            for options, expected in ((["--animation", "loop"], {"spriteFrame": 2, "lastEventId": 27}),
                                      (["--animation", "once", "--frame-seconds", "0.0625"],
                                       {"spriteFrame": 3, "lastEventId": 28, "completed": True}),
                                      (["--particles", "1"], {"spawned": 1, "retired": 1}),
                                      (["--animation", "loop", "--cue-event", "26", "--particles", "1", "--burst-event", "26"],
                                       {"triggers": 1, "cues": 1, "audioFrames": 18000, "device": False,
                                        "firstCueFrame": 6000, "cuePeak": expected_peak}),
                                      (["--animation", "loop", "--cue-event", "27"],
                                       {"cues": 1, "firstCueFrame": 12000}),
                                      (["--animation", "loop", "--cue-event", "28"],
                                       {"cues": 0, "cuePeak": 0}),
                                      (["--animation", "loop", "--particles", "1", "--burst-event", "26"],
                                       {"spriteFrame": 2, "triggers": 1, "spawned": 1, "alive": 1, "retired": 0}),
                                      (["--animation", "loop", "--particles", "1", "--burst-event", "28"],
                                       {"spriteFrame": 2, "triggers": 0, "spawned": 0, "alive": 0})):
                result = subprocess.run([exe, *options], cwd=root, env=clean, capture_output=True, timeout=45)
                assert result.returncode == 0, result
                payload = json.loads(result.stdout.splitlines()[-1])
                assert expected.items() <= payload.items(), payload
            invalid = subprocess.run([exe, "--animation", "loop", "--particles", "1", "--burst-event", "99"],
                                     cwd=root, env=clean, capture_output=True, timeout=45)
            assert invalid.returncode and b"ARP-SPRITE-BURST-EVENT" in invalid.stderr, invalid
            for extra, layer in (([], 1), (["--behind"], -1)):
                label = subprocess.check_output([exe, "--world-text", "A17A", *extra],
                                                cwd=root, env=clean, timeout=45)
                assert json.loads(label.splitlines()[-1]) == {"pass":"Scene2D", "glyphs":4, "layer":layer, "draws":2}, label
            missing_glyph = subprocess.run([exe, "--world-text", "得分"], cwd=root, env=clean,
                                           capture_output=True, timeout=30)
            assert missing_glyph.returncode and b"ARP-SIGN-GLYPH-MISSING" in missing_glyph.stderr
            play = [exe, "--animation", "loop", "--cue-event", "26"]
            package.rename(root / "removed.arpaudio")
            missing = subprocess.run(play, cwd=root, env=clean, capture_output=True, timeout=45)
            assert missing.returncode and b"ARP-SPRITE-CUE" in missing.stderr, missing
            music.rename(package)
            looping = subprocess.run(play, cwd=root, env=clean, capture_output=True, timeout=45)
            assert looping.returncode and b"ARP-SPRITE-CUE-LOOP" in looping.stderr, looping
            (release / "assets/atlas.png").rename(root / "missing.png")
            missing = subprocess.run([exe, "--animation", "loop"], cwd=root, env=clean,
                                     capture_output=True, timeout=45)
            assert missing.returncode and b"ARP-SPRITE-ATLAS" in missing.stderr, missing
            print("ARP-EVIDENCE sprite-atlas-project/v1", flush=True)
            print("ARP-EVIDENCE renderer.frame-burst/v1", flush=True)
            print("ARP-EVIDENCE audio.frame-cue/v1", flush=True)
            print("ARP-EVIDENCE 2d.world-text/v1", flush=True)
            return
        if args.game == "ui":
            art = root / "Original menu images"
            shutil.copytree(skill / "examples/menu-icon", art)
            manifest = art / "frames.json"
            data = json.loads(manifest.read_text(encoding="utf-8"))
            artist = [sys.executable, skill / "scripts/author_atlas.py", manifest]
            first, second = art / "First", art / "Second"
            build(*artist, first)
            custom = root / "Custom menu"
            menu = [*create[:3], custom, *create[4:]]
            sources = ["--atlas", first / "atlas.yaml", first / "atlas.png"]
            build_receipt([*menu, *sources, "--frame", "badge", "1"], None, b"ARP-PROJECT-ATLAS-BINDING")
            build_receipt([*menu, "--atlas", sources[1], manifest], None, b"ARP-ATLAS-REJECTED")
            assert not custom.exists()
            built = build_receipt([*menu, *sources], custom / "release")
            assert data["resourceId"] in (custom / "icon_binding.h").read_text()
            assert not (custom / "relay.png").exists()
            original, replaced = root / "First menu", root / "New menu"
            baseline = custom / "atlas.baseline.yaml"
            metadata = (first / "atlas.yaml").read_bytes()
            assert baseline.read_bytes() == metadata
            assert not (custom / "release/assets/atlas.baseline.yaml").exists()
            publish = [*menu, "--publish", original]
            baseline.unlink()
            build_receipt(publish, None, b"ARP-PROJECT-ATLAS-BASELINE")
            baseline.write_bytes(metadata.replace(b"contractVersion: 1", b"contractVersion: 2"))
            build_receipt(publish, None, b"ARP-ATLAS-BASELINE")
            baseline.write_bytes(metadata)
            for changed, marker in ((metadata.replace(b"badge", b"emblem"), b"ARP-ATLAS-SLICE-MISSING badge"),
                                    (metadata.replace(data["resourceId"].encode(),
                                                      b"59e1f310-4638-467b-a8e4-cb41d2987f2d"), b"ARP-ATLAS-ID-CHANGED")):
                assert changed != metadata
                (custom / "atlas.yaml").write_bytes(changed)
                build_receipt(publish, None, marker)
                assert not original.exists()
            (custom / "atlas.yaml").write_bytes(metadata)
            (custom / "atlas.png").write_bytes(b"broken image")
            failed = subprocess.run(publish, cwd=root, env=env, capture_output=True, timeout=30)
            assert failed.returncode and b"ARP-ATLAS-REJECTED" in failed.stderr and not original.exists(), failed
            shutil.copyfile(first / "atlas.png", custom / "atlas.png")
            rules = custom / "CMakeLists.txt"
            expected = rules.read_bytes()
            rules.write_bytes(expected + b'\ninstall(FILES font.png DESTINATION assets RENAME atlas.png)\n')
            build_receipt(publish, None, b"ARP-PROJECT-PUBLISH-ATLAS assets/atlas.png")
            assert not original.exists() and not list(root.glob(".arp-publish-*"))
            rules.write_bytes(expected)
            remove_test_kit(custom / "build")
            remove_test_kit(custom / "release")
            published = build_receipt([*menu, "--publish", original], original)
            for name in ("atlas.yaml", "atlas.png"):
                assert built["package"]["sha256"]["assets/" + name] == published["package"]["sha256"]["assets/" + name]
                assert (original / "assets" / name).read_bytes() == (first / name).read_bytes()
            data["frames"][0]["file"] = "ship2.png"
            manifest.write_text(json.dumps(data), encoding="utf-8")
            build(*artist, second)
            for name in ("atlas.yaml", "atlas.png"):
                shutil.copyfile(second / name, custom / name)
            rebuilt = root / "Rebuilt menu"
            build(*menu, "--publish", rebuilt)
            assert (rebuilt / "assets/atlas.png").read_bytes() == (second / "atlas.png").read_bytes()
            assert baseline.read_bytes() == metadata
            replace = [sys.executable, skill / "scripts/reimport.py", original, replaced, "--atlas"]
            wrong = subprocess.run([*replace, skill / "examples/project/relay.atlas.yaml",
                                    skill / "examples/project/relay.png"], cwd=root, env=env,
                                   capture_output=True, timeout=30)
            assert wrong.returncode and b"ARP-ATLAS-ID-CHANGED" in wrong.stderr and not replaced.exists(), wrong
            update = json.loads(subprocess.check_output([*replace, second / "atlas.yaml", second / "atlas.png"],
                                                         cwd=root, env=env, timeout=30))
            assert update["atlas"]["resourceId"] == data["resourceId"]
            assert update["files"]["atlas.png"]["before"] != update["files"]["atlas.png"]["after"]
            assert (original / "assets/atlas.png").read_bytes() == (first / "atlas.png").read_bytes()
            assert (replaced / "assets/atlas.png").read_bytes() == (second / "atlas.png").read_bytes()
            assert (original / "MyGame.exe").read_bytes() == (replaced / "MyGame.exe").read_bytes()
            for path in (custom, art):
                remove_test_kit(path)
            build(*create)
            document = project / "menu.arpui"
            labels = document.read_text(encoding="utf-8")
            for old, new in (("PAUSED", "游戏暂停"), ("Score {score}", "得分 {score}"),
                             ("Resume", "继续游戏"), ("Restart", "重新开始")):
                assert labels.count("text: " + old) == 1
                labels = labels.replace("text: " + old, "text: " + new)
            document.write_text(labels, encoding="utf-8")
            localized = project / "localized"
            publish_local = [*create, "--publish", localized]
            binding = project / "font.yaml"
            bound = binding.read_bytes()
            binding.unlink()
            build_receipt(publish_local, None, b"ARP-PROJECT-MEDIA-MISSING font.yaml")
            for before, after, issue in ((b"5cb8fc7c", b"5cb8fc7d", b"ARP-UI-FONT-PROJECT-ID"),
                                         (b"ui.menu", b"ui.wrong", b"ARP-UI-FONT-PROJECT-BINDING")):
                assert before in bound
                binding.write_bytes(bound.replace(before, after))
                build_receipt(publish_local, None, issue)
            binding.write_bytes(bound)
            build_receipt(publish_local, None, b"GUI-BITMAP-TEXT-GLYPH-MISSING")
            assert not localized.exists()
            build(args.cmake, "--install", project / "build", "--prefix", release)
            clean = dict(env, PATH=str(system))
            invalid = subprocess.run([exe, "--score", "73"], cwd=root, env=clean, timeout=30, capture_output=True)
            assert invalid.returncode == 1 and b"GUI-BITMAP-TEXT-GLYPH-MISSING" in invalid.stderr, invalid
            actual = subprocess.check_output([exe, "--font-characters"], cwd=root, env=clean, timeout=30)
            assert actual.decode("utf-8") == "游戏暂停得分 0123456789继续游戏重新开始", actual
            build(sys.executable, skill / "scripts/rasterize_ui_bitmap_font.py",
                  "--source", Path(os.environ["ARP_GAME_CJK_FONT"]).resolve(), "--output", project,
                  "--token", "ui.menu", "--size", "24", "--atlas-id", "36236de0-5cd5-42b1-a6e1-9f25554dbcc5",
                  "--font-id", "5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee",
                  "--menu-exe", exe)
            remove_test_kit(release)
            build_receipt(publish_local, localized)
            localized.rename(release)
            for path in (project, sdk, skill):
                remove_test_kit(path)
            assert not any(p.suffix.lower() in (".ttf", ".otf") for p in release.rglob("*"))
            for options, score, focus, action, quads in (
                    ([], 73, "resume", "continue", 20),
                    (["--update-score", "123456"], 123456, "resume", "continue", 24),
                    (["--next", "--size", "960", "600"], 0, "restart", "reset", 19),
                    (["--click", "100", "416", "--size", "960", "600"], 0, "restart", "reset", 19),
                    (["--click", "224", "140", "--size", "960", "360"], 73, "resume", "continue", 20)):
                result = json.loads(subprocess.check_output([exe, "--score", "73", *options],
                                                            cwd=root, env=clean, timeout=30))
                assert (result["score"], result["focus"], result["action"], result["quads"]) == (
                    score, focus, action, quads), result
            for camera, x in (("0", 70), ("1", 30)):
                result = json.loads(subprocess.check_output(
                    [exe, "--score", "73", "--camera-x", camera], cwd=root, env=clean, timeout=30))
                assert (result["anchorX"], result["anchorY"], result["quads"], result["score"]) == (x, 40, 20, 73)
            rejected = subprocess.run([exe, "--camera-x", "-2"], cwd=root, env=clean,
                                      capture_output=True, timeout=30)
            assert rejected.returncode and b"ARP-MENU-ANCHOR-BOUNDS" in rejected.stderr
            print("ARP-EVIDENCE ui.world-anchor/v1", flush=True)
            for name, error in (("missing", b"ARP-MENU-ICON-SLICE"), ("harbor", b"ARP-MENU-ICON-SIZE")):
                rejected = subprocess.run([exe, "--icon", name], cwd=root, env=clean, capture_output=True, timeout=30)
                assert rejected.returncode == 1 and error in rejected.stderr, rejected
            for name in ("ship0", "ship1"):
                result = json.loads(subprocess.check_output([exe, "--score", "73", "--icon", name],
                                                            cwd=root, env=clean, timeout=30))
                assert (result["score"], result["quads"], result["externalImages"]) == (73, 21, 1), result
            print("ARP-EVIDENCE ui.external-image/v1", flush=True)
            for folder in (original, replaced, rebuilt):
                result = json.loads(subprocess.check_output([folder / "MyGame.exe", "--score", "73", "--icon", "badge"],
                                                            cwd=root, env=clean, timeout=30))
                assert (result["score"], result["externalImages"]) == (73, 1), result
            for name in ("atlas.yaml", "atlas.png"):
                shutil.copyfile(release / "assets" / name, replaced / "assets" / name)
            wrong = subprocess.run([replaced / "MyGame.exe", "--icon", "ship0"], cwd=root, env=clean,
                                   capture_output=True, timeout=30)
            assert wrong.returncode and b"ARP-MENU-ICON-ATLAS" in wrong.stderr, wrong
            print("ARP-EVIDENCE ui.icon-import/v1", flush=True)
            print("ARP-EVIDENCE ui.font-publish/v1", flush=True)
            print("ARP-EVIDENCE atlas.publish/v1", flush=True)
            print("ARP-EVIDENCE ui.chinese-menu/v1", flush=True)
            print("ARP-EVIDENCE ui.score-binding/v1", flush=True)
            print("ARP-EVIDENCE ui.pointer/v1", flush=True)
            return
        if args.game == "dock3d":
            texture = skill / "examples/pbr/1.png"
            missing = texture.rename(root / "normal.png")
            broken = subprocess.run(create, cwd=root, env=env, timeout=30, capture_output=True)
            assert broken.returncode and b"ARP-DOCK-MAP-MISSING 1" in broken.stderr
            assert not project.exists()
            missing.rename(texture)
            build(*create)
            authored = root / "standalone pilot.glb"
            build(sys.executable, skill / "scripts/author_rig.py", authored, "--character")
            assert authored.read_bytes() == (project / "pilot.glb").read_bytes()
            (project / "release").rename(release)
            author = [sys.executable, skill / "scripts/author_rig.py"]
            standard = root / "standard.glb"
            build(*author, standard, "--deck", "standard")
            assert standard.read_bytes() == (project / "deck.glb").read_bytes()
            chart = root / "UV maps"
            build(*author, chart, "--uv-guide")
            repeat = subprocess.run([*author, chart, "--uv-guide"], cwd=root, env=env,
                                    capture_output=True, timeout=30)
            assert repeat.returncode and b"ARP-RIG-OUTPUT-EXISTS" in repeat.stderr
            test_deck = root / "chart.glb"
            imported = json.loads(subprocess.check_output(
                [*author, test_deck, "--deck", "standard", "--maps", chart], cwd=root, env=env, timeout=45))
            base = imported["textures"][0]
            assert (base["width"], base["height"], base["srgb"]) == (32, 32, True)
            shutil.copyfile(test_deck, project / "deck.glb")
            guide = root / "UV release"
            build(args.cmake, "--install", project / "build", "--prefix", guide)
            maps = shutil.copytree(skill / "examples/pbr", root / "deck textures")
            signal = root / "signal.glb"
            command = [*author, signal, "--deck", "signal", "--maps", maps]
            normal = maps / "1.png"
            normal.rename(root / "normal backup.png")
            for failure in (b"ARP-DOCK-MAP-MISSING 1", b"ARP-DOCK-IMPORT"):
                rejected = subprocess.run(command, cwd=root, env=env, timeout=45, capture_output=True)
                assert rejected.returncode and failure in rejected.stderr and not signal.exists(), rejected
                if not normal.exists():
                    normal.write_bytes(b"invalid texture")
            shutil.copyfile(root / "normal backup.png", normal)
            receipt = json.loads(subprocess.check_output(command, cwd=root, env=env, timeout=45))
            assert (receipt["vertices"], receipt["indices"], receipt["sections"]) == (384, 672, 4)
            assert [t["srgb"] for t in receipt["textures"]] == [True, False, False, False, True]
            assert all(m["baseColorTexture"] == 0 for m in receipt["materials"])
            shutil.copyfile(signal, project / "deck.glb")
            replacement = root / "Signal"
            build_receipt([*create, "--publish", replacement], replacement)
            assert subprocess.check_output([replacement / "MyGame.exe", "--check-model"], cwd=root, env=env,
                                           timeout=30).strip() == b"ARP-MODEL-READY dock"
            host = project / "dock3d.cpp"
            source = host.read_bytes()
            eye = b"stage.eye = {3.1f, 7.4f, 9.1f};"
            assert source.count(eye) == 1
            host.write_bytes(source.replace(eye, b"stage.eye = {0, 8.8f, 9.1f};"))
            overhead = root / "Overlook"
            build(args.cmake, "--build", project / "build")
            build(args.cmake, "--install", project / "build", "--prefix", overhead)
            build(*author, root / "reach.glb", "--character", "--motion", "Reach")
            probe = [skill / "tools/arp_skinned_sample.exe", "--input", root / "reach.glb"]
            catalog = json.loads(subprocess.check_output([*probe, "--inspect", "0"], cwd=root, env=env, timeout=30))
            assert catalog["type"] == "arp.rig/1" and catalog["scene"] == 0
            assert (catalog["vertices"], catalog["joints"], catalog["sections"]) == (1200, 5, 5), catalog
            clip, = catalog["clips"]
            assert clip["name"] == "Reach" and clip["seconds"] == 2 and clip["channels"] > 0, clip
            for arguments, diagnostic in ((["0", "Wave", ".5"], b"ARP-RIG-SAMPLE"),
                                          (["--inspect", "-1"], b"ARP-RIG-ARGS"),
                                          (["--inspect", "1"], b"ARP-RIG-IMPORT")):
                rejected = subprocess.run([*probe, *arguments], cwd=root, env=env, capture_output=True, timeout=30)
                assert rejected.returncode and diagnostic in rejected.stderr and not rejected.stdout, rejected
            shutil.copyfile(standard, project / "deck.glb")
            shutil.copyfile(root / "reach.glb", project / "pilot.glb")
            host.write_bytes(source)
            header = project / "pilot_binding.h"
            binding = header.read_bytes()
            assert binding.count(b'"Wave"') == 1
            rejected = root / "Rejected pilot"
            build_receipt([*create, "--publish", rejected], None, b"ARP-PBR-CLIP")
            assert not rejected.exists()
            print("ARP-EVIDENCE dock.publish/v1", flush=True)
            header.write_bytes(binding.replace(b'"Wave"', b'"Reach"'))
            reach = root / "Reach"
            build(args.cmake, "--build", project / "build")
            build(args.cmake, "--install", project / "build", "--prefix", reach)
            rig = root / "Offset pilot.glb"
            made = json.loads(subprocess.check_output([*author, rig, "--character", "--offset-rig"],
                                                       cwd=root, env=env, timeout=30))
            assert made["placement"] == {"space": "imported", "foot": [-.25, -.75, .125],
                                         "worldUnitsPerModelUnit": 1.12, "clip": "Wave", "scene": 0}
            aligned = root / "External pilot"
            external = [aligned if arg == project else arg for arg in create] + ["--rig", rig]
            options = ["--rig-scene", "0", "--rig-scale", "1.12", "--rig-foot", "-.25", "-.75", ".125"]
            for extra, diagnostic in (([], b"ARP-DOCK-RIG-BINDING"),
                                      ([*options, "--rig-clip", "Reach"], b"ARP-DOCK-RIG-CLIP")):
                bad = subprocess.run([*external, *extra], cwd=root, env=env, capture_output=True, timeout=30)
                assert bad.returncode and diagnostic in bad.stderr and not aligned.exists(), bad
            bare = root / "No textures.glb"
            build(*author, bare, "--height", "2")
            missing = subprocess.run([*external[:-1], bare, *options, "--rig-clip", "Rise"],
                                     cwd=root, env=env, capture_output=True, timeout=45)
            assert missing.returncode and not aligned.exists(), missing
            assert b"ARP-DOCK-RIG-MATERIAL SCENE-PBR-TEXTURE-COUNT material=0 missing=baseColor,normal,metallicRoughness,occlusion,emissive" in missing.stderr, missing
            build(*external, *options, "--rig-clip", "Wave")
            assert (aligned / "release/assets/pilot.glb").read_bytes() == rig.read_bytes()
            rig.unlink()
            isolated = (aligned / "release").rename(root / "Independent Release")
            remove_test_kit(aligned)
            for path in (project, sdk, skill):
                remove_test_kit(path)
            verify_dock(exe, root, dict(env, PATH=str(system)),
                        (replacement / "MyGame.exe", overhead / "MyGame.exe"), guide / "MyGame.exe",
                        reach / "MyGame.exe", isolated / "MyGame.exe")
            return

        def launch(mode, error=None, device=False):
            proc = subprocess.run([exe, "--record", record, "--replay", mode,
                                   *([] if device else ["--offline"])], cwd=root, env=dict(env, PATH=str(system)),
                                  capture_output=True, text=True, timeout=105)
            if error:
                assert proc.returncode == 1 and error in proc.stderr, proc
                return
            if device and proc.returncode == 1 and "RELAY-ERROR RELAY-DEVICE-AUDIO" in proc.stderr:
                print("RELAY-DEVICE-AUDIO unavailable", flush=True)
                return
            assert proc.returncode == 0, proc
            result = json.loads(proc.stdout)
            clear = mode == "clear"
            assert (result["phase"], result["score"], result["missed"], result["frames"]) == (
                (2, 8, 0, 846) if clear else (3, 2, 3, 558)), result
            assert result["pausedTicks"] == 30 and result["draws"] == 2
            assert result["animationEvents"] == (136 if clear else 88)
            assert result["particles"] == 12 * result["score"] and result["chimes"] == result["score"]
            assert result["device"] is device and result["audioFrames"] > 0
            if not device:
                assert result["audioFrames"] == result["frames"] * 800
            assert result["bestBefore"] == (0 if clear else 8) and result["best"] == 8
            print(result, flush=True)
            return result

        # Break an embedded script in the isolated template, repair the generated
        # project, and prove that rebuilding actually invalidates logic.h.
        source = skill / "examples/project/skyrelay.arp"
        good = source.read_bytes()
        source.write_bytes(b"def bad(\n")
        build(*create)
        (project / "release").rename(release)
        launch("clear", "RELAY-SCRIPT logic.arp")
        (project / "logic.arp").write_bytes(good)
        build(args.cmake, "--build", project / "build")
        build(args.cmake, "--install", project / "build", "--prefix", project / "repaired")
        remove_test_kit(release)
        (project / "repaired").rename(release)
        # Change just the last lane and keep the original key sequence for comparison.
        route = b"[1, 0, 2, 1, 2, 0, 1, 0]"
        assert good.count(route) == 1
        (project / "logic.arp").write_bytes(good.replace(route, b"[1, 0, 2, 1, 2, 0, 1, 1]"))
        staged = project / "dist"
        assert (project / "atlas.baseline.yaml").read_bytes() == (project / "relay.atlas.yaml").read_bytes()
        trail = project / "relay.trail.yaml"
        valid_trail = trail.read_bytes()
        trail.write_bytes(valid_trail.replace(b"resourceId: 15d66a38", b"resourceId: 25d66a38"))
        build_receipt([*create, "--publish", staged], None, b"ARP-2D-EFFECT-CONTRACT")
        assert not staged.exists()
        trail.write_bytes(valid_trail)
        published = build_receipt([*create, "--publish", staged], staged)
        inventory = published["package"]["sha256"]
        assets = {"relay.png", "relay.atlas.yaml", "relay.trail.yaml", "font.yaml", "font.png",
                  "font.atlas.yaml", "cue.arpaudio", "music.arpaudio", "NOTICE.txt", "Apache-2.0.txt"}
        shaders = {"scene_2d_sprites." + ext for ext in ("slang", "spv", "wgsl", "metal", "reflection.yaml",
                                                         "artifact-set.yaml")}
        inputs = {"assets/" + name: project / name for name in assets}
        inputs.update({"shaders/" + name: project / "shaders" / name for name in shaders})
        assert set(inventory) == set(inputs) | {"MyGame.exe", "libwinpthread-1.dll"}
        for name, path in inputs.items():
            assert inventory[name] == hashlib.sha256(path.read_bytes()).hexdigest(), name
        alternate = staged.rename(root / "Changed route")
        external = root / "Trusted receipt.json"
        external.write_text(json.dumps(published), encoding="utf-8-sig")
        checker = shutil.copyfile(skill / "scripts/verify_release.py", root / "verify_release.py")
        # Preserve the original route so only the three presentation edits change.
        (project / "logic.arp").write_bytes(good)
        presentation = project / "skyrelay.cpp"
        source = presentation.read_bytes()
        for original, replacement in ((b"{id, .1f, i + 1}", b"{id, .2f, i + 1}"),
                                      (b"burst(pos, 12)", b"burst(pos, 6)"),
                                      (b'"LIGHTS "', b'"POINTS "')):
            assert source.count(original) == 1, original
            source = source.replace(original, replacement)
        presentation.write_bytes(source)
        feedback = root / "Changed presentation"
        build(args.cmake, "--build", project / "build")
        build(args.cmake, "--install", project / "build", "--prefix", feedback)
        for package, score_label in ((release, "LIGHTS "), (feedback, "POINTS ")):
            repertoire = subprocess.check_output([package / "MyGame.exe", "--font-characters"],
                                                  env=dict(env, PATH=str(system)), cwd=root, timeout=20)
            assert repertoire.decode("utf-8") == (
                "SKY RELAY" + score_label + "BEST LIVES IN FLIGHTPAUSEDDELIVEREDSIGNAL LOST0123456789")
        verifier = shutil.copyfile(skill / "scripts/verify_feedback.py", root / "verify_feedback.py")
        for path in (project, sdk, skill):
            remove_test_kit(path)
        clean = dict(env, PATH=str(system))
        check = [sys.executable, "-I", checker, alternate, external]
        missing = (alternate / "assets/font.png").rename(root / "font.png")
        stale = alternate / "old.dll"
        stale.write_bytes(b"obsolete")
        damaged = alternate / "shaders/scene_2d_sprites.spv"
        original_shader = damaged.read_bytes()
        damaged.write_bytes(bytes([original_shader[0] ^ 1]) + original_shader[1:])
        mismatch = subprocess.run(check, env=clean, cwd=root, capture_output=True, timeout=20)
        assert mismatch.returncode == 1 and json.loads(mismatch.stdout) == {
            "type": "arp.release-check/1", "status": "error", "diagnostic": "ARP-RELEASE-CONTENT",
            "missing": ["assets/font.png"], "extra": ["old.dll"], "changed": ["shaders/scene_2d_sprites.spv"]}
        missing.rename(alternate / "assets/font.png")
        stale.unlink()
        damaged.write_bytes(original_shader)
        checked = json.loads(subprocess.check_output(check, env=clean, cwd=root, timeout=20))
        assert checked == {"type": "arp.release-check/1", "status": "ok", "files": len(inventory)}
        print(checked, flush=True)
        report = json.loads(subprocess.check_output([sys.executable, verifier, release, feedback],
                                                    cwd=root, env=dict(env, PATH=str(system)), timeout=220))
        assert report["type"] == "arp.relay-feedback/1" and report["captures"] == {}
        assert report["replays"]["skyrelay"]["animationEvents"] == 136
        assert report["replays"]["skyrelay-feedback"]["particles"] == 48
        print("ARP-EVIDENCE skyrelay-feedback/v1", flush=True)
        keys = root / "Pilot controls.yaml"

        def control_run(*options, error=None):
            run = subprocess.run([exe, *options], cwd=root, env=clean, capture_output=True, text=True, timeout=105)
            if error:
                assert run.returncode and error in run.stderr, run
                return
            assert not run.returncode, run
            return json.loads(run.stdout)

        replay = ["--controls", keys, "--record", root / "Control replay.yaml", "--replay", "clear", "--offline"]
        control_run(*replay, error="ARP-FILE-MISSING")
        assert control_run("--save-controls", keys, "W", "S") == {"committed": True}
        original = keys.read_bytes()
        control_run("--save-controls", keys, "W", "W", error="RELAY-KEY-CONFLICT")
        control_run("--save-controls", keys, "Space", "S", error="RELAY-KEY-UNKNOWN")
        assert keys.read_bytes() == original
        old = control_run(*replay)
        assert (old["phase"], old["missed"], old["score"]) == (3, 3, 2), old
        rebound = control_run(*replay, "--replay-keys", "W", "S")
        assert (rebound["phase"], rebound["score"], rebound["chimes"]) == (2, 8, 8), rebound
        assert keys.read_bytes() == original
        keys.write_bytes(b"type: SkyRelayKeys\ncontractVersion: 2\n")
        control_run(*replay, error="ARP-SAVE-UNSUPPORTED-CONTRACT")
        control_run("--save-controls", keys, "W", "S", error="ARP-SAVE-UNSUPPORTED-CONTRACT")
        assert keys.read_bytes() == b"type: SkyRelayKeys\ncontractVersion: 2\n"
        print("ARP-EVIDENCE skyrelay-controls/v1", flush=True)
        launch("clear")
        saved = record.read_bytes()
        launch("idle")
        assert record.read_bytes() == saved
        changed = subprocess.run([alternate / "MyGame.exe", "--record", root / "alternate.yaml",
                                  "--replay", "clear", "--offline"], cwd=root, env=dict(env, PATH=str(system)),
                                 check=True, capture_output=True, text=True, timeout=105)
        result = json.loads(changed.stdout)
        assert (result["phase"], result["score"], result["missed"]) == (2, 7, 1), result
        assert (result["chimes"], result["particles"], result["best"]) == (7, 84, 7), result
        print(result, flush=True)
        print("ARP-EVIDENCE skyrelay-route/v1", flush=True)
        print("ARP-EVIDENCE engine.release-integrity/v1", flush=True)
        for name, failure in (("relay.png", "ATLAS"), ("cue.arpaudio", "AUDIO"),
                              ("font.yaml", "FONT"), ("relay.trail.yaml", "TRAIL")):
            asset = release / "assets" / name
            omitted = asset.rename(root / name)
            launch("clear", "RELAY-" + failure)
            omitted.rename(asset)
        invalid = b"type: SkyRelay\ncontractVersion: 1\nbest: 9\n"
        record.write_bytes(invalid)
        launch("clear", "RELAY-SAVE-INVALID")
        assert record.read_bytes() == invalid
        record.write_bytes(saved)
        print("ARP-EVIDENCE skyrelay/v1", flush=True)
        if launch("idle", device=True):
            print("ARP-EVIDENCE skyrelay-device/v1", flush=True)


def web_release_contract(verifier):
    # Only test the static receipt here. Chrome and a real Emscripten package
    # are exercised separately after relocating the target SDK.
    with tempfile.TemporaryDirectory(prefix="ARP web receipt ") as temp:
        root = Path(temp)
        files = ("MyGame.html", "MyGame.js", "MyGame.data", "MyGame.wasm", "NOTICE.txt", "Apache-2.0.txt")
        hashes = {}
        for name in files:
            (root / name).write_bytes(name.encode())
            hashes[name] = hashlib.sha256(name.encode()).hexdigest()
        receipt = root / "web-release.json"

        def check(failure=None):
            result = subprocess.run(["node", verifier, root, "--check"], cwd=root, timeout=15,
                                    text=True, capture_output=True)
            if failure:
                assert result.returncode == 1 and result.stderr.strip() == "ARP-WEB-RELEASE-" + failure, result
            else:
                assert result.returncode == 0, result
                assert json.loads(result.stdout) == dict(type="arp.web-release-check/1", files=6,
                    manifestSha256=hashlib.sha256(receipt.read_bytes()).hexdigest())

        check("FILE web-release.json")
        manifest = dict(type="arp.skyrelay-web", contractVersion=1, sha256=hashes)
        for invalid in ("{", "null", json.dumps(dict(manifest, contractVersion=2)),
                        json.dumps(dict(manifest, sha256=dict(hashes, extra="0"*64)))):
            receipt.write_text(invalid, encoding="utf-8")
            check("MANIFEST")
        receipt.write_text(json.dumps(manifest), encoding="utf-8")
        check()
        for name in files:
            (root / name).write_bytes(b"")
            check("FILE " + name)
            (root / name).write_bytes(b"changed")
            check("HASH " + name)
            (root / name).write_bytes(name.encode())
        check()


def target_sdk_smoke(args):
    web = args.target_sdk == "Emscripten"
    with tempfile.TemporaryDirectory(prefix="ARP cross target ") as directory:
        root = Path(directory)
        stage, sdk, skill = root / "stage", root / "relocated SDK", root / "native only"
        env = dict(os.environ)
        for key in ("CMAKE_PREFIX_PATH", "ArpGame_DIR", "CPLUS_INCLUDE_PATH", "CPATH", "LIBRARY_PATH"):
            env.pop(key, None)

        def run(*command, error=None):
            proc = subprocess.run(command, cwd=root, env=env, capture_output=True,
                                  text=True, encoding="utf-8", errors="replace", timeout=150)
            if error:
                assert proc.returncode and error in proc.stdout + proc.stderr, proc
            else:
                assert proc.returncode == 0, (command, proc.stdout[-3000:], proc.stderr[-2000:])
            return proc.stdout

        run(args.cmake, "--install", args.build, "--component", "GameDevelopment", "--prefix", stage)
        stage.rename(sdk)
        checker = [sys.executable, sdk / "skills/arp-start/scripts/check_install.py", sdk]
        report = json.loads(run(*checker))
        assert not report["authoringTools"] and report["sdkTarget"]["system"] == args.target_sdk, report
        run(*checker, "--example", "pickup2d", error="ARP-INSTALL-EXAMPLE-TARGET")
        (sdk / "skills/arp-native-sdk").rename(skill)
        remove_test_kit(sdk / "skills")
        for path in (sdk / "lib/cmake/ArpGame").glob("*.cmake"):
            text = path.read_text(encoding="utf-8")
            for source in (args.build, Path(__file__).resolve().parents[2], stage):
                assert source.as_posix() not in text, (source, path)
        create = [sys.executable, skill / "scripts/project.py", sdk, "--cmake", args.cmake, "--ninja", args.ninja]
        listed = json.loads(run(*create[:3], "--list-profiles"))
        assert listed["sdkTarget"] == report["sdkTarget"]
        assert listed["profiles"]["mixed"]["entry"] == ("release/MyGame.js" if web else "release/MyGame")
        if web:
            run(*create, "--check", error="ARP-PROJECT-WEB-TOOLCHAIN")
            create.extend(["--toolchain", args.toolchain])
        checked = json.loads(run(*create, "--check"))
        assert checked["sdkTarget"] == report["sdkTarget"]
        if web:
            run(*create, "--check", "--macos-arch", "arm64", error="ARP-PROJECT-MACOS-TARGET")
        else:
            assert checked["macOSArchitecture"] in report["sdkTarget"]["architectures"]
            for other in {"arm64", "x86_64"} - set(report["sdkTarget"]["architectures"]):
                run(*create, "invalid", "--profile", "minimal", "--macos-arch", other,
                    error="ARP-PROJECT-MACOS-ARCH")
        if web and report["sdkTarget"]["webExceptions"] != "wasm":
            run(*create, "invalid", "--profile", "skyrelay", error="ARP-PROJECT-WEB-EXCEPTIONS")
        run(*create, "invalid", "--profile", "dock3d", error="ARP-PROJECT-PROFILE-TARGET")
        run(*create, "invalid", "--profile", "minimal", "--lesson", "setup", error="ARP-PROJECT-LESSON")
        assert not (root / "invalid").exists()
        for profile in ("minimal", "mixed"):
            project = root / (profile + " project")
            lesson = ["--lesson", "setup"] if profile == "mixed" else []
            output = run(*create, project, "--profile", profile, *lesson)
            (project / "release").rename(root / profile)
            if profile == "mixed":
                assert json.loads(output.splitlines()[-1]) == {
                    "lesson": "mixed-setup/1", "system": args.target_sdk, "status": "passed"}
                (project / "updated").rename(root / "changed")
            remove_test_kit(project)
        if args.browser:
            project = root / "Browser Game"
            run(*create, project, "--profile", "skyrelay")
            (project / "release").rename(root / "Public web")
            shutil.copyfile(skill / "scripts/verify_skyrelay.cjs", root / "verify.cjs")
            # A source-only YAML newline changes the preload package without
            # altering gameplay. This must invalidate the link and the receipt.
            with (project / "relay.trail.yaml").open("ab") as source:
                source.write(b"\n")
            run(args.cmake, "--build", project / "build")
            run(args.cmake, "--install", project / "build", "--prefix", root / "Web revision")
            remove_test_kit(project)
        if args.macos_bundle:
            assert not web
            project = root / "Metal Game"
            run(*create, project, "--profile", "skyrelay")
            bundle = root / "MyGame.app"
            (project / "release/MyGame.app").rename(bundle)
            shutil.copyfile(skill / "scripts/verify_macos.py", root / "verify_macos.py")
            remove_test_kit(project)
        remove_test_kit(skill)
        remove_test_kit(sdk)
        if not web:
            for name in ("minimal", "mixed", "changed"):
                exe = root / name / "MyGame"
                assert run("xcrun", "lipo", "-archs", exe).split() == [checked["macOSArchitecture"]]
                libraries = run("xcrun", "otool", "-L", exe).splitlines()[1:]
                assert libraries and all(line.strip().startswith(("/usr/lib/", "/System/Library/"))
                                         for line in libraries), libraries
            print("ARP-EVIDENCE Darwin-system-libraries/v1", flush=True)
        for name, expected, negative, diagnostic in (
                ("minimal", "ARP-GAME-READY minimal structure=stable ticks=1", "--root-only", "ARP-GAME-SCENE-BUDGET"),
                ("mixed", "ARP-GAME-READY mixed value=42 objects=1", "--setup", "ARP-GAME-SCRIPT-ENTRY")):
            command = ["node", root / name / "MyGame.js"] if web else [root / name / "MyGame"]
            assert expected in run(*command)
            run(*command, negative, error=diagnostic)
            print(f"ARP-EVIDENCE {args.target_sdk}-{name}/v1", flush=True)
        changed = ["node", root / "changed/MyGame.js"] if web else [root / "changed/MyGame"]
        assert "ARP-GAME-READY mixed value=42 objects=1" in run(*changed)
        assert "ARP-GAME-READY mixed value=73 objects=2" in run(*changed, "--setup")
        print(f"ARP-EVIDENCE {args.target_sdk}-mixed-setup/v1", flush=True)
        print(f"ARP-EVIDENCE {args.target_sdk}-republish/v1", flush=True)
        if args.macos_bundle:
            program = bundle / "Contents/MacOS/MyGame"
            assert run("xcrun", "lipo", "-archs", program).split() == [checked["macOSArchitecture"]]
            replay = json.loads(run(sys.executable, root / "verify_macos.py", bundle))
            assert replay["status"] == "replay-passed", replay
            print("ARP-EVIDENCE Darwin-metal-bundle/v1", flush=True)
            print(replay, flush=True)
        if args.browser:
            web_root = root / "Public web"
            verify = ["node", root / "verify.cjs", web_root]
            baseline = json.loads(run(*verify, "--check"))
            revision = json.loads(run("node", root / "verify.cjs", root / "Web revision", "--check"))
            assert baseline["manifestSha256"] != revision["manifestSha256"]
            notice = (web_root / "NOTICE.txt").rename(root / "notice removed")
            run(*verify, "--check", error="ARP-WEB-RELEASE-FILE NOTICE.txt")
            notice.rename(web_root / "NOTICE.txt")
            saved = (web_root / "MyGame.data").rename(root / "original data")
            shutil.copyfile(root / "Web revision/MyGame.data", web_root / "MyGame.data")
            run(*verify, root / "rejected", args.browser, error="ARP-WEB-RELEASE-HASH MyGame.data")
            assert not (root / "rejected").exists()
            saved.replace(web_root / "MyGame.data")
            assert json.loads(run(*verify, "--check")) == baseline
            print("ARP-EVIDENCE web-release/v1", flush=True)
            reports = run(*verify, root / "results", args.browser)
            assert json.loads((root / "results/release.json").read_text(encoding="utf-8")) == baseline
            assert [json.loads(line)["mode"] for line in reports.splitlines()] == [
                "clear", "idle", "invalid", "save", "touch", "audio"]
            print("ARP-EVIDENCE web-skyrelay/v1", flush=True)
            print("ARP-EVIDENCE web-canvas-touch/v1", flush=True)
            print("ARP-EVIDENCE web-indexeddb-save/v1", flush=True)
            print("ARP-EVIDENCE web-audio-output/v1", flush=True)
            print(reports)


def native_consumer(args):
    with tempfile.TemporaryDirectory(prefix="ARP Game SDK ") as folder:
        root = Path(folder)
        sdk = root / "relocated kit"
        stage = root / "stage"
        subprocess.run([args.cmake, "--install", args.build, "--component", "GameDevelopment",
                        "--prefix", stage], check=True, stdout=subprocess.DEVNULL, timeout=150)
        skill = root / "native only"
        profiler = root / "performance only"
        shutil.copytree(stage / "skills/arp-performance/scripts", profiler / "scripts")
        public_model = root / "Published Material.glb"
        pbr_model = root / "Published Five Maps.glb"
        character = make_character(stage / "skills/arp-3d", root, os.environ)
        terrain_package, terrain_id = make_terrain(stage / "skills/arp-3d", root, os.environ)
        subprocess.run([sys.executable, stage / "skills/arp-3d/scripts/author_material.py", pbr_model,
                        "--metallic", "0.25", "--roughness", "0.75", "--scene-pbr"],
                       check=True, cwd=root, timeout=30, stdout=subprocess.DEVNULL)
        delivery = cook_texture(stage / "skills/arp-resources", root, os.environ)
        rig = root / "Public Rig.glb"
        replacement = root / "Replacement Rig.glb"
        for target, height in ((rig, "4"), (replacement, "6")):
            subprocess.run([sys.executable, stage / "skills/arp-animation/scripts/author_rig.py", target,
                            "--height", height, *(["--lift", "8"] if target == rig else [])],
                           check=True, cwd=root, timeout=30, stdout=subprocess.DEVNULL)
        subprocess.run([sys.executable, stage / "skills/arp-3d/scripts/author_material.py", public_model,
                        "--metallic", "0.25", "--roughness", "0.75"], check=True, cwd=root, timeout=30,
                       stdout=subprocess.DEVNULL)
        shutil.copytree(stage / "skills/arp-native-sdk", skill)
        shutil.copytree(stage, sdk, ignore=shutil.ignore_patterns("skills"))
        remove_test_kit(stage)
        system = Path(os.environ["SystemRoot"]) / "System32"
        environment = dict(os.environ, PATH=os.pathsep.join((str(args.compiler.parent), str(system))))
        # Keep the receipt within CTest's default successful-output limit.
        def build_project(command, timeout):
            process = subprocess.run(command, cwd=root, env=environment, timeout=timeout,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            if process.returncode:
                sys.stderr.buffer.write(process.stdout)
                process.check_returncode()

        for key in ("CMAKE_PREFIX_PATH", "ArpGame_DIR", "CPLUS_INCLUDE_PATH", "CPATH", "LIBRARY_PATH", "VULKAN_SDK"):
            environment.pop(key, None)
        for metadata in (sdk / "lib/cmake/ArpGame").glob("*.cmake"):
            contents = metadata.read_text(encoding="utf-8").replace("\\", "/").lower()
            assert args.build.as_posix().lower() not in contents
            assert Path(__file__).resolve().parents[2].as_posix().lower() not in contents
        check = [sys.executable, skill / "scripts/project.py", sdk, "--check", "--cmake", args.cmake,
                 "--ninja", args.ninja, "--compiler", args.compiler]
        result = json.loads(subprocess.check_output([*check, "--compile-headers"], cwd=root,
                                                    env=environment, timeout=300))
        assert result["compiledHeaders"] == sum(map(len, result["headers"].values())) > 0
        assert result["linkedProfile"] == "minimal"
        assert "core/io/browser_save_slot.h" not in result["headers"]["core"]
        header = sdk / "include/scene/scene.h"
        omitted = header.rename(root / "omitted.h")
        failed = subprocess.run(check, cwd=root, env=environment, capture_output=True, timeout=30)
        assert failed.returncode and b"ARP-PROJECT-HEADER-MISSING scene/scene.h" in failed.stderr, failed
        omitted.rename(header)
        releases = {}
        for profile in ("minimal", "physics2d", "physics3d", "scene3d", "skinned", "cooked", "gameplay", "controls", "sprite2d", "lit3d", "pbr3d", "audio", "ui", "network", "mixed"):
            project = root / ("new " + profile)
            command = [sys.executable, skill / "scripts/project.py", sdk, project, "--profile", profile,
                       "--cmake", args.cmake, "--ninja", args.ninja, "--compiler", args.compiler]
            if profile == "physics3d":
                missing = subprocess.run(command, cwd=root, env=environment, capture_output=True, timeout=20)
                assert missing.returncode and b"ARP-PROJECT-TERRAIN" in missing.stderr
                command.extend(["--terrain", terrain_package])
            if profile == "pbr3d":
                missing = subprocess.run(command, cwd=root, env=environment, capture_output=True, timeout=20)
                assert missing.returncode and b"ARP-PROJECT-PBR-MODEL" in missing.stderr
                command.extend(["--model", pbr_model, "--terrain", terrain_package])
            if profile == "skinned":
                missing = subprocess.run(command, cwd=root, env=environment, capture_output=True, timeout=20)
                assert missing.returncode and b"ARP-PROJECT-RIG-MISSING" in missing.stderr
                command.extend(["--rig", rig])
            if profile == "cooked":
                missing = subprocess.run(command, cwd=root, env=environment, capture_output=True, timeout=20)
                assert missing.returncode and b"ARP-PROJECT-DELIVERY-MISSING" in missing.stderr
                command.extend(["--delivery", delivery])
            if profile == "sprite2d":
                shader_dir = root / "project shader inputs"
                command.extend(["--shaders", shader_dir])
                missing = subprocess.run(command, cwd=root, env=environment, capture_output=True, timeout=20)
                assert missing.returncode and b"ARP-PROJECT-SHADER-MISSING" in missing.stderr and not project.exists()
                shader_dir.mkdir()
                for path in (sdk / "share/arp/shaders").glob("scene_2d_sprites.*"):
                    path.rename(shader_dir / path.name)
            build_project(command, 180)
            rejected = subprocess.run(command, cwd=root, env=environment, capture_output=True, timeout=20)
            assert rejected.returncode and b"ARP-PROJECT-EXISTS" in rejected.stderr
            release = root / ("release " + profile)
            shutil.copytree(project / "release", release)
            if profile == "skinned":
                rig.unlink()
                shutil.rmtree(project)
            elif profile == "cooked":
                shutil.rmtree(delivery)
                shutil.rmtree(project)
            elif profile == "network":
                shutil.copyfile(project / "match.py", root / "match.py")
                shutil.rmtree(project)
            elif profile in ("physics3d", "gameplay", "controls", "sprite2d", "lit3d", "pbr3d", "audio", "ui"):
                shutil.rmtree(project)
                if profile == "pbr3d":
                    pbr_model.unlink()
                    shutil.rmtree(terrain_package.parent)
                if profile == "sprite2d":
                    remove_test_kit(shader_dir)
            else:
                releases[release] = "ARP-GAME-READY " + profile + (" value=42 objects=1" if profile == "mixed" else "")
        for source, diagnostic in [("def bad(\n", "ARP-GAME-SCRIPT"),
                                   ("def create() -> int:\n    return 73\n", "ARP-GAME-READY mixed value=73")]:
            (project / "logic.arp").write_text(source, encoding="utf-8")
            build_project([args.cmake, "--build", project / "build"], 180)
            build_project([args.cmake, "--install", project / "build", "--prefix", project / "release"], 30)
            release = root / diagnostic
            shutil.copytree(project / "release", release)
            releases[release] = diagnostic
        remove_test_kit(sdk)
        released = root / "release skinned"
        command = [released / "MyGame.exe", "0", "Rise", "0.5"]
        clean = dict(environment, PATH=str(system))
        verify_match(root / "match.py", root / "release network/MyGame.exe", root, clean)
        print("ARP-EVIDENCE room-network/v1", flush=True)
        verify_menu(root / "release ui/MyGame.exe", root, clean)
        print("ARP-EVIDENCE menu-project/v1", flush=True)
        verify_audio(root / "release audio/MyGame.exe", root, clean)
        print("ARP-EVIDENCE sound-project/v1", flush=True)
        # The device receipt is independent of offline mix verification. A host
        # without an endpoint must not acquire a successful hardware marker.
        device = subprocess.run([root / "release audio/MyGame.exe", "--device"], cwd=root,
                                env=clean, capture_output=True, text=True, timeout=20)
        if device.returncode == 1 and device.stderr.strip() == "ARP-SOUND-DEVICE":
            print("ARP-SOUND-DEVICE unavailable", flush=True)
        else:
            assert device.returncode == 0, device
            sound = json.loads(device.stdout)
            assert sound["device"] is True and sound["renderedFrames"] > 120000
            assert sound["active"] == sound["dropped"] == 0
            print(sound, flush=True)
            print("ARP-EVIDENCE sound-device/v1", flush=True)
        verify_gameplay(root / "release gameplay/MyGame.exe", root, clean)
        print("ARP-EVIDENCE gameplay-project/v1", flush=True)
        devices = verify_controls(root / "release controls/MyGame.exe", root, clean)
        print("ARP-EVIDENCE input-project/v1", flush=True)
        verify_sprite(root / "release sprite2d/MyGame.exe", root, clean)
        verify_sprite_profile(profiler, root, clean, root / "release sprite2d/MyGame.exe")
        print("ARP-EVIDENCE sprite-profile-project/v1", flush=True)
        print("ARP-EVIDENCE sprite-project/v1", flush=True)
        verify_sequence(root / "release sprite2d/MyGame.exe", root, clean)
        print("ARP-EVIDENCE sequence-project/v1", flush=True)
        verify_particles(root / "release sprite2d/MyGame.exe", root, clean)
        print("ARP-EVIDENCE particle-project/v1", flush=True)
        verify_lighting(root / "release lit3d/MyGame.exe", root, clean)
        pbr = root / "release pbr3d"
        verify_pbr_frame([pbr / "MyGame.exe"], root, clean)
        verify_terrain([pbr / "MyGame.exe"], terrain_id, root, clean)
        (pbr / "assets/terrain.arpkg").rename(root / "omitted terrain.arpkg")
        missing = subprocess.run([pbr / "MyGame.exe", "--terrain-id", terrain_id], cwd=root,
                                 env=clean, capture_output=True, timeout=30)
        assert missing.returncode == 1 and b"ARP-PBR-TERRAIN-PACKAGE" in missing.stderr, missing
        print("ARP-EVIDENCE terrain-project/v1", flush=True)
        verify_drop([root / "release physics3d/MyGame.exe"], terrain_id, root, clean)
        print("ARP-EVIDENCE physics3d-project/v1", flush=True)
        (pbr / "assets/model.glb").rename(root / "omitted model.glb")
        missing = subprocess.run([pbr / "MyGame.exe"], cwd=root, env=clean, capture_output=True, timeout=20)
        assert missing.returncode == 1 and b"ARP-PBR-MESH" in missing.stderr, missing
        print("ARP-EVIDENCE pbr-project/v1", flush=True)
        character.rename(pbr / "assets/model.glb")
        verify_character([pbr / "MyGame.exe"], root, clean)
        print("ARP-EVIDENCE character-project/v1", flush=True)
        print("ARP-EVIDENCE lighting-project/v1", flush=True)
        print("ARP-EVIDENCE shadow-project/v1", flush=True)
        print("ARP-EVIDENCE post-project/v1", flush=True)
        print(json.dumps(devices), flush=True)
        published = root / "release cooked"
        texture = [published / "MyGame.exe", TEXTURE_ID]
        receipt = json.loads(subprocess.check_output(texture, cwd=root, env=clean, timeout=30))
        assert receipt["released"] and receipt["rgbaBytes"] == 512 and receipt["srgb"] and receipt["alpha"]
        stream = [texture[0], "--stream", "2", *STREAM_IDS]
        streamed = json.loads(subprocess.check_output(stream, cwd=root, env=clean, timeout=30))
        assert streamed["released"] and streamed["peak"] == 2 and streamed["keeps"] == 2
        assert streamed["loads"] == streamed["unloads"] == 4, streamed
        denied = subprocess.run([texture[0], "--stream", "1", *STREAM_IDS], cwd=root, env=clean,
                                capture_output=True, timeout=30)
        assert denied.returncode == 1 and b"ARP-STREAM-PLAN" in denied.stderr, denied
        print("ARP-EVIDENCE resource.stream/v1", flush=True)
        payload = published / "assets/payload.arpbin"
        data = bytearray(payload.read_bytes())
        data[-1] ^= 1
        payload.write_bytes(data)
        corrupt = subprocess.run(stream, cwd=root, env=clean, capture_output=True, timeout=30)
        assert corrupt.returncode == 1 and b"ARP-TEXTURE-LOAD" in corrupt.stderr, corrupt
        print("ARP-EVIDENCE resource.async/v1", flush=True)
        pose = json.loads(subprocess.check_output(command, cwd=root, env=clean, timeout=30))
        catalog = json.loads(subprocess.check_output([command[0], "--inspect", "0"], cwd=root, env=clean, timeout=30))
        assert [(c["name"], c["seconds"]) for c in catalog["clips"]] == [("Rise", 1), ("Lift", 2)]
        assert pose["sampleY"] == 2 and pose["vertices"] == 3 and pose["clips"] == 2
        for weight, seconds, phase, y in [(-1, .5, .5, 2), (.25, .5, .5, 2.5),
                                          (.5, .5, .5, 3), (2, .5, .5, 4), (.5, 1.25, .25, 1.5)]:
            sample = [command[0], "--blend", "Lift", str(weight), "0", "Rise", str(seconds)]
            actual = json.loads(subprocess.check_output(sample, cwd=root, env=clean, timeout=30))
            assert actual == {"state":"Motion", "phase":phase, "amount":weight, "sampleY":y}, actual
        for name, value, diagnostic in [("Unknown", ".5", b"ARP-RIG-BLEND-CLIP"),
                                        ("Rise", ".5", b"ARP-RIG-BLEND-CLIP"),
                                        ("Lift", "nan", b"ARP-RIG-BLEND-AMOUNT")]:
            failed = subprocess.run([command[0], "--blend", name, value, *command[1:]],
                                    cwd=root, env=clean, capture_output=True, timeout=30)
            assert failed.returncode and diagnostic in failed.stderr, failed
        print("ARP-EVIDENCE blend-project/v1", flush=True)
        reload = [command[0], "--reload", replacement, *command[1:]]
        updated = json.loads(subprocess.check_output(reload, cwd=root, env=clean, timeout=30))
        assert updated["reload"] == "committed" and updated["generation"] == updated["previousGeneration"] + 1
        assert updated["initialY"] == 2 and updated["sampleY"] == 3, updated
        glb = replacement.read_bytes()
        assert glb.count(b'"Rise"') == 1
        # Keep the GLB chunk sizes intact to exercise clip admission separately from decode failure.
        for body, diagnostic in ((glb.replace(b'"Rise"', b'"Rest"'), b"RESOURCE-TRANSACTION-ADMISSION-REJECTED"),
                                 (b"invalid glb", b"ARP-RIG-RELOAD ")):
            replacement.write_bytes(body)
            failed = subprocess.run(reload, cwd=root, env=clean, capture_output=True, timeout=30)
            assert failed.returncode == 1 and b"ARP-RIG-RELOAD " in failed.stderr and diagnostic in failed.stderr, failed
            retained = json.loads(failed.stdout)
            assert retained["reload"] == "rejected" and retained["generation"] == retained["previousGeneration"]
            assert retained["initialY"] == retained["sampleY"] == 2, retained
        print("ARP-EVIDENCE resource.hot-reload/v1", flush=True)
        (released / "assets/rig.glb").write_bytes(b"invalid glb")
        failed = subprocess.run(command, cwd=root, env=clean, capture_output=True, timeout=30)
        assert failed.returncode == 1 and b"ARP-RIG-IMPORT" in failed.stderr, failed
        print("ARP-EVIDENCE assets.skin/v1", flush=True)
        for release, marker in releases.items():
            result = subprocess.run([release / "MyGame.exe"], cwd=root, env=dict(environment, PATH=str(system)),
                                    capture_output=True, text=True, timeout=30)
            assert result.returncode == int(marker == "ARP-GAME-SCRIPT") and marker in (
                result.stdout + result.stderr), result
            if release.name == "release minimal":
                assert "structure=stable ticks=1" in result.stdout
                negative = subprocess.run([release / "MyGame.exe", "--root-only"], cwd=root, env=clean,
                                          capture_output=True, text=True, timeout=30)
                assert negative.returncode == 1 and negative.stderr.strip() == "ARP-GAME-SCENE-BUDGET", negative
                print("ARP-EVIDENCE scene-structure/v1", flush=True)
                print("ARP-EVIDENCE engine.sdk/v1", flush=True)
            if release.name in ("release physics2d", "release scene3d"):
                sprite = release.name == "release physics2d"
                assert ("pixels=128" if sprite else "vertices=3") in result.stdout, result
                asset = release / "assets" / ("atlas.png" if sprite else "plant.glb")
                if sprite:
                    for layer, hits in (("actor", 1), ("terrain", 0)):
                        query = subprocess.run([release / "MyGame.exe", "--query-layer", layer], cwd=root,
                                               env=clean, capture_output=True, text=True, timeout=30)
                        assert query.returncode == 0 and f"x=0.1 pixels=128 hits={hits}" in query.stdout, query
                    bad_layer = subprocess.run([release / "MyGame.exe", "--query-layer", "unknown"], cwd=root,
                                               env=clean, capture_output=True, text=True, timeout=30)
                    assert bad_layer.returncode == 2 and bad_layer.stderr.startswith("ARP-GAME-QUERY-LAYER"), bad_layer
                    asset.rename(release / "omitted.png")
                else:
                    shutil.copyfile(public_model, asset)
                    ordinary = subprocess.run([release / "MyGame.exe", "--scene"], cwd=root,
                                              env=dict(environment, PATH=str(system)),
                                              capture_output=True, text=True, timeout=30)
                    assert ordinary.returncode == 0 and (
                        "vertices=6 materials=1 textures=1 images=1" in ordinary.stdout), ordinary
                    assert "srgb=1 rgbaBytes=512" in ordinary.stdout, ordinary
                    asset.write_bytes(b"invalid glb")
                rejected = subprocess.run([release / "MyGame.exe"], cwd=root,
                                          env=dict(environment, PATH=str(system)),
                                          capture_output=True, text=True, timeout=30)
                assert rejected.returncode == 1 and (
                    "ARP-GAME-ATLAS" if sprite else "ARP-GAME-MESH") in rejected.stderr, rejected
                if sprite:
                    assert "ARP-GAME-READY physics2d x=" in result.stdout, result
                    print("ARP-EVIDENCE physics.dynamic/v2", flush=True)
                    print("ARP-EVIDENCE assets.atlas-runtime/v1", flush=True)
                else:
                    assert "ARP-GAME-READY scene3d z=5" in result.stdout, result
                    print("ARP-EVIDENCE assets.mesh/v1", flush=True)
                    print("ARP-EVIDENCE assets.glb-runtime/v1", flush=True)
                    print("ARP-EVIDENCE 3d.transform/v1", flush=True)
        assert {"release mixed", "ARP-GAME-SCRIPT", "ARP-GAME-READY mixed value=73"} <= {
            path.name for path in releases}
        print("ARP-EVIDENCE engine.interpreter/v1", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--skills", type=Path)
    parser.add_argument("--cmake", type=Path)
    parser.add_argument("--build", type=Path)
    parser.add_argument("--compiler", type=Path)
    parser.add_argument("--target-sdk", choices=("Emscripten", "Darwin"))
    parser.add_argument("--web-release-contract", type=Path)
    parser.add_argument("--macos-bundle", action="store_true")
    parser.add_argument("--browser", type=Path)
    parser.add_argument("--toolchain", type=Path)
    parser.add_argument("--diagnostics", action="store_true")
    parser.add_argument("--game", choices=("skyrelay", "dock3d", "direct3d", "pbr3d", "skinned", "lit3d", "ui", "sprite2d", "audio", "network", "cooked", "gameplay", "controls", "tilemap", "component", "levels", "levelpack", "mixed2d"))
    parser.add_argument("--shader-sdk", type=Path)
    parser.add_argument("--nm", default="nm.exe")
    parser.add_argument("--runtime-skill", "--sprite-skill", choices=("assets", "animation", "vfx", "audio", "ui", "network", "3d", "physics", "performance"))
    parser.add_argument("--ninja", type=Path)
    parser.add_argument("--survivors", action="store_true")
    diagnostics = parser.add_mutually_exclusive_group()
    diagnostics.add_argument("--stress", action="store_true")
    diagnostics.add_argument("--profile", action="store_true")
    parser.add_argument("--survivors-output", type=Path)
    parser.add_argument("--pickup", action="store_true")
    parser.add_argument("--pickup-output", type=Path)
    parser.add_argument("--room", action="store_true")
    parser.add_argument("--room-output", type=Path)
    args = parser.parse_args()
    if (args.stress or args.profile) and not args.survivors:
        parser.error("--stress and --profile require --survivors")
    if args.skills:
        validate_skills(args.skills.resolve())
    elif args.web_release_contract:
        web_release_contract(args.web_release_contract.resolve())
    elif args.target_sdk:
        target_sdk_smoke(args)
    elif args.diagnostics:
        diagnostic_smoke(args)
    elif args.game:
        whole_game_smoke(args)
    elif args.compiler:
        native_consumer(args)
    elif args.shader_sdk:
        project_shader(args)
    elif args.runtime_skill:
        runtime_skill(args)
    else:
        smoke(args.cmake.resolve(), args.build.resolve(), args.survivors, args.pickup,
              args.pickup_output, args.survivors_output, args.room, args.room_output, args.stress, args.profile)


if __name__ == "__main__":
    main()
