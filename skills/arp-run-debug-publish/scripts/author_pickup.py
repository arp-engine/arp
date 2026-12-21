"""Attach the pickup example's script through the Editor's public CLI."""

import argparse
import json
from pathlib import Path
import subprocess
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("install", type=Path)
    parser.add_argument("project", help="Project folder relative to the Editor's project root")
    args = parser.parse_args()
    cli = args.install.resolve() / "bin/arp_editor_cli.exe"

    def call(*values):
        result = subprocess.run([cli, *values], capture_output=True, encoding="utf-8", timeout=30)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)
        return json.loads(result.stdout)

    def wait(initial, key):
        task = initial["snapshot"][key]
        deadline = time.monotonic() + 20
        while task["status"] == "pending" and time.monotonic() < deadline:
            time.sleep(0.05)
            response = call("state") if key == "projectIoTask" else call(
                "scene.task.get", str(task["taskId"]))
            polled = response["snapshot"][key]
            if polled["taskId"] != task["taskId"]:
                raise RuntimeError("Editor task changed during authoring")
            task = polled
        if task["status"] != "succeeded":
            raise RuntimeError(json.dumps(task))

    wait(call("project.open.source", "workspace", args.project), "projectIoTask")
    call("activate", "workspace_3D")
    wait(call("scene.load", "pickup.arp.yaml"), "scenePersistenceTask")
    owner = next(item["objectId"] for item in call("scene.hierarchy.get")["sceneHierarchy"]["entries"]
                 if item["name"] == "Game")
    wait(call("scene.script.prepare"), "projectIoTask")
    wait(call("scene.script.add", str(owner), "2a34f226-8b0b-41da-bb57-812b3cda2163",
              "PickupGame", "1", "true",
              'sprite_id: "7396d609-680f-40ab-97a8-78129e7ab717"\n'
              "score: 0\nclick_x: 0.0\ntarget_x: 2.0\ntarget_y: 1.0\n"),
         "projectIoTask")
    wait(call("scene.save", "saved-pickup.arp.yaml"), "scenePersistenceTask")


if __name__ == "__main__":
    main()
