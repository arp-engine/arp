"""Install, relocate, compile and run the static SDK without source include paths."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

from public_render_header_delivery_smoke import declared_public_headers

ROOT = Path(__file__).resolve().parents[2]


def run(args):
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    started = time.perf_counter()
    steps = []

    def command(label, argv, cwd=output, expected_diagnostic=None):
        result = subprocess.run([str(arg) for arg in argv], cwd=cwd,
                                capture_output=True, encoding="utf-8", errors="replace",
                                timeout=1800)
        log = output / (label + ".log")
        log.write_text(result.stdout + result.stderr, encoding="utf-8")
        steps.append(dict(step=label, command=[str(arg) for arg in argv],
                          exitCode=result.returncode, log=str(log)))
        if expected_diagnostic:
            if result.returncode == 0 or expected_diagnostic not in result.stdout + result.stderr:
                raise RuntimeError(f"ARP-SDK-{label.upper()}-EXPECTED-REJECTION-MISSING: {log}")
            steps[-1]["expectedDiagnostic"] = expected_diagnostic
        elif result.returncode:
            raise RuntimeError(f"ARP-SDK-{label.upper()}-FAILED: {log}")

    report = dict(type="arp.render-world-binary-sdk-smoke/v1", status="failed", steps=steps,
                  platform="Not yet validated", productionReady=False)
    try:
        build = args.build_dir.resolve(strict=True)
        command("build-sdk", [args.cmake, "--build", build, "--target",
                              "arp_render_world_sdk", "-j", args.jobs])
        install_build = args.install_build_dir.resolve(strict=True) if args.install_build_dir else build
        command("install", [args.cmake, "--install", install_build, "--prefix", output / "installed",
                            "--component", "RenderWorldSDK"])
        package = output / "relocated-sdk"
        shutil.copytree(output / "installed", package)
        # Consumer configuration must contain no dependency on either original
        # directory. This catches leaked includes and absolute archive paths.
        forbidden = [str(ROOT.resolve()), str(build), str(output / "installed")]
        for config in (package / "lib/cmake/ArpRenderWorld").glob("*.cmake"):
            text = config.read_text(encoding="utf-8").replace("\\", "/").lower()
            for path in forbidden:
                if path.replace("\\", "/").lower() in text:
                    raise RuntimeError(f"ARP-SDK-NONRELOCATABLE-CONFIG: {config}")
        source = output / "consumer"
        shutil.copytree(ROOT / "tests/fixtures/render_world_sdk", source)
        (source / "headers").mkdir()
        public = declared_public_headers()
        for entry in public:
            if not (package / "include" / entry).is_file():
                raise RuntimeError(f"ARP-SDK-MISSING-PUBLIC-HEADER: {entry}")
            (source / "headers" / (entry.replace("/", "_") + ".cpp")).write_text(
                f'#include "{entry}"\n', encoding="utf-8")
        consumer_build = output / "consumer-build"
        command("configure-consumer", [args.cmake, "-S", source, "-B", consumer_build,
            "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_CXX_COMPILER={args.compiler}",
            f"-DCMAKE_MAKE_PROGRAM={args.ninja}", f"-DCMAKE_PREFIX_PATH={package}",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"])
        command("build-consumer", [args.cmake, "--build", consumer_build, "-j", args.jobs])
        compile_commands = json.loads((consumer_build / "compile_commands.json").read_text())
        for item in compile_commands:
            text = item["command"].replace("\\", "/").lower()
            for path in forbidden:
                if path.replace("\\", "/").lower() in text:
                    raise RuntimeError("ARP-SDK-SOURCE-OR-BUILD-INCLUDE-LEAK")
        suffix = ".exe" if args.compiler.suffix.lower() == ".exe" else ""
        command("run-consumer", [consumer_build / ("installed_render_world" + suffix)])
        command("run-whole-archive-consumer", [consumer_build / ("all_sdk_archives" + suffix)])
        command("aot-only-symbols", [args.cmake, f"-DNM_EXECUTABLE={args.nm}",
            f"-DARTIFACT={consumer_build / ('all_sdk_archives' + suffix)}", "-P",
            ROOT / "cmake/VerifyScriptAotOnlySymbols.cmake"])
        command("reject-incompatible-abi", [args.cmake, "-S", source, "-B", output / "incompatible-build",
            "-G", "Ninja", "-DCMAKE_SYSTEM_NAME=Generic", f"-DCMAKE_CXX_COMPILER={args.compiler}",
            f"-DCMAKE_MAKE_PROGRAM={args.ninja}", f"-DCMAKE_PREFIX_PATH={package}"],
            expected_diagnostic="ARP-SDK-BINARY-ABI-MISMATCH")
        files = []
        for path in sorted(package.rglob("*")):
            if path.is_file():
                data = path.read_bytes()
                files.append(dict(path=path.relative_to(package).as_posix(), bytes=len(data),
                                  sha256=hashlib.sha256(data).hexdigest()))
        report.update(status="passed", publicHeaders=len(public), inventory=files,
                      compiledTranslationUnits=len(compile_commands),
                      platform="Windows MinGW validated" if suffix else "Native host validated",
                      scope="Relocated static SDK compile/link/runtime; not all-domain GPU visual acceptance")
    except Exception as error:
        report["error"] = str(error)
        print(error)
    finally:
        report["elapsedSeconds"] = time.perf_counter() - started
        (output / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(report["status"])
    return 0 if report["status"] == "passed" else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--install-build-dir", type=Path,
                        help="Engine binary directory when an embedding project excludes subdirectory installation")
    parser.add_argument("--output", type=Path, help="New persistent evidence directory; otherwise use a temporary directory")
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--ninja", default=shutil.which("ninja") or "ninja")
    parser.add_argument("--nm", default=shutil.which("nm") or "nm")
    parser.add_argument("--jobs", type=int, choices=range(1, 5), default=4)
    args = parser.parse_args()
    if args.output:
        return run(args)
    with tempfile.TemporaryDirectory(prefix="arp-binary-sdk-") as directory:
        args.output = Path(directory) / "evidence"
        return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
