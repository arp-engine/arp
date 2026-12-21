"""Measure the published example host's process time for a fixed boot workload."""

import argparse
import json
import math
from pathlib import Path
import statistics
import subprocess
import sys
import time


def measure(player, boot, mode, runs):
    samples = []
    for index in range(runs + 1):
        start = time.perf_counter()
        child = subprocess.run(
            [player, mode, boot], cwd=boot.parent, capture_output=True, timeout=30,
        )
        elapsed_ms = (time.perf_counter() - start) * 1000
        if child.returncode != 0:
            diagnostic = child.stderr.decode("utf-8", errors="replace").strip()
            raise RuntimeError(f"ARP-PERF-PLAYER-FAILED {child.returncode} {diagnostic}")
        if index:
            samples.append(elapsed_ms)
    return {
        "metric": "playerProcessWallMs",
        "mode": mode,
        "warmups": 1,
        "runs": runs,
        "medianMs": statistics.median(samples),
        "p95Ms": sorted(samples)[math.ceil(runs * 0.95) - 1],
        "samplesMs": samples,
    }


def positive_finite(value):
    number = float(value)
    if not math.isfinite(number) or number <= 0:
        raise argparse.ArgumentTypeError("expected a positive finite budget in milliseconds")
    return number


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("boot", type=Path)
    parser.add_argument("--mode", choices=("headless", "window-smoke"), default="headless")
    parser.add_argument("--runs", type=int, choices=range(3, 31), default=5)
    parser.add_argument("--max-p95-ms", type=positive_finite)
    args = parser.parse_args()
    boot = args.boot.resolve()
    player = boot.with_name("arp_player.exe")
    flag = {"headless": "--run-headless", "window-smoke": "--smoke-window"}[args.mode]
    try:
        report = measure(player, boot, flag, args.runs)
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(str(error), file=sys.stderr)
        return 1
    limit = args.max_p95_ms
    exceeded = limit is not None and report["p95Ms"] > limit
    print(json.dumps({**report, "p95BudgetMs": limit, "exceeded": exceeded}, allow_nan=False))
    if exceeded:
        print("ARP-PERF-P95-BUDGET", file=sys.stderr)
    return int(exceeded)


if __name__ == "__main__":
    raise SystemExit(main())
