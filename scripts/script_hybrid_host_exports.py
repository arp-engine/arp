"""Export the Native runtime archive closure from a static MinGW host.

Editor/rendering/vendor symbols are outside this script ABI. PE's export ordinal
limit makes exporting the entire editor invalid. The runtime archives define
the Native ABI, without a guessed symbol-name allowlist.
"""
import argparse
from pathlib import Path
import subprocess


def symbols(output):
    result = set()
    for line in output.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[1] in ("T", "D", "B", "R"):
            name = fields[2]
            if not name.startswith("."):
                result.add(name)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nm", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("archives", nargs="+", type=Path)
    args = parser.parse_args()
    exports = set()
    for archive in args.archives:
        exports.update(symbols(subprocess.check_output(
            [args.nm, "-g", "--defined-only", str(archive)], text=True)))
    if not exports or len(exports) >= 65536:
        raise RuntimeError("ARP-HYBRID-HOST-EXPORT-BUDGET")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("EXPORTS\n" + "".join(
        "    " + name + "\n" for name in sorted(exports)), encoding="ascii")
    print(f"Hybrid host Native ABI: {len(exports)} symbols")


if __name__ == "__main__":
    main()
