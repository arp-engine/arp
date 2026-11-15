"""Generate immutable name/offset lookup metadata from pinned volk tables."""
from pathlib import Path
import re
import sys


def generate(source):
    output = ["// Generated from 3rd/volk/volk.h; do not edit."]
    for scope in ("Instance", "Device"):
        body = source.split(f"struct Volk{scope}Table\n{{", 1)[1].split("\n};", 1)[0]
        guards, entries = [], []
        for line in body.splitlines():
            line = line.strip()
            if line.startswith("#if "):
                guards.append(line[4:])
            elif line.startswith("#else"):
                # The alternate arm contains only ABI padding, never commands.
                guards[-1] = f"!({guards[-1]})"
            elif line.startswith("#endif"):
                guards.pop()
            elif line.startswith("#elif"):
                raise ValueError("Unsupported volk table conditional")
            else:
                match = re.fullmatch(r"PFN_(vk\w+) (vk\w+);", line)
                if match:
                    if match[1] != match[2]:
                        raise ValueError("Mismatched volk command type")
                    entries.append((match[1], " && ".join(f"({g})" for g in guards)))
        if guards or not entries or len({name for name, _ in entries}) != len(entries):
            raise ValueError("Invalid volk command table")
        output.append(f"#if defined(ARP_VOLK_{scope.upper()}_ENTRIES)")
        for name, guard in sorted(entries):
            output.extend((f"#if {guard}", f"ARP_VOLK_ENTRY(Volk{scope}Table, {name})", "#endif"))
        output.append("#endif")
    return "\n".join(output) + "\n"


if __name__ == "__main__":
    source, destination = map(Path, sys.argv[1:])
    destination.parent.mkdir(parents=True, exist_ok=True)
    content = generate(source.read_text(encoding="utf-8"))
    if not destination.exists() or destination.read_text(encoding="utf-8") != content:
        destination.write_text(content, encoding="utf-8", newline="\n")
