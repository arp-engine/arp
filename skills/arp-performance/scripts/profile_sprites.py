"""Compare rebuilding a static sprite packet against reusing it, at equal load."""
import argparse
import json
import math
from pathlib import Path
import subprocess
import sys


def measure(host, frames, instances, rebuild):
    command = [host, "--instances", str(instances), "--profile", str(frames)]
    if rebuild:
        command.append("--rebuild")
    run = subprocess.run(command, cwd=host.parent, timeout=100, capture_output=True)
    if run.returncode:
        raise RuntimeError(run.stderr.decode(errors="replace").strip())
    lines = run.stdout.splitlines()
    sample = json.loads(lines[-1]) if lines else {}
    if (not isinstance(sample, dict) or sample.get("type") != "arp.sprite-profile/1"
            or sample.get("mode") != ("rebuild" if rebuild else "reuse")
            or sample.get("instances") != instances or sample.get("samples") != frames
            or sample.get("warmup") != 16):
        raise ValueError("ARP-PERF-WORKLOAD")
    for key in ("gpuSamples", "maxDraws", "coreLiveBytes", "corePeakBytes",
                "gpuLiveBytes", "gpuPeakBytes", "gpuCapacityBytes", "gpuRejections"):
        if type(sample.get(key)) is not int or sample[key] < 0:
            raise ValueError(f"ARP-PERF-COUNTER {key}")
    for key in ("frameP95Ms", "frameP99Ms", "cpuP95Ms", "gpuP95Ms"):
        if (type(sample.get(key)) not in (float, int) or not math.isfinite(sample[key])
                or sample[key] < 0):
            raise ValueError(f"ARP-PERF-TIMING {key}")
    if not (0 < sample["gpuSamples"] <= frames and sample["maxDraws"] > 0
            and sample["frameP99Ms"] >= sample["frameP95Ms"] > 0
            and 0 < sample["coreLiveBytes"] <= sample["corePeakBytes"]
            and 0 < sample["gpuLiveBytes"] <= sample["gpuPeakBytes"] <= sample["gpuCapacityBytes"]):
        raise ValueError("ARP-PERF-INCONSISTENT")
    return sample


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=Path(__file__).resolve().parents[1] / "tools/arp_sprite_frame.exe")
    parser.add_argument("--frames", type=int, default=120)
    parser.add_argument("--instances", type=int, default=1024)
    parser.add_argument("--max-frame-ms", type=float)
    parser.add_argument("--max-cpu-ms", type=float)
    parser.add_argument("--max-gpu-ms", type=float)
    parser.add_argument("--max-core-bytes", type=int)
    parser.add_argument("--max-gpu-bytes", type=int)
    parser.add_argument("--max-draws", type=int)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    limits = {"frameP95Ms": args.max_frame_ms, "cpuP95Ms": args.max_cpu_ms,
              "gpuP95Ms": args.max_gpu_ms, "corePeakBytes": args.max_core_bytes,
              "gpuPeakBytes": args.max_gpu_bytes, "maxDraws": args.max_draws}
    limits = {key: value for key, value in limits.items() if value is not None}
    if any(value <= 0 or not math.isfinite(value) for value in limits.values()):
        parser.error("ARP-PERF-LIMIT")
    if not 30 <= args.frames <= 600 or not 1 <= args.instances <= 1024:
        parser.error("ARP-PERF-WORKLOAD")
    try:
        before, after = (measure(args.host.resolve(strict=True), args.frames, args.instances, flag)
                         for flag in (True, False))
        exceeded = [key for key, limit in limits.items() if after[key] > limit]
        if after["gpuRejections"]:
            exceeded.append("gpuRejections")
        delta = {key: after[key] - before[key] for key in
                 ("frameP95Ms", "cpuP95Ms", "gpuP95Ms", "corePeakBytes", "gpuPeakBytes", "maxDraws")}
        report = json.dumps(dict(before=before, after=after, delta=delta, limits=limits, exceeded=exceeded),
                            allow_nan=False)
        if args.output:
            with args.output.open("x", encoding="utf-8") as stream:
                print(report, file=stream)
        print(report)
        if exceeded:
            print("ARP-PERF-BUDGET", *exceeded, file=sys.stderr)
        return int(bool(exceeded))
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        print("ARP-PERF-MEASURE", error, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
