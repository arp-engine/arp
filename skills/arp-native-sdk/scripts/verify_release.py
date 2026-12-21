"""Compare a relocated game with its trusted, external build or reimport receipt."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import stat


def release_entry(system, profile):
    if system == "Emscripten":
        return "MyGame.html" if profile == "skyrelay" else "MyGame.js"
    if system == "Darwin":
        return "MyGame.app" if profile == "skyrelay" else "MyGame"
    if system == "Windows":
        return "MyGame.exe"
    raise ValueError("sdkTarget.system")


def launcher_path(entry):
    return "MyGame.app/Contents/MacOS/MyGame" if entry == "MyGame.app" else entry


def release_hashes(root):
    # Traverse the actual tree, never paths supplied by a receipt. Fail on unreadable
    # directories and links (including Windows junctions) instead of skipping them.
    hashes = {}
    pending = [root]
    while pending:
        path = pending.pop()
        info = path.lstat()
        name = path.relative_to(root).as_posix()
        if (stat.S_ISLNK(info.st_mode) or
                getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError(name)
        if stat.S_ISDIR(info.st_mode):
            pending.extend(path.iterdir())
        elif path == root or not stat.S_ISREG(info.st_mode) or "\\" in name or ":" in name:
            raise ValueError(name)
        else:
            digest = hashlib.sha256()
            with path.open("rb") as stream:
                for block in iter(lambda: stream.read(1024 * 1024), b""):
                    digest.update(block)
            hashes[name] = digest.hexdigest()
    return dict(sorted(hashes.items()))


def unique_fields(pairs):
    fields = dict(pairs)
    if len(fields) != len(pairs):
        raise ValueError("duplicate field")
    return fields


def read_receipt(receipt):
    report = json.loads(receipt.read_text(encoding="utf-8-sig"), object_pairs_hook=unique_fields)
    if not isinstance(report, dict) or report.get("type") != "arp.project-build/1":
        raise ValueError("type")
    package = report.get("package")
    if not isinstance(package, dict):
        raise ValueError("package")
    entry, hashes = package.get("entry"), package.get("sha256")
    if not isinstance(hashes, dict) or not hashes or package.get("files") != sorted(hashes):
        raise ValueError("package.sha256")
    for name, digest in hashes.items():
        if ("\\" in name or ":" in name or "\0" in name or any(p in ("", ".", "..") for p in name.split("/"))
                or not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest)):
            raise ValueError("package.sha256")
    target, profile = report.get("sdkTarget"), report.get("profile")
    if (not isinstance(target, dict) or not isinstance(profile, str) or not profile
            or entry != release_entry(target.get("system"), profile)):
        raise ValueError("package.entry")
    launcher = launcher_path(entry)
    if launcher not in hashes or hashes[launcher] == hashlib.sha256().hexdigest():
        raise ValueError("package.entry")
    return report


def verify(root, receipt):
    try:
        expected = read_receipt(receipt)["package"]["sha256"]
    except (OSError, ValueError, RecursionError):
        return {"diagnostic": "ARP-RELEASE-RECEIPT"}
    return verify_contents(root, expected)


def verify_contents(root, expected):
    try:
        actual = release_hashes(root)
    except ValueError as error:
        return {"diagnostic": "ARP-RELEASE-PATH", "path": str(error)}
    except OSError:
        return {"diagnostic": "ARP-RELEASE-IO"}
    if actual != expected:
        return {"diagnostic": "ARP-RELEASE-CONTENT",
                "missing": sorted(expected.keys() - actual.keys()),
                "extra": sorted(actual.keys() - expected.keys()),
                "changed": sorted(k for k in expected.keys() & actual.keys() if expected[k] != actual[k])}
    return {"files": len(actual)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("release", type=Path)
    parser.add_argument("receipt", type=Path)
    args = parser.parse_args()
    result = verify(args.release, args.receipt)
    failed = "diagnostic" in result
    print(json.dumps({"type": "arp.release-check/1", "status": "error" if failed else "ok", **result}))
    raise SystemExit(int(failed))
