"""Build or validate one self-contained ARP Slang artifact set."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import yaml


class ShaderSet:
    """Keep reflection bindings and their publication digest in sync on relocation."""

    extensions = {"source": "slang", "spirv": "spv", "metal": "metal",
                  "wgsl": "wgsl", "reflection": "reflection.yaml"}

    def __init__(self, manifest):
        if not manifest.name.endswith(".artifact-set.yaml"):
            raise ValueError("ARP-SHADER-MANIFEST")
        self.name = manifest.name.removesuffix(".artifact-set.yaml")
        if not re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*", self.name):
            raise ValueError("ARP-SHADER-NAME")
        publication = self.publication = yaml.safe_load(manifest.read_bytes())
        if (publication["type"] != "GeneratedShaderArtifactSet" or publication["contractVersion"] != 1
                or publication["matrixLayout"] != "row-major" or set(publication["files"]) != set(self.extensions)):
            raise ValueError("ARP-SHADER-CONTRACT")
        self.payloads = {}
        for role, suffix in self.extensions.items():
            item = publication["files"][role]
            if item.get("path") != self.name + "." + suffix:
                raise ValueError("ARP-SHADER-ROLE " + role)
            data = (manifest.parent / item["path"]).read_bytes()
            if not data or hashlib.sha256(data).hexdigest() != item["sha256"]:
                raise ValueError("ARP-SHADER-HASH " + role)
            self.payloads[role] = data
        reflection = self.reflection = yaml.safe_load(self.payloads["reflection"])
        if (reflection["reflectionContractVersion"] != "ShaderReflection/3"
                or reflection["sourceSha256"] != publication["files"]["source"]["sha256"]
                or set(reflection["targets"]) != {"spirv", "metal", "wgsl"}):
            raise ValueError("ARP-SHADER-REFLECTION")
        bindings = {"source": reflection["sourcePath"], **reflection["targets"]}
        if bindings != publication["reflectionBindings"] or any(
                Path(path).name != publication["files"][role]["path"] for role, path in bindings.items()):
            raise ValueError("ARP-SHADER-BINDING")

    def portable(self, directory):
        files = self.publication["files"]
        targets = {key: files[key]["path"] for key in self.reflection["targets"]}
        self.reflection.update(sourcePath=files["source"]["path"], targets=targets)
        self.publication["reflectionBindings"] = {"source": self.reflection["sourcePath"], **targets}
        self.payloads["reflection"] = yaml.safe_dump(self.reflection, sort_keys=False).encode()
        files["reflection"]["sha256"] = hashlib.sha256(self.payloads["reflection"]).hexdigest()
        directory.mkdir(exist_ok=True, parents=True)
        for role, data in self.payloads.items():
            (directory / files[role]["path"]).write_bytes(data)
        publication = directory / (self.name + ".artifact-set.yaml")
        publication.write_bytes(yaml.safe_dump(self.publication, sort_keys=False).encode())
        return publication

    def report(self):
        if any(name != self.publication["files"][role]["path"]
               for role, name in self.publication["reflectionBindings"].items()):
            raise ValueError("ARP-SHADER-NOT-PORTABLE")
        return {"module": self.reflection["moduleName"], "sourceSha256": self.reflection["sourceSha256"],
                "entries": self.reflection["entryPoints"], "targets": self.reflection["targets"],
                "bindings": self.reflection["bindings"]}


def compile_project(args):
    source, dest = args.source.resolve(), args.output.resolve()
    if dest.exists():
        raise ValueError("ARP-SHADER-OUTPUT-EXISTS")
    if source.suffix != ".slang" or not re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*", source.stem):
        raise ValueError("ARP-SHADER-NAME")
    tools = Path(__file__).resolve().parents[1] / "tools"
    compiler = tools / "compiler/compile_shaders.py"
    inventory = tools / "arp_tool_file_inventory.exe"
    sdk = args.sdk.resolve()
    slang = sdk / "Bin/slangc.exe"
    reflect = sdk / "Bin/spirv-reflect.exe"
    for required in (compiler, inventory, tools / "libwinpthread-1.dll", slang, reflect, source):
        if not required.is_file():
            raise ValueError("ARP-SHADER-INPUT " + str(required))
    dest.parent.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=dest.parent, prefix=".arp-shader-") as folder:
        work = Path(folder)
        # Compile an immutable, standalone source snapshot, never adjacent project files.
        snapshot = work / source.name
        authored = source.read_bytes()
        snapshot.write_bytes(authored)
        result = subprocess.run([sys.executable, "-B", compiler, "--project-source", snapshot,
                                 "--project-profile", args.profile, "--io-tool", inventory,
                                 "--vulkan-sdk", sdk, "--slangc", slang, "--spirv-reflect", reflect,
                                 "--out-dir", work / "compiled"], cwd=work, stdout=sys.stderr)
        if result.returncode:
            raise ValueError("ARP-SHADER-COMPILE")
        output = ShaderSet(work / "compiled" / (source.stem + ".artifact-set.yaml"))
        if output.payloads["source"] != authored.replace(b"\r\n", b"\n"):
            raise ValueError("ARP-SHADER-SOURCE-CHANGED")
        staged = work / "portable"
        report = ShaderSet(output.portable(staged)).report()
        staged.rename(dest)
        return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    build = commands.add_parser("compile")
    build.add_argument("source", type=Path)
    build.add_argument("output", type=Path)
    build.add_argument("--sdk", type=Path, required=True)
    build.add_argument("--profile", choices=("graphics", "compute"), required=True)
    commands.add_parser("verify").add_argument("manifest", type=Path)
    package = commands.add_parser("package")
    package.add_argument("manifest", type=Path)
    package.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        if args.command == "compile":
            report = compile_project(args)
        else:
            data = ShaderSet(args.manifest)
            if args.command == "package":
                data = ShaderSet(data.portable(args.output))
            report = data.report()
        print(json.dumps(report))
    except (KeyError, TypeError, ValueError, AttributeError, OSError, yaml.YAMLError) as error:
        print("ARP-SHADER-FAILED", error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
