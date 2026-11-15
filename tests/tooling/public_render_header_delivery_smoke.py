"""Compile each declared public header from a separate, owning header delivery.

No source-tree include path, precompiled header or other public entry can hide a
missing dependency. This checks header delivery, not binary SDK installation.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
INCLUDES = re.compile(r'^\s*#\s*include\s*[<"]([^>"\n]+)[>"]', re.MULTILINE)


def declared_public_headers():
    source = (ROOT / "src").resolve()
    manifest = source / "engine/distribution/package_manifest.h"
    initializer = manifest.read_text(encoding="utf-8").split(
        "manifest.publicHeaders = {", 1)[1].split("};", 1)[0]
    # The manifest owns the inventory; reject a changed initializer grammar
    # rather than silently publishing only the literals we still recognize.
    if not re.fullmatch(r'\s*(?:"[^"\n]+"\s*,\s*)+', initializer):
        raise ValueError("PUBLIC-HEADERS-MANIFEST-INITIALIZER")
    public = re.findall(r'"([^"\n]+)"', initializer)
    if len(public) != len(set(public)):
        raise ValueError("PUBLIC-HEADERS-DUPLICATE")
    return public


def stage_headers(destination):
    source = (ROOT / "src").resolve()
    public = declared_public_headers()
    pending = [source / name for name in public]
    inventory = []
    visited = set()
    while pending:
        path = pending.pop().resolve()
        if not path.is_relative_to(source) or not path.is_file():
            raise ValueError(f"PUBLIC-HEADERS-INVALID-PATH: {path}")
        if path in visited:
            continue
        visited.add(path)
        data = path.read_bytes()
        relative = path.relative_to(source)
        target = destination / "include" / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        inventory.append(dict(path=relative.as_posix(), bytes=len(data),
                              sha256=hashlib.sha256(data).hexdigest()))
        for name in INCLUDES.findall(data.decode("utf-8")):
            for base in (path.parent, source):
                dependency = (base / name).resolve()
                if dependency.is_file():
                    if not dependency.is_relative_to(source):
                        raise ValueError(f"PUBLIC-HEADERS-ESCAPED-DEPENDENCY: {name}")
                    pending.append(dependency)
                    break
    return public, sorted(inventory, key=lambda item: item["path"])


def check_delivery(destination, compiler, jobs):
    started = time.perf_counter()
    public, inventory = stage_headers(destination)
    staging_seconds = time.perf_counter() - started
    compiler_version = subprocess.check_output([str(compiler), "--version"],
                                               text=True).splitlines()[0]

    def compile_header(entry):
        unit = destination / (entry.replace("/", "_") + ".cpp")
        unit.write_text(f'#include "{entry}"\n', encoding="utf-8")
        command = [str(compiler), "-std=c++17", "-DARP_STATIC_LINK=1", "-fsyntax-only",
                   "-I" + str(destination / "include"), str(unit)]
        compile_started = time.perf_counter()
        result = subprocess.run(command, cwd=destination, capture_output=True,
                                encoding="utf-8", errors="replace", timeout=90)
        seconds = time.perf_counter() - compile_started
        log = unit.with_suffix(".log")
        log.write_text(result.stdout + result.stderr, encoding="utf-8")
        return dict(header=entry, exitCode=result.returncode, command=command,
                    log=str(log), seconds=seconds)

    with ThreadPoolExecutor(max_workers=jobs) as executor:
        results = list(executor.map(compile_header, public))
    passed = all(result["exitCode"] == 0 for result in results)
    report = dict(type="arp.public-header-delivery-smoke/v1",
                  status="passed" if passed else "failed",
                  scope="Isolated static C++17 header compilation; no binary SDK/link/runtime claim",
                  publicHeaders=public, inventory=inventory, checks=results,
                  compilerVersion=compiler_version, jobs=jobs,
                  stagingSeconds=staging_seconds,
                  elapsedSeconds=time.perf_counter() - started,
                  timingScope="Current host wall time; parallel header jobs; no historical speedup claim")
    (destination / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    for result in results:
        if result["exitCode"]:
            print(Path(result["log"]).read_text(encoding="utf-8"))
    print(f"{report['status']}: {len(public)} public entries, {len(inventory)} owning headers")
    return 0 if passed else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--output", type=Path, help="New directory for persistent evidence")
    parser.add_argument("--jobs", type=int, default=2, choices=range(1, 5))
    args = parser.parse_args()
    compiler = args.compiler.resolve(strict=True)
    if args.output:
        destination = args.output.resolve()
        destination.mkdir(parents=True, exist_ok=False)
        return check_delivery(destination, compiler, args.jobs)
    with tempfile.TemporaryDirectory(prefix="arp-public-headers-") as temporary:
        return check_delivery(Path(temporary), compiler, args.jobs)


if __name__ == "__main__":
    raise SystemExit(main())
