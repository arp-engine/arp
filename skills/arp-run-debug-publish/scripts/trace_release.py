"""Run a trusted local game in MinGW GDB and preserve a bounded thread backtrace."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--gdb", default="gdb")
    parser.add_argument("executable", type=Path)
    parser.add_argument("arguments", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    gdb = shutil.which(args.gdb)
    if not gdb or not args.executable.is_file() or os.name != "nt":
        parser.error("ARP-TRACE-INPUT")
    game = args.executable.resolve()
    env = dict(os.environ, LC_ALL="C", LANG="C", DEBUGINFOD_URLS="")
    # Keep the debugger's environment intact but remove build tools from the inferior's PATH.
    command = [gdb, "-nx", "-batch", "-iex", "set auto-load off", "-iex", "set debuginfod enabled off",
               "-ex", "set environment PATH=" + os.environ["SystemRoot"] + r"\System32",
               "-ex", "run", "-ex", "thread apply all bt 24", "--args", game, *args.arguments]
    try:
        with args.output.open("xb") as trace:
            result = subprocess.run(command, cwd=game.parent, env=env, timeout=90, stdout=trace,
                                    stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        log = args.output.read_text(encoding="utf-8", errors="replace")
    except (OSError, subprocess.TimeoutExpired) as issue:
        print("ARP-TRACE-RUN", issue, file=sys.stderr)
        return 2
    signal = re.search(r"received signal (SIG[A-Z0-9]+)", log)
    if signal and re.search(r"^#0\s", log, re.MULTILINE):
        print(json.dumps({"diagnostic": "ARP-TRACE-SIGNAL", "signal": signal[1], "trace": str(args.output)}))
        return 1
    if result.returncode or "exited normally" not in log:
        print("ARP-TRACE-INCOMPLETE", args.output, file=sys.stderr)
        return 2
    print(json.dumps({"diagnostic": "ARP-TRACE-CLEAN", "trace": str(args.output)}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
