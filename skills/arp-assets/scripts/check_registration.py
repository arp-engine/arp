"""Try opening an ARP project in the configured Editor and verify the commit."""
import argparse
import json
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arp_root", type=Path)
    parser.add_argument("project", type=Path)
    parser.add_argument("--expect-rejected", action="store_true")
    args = parser.parse_args()
    cli = args.arp_root.resolve() / "bin/arp_editor_cli.exe"

    def call(*arguments):
        return subprocess.run([cli, *arguments], capture_output=True, text=True,
                              encoding="utf-8", timeout=30)

    previous = call("state")
    previous.check_returncode()
    previous_project = json.loads(previous.stdout)["snapshot"]["projectRoot"]
    result = call("project.open", args.project.resolve())
    state = call("state")
    state.check_returncode()
    snapshot = json.loads(state.stdout)["snapshot"]
    if args.expect_rejected:
        if result.returncode == 0:
            raise RuntimeError("The Editor accepted the unavailable resource package")
        assert snapshot["projectRoot"] == previous_project, snapshot
        print(result.stdout or result.stderr)
    else:
        result.check_returncode()
        assert snapshot["hasProject"], snapshot
    print(json.dumps({"status": "ok", "project": str(args.project),
                      "expectRejected": args.expect_rejected}))


if __name__ == "__main__":
    main()
