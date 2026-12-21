"""Exercise the installed Editor and CLI using a disposable project."""
import argparse
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time
import urllib.error
import urllib.request
import uuid


class EditorSession:
    def __init__(self, install, workspace, log, *, source_writes=False, environment=None):
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            port = listener.getsockname()[1]
        self.environment = dict(environment if environment is not None else os.environ,
                                ARP_EDITOR_REMOTE_TOKEN=uuid.uuid4().hex,
                                ARP_EDITOR_REMOTE_URL=f"http://127.0.0.1:{port}")
        self.cli = install / "bin/arp_editor_cli.exe"
        self.workspace = workspace
        self.log = log
        arguments = [
            install / "bin/arp_editor.exe", "--hidden-remote", "--installed-data", install / "share/arp",
            "--project-root", workspace, "--remote-port", str(port),
        ]
        if source_writes:
            arguments.append("--source-write")
        self.process = subprocess.Popen(arguments, env=self.environment, cwd=workspace,
                                        stdout=log, stderr=subprocess.STDOUT)

    def command(self, *arguments, expect_success=True):
        result = subprocess.run([self.cli, *arguments], env=self.environment, cwd=self.workspace,
                                capture_output=True, text=True, encoding="utf-8", timeout=30)
        if not expect_success:
            assert result.returncode != 0, result.stdout
            return
        if result.returncode:
            detail = result.stdout + result.stderr
            if arguments[0].startswith("project."):
                try:
                    state = self.command("state")["snapshot"]
                    detail += f"\n{arguments[0]}: {state.get('projectDiagnostic', '')}"
                except (AssertionError, KeyError, ValueError, subprocess.TimeoutExpired) as error:
                    detail += f"\nstate query failed: {error}"
            raise AssertionError(detail)
        return json.loads(result.stdout)

    def mcp(self, method):
        request = urllib.request.Request(
            self.environment["ARP_EDITOR_REMOTE_URL"] + "/mcp",
            json.dumps({"jsonrpc": "2.0", "id": 1, "method": method}).encode(),
            {"Content-Type": "application/json", "Accept": "application/json, text/event-stream",
             "MCP-Protocol-Version": "2025-11-25", "Authorization":
             "Bearer " + self.environment["ARP_EDITOR_REMOTE_TOKEN"]})
        with urllib.request.urlopen(request, timeout=5) as response:
            return json.load(response)

    def wait_for_mcp(self):
        deadline = time.monotonic() + 40
        while time.monotonic() < deadline and self.process.poll() is None:
            try:
                return self.mcp("tools/list")["result"]["tools"]
            except urllib.error.HTTPError as error:
                raise RuntimeError(error.read().decode(errors="replace")) from error
            except (urllib.error.URLError, TimeoutError):
                time.sleep(0.1)
        raise RuntimeError("Installed Editor did not start")

    def wait_scene(self, response):
        task = response["snapshot"]["scenePersistenceTask"]
        deadline = time.monotonic() + 20
        while task["status"] == "pending" and time.monotonic() < deadline:
            task = self.command("scene.task.get", str(task["taskId"]))["snapshot"]["scenePersistenceTask"]
        assert task["status"] == "succeeded", task

    def close(self):
        if self.process.poll() is not None:
            return
        try:
            self.command("editor.exit", "discard")
            self.process.wait(timeout=15)
        except (AssertionError, subprocess.TimeoutExpired):
            self.process.terminate()
            self.process.wait(timeout=10)
            raise


def run(install, workspace, check_extra=None, environment=None, template="2d", catalog_output=None):
    with (workspace / "editor.log").open("w+", encoding="utf-8") as log:
        session = EditorSession(install, workspace, log, environment=environment)
        try:
            registered = session.wait_for_mcp()
            tools = {tool["name"]: tool for tool in registered}
            if len(tools) != len(registered) or any("inputSchema" not in t for t in registered):
                raise ValueError("ARP-EDITOR-TOOL-CONTRACT")
            assert "manifestYaml" in tools["project.create"]["inputSchema"]["required"]
            project = workspace / f"Roundtrip {template} Game"
            manifest = f"""type: arp.project
contractVersion: 1
id: {uuid.uuid4()}
name: Roundtrip Game
engineContract: arp.scene-asset/2
entryScene: {uuid.uuid4()}
editorMetadata: null
physics2d: null
execution: Interpreter
scriptModules: []
assetPackages: []
"""
            session.command("project.create", str(project), manifest, template)
            session.command("activate", "workspace_3D")
            assert session.command("state")["snapshot"]["hasProject"]
            catalog = session.command("scene.component.catalog.get")["sceneComponentCatalog"]["entries"]
            assert any(item["typeName"] == "MeshComponent" for item in catalog), catalog
            entries = session.command("scene.hierarchy.get")["sceneHierarchy"]["entries"]
            camera_name = "Camera2D" if template == "2d" else "Camera3D"
            camera = next(item for item in entries if item["name"] == camera_name)
            if template == "3d":
                assert any(item["name"] == "Sky" for item in entries), entries
            session.command("scene.rename", str(camera["objectId"]), "Game Camera")
            session.wait_scene(session.command("scene.save", "roundtrip.arp.yaml"))
            session.command("project.close")
            session.command("project.open", str(project))
            session.wait_scene(session.command("scene.load", "roundtrip.arp.yaml"))
            entries = session.command("scene.hierarchy.get")["sceneHierarchy"]["entries"]
            assert any(item["name"] == "Game Camera" for item in entries), entries
            session.command("scene.load", "../outside.arp.yaml", expect_success=False)
            if check_extra is not None:
                check_extra(session, project)
            if catalog_output is not None:
                with catalog_output.open("x", encoding="utf-8") as destination:
                    json.dump({"contractVersion": 1, "template": template, "tools": tools,
                               "components": catalog}, destination, indent=2, sort_keys=True)
            return project
        except Exception:
            log.seek(0)
            print(log.read())
            raise
        finally:
            session.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arp_root", type=Path)
    parser.add_argument("--template", choices=("2d", "3d"), default="2d")
    parser.add_argument("--output", type=Path, help="Copy the verified project to an absent directory")
    parser.add_argument("--catalog", type=Path, help="Write MCP schemas and Editor component entries to a new file")
    args = parser.parse_args()
    if args.catalog and args.catalog.exists():
        parser.error("ARP-EDITOR-CATALOG-EXISTS")
    if args.output and args.output.exists():
        parser.error("ARP-EDITOR-PROJECT-EXISTS")
    with tempfile.TemporaryDirectory(prefix="arp project example ") as directory:
        project = run(args.arp_root.resolve(), Path(directory), template=args.template, catalog_output=args.catalog)
        if args.output:
            shutil.copytree(project, args.output.resolve())
    print(json.dumps({"status": "ok", "scenario": "project-roundtrip", "template": args.template}))


if __name__ == "__main__":
    main()
