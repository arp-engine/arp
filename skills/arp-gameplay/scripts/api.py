"""Project generated reflection into a relocatable, exact-name scene API index."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys


class SceneApi:
    modules = ("arp_core", "arp_scene", "arp_scene2d", "arp_scene3d", "arp_resources", "arp_network",
               "arp_editor_component_properties")
    hosts = ("window2d", "survivors", "mixed", "mixed2d", "component", "skyrelay")

    @staticmethod
    def validate_registry(catalog, registry):
        if not registry or not registry.keys() <= catalog.keys():
            raise ValueError("ARP-API-REGISTRY-MODULE")
        for module, exports in registry.items():
            entries = catalog[module]
            services = exports["requiredServices"]
            if not (exports["moduleVersion"] > 0 and exports["exportContractHash"]
                    and exports["reflectionRegistryHash"] and isinstance(services, dict)
                    and (services == {} if module == "arp_core" else services)):
                raise ValueError("ARP-API-REGISTRY-METADATA")
            names = set(exports["exports"])
            for name, entry in entries.items():
                if name.split(".", 1)[0] not in names:
                    raise ValueError(f"ARP-API-EXPORT-MISSING: {module}.{name}")
            expected = {f"{module}.{name}": entry for name, entry in entries.items()
                        if entry["kind"] in ("method", "function")}
            if expected.keys() != exports["callables"].keys():
                raise ValueError(f"ARP-API-CALLABLES: {module}")
            for key, contract in exports["callables"].items():
                method = expected[key]
                if (contract["arity"] != len(method["parameters"])
                        or contract["maySuspend"] != method["maySuspend"]
                        or not contract["signatureHash"] or not contract["bindingId"]
                        or contract["lifetimeVersion"] < 1):
                    raise ValueError(f"ARP-API-SIGNATURE: {key}")

    @staticmethod
    def signature(method):
        return {key: method[key] for key in ("parameters", "returnType", "nullableReturn",
                                              "returnReferenceKind", "maySuspend")}

    @classmethod
    def build(cls, output, inputs, registry, inventory=None, templates=None):
        catalog = {}
        for path in inputs:
            schema = json.loads(path.read_text(encoding="utf-8"))
            module = schema["module"]
            if module not in cls.modules or module in catalog:
                raise ValueError("ARP-API-MODULE")
            entries = catalog[module] = {}

            def add(name, kind, **details):
                if not name or name in entries:
                    raise ValueError(f"ARP-API-DUPLICATE: {module}.{name}")
                entries[name] = dict(kind=kind, **details)

            for enum in schema["enums"]:
                add(enum["reflectName"], "enum", values=enum["values"])
            for function in schema["functions"]:
                add(function["reflectName"], "function", **cls.signature(function))
            for item in schema["classes"]:
                name = item["reflectName"]
                methods = [m["reflectName"] for m in item["methods"]]
                fields = [p for p in item["properties"] if p["access"] == "public"]
                add(name, item["kind"], defaultConstruct=item["defaultConstruct"],
                    bases=item["bases"], methods=methods, fields=[p["name"] for p in fields])
                if item["moduleExport"]:
                    add(item["moduleExport"], "instance", type=name)
                for field in fields:
                    add(name + "." + field["name"], "field", cppType=field["cppType"],
                        flags=field["flags"])
                for method in item["methods"]:
                    add(name + "." + method["reflectName"], "method", static=method["static"],
                        **cls.signature(method))
        if set(catalog) != set(cls.modules):
            raise ValueError("ARP-API-INCOMPLETE")
        profiles = {}
        for host in cls.hosts:
            modules = json.loads(subprocess.check_output([registry, host], timeout=30))
            cls.validate_registry(catalog, modules)
            profiles[host] = modules
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(json.dumps({"contractVersion": 2, "modules": catalog, "hosts": profiles},
                                     indent=2, sort_keys=True), encoding="utf-8")
        if inventory:
            # Project only validated, exact-name bindings. A reflected field or
            # an exported class does not imply a callable method.
            methods = {}
            for module, entries in catalog.items():
                for name, entry in entries.items():
                    if entry["kind"] not in ("function", "method"):
                        continue
                    key = f"{module}.{name}"
                    hosts = [host for host, modules in profiles.items()
                             if module in modules and key in modules[module]["callables"]]
                    methods[key] = {"kind": entry["kind"], "registeredHosts": sorted(hosts)}
            if not templates:
                raise ValueError("ARP-API-TEMPLATES: --inventory needs --templates")
            sources = {}
            for name, host in (("logic.arp", "mixed"), ("setup.arp", "mixed"),
                               ("component.arp", "component"), ("mixed2d.arp", "mixed2d")):
                sources[name] = cls.references(registry, profiles[host], host, templates / name)
            inventory.write_text(json.dumps({"type": "arp.script-inventory/1", "platform": "windows",
                                             "hosts": sorted(profiles), "symbols": methods, "templates": sources},
                                            sort_keys=True, indent=2), encoding="utf-8")

    @staticmethod
    def references(registry, modules, host, source):
        compiled = subprocess.run([registry, host, "--references", source], capture_output=True, timeout=60)
        if compiled.returncode:
            raise ValueError(compiled.stderr.decode("utf-8", errors="replace").strip())
        report = json.loads(compiled.stdout)
        raw = source.read_bytes()
        digest = "sha256:" + hashlib.sha256(raw).hexdigest()
        if report["sourceSha256"] != digest:
            raise ValueError("ARP-API-SOURCE-CHANGED")
        bindings = {}
        for module in modules.values():
            for name, entry in module["callables"].items():
                if entry["bindingId"] in bindings:
                    raise ValueError("ARP-API-DUPLICATE-BINDING")
                bindings[entry["bindingId"]] = name
        calls = {}
        line_count = len(raw.splitlines())
        for site in report["sites"]:
            name = bindings.get(site["bindingId"])
            if not name:
                continue
            function = site["function"].removeprefix("arp-fn:logic/")
            line = site["line"]
            if (not function or function == site["function"] or type(line) is not int
                    or not 1 <= line <= line_count):
                raise ValueError("ARP-API-SOURCE-LOCATION")
            # Multiple IR operations can implement one call. This is a line index.
            location = dict(function=function, line=line)
            entries = calls.setdefault(name, [])
            if location not in entries:
                entries.append(location)
        return dict(host=host, sourceSha256=digest, calls=calls)

    @classmethod
    def sites(cls, host, script, symbol):
        probe = Path(__file__).resolve().parents[1] / "tools/arp_script_catalog.exe"
        try:
            catalog = cls.read_catalog()
            modules = catalog["hosts"][host]
            cls.validate_registry(catalog["modules"], modules)
            if json.loads(subprocess.check_output([probe, host], timeout=30)) != modules:
                return {"diagnostic": "ARP-API-PROJECT-REGISTRATION"}
            if symbol and not any(symbol in m["callables"] for m in modules.values()):
                return {"diagnostic": "ARP-API-SYMBOL-NOT-REGISTERED"}
        except (OSError, KeyError, TypeError, ValueError, AttributeError, subprocess.SubprocessError):
            return {"diagnostic": "ARP-API-CATALOG-INVALID"}
        try:
            result = cls.references(probe, modules, host, script)
            if symbol:
                result["calls"] = {symbol: result["calls"].get(symbol, [])}
            return dict(type="arp.project-sites/1", **result)
        except (OSError, KeyError, TypeError, ValueError, subprocess.SubprocessError) as error:
            return {"diagnostic": "ARP-API-PROJECT-BUILD", "details": str(error)}

    @classmethod
    def read_catalog(cls):
        path = Path(__file__).resolve().parents[1] / "references/scene-api.json"
        catalog = json.loads(path.read_text(encoding="utf-8"))
        if (catalog["contractVersion"] != 2 or set(catalog["modules"]) != set(cls.modules)
                or set(catalog["hosts"]) != set(cls.hosts)):
            raise ValueError("ARP-API-CATALOG-INVALID")
        return catalog

    @classmethod
    def usage(cls, script, report):
        try:
            catalog = cls.read_catalog()
            registered = catalog["hosts"]["mixed"]
            cls.validate_registry(catalog["modules"], registered)
            scene = registered["arp_scene"]
        except (OSError, KeyError, TypeError, ValueError, AttributeError):
            return {"diagnostic": "ARP-API-CATALOG-INVALID"}
        try:
            if script is not None:
                probe = Path(__file__).resolve().parents[1] / "tools/arp_check_mixed.exe"
                result = subprocess.run([probe, script, "--describe"], capture_output=True, timeout=30)
                if result.returncode:
                    return {"diagnostic": "ARP-API-PROJECT-BUILD",
                            "detail": result.stderr.decode("utf-8", errors="replace").strip()}
                data = json.loads(result.stdout)
            else:
                data = json.load(sys.stdin) if report == "-" else json.loads(
                    Path(report).read_text(encoding="utf-8-sig"))
            if (data["type"] != "arp.mixed-entries/1" or data["host"] != "mixed"
                    or data["module"] != "logic" or not isinstance(data["sceneReferences"], list)
                    or not re.fullmatch(r"sha256:[0-9a-f]{64}", data["sourceSha256"])
                    or type(data["sceneVersion"]) is not int
                    or not isinstance(data["imports"], list)
                    or not all(isinstance(name, str) for name in data["imports"])):
                raise ValueError()
            if (data["sceneContract"] != scene["exportContractHash"]
                    or data["sceneRegistry"] != scene["reflectionRegistryHash"]
                    or data["sceneVersion"] != scene["moduleVersion"]):
                return {"diagnostic": "ARP-API-PROJECT-REGISTRATION"}
            references = []
            functions = {entry["id"] for entry in data["functions"]}
            if "initializer" in data:
                initializer = data["initializer"]
                if not isinstance(initializer, str) or not initializer or initializer in functions:
                    raise ValueError()
                functions.add(initializer)
            sites = set()
            for site in data["sceneReferences"]:
                symbol = site["symbol"]
                location = (symbol, site["function"], site["line"], site["column"])
                if (site["function"] not in functions or location in sites
                        or any(type(value) is not int or value < 0 for value in location[2:])):
                    raise ValueError()
                sites.add(location)
                binding = scene["callables"].get(symbol)
                if (not binding or site["bindingId"] != binding["bindingId"]
                        or site["signatureHash"] != binding["signatureHash"]):
                    return {"diagnostic": "ARP-API-PROJECT-BINDING", "symbol": symbol}
                method = catalog["modules"]["arp_scene"][symbol.removeprefix("arp_scene.")]
                references.append(dict(symbol=symbol, function=site["function"], line=site["line"],
                                       column=site["column"], **cls.signature(method)))
            return {"type": "arp.mixed-usage/1", "sourceSha256": data["sourceSha256"],
                    "registeredModules": sorted(registered), "imports": data["imports"],
                    "sceneReferences": references}
        except (OSError, KeyError, TypeError, ValueError, AttributeError, subprocess.TimeoutExpired):
            return {"diagnostic": "ARP-API-PROJECT-REPORT"}

    @classmethod
    def query(cls, module, symbol, host):
        try:
            catalog = cls.read_catalog()
            runtime = host != "reflection"
            modules = catalog["hosts"][host] if runtime else catalog["modules"]
            if runtime:
                cls.validate_registry(catalog["modules"], modules)
            if not module:
                return {"modules": list(modules), "reflectionOnly": not runtime}
            if module not in modules:
                return {"diagnostic": "ARP-API-MODULE-NOT-IMPORTED"}
            entries = catalog["modules"][module]
            info = {}
            if runtime:
                registered = modules[module]
                info["registration"] = {key: registered[key] for key in (
                    "moduleVersion", "exportContractHash", "reflectionRegistryHash", "requiredServices")}
            if not symbol:
                return {"symbols": [s for s in entries if "." not in s], **info}
            if symbol not in entries:
                return {"diagnostic": "ARP-API-SYMBOL-NOT-FOUND"}
            entry = entries[symbol]
            info["availability"] = "reflection"
            if runtime and entry["kind"] in ("method", "function"):
                info["binding"] = registered["callables"][f"{module}.{symbol}"]
                info["availability"] = "registered-callable"
            elif runtime and symbol in registered["exports"]:
                info["availability"] = "registered-export"
            return {"symbol": symbol, **entry, **info}
        except (OSError, KeyError, TypeError, ValueError, AttributeError):
            return {"diagnostic": "ARP-API-CATALOG-INVALID"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(required=True, dest="command")
    build = commands.add_parser("build", help="Development kit build step")
    build.add_argument("output", type=Path)
    build.add_argument("inputs", nargs=len(SceneApi.modules), type=Path)
    build.add_argument("--registry", type=Path, required=True)
    build.add_argument("--inventory", type=Path, help="Write the standalone arp-start callable inventory")
    build.add_argument("--templates", type=Path, help="Compile the shipped native SDK project scripts")
    query = commands.add_parser("query")
    query.add_argument("module", choices=SceneApi.modules)
    query.add_argument("symbol", nargs="?")
    query.add_argument("--host", choices=(*SceneApi.hosts, "reflection"), required=True)
    inventory = commands.add_parser("modules")
    inventory.add_argument("--host", choices=(*SceneApi.hosts, "reflection"), required=True)
    usage = commands.add_parser("usage", help="Cross-check compiled mixed scene references against this kit")
    inputs = usage.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--script", type=Path, help="Trusted mixed project source")
    inputs.add_argument("--report", help="Mixed --describe JSON file or - for stdin")
    usage.set_defaults(host="mixed")
    sites = commands.add_parser("sites", help="Locate compiled native calls in an edited logic.arp")
    sites.add_argument("--host", choices=("mixed", "mixed2d", "component"), required=True)
    sites.add_argument("--script", type=Path, required=True)
    sites.add_argument("--symbol", help="Exact module-qualified callable name")
    args = parser.parse_args()
    if args.command == "build":
        SceneApi.build(args.output, args.inputs, args.registry, args.inventory, args.templates)
        return 0
    if args.command == "sites":
        result = SceneApi.sites(args.host, args.script, args.symbol)
    elif args.command == "usage":
        result = SceneApi.usage(args.script, args.report)
    elif args.command == "modules":
        result = SceneApi.query(None, None, args.host)
    else:
        result = dict(module=args.module, **SceneApi.query(args.module, args.symbol, args.host))
    print(json.dumps({"host": args.host, **result}))
    return int("diagnostic" in result)


if __name__ == "__main__":
    raise SystemExit(main())
