"""Attach a Counter ScriptComponent in the supplied disposable source workspace."""
import argparse
import json
from pathlib import Path
import subprocess
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arp_root", type=Path)
    args = parser.parse_args()
    cli = args.arp_root.resolve() / "bin/arp_editor_cli.exe"

    def call(*arguments):
        result = subprocess.run([cli, *arguments], capture_output=True, encoding="utf-8", timeout=30)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)
        return json.loads(result.stdout)

    def wait(receipt, task_name, expected):
        task = receipt["snapshot"][task_name]
        task_id = task["taskId"]
        deadline = time.monotonic() + 20
        while task["status"] == "pending" and time.monotonic() < deadline:
            time.sleep(0.05)
            response = (call("scene.task.get", str(task_id))
                        if task_name == "scenePersistenceTask" else call("state"))
            task = response["snapshot"][task_name]
            assert task["taskId"] == task_id
        assert task["status"] == expected, task

    wait(call("project.open.source", "workspace", "workspace"), "projectIoTask", "succeeded")
    call("activate", "workspace_3D")
    wait(call("scene.load", "counter.arp.yaml"), "scenePersistenceTask", "succeeded")
    entries = call("scene.hierarchy.get")["sceneHierarchy"]["entries"]
    owner = str(next(entry["objectId"] for entry in entries if entry["name"] == "Counter Owner"))
    call("scene.select", owner)
    wait(call("scene.script.prepare"), "projectIoTask", "succeeded")
    module_args = (owner, "d8fd5119-0c0b-42ac-b3f9-d5c52feb4e70", "Counter", "1", "true")
    wait(call("scene.script.add", *module_args, "value: wrong-type\n"), "projectIoTask", "failed")
    wait(call("scene.script.add", *module_args, "value: 12\n"), "projectIoTask", "succeeded")
    wait(call("scene.save", "saved-counter.arp.yaml"), "scenePersistenceTask", "succeeded")
    wait(call("scene.load", "saved-counter.arp.yaml"), "scenePersistenceTask", "succeeded")
    entries = call("scene.hierarchy.get")["sceneHierarchy"]["entries"]
    call("scene.select", str(next(entry["objectId"] for entry in entries
                                  if entry["name"] == "Counter Owner")))
    selection = call("scene.inspector.selection.get")["sceneInspectorSelection"]
    assert "Counter" in json.dumps(selection), selection
    print(json.dumps({"status": "ok", "scenario": "script-component-roundtrip"}))


if __name__ == "__main__":
    main()
