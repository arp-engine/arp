"""Query the shipped task inventory. A test name is not evidence of execution."""
import argparse
import json
from pathlib import Path
import re
import xml.etree.ElementTree as ET


class Coverage:
    scopes = ("project", "tool", "sample", "editor", "metadata", "pending")
    demos = ("skyrelay", "copperlight", "dockshift")

    def __init__(self, path, reports=()):
        self.references = path.parent
        data = json.loads(path.read_text(encoding="utf-8"))
        if data["contractVersion"] != 1 or not data["capabilities"]:
            raise ValueError("catalog version or empty inventory")
        self.rows = data["capabilities"]
        steps = data.get("nativeSteps", {})
        for key, step in steps.items():
            if "header" in step and (not isinstance(step["header"], str)
                    or not re.fullmatch(r"(?:[\w-]+/)+[\w-]+\.h", step["header"])
                    or not step["file"].endswith((".h", ".cpp"))):
                raise ValueError("invalid native step header: " + key)
            if (not re.fullmatch(r"[A-Za-z0-9_]+\.(cpp|h)|logic\.arp|CMakeLists\.txt", step["file"])
                    or not all(isinstance(step[field], str) and step[field].strip()
                               for field in ("api", "anchor", "purpose"))
                    or step["anchor"].splitlines() != [step["anchor"].strip()]):
                raise ValueError("invalid native step: " + key)
        outcomes = {}
        markers = {}
        for report in reports:
            suite = ET.parse(report).getroot()
            if suite.tag not in ("testsuite", "testsuites"):
                raise ValueError("expected CTest JUnit")
            for case in suite.iter("testcase"):
                name = case.attrib["name"]
                if any(case.find(tag) is not None for tag in ("failure", "error")):
                    outcome = "failed"
                elif case.get("status") != "run" or case.find("skipped") is not None:
                    outcome = "skipped"
                else:
                    outcome = "passed"
                    lines = case.findtext("system-out", "").splitlines()
                    markers.setdefault(name, set()).update(line for line in lines if line.startswith("ARP-EVIDENCE "))
                outcomes.setdefault(name, set()).add(outcome)
        ids = set()
        for row in self.rows:
            if row["id"] in ids or not row["id"].startswith(row["module"] + "."):
                raise ValueError(row["id"])
            ids.add(row["id"])
            if not row["feature"] or not row["host"] or not row["platform"]:
                raise ValueError(row["id"])
            boundary = row.get("boundary")
            if row.get("scope") not in self.scopes or not isinstance(boundary, str) or not boundary.strip():
                raise ValueError("invalid scope or boundary: " + row["id"])
            if row["scope"] == "project" and (row["host"] != "project" or not row["interfaces"]):
                raise ValueError("project requires a public project interface: " + row["id"])
            if (row["scope"] == "project") != ("project" in row):
                raise ValueError("inconsistent project recipe: " + row["id"])
            if row["scope"] == "project":
                project = row["project"]
                if not isinstance(project, dict) or not all(
                        isinstance(project.get(key), str) and project[key].strip()
                        for key in ("section", "edit", "run")):
                    raise ValueError("incomplete project recipe: " + row["id"])
                project["skill"] = "arp-native-sdk"
                project["guide"] = "examples/project/README.md"
                if "profile" in project:
                    profile = project["profile"]
                    if not isinstance(profile, str) or not profile.isalnum() or "create" in project:
                        raise ValueError("invalid project profile: " + row["id"])
                    project["create"] = (f'python scripts/project.py "$ArpRoot" "$game" --profile {profile} '
                                         + project.get("options", "")).rstrip()
                elif not isinstance(project.get("create"), str) or not project["create"].strip():
                    raise ValueError("missing project creation command: " + row["id"])
                if "steps" in project:
                    route = project["steps"]
                    prefix = project.get("profile", row["id"]) + "."
                    if (not isinstance(route, list) or not route or len(route) != len(set(route))
                            or not all(key.startswith(prefix) for key in route)):
                        raise ValueError("invalid native route: " + row["id"])
                    project["steps"] = [steps[key] for key in route]
                    if "entry" not in project and any(step["file"] == "logic.arp" for step in project["steps"]):
                        raise ValueError("script step without a project entry: " + row["id"])
                if "scriptCalls" in project or "entry" in project:
                    entry = project["entry"]
                    functions = entry["scriptFunctions"]
                    if (not re.fullmatch(r"\w+\.arp", entry["scriptTemplate"])
                            or not re.fullmatch(r"\w+", entry["hostFunction"])
                            or not isinstance(functions, list) or not functions
                            or len(set(functions)) != len(functions)
                            or not all(re.fullmatch(r"\w+(?:\.\w+)?", name) for name in functions)):
                        raise ValueError("invalid project entry: " + row["id"])
                    entry["hostFile"] = project["profile"] + ".cpp"
            lessons = row.get("lessons", {})
            if not isinstance(lessons, dict) or any(
                    demo not in self.demos or not isinstance(note, str) or not note.strip()
                    for demo, note in lessons.items()):
                raise ValueError("invalid demo lesson: " + row["id"])
            example = row.get("example")
            if example and not all(example.get(k) for k in ("guide", "command", "success", "failure")):
                raise ValueError(row["id"])
            test = row.get("evidence", {}).get("installTest")
            marker = row.get("evidence", {}).get("marker")
            if not test or not isinstance(marker, str) or not marker.startswith("ARP-EVIDENCE "):
                raise ValueError("missing installation test or evidence marker: " + row["id"])
            observed = outcomes.get(test, set())
            verified = marker in markers.get(test, set())
            if "failed" in observed:
                status = "conflict" if verified else "failed"
            elif "skipped" in observed:
                status = "skipped"
            elif not observed:
                status = "not-run"
            else:
                status = "verified" if verified else "missing-marker"
            row["verification"] = status
            row["installed"] = None if status in ("not-run", "missing-marker", "skipped") else status == "verified"
            row["gaps"] = list(row.get("gaps", []))
            for key, gap in (("interfaces", "not-public"), ("workflow", "undocumented"),
                             ("example", "no-example"), ("installed", "unverified")):
                if not row.get(key):
                    row["gaps"].append(gap)
            row["version"] = data["version"]

    @staticmethod
    def recipe(task):
        project = task["project"]
        fields = ("profile", "skill", "guide", "section", "requires", "create", "edit", "run", "entry", "steps")
        recipe = {name: project[name] for name in fields if name in project}
        recipe.update(task=task["id"], verification=task["verification"])
        if task.get("example"):
            # A domain tool check and the editable SDK project may live in different skills.
            recipe["check"] = {"skill": task["skill"], **task["example"]}
        return recipe

    def native_api(self, args):
        """Use the SDK allowlist, not the installed transitive include closure."""
        path = self.references / "native-inventory.json"
        if not path.is_file():
            raise ValueError("ARP-COVERAGE-NATIVE-INVENTORY: install the Windows development kit")
        data = json.loads(path.read_text(encoding="utf-8"))
        if (data["contractVersion"] != 1 or data["package"] != "ArpGame" or data["target"] != "ARP::Game"
                or not isinstance(data["headers"], dict) or not data["headers"]):
            raise ValueError("invalid native inventory")
        modules = {}
        for module, headers in data["headers"].items():
            if not module or not isinstance(headers, list) or not headers:
                raise ValueError("invalid header group")
            for header in headers:
                if (not header.endswith(".h") or header in modules or "\\" in header or ":" in header
                        or any(part in ("", ".", "..") for part in header.split("/"))):
                    raise ValueError("invalid public header: " + header)
                modules[header] = module

        only = data["targetOnly"]
        if (not isinstance(only, dict) or set(only) - modules.keys()
                or any(target not in ("Emscripten", "Darwin", "Windows") for target in only.values())):
            raise ValueError("invalid native header target")
        examples = {}
        for task in self.rows:
            project = task.get("project", {})
            if task["platform"] != "windows" or "profile" not in project:
                continue
            headers = project.get("headers")
            if headers is None:
                header = task["interfaces"].get("C++")
                if header is None:
                    continue
                headers = [header]
            if not isinstance(headers, list) or not headers or len(set(headers)) != len(headers):
                raise ValueError("invalid header list: " + task["id"])
            sites = {}
            for step in project.get("steps", ()):
                if "header" in step:
                    sites.setdefault(step["header"], []).append(step)
            for header in dict.fromkeys([*headers, *sites]):
                if header not in modules:
                    raise ValueError(f"{task['id']}: not a public SDK header: {header}")
                if only.get(header, "Windows") != "Windows":
                    raise ValueError(f"{task['id']}: header not available on Windows: {header}")
                recipe = self.recipe(task)
                if header in sites:
                    recipe["sites"] = sites[header]
                examples.setdefault(header, []).append(recipe)

        rows = []
        for header, module in modules.items():
            if args.module and module != args.module:
                continue
            if args.feature and args.feature.casefold() not in header.casefold():
                continue
            recipes = examples.get(header, [])
            verified = any(r["verification"] == "verified" for r in recipes)
            gaps = [] if verified else ["unverified-recipe" if recipes else "no-project-example"]
            if only.get(header, "Windows") != "Windows":
                gaps = ["other-platform"]
            if not args.gap or args.gap in gaps:
                rows.append(dict(module=module, header=header, projects=recipes, gaps=gaps,
                                 targetOnly=only.get(header),
                                 verifiedRecipe=verified if args.junit else None))
        result = dict(type="arp.native-coverage/1", platform="windows", target=data["target"],
                      otherPlatform=sum("other-platform" in r["gaps"] for r in rows),
                      total=len(rows), withProject=sum(bool(r["projects"]) for r in rows),
                      withVerifiedRecipe=sum(r["verifiedRecipe"] for r in rows) if args.junit else None)
        if not args.summary:
            result["headers"] = rows
        return result

    def script_api(self, args):
        """Join registered callables to explicit project recipes, never to free-form API mentions."""
        path = self.references / "script-inventory.json"
        if not path.is_file():
            raise ValueError("ARP-COVERAGE-SCRIPT-INVENTORY: install the Windows development kit")
        data = json.loads(path.read_text(encoding="utf-8"))
        hosts, symbols = data["hosts"], data["symbols"]
        if (data["type"] != "arp.script-inventory/1" or data["platform"] != "windows"
                or not isinstance(hosts, list) or not hosts or hosts != sorted(set(hosts))
                or not all(isinstance(h, str) and h for h in hosts)
                or not isinstance(symbols, dict) or not symbols):
            raise ValueError("invalid script inventory")
        if args.host and args.host not in hosts:
            raise ValueError("unknown script host: " + args.host)
        templates = data.get("templates")
        if not isinstance(templates, dict) or not templates:
            raise ValueError("ARP-COVERAGE-SCRIPT-SITES: missing compiled template index")
        examples = {}
        for task in self.rows:
            project = task.get("project", {})
            if "scriptCalls" not in project:
                continue
            profile, calls = project["profile"], project["scriptCalls"]
            if (task["platform"] != data["platform"] or profile not in hosts
                    or not isinstance(calls, list) or not calls or len(set(calls)) != len(calls)):
                raise ValueError("invalid script recipe: " + task["id"])
            entry = project["entry"]
            template = templates[entry["scriptTemplate"]]
            if (template["host"] != profile
                    or not re.fullmatch(r"sha256:[a-f0-9]{64}", template["sourceSha256"])):
                raise ValueError("template host or digest mismatch: " + task["id"])
            for symbol in calls:
                if symbol not in symbols or profile not in symbols[symbol]["registeredHosts"]:
                    raise ValueError(f"{task['id']}: unregistered call {symbol} on {profile}")
                sites = [site for site in template["calls"].get(symbol, [])
                         if site["function"] in entry["scriptFunctions"]]
                if not sites or any(type(s["line"]) is not int or s["line"] < 1 for s in sites):
                    raise ValueError(f"{task['id']}: no compiled call site for {symbol}")
                if not args.host or args.host == profile:
                    recipe = self.recipe(task)
                    recipe.update(sites=sites, sourceSha256=template["sourceSha256"])
                    examples.setdefault(symbol, []).append(recipe)

        rows = []
        for name, item in symbols.items():
            registered = item["registeredHosts"]
            module, _, member = name.partition(".")
            if (not module or not member or item["kind"] not in ("method", "function")
                    or not isinstance(registered, list) or registered != sorted(set(registered))
                    or not set(registered) <= set(hosts)):
                raise ValueError("invalid script registration: " + name)
            if args.module and args.module != module:
                continue
            if args.feature and args.feature.casefold() not in name.casefold():
                continue
            bound = args.host in registered if args.host else bool(registered)
            recipes = examples.get(name, [])
            verified = any(r["verification"] == "verified" for r in recipes)
            gaps = []
            if not bound:
                gaps.append("unbound")
            elif not recipes:
                gaps.append("no-project-example")
            elif not verified:
                gaps.append("unverified-recipe")
            if not args.gap or args.gap in gaps:
                rows.append(dict(symbol=name, **item, registered=bound, projects=recipes,
                                 verifiedRecipe=verified if args.junit else None, gaps=gaps))
        result = dict(type="arp.script-coverage/1", platform=data["platform"], host=args.host,
                      hosts=hosts, total=len(rows), registered=sum(r["registered"] for r in rows),
                      withProject=sum(bool(r["projects"]) for r in rows),
                      withVerifiedRecipe=sum(r["verifiedRecipe"] for r in rows) if args.junit else None)
        if not args.summary:
            result["symbols"] = rows
        return result

    @staticmethod
    def locate(rows, directory):
        # Exact template lines are reading aids, not a parser or an execution trace.
        root = directory.resolve(strict=True)
        templates = {row["project"]["entry"]["scriptTemplate"] for row in rows if "entry" in row["project"]}
        if len(templates) > 1:
            raise ValueError("ARP-COVERAGE-NATIVE-VARIANT: select --recipe from " +
                             ", ".join(row["id"] for row in rows))
        sources = {}
        for row in rows:
            project = row["project"]
            if not project.get("steps"):
                raise ValueError("ARP-COVERAGE-NATIVE-UNMAPPED: " + row["id"])
            located = []
            for step in project["steps"]:
                name = step["file"]
                if name not in sources:
                    source = (root / name).resolve()
                    if source.parent != root or not source.is_file():
                        raise ValueError("ARP-COVERAGE-NATIVE-FILE: " + name)
                    sources[name] = [line.strip() for line in source.read_text(encoding="utf-8-sig").splitlines()]
                found = [index for index, line in enumerate(sources[name], 1) if line == step["anchor"]]
                if len(found) != 1:
                    raise ValueError(f"ARP-COVERAGE-NATIVE-ANCHOR: {name} {step['api']} matches={len(found)} "
                                     f"expected={step['anchor']}")
                located.append(dict(step, line=found[0]))
            row["project"] = dict(project, steps=located)

    def query(self, args):
        term = args.feature.casefold() if args.feature else ""

        def matches_feature(row):
            if not term or term in (row["id"] + " " + row["feature"]).casefold():
                return True
            project = row.get("project", {})
            entry = project.get("entry", {})
            # Never include another demo's notes in a selected demo search.
            fields = (row.get("lessons", {}).get(args.demo, ""), *row["interfaces"].values(),
                      row.get("example", {}).get("failure", ""),
                      project.get("section", ""), project.get("edit", ""),
                      entry.get("hostFunction", ""), entry.get("hostFile", ""),
                      entry.get("scriptTemplate", ""), *entry.get("scriptFunctions", ()),
                      *project.get("headers", ()), *project.get("scriptCalls", ()))
            return (any(term in field.casefold() for field in fields)
                    or any(term in step.get(field, "").casefold() for step in project.get("steps", ())
                           for field in ("api", "file", "anchor", "header")))

        rows = [r for r in self.rows if all(
            not getattr(args, k) or getattr(args, k) == r[k]
            for k in ("module", "platform", "host", "scope", "skill", "priority", "verification"))
            and (not args.demo or args.demo in r.get("lessons", {}))
            and (not args.recipe or (r["id"] == args.recipe and "project" in r))
            and (not args.profile or args.profile == r.get("project", {}).get("profile"))
            and (not args.interface or args.interface in r["interfaces"])
            and (not args.gap or args.gap in r["gaps"])
            and matches_feature(r)]
        if args.project_dir:
            rows = [row.copy() for row in rows]
            self.locate(rows, args.project_dir)
        metrics = {}
        for key in ("interfaces", "workflow", "example", "installed"):
            n = sum(bool(r.get(key)) for r in rows)
            measured = key != "installed" or any(r["installed"] is not None for r in rows)
            metrics[key] = {"count": n if measured else None,
                            "percent": round(100 * n / len(rows), 2) if rows and measured else None}
        statuses, by_scope = {}, {}
        for row in rows:
            key = row["verification"]
            statuses[key] = statuses.get(key, 0) + 1
            group = by_scope.setdefault(row["scope"], {"total": 0, "verified": 0, "untested": 0})
            group["total"] += 1
            group["verified"] += key == "verified"
            group["untested"] += row["installed"] is None
        result = {"total": len(rows), "coverage": metrics, "verification": statuses,
                  "untested": sum(r["installed"] is None for r in rows), "byScope": by_scope}
        if not args.summary:
            result["capabilities"] = rows
        return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("module", "interface", "platform", "gap", "host", "skill", "priority"):
        parser.add_argument("--" + field)
    parser.add_argument("--feature", help="match ID, title, API, project entry or file; with --demo also match its lesson")
    parser.add_argument("--scope", choices=Coverage.scopes, help="limit results to this usage boundary")
    parser.add_argument("--demo", choices=Coverage.demos, help="find lessons and related reusable recipes")
    parser.add_argument("--profile", help="find project recipes for an editable native SDK profile")
    parser.add_argument("--recipe", help="select one project recipe by its exact capability ID")
    parser.add_argument("--project-dir", type=Path, help="locate CMake, C++ and ArpScript steps for --profile or --recipe")
    parser.add_argument("--junit", type=Path, action="append", default=[])
    parser.add_argument("--verification", choices=("verified", "not-run", "skipped", "failed",
                                                    "missing-marker", "conflict"))
    parser.add_argument("--summary", action="store_true")
    inventory = parser.add_mutually_exclusive_group()
    inventory.add_argument("--script-api", action="store_true", help="audit reflected methods and functions by host")
    inventory.add_argument("--native-api", action="store_true", help="audit public ARP::Game headers by module")
    args = parser.parse_args()
    if args.project_dir and (not (args.profile or args.recipe) or args.summary):
        parser.error("--project-dir requires --profile or --recipe and detailed results")
    if args.script_api or args.native_api:
        if (any((args.scope, args.demo, args.profile, args.recipe, args.skill, args.priority, args.interface, args.verification))
                or args.platform not in (None, "windows")
                or args.gap not in (None, "other-platform" if args.native_api else "unbound",
                                    "no-project-example", "unverified-recipe")
                or (args.native_api and (args.host or args.gap == "unbound"))):
            parser.error("use --module, --feature, --gap, --junit and --summary; --host is script-only")
    try:
        catalog = Coverage(Path(__file__).resolve().parents[1] / "references/coverage.json", args.junit)
        if args.native_api:
            result = catalog.native_api(args)
        elif args.script_api:
            result = catalog.script_api(args)
        else:
            result = catalog.query(args)
    except (KeyError, TypeError, AttributeError, ValueError, OSError, ET.ParseError) as exc:
        print(json.dumps({"diagnostic": "ARP-COVERAGE-INVALID", "reason": str(exc)}))
        return 2
    print(json.dumps(result))
    return 0 if result["total"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
