"""Create, publish, run and verify Copperlight Survivors from the installed kit."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import sys
import tempfile
import time
import uuid


SKILL = Path(__file__).resolve().parents[1]
EXAMPLE = SKILL / "examples/survivors"
TEMPLATE = EXAMPLE / "template"


def call_editor(install, *arguments):
    output = subprocess.check_output([install / "bin/arp_editor_cli.exe", *arguments],
                                     text=True, encoding="utf-8", timeout=30)
    return json.loads(output)


def create_project(install, project):
    if project.exists():
        raise ValueError("ARP-SURVIVORS-PROJECT-EXISTS")
    manifest = {"type": "arp.project", "contractVersion": 1, "id": str(uuid.uuid4()),
                "name": "Copperlight Survivors", "engineContract": "arp.scene-asset/2",
                "entryScene": str(uuid.uuid4()), "editorMetadata": None, "physics2d": None,
                "execution": "Interpreter", "scriptModules": [], "assetPackages": []}
    call_editor(install, "project.create", project, json.dumps(manifest), "2d")
    shutil.copytree(TEMPLATE / "assets", project / "assets", dirs_exist_ok=True)
    shutil.copyfile(EXAMPLE / "release-inputs.json", project / "release-inputs.json")
    receipt = call_editor(install, "scene.save", "copperlight.arp.yaml")["snapshot"]["scenePersistenceTask"]
    deadline = time.monotonic() + 20
    while receipt["status"] == "pending" and time.monotonic() < deadline:
        time.sleep(0.1)
        receipt = call_editor(install, "scene.task.get", str(receipt["taskId"]))["snapshot"]["scenePersistenceTask"]
    if receipt["status"] != "succeeded":
        raise ValueError(receipt)


def publish_project(install, project, release):
    if release.exists() or not release.parent.is_dir() or release.is_relative_to(project):
        raise ValueError("ARP-SURVIVORS-RELEASE-DIRECTORY")
    current_project = Path(call_editor(install, "state")["snapshot"]["projectRoot"]).resolve()
    if current_project != project:
        raise ValueError("ARP-SURVIVORS-EDITOR-PROJECT")
    with (project / "release-inputs.json").open(encoding="utf-8") as source:
        inputs = json.load(source)
    if set(inputs) != {"contractVersion", "files", "audio"} or inputs["contractVersion"] != 1:
        raise ValueError("ARP-SURVIVORS-RELEASE-INPUTS")

    def asset(name):
        path = PurePosixPath(name)
        root = project / "assets"
        source = (root / name).resolve(strict=True)
        if (not path.parts or path.is_absolute() or ".." in path.parts or "\\" in name
                or not source.is_relative_to(root) or not source.is_file()):
            raise ValueError(f"ARP-SURVIVORS-RELEASE-INPUT {name}")
        return source

    with tempfile.TemporaryDirectory(prefix="copperlight publish ", dir=release.parent) as staging:
        output = Path(staging) / "game"
        bundle = output / "bundle"
        assets = bundle / "assets"
        assets.mkdir(parents=True)
        for name in inputs["files"]:
            target = assets / name
            source = asset(name)
            if target.exists() or target.suffix == ".wav":
                raise ValueError(f"ARP-SURVIVORS-RELEASE-INPUT {name}")
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
        for name in inputs["audio"]:
            target = assets / PurePosixPath(name).with_suffix(".arpaudio")
            source = asset(name)
            if target.exists() or source.suffix.lower() != ".wav":
                raise ValueError(f"ARP-SURVIVORS-RELEASE-AUDIO {name}")
            target.parent.mkdir(parents=True, exist_ok=True)
            subprocess.run([SKILL / "tools/arp_audio_preview.exe", "wav", source, "--cook", target],
                           check=True, timeout=30, stdout=subprocess.DEVNULL)

        call_editor(install, "scene.duplicate")
        receipt = subprocess.check_output([sys.executable, SKILL / "scripts/export_scene.py", install,
                                           "survivors-export-" + uuid.uuid4().hex], text=True,
                                          encoding="utf-8", timeout=55)
        task = json.loads(receipt)
        package = Path(task["outputPath"]).resolve(strict=True)
        if not package.is_relative_to(project):
            raise ValueError("ARP-SURVIVORS-RELEASE-SCENE")
        shutil.copytree(package, bundle / "scene")
        shutil.copytree(TEMPLATE / "shaders", bundle / "shaders")
        files = []
        for path in sorted(bundle.rglob("*")):
            if path.is_file():
                with path.open("rb") as source:
                    digest = hashlib.file_digest(source, "sha256").hexdigest()
                files.append({"path": path.relative_to(bundle).as_posix(), "bytes": path.stat().st_size,
                              "sha256": digest})
        index = {"type": "arp.sealed-asset-sources", "contractVersion": 1, "files": files}
        (bundle / "asset-sources.json").write_text(json.dumps(index, indent=2), encoding="utf-8")
        for name, source in (("arp_survivors.exe", TEMPLATE), ("LICENSE", TEMPLATE),
                             ("libwinpthread-1.dll", install / "bin")):
            shutil.copyfile(source / name, output / name)
        for name in ("PROVENANCE.yaml", "Kenney-License.txt"):
            shutil.copyfile(project / "assets" / name, output / name)
        (output / "Play.cmd").write_text('@echo off\n"%~dp0arp_survivors.exe" --asset-bundle "%~dp0bundle" %*\n',
                                         encoding="ascii")
        environment = dict(os.environ, PATH=str(Path(os.environ["SystemRoot"]) / "System32"))
        subprocess.run([output / "arp_survivors.exe", "--asset-bundle", bundle, "--save-dir",
                        Path(staging) / "smoke-user-data", "--hidden", "--autoplay", "--fixed-step",
                        "--frames", "20", "--seed", "42", "--mute"], check=True, timeout=60,
                       cwd=output, env=environment)
        deadline = time.monotonic() + 5
        while True:
            try:
                output.rename(release)
                break
            except PermissionError:
                if time.monotonic() >= deadline:
                    raise
                time.sleep(0.1)


def run_fields(output):
    fields = {}
    for line in output.splitlines():
        key, separator, value = line.partition(": ")
        if separator:
            fields.setdefault(key, []).append(value)
    return fields


def check_opening_wave(output, expected):
    """Measure live enemies before the second spawn tick in the published demo."""
    fields = run_fields(output)
    required = {"type": "arp.survivors-run", "contractVersion": "1", "mode": "VulkanGame",
                "ready": "true", "frames": "20", "kills": "0", "rejectedSpawns": "0",
                "renderPath": "RenderGraph", "scriptExecution": "Interpreter",
                "gameplaySource": "SealedBundle", "contentSource": "SealedBundle",
                "shaderSource": "SealedBundle"}
    for key, value in required.items():
        if fields.get(key) != [value]:
            raise ValueError(f"ARP-SURVIVORS-WAVE-REPORT {key}")
    result = {"type": "arp.copperlight-wave/1", "frames": 20}
    for key in ("gameplayScriptSha256", "gameplayConfigSha256", "enemies"):
        values = fields.get(key, [])
        pattern = r"[0-9]+" if key == "enemies" else r"sha256:[0-9a-f]{64}"
        if len(values) != 1 or not re.fullmatch(pattern, values[0]):
            raise ValueError(f"ARP-SURVIVORS-WAVE-REPORT {key}")
        result[key] = values[0]
    result["enemies"] = int(result["enemies"])
    if result["enemies"] != expected:
        raise ValueError(f"ARP-SURVIVORS-WAVE-MISMATCH expected={expected} actual={result['enemies']}")
    return result


class CombatStress:
    """The reference release workload, not a configurable microbenchmark."""

    workload = {"release": True, "completed": True, "width": 1920, "height": 1080,
                "warmupSeconds": 30, "sampleSeconds": 180, "seed": 42, "enemies": 1000,
                "projectiles": 2000, "pickups": 3000}
    population_entries = {"arp-fn:survivors/Enemy.on_fixed_update": "enemies",
                          "arp-fn:survivors/Projectile.on_fixed_update": "projectiles",
                          "arp-fn:survivors/ExperiencePickup.on_fixed_update": "pickups"}
    frame_phases = ("gameplayWork", "extractWork", "packetWork", "submitWork", "variableWork")
    step_phases = ("stepPrepareWork", "fixedSceneWork", "physicsStepWork", "bodySyncWork", "stepEventsWork")
    phases = frame_phases + step_phases
    packet_phases = ("packetPlanWork", "packetPublishWork", "packetBuildWork")
    thread_sources = {"threadCpuSource": "Win32.GetThreadTimes",
                      "threadCycleSource": "Win32.QueryThreadCycleTime"}

    @classmethod
    def validate_casts(cls, report):
        scene, casts = report.get("fixedSceneWork"), report.get("shapeCastWork")
        steps = scene.get("visits") if isinstance(scene, dict) else None
        if type(steps) is not int or steps <= 0 or not isinstance(casts, dict):
            raise ValueError("ARP-STRESS-SHAPE-CAST-WORKLOAD")
        count = cls.workload["projectiles"]
        expected = dict(version=1, total=steps * count, minPerStep=count, maxPerStep=count)
        for key, value in expected.items():
            if type(casts.get(key)) is not int or casts[key] != value:
                raise ValueError(f"ARP-STRESS-SHAPE-CAST-WORKLOAD {key}")

    @classmethod
    def evaluate(cls, output, code, *, timing=False):
        lines = run_fields(output)
        if any(lines.get(key) != [source] for key, source in cls.thread_sources.items()):
            raise ValueError("ARP-STRESS-THREAD-CPU-SOURCE")
        if (timing and ("stressRun" in lines or "performanceAcceptance" in lines)
                or not timing and "vmTiming" in lines):
            raise ValueError("ARP-STRESS-MIXED-TIMING")
        fields = {}
        keys = ("vmTiming", "fixedSceneWork") if timing else ("stressRun", *cls.phases, *cls.packet_phases)
        for key in (*keys, "shapeCastWork"):
            values = lines.get(key, [])
            if len(values) != 1:
                raise ValueError(f"ARP-STRESS-MISSING {key}")
            try:
                fields[key] = json.loads(values[0])
            except json.JSONDecodeError as exc:
                raise ValueError(f"ARP-STRESS-INVALID {key}") from exc
        cls.validate_casts(fields)
        for line in ("mode: VulkanStress", "renderPath: RenderGraph", "scriptExecution: Interpreter",
                     "gameplaySource: SealedBundle", "contentSource: SealedBundle",
                     "shaderSource: SealedBundle", "gpuTimingSource: RHI-latest-completed-frame"):
            key, value = line.split(": ")
            if lines.get(key) != [value]:
                raise ValueError(f"ARP-STRESS-SOURCE {line}")
        if timing:
            if code != 0:
                raise ValueError("ARP-STRESS-VM-RESULT")
            for key in ("enemies", "projectiles", "pickups"):
                if lines.get(key) != [str(cls.workload[key])]:
                    raise ValueError(f"ARP-STRESS-VM-WORKLOAD {key}")
                fields[key] = cls.workload[key]
            return cls.timing_metrics(fields)
        fields.update(type="arp.copperlight-stress/3", **cls.thread_sources)
        if lines.get("performanceAcceptance") not in (["Passed"], ["Failed"]):
            raise ValueError("ARP-STRESS-MISSING performanceAcceptance")
        return dict(fields, **cls.metrics(fields, code == 0 and lines["performanceAcceptance"] == ["Passed"]))

    @classmethod
    def timing_metrics(cls, fields):
        timing, scene = fields.get("vmTiming"), fields.get("fixedSceneWork")
        if not isinstance(timing, dict) or not isinstance(scene, dict):
            raise ValueError("ARP-STRESS-VM-RESULT")
        for key in ("enemies", "projectiles", "pickups"):
            if type(fields.get(key)) is not int or fields[key] != cls.workload[key]:
                raise ValueError(f"ARP-STRESS-VM-WORKLOAD {key}")
        expected = {key: cls.workload[key] for key in ("width", "height", "seed")}
        version = timing.get("version")
        if type(version) is not int or version not in (1, 2) or (version == 1 and "entries" in timing):
            raise ValueError("ARP-STRESS-VM-VERSION")
        for key, value in dict(expected, warmupSeconds=1, sampleSeconds=7).items():
            if type(timing.get(key)) is not int or timing[key] != value:
                raise ValueError(f"ARP-STRESS-VM-WORKLOAD {key}")
        steps, ms = scene.get("visits"), scene.get("totalMs")
        if (type(steps) is not int or steps <= 0 or type(ms) not in (float, int)
                or not math.isfinite(ms) or ms <= 0):
            raise ValueError("ARP-STRESS-VM-STEPS")
        phases = {}
        total = 0
        for key in ("outside", "entry", "bytecode", "reflection", "host"):
            phase = timing.get(key)
            if (not isinstance(phase, dict)
                    or any(type(phase.get(field)) is not int or phase[field] < 0
                           for field in ("visits", "nanoseconds"))
                    or (not phase["visits"] and (key != "host" or phase["nanoseconds"]))):
                raise ValueError(f"ARP-STRESS-VM-PHASE {key}")
            total += phase["nanoseconds"]
            phases[key] = phase["nanoseconds"] / steps / 1e6
        if timing["outside"]["visits"] != steps or not total or total > round(ms * 1e6):
            raise ValueError("ARP-STRESS-VM-TOTAL")
        report = dict(fields, type=f"arp.copperlight-vm-timing/{version}", msPerStep=phases)
        if version == 2:
            rows = timing.get("entries")
            if not isinstance(rows, list) or not rows:
                raise ValueError("ARP-STRESS-VM-ENTRIES")
            calls = ("entry", "bytecode", "reflection", "host")
            costs = {}
            for row in rows:
                if (not isinstance(row, dict) or not isinstance(row.get("id"), str)
                        or not row["id"] or row["id"] in costs):
                    raise ValueError("ARP-STRESS-VM-ENTRY-ID")
                for key in calls:
                    part = row.get(key)
                    if (not isinstance(part, dict)
                            or any(type(part.get(k)) is not int or part[k] < 0
                                   for k in ("visits", "nanoseconds"))
                            or (not part["visits"] and (key == "entry" or part["nanoseconds"]))):
                        raise ValueError(f"ARP-STRESS-VM-ENTRY-PHASE {key}")
                costs[row["id"]] = sum(row[k]["nanoseconds"] for k in calls)
            for key in calls:
                for field in ("visits", "nanoseconds"):
                    if sum(row[key][field] for row in rows) != timing[key][field]:
                        raise ValueError(f"ARP-STRESS-VM-ENTRY-TOTAL {key} {field}")
            report["entryMsPerStep"] = {
                key: value / steps / 1e6 for key, value in sorted(costs.items(), key=lambda p: -p[1])}
        return report

    @classmethod
    def metrics(cls, fields, accepted):
        for key in ("stressRun", *cls.phases):
            if not isinstance(fields.get(key), dict):
                raise ValueError(f"ARP-STRESS-INVALID {key}")
        run = fields["stressRun"]
        version = {"arp.copperlight-stress/1": 1, "arp.copperlight-stress/2": 2,
                   "arp.copperlight-stress/3": 3}.get(fields.get("type"))
        if not version:
            raise ValueError("ARP-STRESS-RECEIPT")
        if version < 3 and any(key in fields for key in cls.packet_phases):
            raise ValueError("ARP-STRESS-PACKET-VERSION")
        for key, expected in dict(cls.workload, version=version).items():
            if type(run.get(key)) is not type(expected) or run[key] != expected:
                raise ValueError(f"ARP-STRESS-WORKLOAD {key}")
        for key in ("samples", "gpuSamples", "maxDraws", "maxInstances", "allocations"):
            if type(run.get(key)) is not int or run[key] < int(key != "allocations"):
                raise ValueError(f"ARP-STRESS-COUNTER {key}")
        for key in ("frameP95Ms", "frameP99Ms", "cpuP95Ms", "gpuP95Ms", "catchupDebtSeconds"):
            if (type(run.get(key)) not in (float, int) or not math.isfinite(run[key])
                    or run[key] < 0 or (key != "catchupDebtSeconds" and not run[key])):
                raise ValueError(f"ARP-STRESS-TIMING {key}")
        if run["frameP99Ms"] < run["frameP95Ms"] or run["gpuSamples"] > run["samples"]:
            raise ValueError("ARP-STRESS-INCONSISTENT")
        for key in cls.phases + (cls.packet_phases if version == 3 else ()):
            phase = fields.get(key)
            minimum = 1 if key in cls.step_phases else run["samples"]
            if (not isinstance(phase, dict) or type(phase.get("visits")) is not int or phase["visits"] < minimum
                    or type(phase.get("allocations")) is not int or phase["allocations"] < 0
                    or type(phase.get("totalMs")) not in (float, int)
                    or not math.isfinite(phase["totalMs"]) or phase["totalMs"] < 0):
                raise ValueError(f"ARP-STRESS-PHASE {key}")
        steps = fields["fixedSceneWork"]["visits"]
        updates = fields["gameplayWork"]["visits"]
        if fields["variableWork"]["visits"] != updates or any(
                fields[key]["visits"] != steps for key in cls.step_phases):
            raise ValueError("ARP-STRESS-STEP-COUNT")
        children = ("variableWork", *cls.step_phases)
        # Native totals are serialized to six decimal places in milliseconds.
        if (sum(fields[key]["totalMs"] for key in children)
                > fields["gameplayWork"]["totalMs"] + (len(children) + 1) * 1e-6
                or sum(fields[key]["allocations"] for key in children) > fields["gameplayWork"]["allocations"]):
            raise ValueError("ARP-STRESS-STEP-TOTAL")
        metrics = dict(stepsPerUpdate=steps / updates,
                       msPerStep={key: fields[key]["totalMs"] / steps for key in cls.step_phases},
                       passed=accepted and run["frameP95Ms"] <= 16.67 and run["frameP99Ms"] <= 33.33)
        if version >= 2:
            metrics.update(cls.thread_metrics(fields, version))
        elif (any(key in fields for key in (*cls.thread_sources, "threadCpuMsPerVisit", "threadCyclesPerVisit"))
              or any("threadCpu100ns" in fields[key] or "threadCycles" in fields[key] for key in cls.phases)):
            raise ValueError("ARP-STRESS-THREAD-CPU-VERSION")
        return metrics

    @classmethod
    def thread_metrics(cls, fields, version):
        if any(fields.get(key) != source for key, source in cls.thread_sources.items()):
            raise ValueError("ARP-STRESS-THREAD-CPU-SOURCE")
        phases = cls.phases + (cls.packet_phases if version == 3 else ())
        for counter in ("threadCpu100ns", "threadCycles"):
            for key in phases:
                ticks = fields[key].get(counter)
                if type(ticks) is not int or not 0 <= ticks < 2**64:
                    raise ValueError(f"ARP-STRESS-THREAD-CPU {key} {counter}")
            nested = sum(fields[key][counter] for key in ("variableWork", *cls.step_phases))
            if nested > fields["gameplayWork"][counter]:
                raise ValueError(f"ARP-STRESS-THREAD-CPU-TOTAL {counter}")
        if version == 3:
            packet = fields["packetWork"]
            if any(fields[key]["visits"] != packet["visits"] for key in cls.packet_phases):
                raise ValueError("ARP-STRESS-PACKET-COUNT")
            for counter in ("totalMs", "allocations", "threadCpu100ns", "threadCycles"):
                margin = (len(cls.packet_phases) + 1) * 1e-6 if counter == "totalMs" else 0
                if sum(fields[key][counter] for key in cls.packet_phases) > packet[counter] + margin:
                    raise ValueError(f"ARP-STRESS-PACKET-TOTAL {counter}")
        if not fields["fixedSceneWork"]["threadCycles"]:
            raise ValueError("ARP-STRESS-THREAD-CPU-FIXED")
        # A zero time delta can mean no clock tick fell inside a short window.
        return {"threadCpuMsPerVisit": {
                    key: fields[key]["threadCpu100ns"] / 10000 / fields[key]["visits"]
                    if fields[key]["threadCpu100ns"] else None for key in phases},
                "threadCyclesPerVisit": {
                    key: fields[key]["threadCycles"] / fields[key]["visits"] for key in phases}}

    @classmethod
    def compare(cls, before, after, *, timing=False):
        for report in (before, after):
            if not isinstance(report, dict) or not isinstance(report.get("type"), str):
                raise ValueError("ARP-STRESS-RECEIPT")
            # Receipts predating world counters can only establish timing deltas.
            if "shapeCastWork" in report:
                cls.validate_casts(report)
            if timing and (report["type"] != "arp.copperlight-vm-timing/2"
                           or any(k in report for k in ("passed", "performanceAcceptance", "stressRun"))):
                raise ValueError("ARP-STRESS-VM-RECEIPT")
            for key in ("hostSha256", "manifestSha256"):
                if not isinstance(report.get(key), str) or not re.fullmatch("[0-9a-f]{64}", report[key]):
                    raise ValueError(f"ARP-STRESS-RECEIPT {key}")
            if timing:
                verified = cls.timing_metrics(report)
                if verified["type"] != report["type"]:
                    raise ValueError("ARP-STRESS-VM-VERSION")
                for key in ("msPerStep", "entryMsPerStep"):
                    if (report.get(key) != verified[key]
                            or any(type(v) not in (int, float) for v in report[key].values())):
                        raise ValueError(f"ARP-STRESS-INCONSISTENT {key}")
                allocations = report["fixedSceneWork"].get("allocations")
                if type(allocations) is not int or allocations < 0:
                    raise ValueError("ARP-STRESS-VM-ALLOCATIONS")
                continue
            if type(report.get("passed")) is not bool:
                raise ValueError("ARP-STRESS-RECEIPT")
            for key, expected in cls.metrics(report, report["passed"]).items():
                if report.get(key) != expected:
                    raise ValueError(f"ARP-STRESS-INCONSISTENT {key}")
        if before["manifestSha256"] != after["manifestSha256"]:
            raise ValueError("ARP-STRESS-MANIFEST-MISMATCH")

        def change(a, b):
            return {"before": a, "after": b, "delta": b - a}

        identity = {"manifestSha256": before["manifestSha256"],
                    "shapeCastsComparable": "shapeCastWork" in before and "shapeCastWork" in after,
                    "beforeHostSha256": before["hostSha256"], "afterHostSha256": after["hostSha256"]}
        if timing:
            # Fixed-step counts vary with throughput; an entry can run many
            # times per step. Never compare row positions or raw totals.
            def costs(report):
                scene = report["fixedSceneWork"]
                steps = scene["visits"]
                summary = {"steps": steps, "fixedSceneMsPerStep": scene["totalMs"] / steps,
                           "allocationsPerStep": scene["allocations"] / steps}
                entries, visits = {}, {}
                for row in report["vmTiming"]["entries"]:
                    calls = row["entry"]["visits"]
                    visits[row["id"]] = calls
                    parts = {k: row[k]["nanoseconds"] / steps / 1e6
                             for k in ("entry", "bytecode", "reflection", "host")}
                    total = report["entryMsPerStep"][row["id"]]
                    reflected = row["reflection"]["visits"]
                    entries[row["id"]] = dict(parts, callsPerStep=calls / steps,
                                              reflectionCallsPerStep=reflected / steps,
                                              reflectionNsPerCall=(row["reflection"]["nanoseconds"] / reflected
                                                                   if reflected else None),
                                              msPerStep=total, msPerCall=total * steps / calls)
                mismatches = sorted(key for key, population in cls.population_entries.items()
                                    if visits.get(key) != steps * report[population])
                return summary, entries, visits, mismatches

            initial, left, first_calls, first_mismatches = costs(before)
            final, right, last_calls, last_mismatches = costs(after)
            if left.keys() != right.keys():
                raise ValueError("ARP-STRESS-VM-ENTRY-MISMATCH")
            # Ratios are exact even if the sample windows contain different step counts.
            changed = sorted(key for key in left
                             if first_calls[key] * final["steps"] != last_calls[key] * initial["steps"])

            def changes(a, b):
                return {key: change(value, b[key]) if None not in (value, b[key]) else None
                        for key, value in a.items()}

            return dict(identity, type="arp.copperlight-vm-comparison/1",
                        callsComparable=not (changed or first_mismatches or last_mismatches),
                        changedCallsPerStep=changed,
                        populationMismatches={"before": first_mismatches, "after": last_mismatches},
                        summary=changes(initial, final),
                        msPerStep=changes(before["msPerStep"], after["msPerStep"]),
                        entries={key: changes(left[key], right[key]) for key in
                                 sorted(right, key=lambda k: (-right[k]["msPerStep"], k))})

        runs = (before["stressRun"], after["stressRun"])
        summary = {key: change(a, runs[1][key]) for key, a in runs[0].items()
                   if key in ("samples", "gpuSamples", "frameP95Ms", "frameP99Ms",
                              "cpuP95Ms", "gpuP95Ms", "catchupDebtSeconds", "maxDraws", "maxInstances")}
        summary["stepsPerUpdate"] = change(before["stepsPerUpdate"], after["stepsPerUpdate"])
        # All five step spans are siblings. Normalize their totals by both
        # clocks so a change in catch-up rate cannot masquerade as cheaper steps.
        def fixed_cost(report):
            updates = report["gameplayWork"]["visits"]
            steps = report["fixedSceneWork"]["visits"]
            costs = {}
            for field, unit in (("totalMs", "Ms"), ("allocations", "Allocations")):
                fixed = sum(report[key][field] for key in cls.step_phases)
                remainder = report["gameplayWork"][field] - report["variableWork"][field] - fixed
                costs[f"fixed{unit}PerStep"] = fixed / steps
                costs[f"fixed{unit}PerUpdate"] = fixed / updates
                # metrics() rejects overshoots beyond the serialization precision.
                costs[f"unattributedGameplay{unit}PerUpdate"] = max(0, remainder) / updates
            return costs

        initial, final = fixed_cost(before), fixed_cost(after)
        summary.update({key: change(value, final[key]) for key, value in initial.items()})
        # A deferred presentation may not have visited every outer span.
        # Do not sum different clocks, nested packet phases or GPU samples.
        serial = all(report[key]["visits"] == report["gameplayWork"]["visits"]
                     for report in (before, after) for key in cls.frame_phases)
        if serial:
            nonfixed = [sum(report[key]["totalMs"] for key in cls.frame_phases
                            if key != "gameplayWork") / report["gameplayWork"]["visits"]
                        for report in (before, after)]
            summary["nonFixedMsPerUpdate"] = change(*nonfixed)
            summary["oneStepSerialMs"] = change(nonfixed[0] + initial["fixedMsPerStep"],
                                                nonfixed[1] + final["fixedMsPerStep"])
        else:
            summary["nonFixedMsPerUpdate"] = summary["oneStepSerialMs"] = None
        phases = {}
        cpu = all("threadCpuMsPerVisit" in report for report in (before, after))
        packet = all(report["stressRun"]["version"] == 3 for report in (before, after))
        for key in cls.phases + (cls.packet_phases if packet else ()):
            a, b = before[key], after[key]
            phases[key] = {"visits": change(a["visits"], b["visits"]),
                           "msPerVisit": change(a["totalMs"] / a["visits"], b["totalMs"] / b["visits"]),
                           "allocationsPerVisit": change(a["allocations"] / a["visits"],
                                                         b["allocations"] / b["visits"])}
            if cpu:
                for field in ("threadCpuMsPerVisit", "threadCyclesPerVisit"):
                    left, right = before[field][key], after[field][key]
                    phases[key][field] = change(left, right) if None not in (left, right) else None
        return {"type": "arp.copperlight-stress-comparison/3", **identity,
                "threadCpuComparable": cpu, "packetComparable": packet, "serialComparable": serial,
                "beforePassed": before["passed"], "afterPassed": after["passed"],
                "summary": summary, "phases": phases}

    @classmethod
    def run(cls, project, output, *, timing=False):
        host = project / "arp_survivors.exe"
        manifest = project / "bundle/asset-sources.json"
        if not host.is_file() or not manifest.is_file():
            raise ValueError("ARP-STRESS-SEALED-RELEASE")
        if output and (output.exists() or output.resolve().is_relative_to(project)):
            raise ValueError("ARP-STRESS-OUTPUT")
        receipt = {}
        for name, path in (("hostSha256", host), ("manifestSha256", manifest)):
            with path.open("rb") as source:
                receipt[name] = hashlib.file_digest(source, "sha256").hexdigest()
        with tempfile.TemporaryDirectory(prefix="Copperlight stress ") as folder:
            command = [host, "--asset-bundle", manifest.parent, "--script-interpreter", "--hidden",
                       "--mute", "--stress", "--save-dir", Path(folder) / "records"]
            for key in ("width", "height", "seed"):
                command.extend(["--" + key, str(cls.workload[key])])
            if timing:
                command.extend(["--vm-timing", "--seconds", "8"])
            env = dict(os.environ, PATH=str(Path(os.environ["SystemRoot"]) / "System32"))
            result = subprocess.run(command, cwd=folder, env=env, timeout=330, stdout=subprocess.PIPE,
                                    encoding="utf-8", errors="replace")
        try:
            receipt.update(cls.evaluate(result.stdout, result.returncode, timing=timing))
        except ValueError:
            print(result.stdout, file=sys.stderr)
            raise
        encoded = json.dumps(receipt, allow_nan=False)
        if output:
            with output.open("x", encoding="utf-8") as stream:
                print(encoded, file=stream)
        print(encoded)
        if timing:
            return 0
        if not receipt["passed"]:
            print("ARP-STRESS-BUDGET", file=sys.stderr)
        return int(not receipt["passed"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("create", "create-project", "publish", "run", "smoke", "profile",
                                              "stress", "time-script", "compare-stress", "compare-script"))
    parser.add_argument("project", type=Path)
    parser.add_argument("--after", type=Path)
    parser.add_argument("--arp-root", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--seconds", type=int)
    parser.add_argument("--mute", action="store_true")
    parser.add_argument("--expect-wave", type=int, help="smoke: check live enemies on frame 20 of a release")
    args = parser.parse_args()
    project = args.project.resolve()
    if args.expect_wave is not None and (args.operation != "smoke" or args.expect_wave < 0
                                         or not (project / "Play.cmd").is_file()):
        parser.error("--expect-wave requires smoke on a published game and a non-negative count")
    try:
        if args.operation in ("compare-stress", "compare-script"):
            if not args.after or args.seconds is not None or args.mute or args.arp_root:
                parser.error(f"{args.operation} BEFORE --after AFTER [--output NEW_FILE]")
            comparison = CombatStress.compare(json.loads(project.read_text(encoding="utf-8")),
                                               json.loads(args.after.read_text(encoding="utf-8")),
                                               timing=args.operation == "compare-script")
            encoded = json.dumps(comparison, allow_nan=False)
            if args.output:
                with args.output.open("x", encoding="utf-8") as stream:
                    print(encoded, file=stream)
            print(encoded)
            return 0
        if args.after:
            parser.error("--after requires compare-stress or compare-script")
        if args.operation in ("stress", "time-script"):
            if args.seconds is not None:
                parser.error("ARP-STRESS-FIXED-WORKLOAD")
            return CombatStress.run(project, args.output, timing=args.operation == "time-script")
        if args.seconds is None:
            args.seconds = 8
        if args.operation in {"create-project", "publish"}:
            if args.arp_root is None or (args.operation == "publish" and args.output is None):
                parser.error("create-project requires --arp-root and publish also requires --output")
            if args.operation == "create-project":
                create_project(args.arp_root.resolve(), project)
            else:
                publish_project(args.arp_root.resolve(), project, args.output.resolve())
            return 0
        if args.operation == "create":
            if not (TEMPLATE / "arp_survivors.exe").is_file():
                parser.error("install the GameDevelopment package to obtain the demo runtime")
            shutil.copytree(TEMPLATE, project)
            print(project)
            return 0
        executable = project / "arp_survivors.exe"
        if not executable.is_file():
            parser.error("project must contain the installed Survivors runtime")
        command = [executable, "--script-interpreter"]
        if (project / "Play.cmd").is_file():
            command.extend(("--asset-bundle", project / "bundle"))
        if args.operation == "smoke":
            command.extend(("--hidden", "--autoplay", "--fixed-step", "--frames", "20",
                            "--seed", "42", "--mute"))
            if args.expect_wave is not None:
                with tempfile.TemporaryDirectory(prefix="copperlight-wave-") as saves:
                    run = subprocess.run([*command, "--save-dir", saves], cwd=project, check=True,
                                         stdout=subprocess.PIPE, text=True, encoding="utf-8", timeout=45)
                print(json.dumps(check_opening_wave(run.stdout, args.expect_wave)))
                return 0
        command.extend(("--save-dir", project / "user-data"))
        if args.operation == "profile":
            command.extend(("--profile", "--hidden", "--autoplay", "--seed", "42", "--seconds", str(args.seconds)))
        if args.mute:
            command.append("--mute")
        return subprocess.run(command, cwd=project,
                              timeout=45 if args.operation == "smoke" else
                              args.seconds + 60 if args.operation == "profile" else None).returncode
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(f"ARP-SURVIVORS-DEMO: {error}", file=sys.stderr)
        if isinstance(error, subprocess.CalledProcessError) and error.stdout:
            print(error.stdout, file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
