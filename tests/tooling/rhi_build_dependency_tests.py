"""Check configured links and source ownership, including transitive targets."""
import argparse
from pathlib import Path
import re
import unittest

from cpp_source_evidence import tokens


def uses_null_validator(source):
    if "createNullDevice" not in source:
        return False
    lexical = [token for token, _, _ in tokens(source)
               if not token.startswith(("//", "/*"))]
    return any(
        token == "createNullDevice" and following == "("
        for token, following in zip(lexical, lexical[1:]))


def reachable(graph, start):
    pending, visited = [start], set()
    while pending:
        current = pending.pop()
        if current in visited:
            continue
        visited.add(current)
        pending.extend(graph.get(current, ()))
    return visited


RENDERER_FORBIDDEN_TARGETS = {
    "arp_scene", "arp_scene_assets", "arp_scene3d_assets", "arp_3d", "arp_2d",
    "arp_ui_runtime", "arp_input", "arp_audio", "arp_terrain", "arp_terrain_scene_runtime",
    "arp_ui_presentation_resources", "arp_scene_render_publisher",
}


def renderer_dependency_violations(graph, start="arp_renderer"):
    return reachable(graph, start) & RENDERER_FORBIDDEN_TARGETS


class RhiBuildDependencyTests(unittest.TestCase):
    graph_path = None

    def setUp(self):
        self.assertIsNotNone(self.graph_path, "Run this check through configured CTest")
        entries = [line.split("\t", 3) for line in self.graph_path.read_text(encoding="utf-8").splitlines()]
        self.assertTrue(entries)
        self.assertTrue(all(len(row) == 4 for row in entries))
        names = {row[0] for row in entries}
        self.links = {name: set(re.findall(r"\b[A-Za-z_]\w*\b", links)) & names
                      for name, _, links, _ in entries}
        for name, _, _, sources in entries:
            self.links[name].update(re.findall(r'\$<TARGET_OBJECTS:([^>]+)>', sources))
        root = Path(__file__).resolve().parents[2]
        def normalize(source):
            if source and "$<" not in source:
                candidate = Path(source)
                if candidate.is_absolute():
                    candidate = candidate.resolve()
                    return (candidate.relative_to(root).as_posix()
                            if candidate.is_relative_to(root) else candidate.as_posix())
            return source.replace("\\", "/")
        self.sources = {name: [normalize(source) for source in sources.split(";")]
                        for name, _, _, sources in entries}

    def test_full_renderer_and_production_null_consumer_exclude_logical_targets(self):
        for target in ("arp_renderer", "arp_renderer_rhi_production_frame_tests"):
            self.assertIn(target, self.links)
            self.assertFalse(renderer_dependency_violations(self.links, target), target)
        self.assertIn("arp_renderer", reachable(self.links, "arp_renderer_rhi_production_frame_tests"))
        self.assertIn("arp_rhi_null", reachable(self.links, "arp_renderer_rhi_production_frame_tests"))
        self.assertIn("arp_audio_runtime", reachable(self.links, "arp_resource"))
        self.assertIn("arp_audio_runtime", reachable(self.links, "arp_audio"))
        self.assertIn("arp_scene", reachable(self.links, "arp_audio"))

    def test_split_runtime_sources_have_one_configured_owner(self):
        expected = {
            "src/audio/audio_components.cpp": "arp_audio",
            **{f"src/audio/{name}.cpp": "arp_audio_runtime" for name in (
                "audio_cue_presenter", "audio_importer", "audio_system", "miniaudio_backend")},
            "src/2d/sprite_resources.cpp": "arp_sprite_resources",
            **{f"src/ui/{name}.cpp": "arp_ui_render_resources" for name in (
                "ui_atlas_metadata_resource", "ui_atlas_image_resource",
                "ui_font_set_resource", "ui_bitmap_font_resource")},
            "src/ui/ui_theme_resource.cpp": "arp_ui_runtime",
            "src/3d/bvh.cpp": "arp_render_spatial",
            "src/3d/dynamic_aabb_tree.cpp": "arp_render_spatial",
        }
        for source, owner in expected.items():
            self.assertEqual({name for name, sources in self.sources.items() if source in sources},
                             {owner}, source)

    def test_renderer_transitive_implementation_include_closure_excludes_game_objects(self):
        root = Path(__file__).resolve().parents[2] / "src"
        pending = []
        for target in reachable(self.links, "arp_renderer"):
            for source in self.sources.get(target, ()):
                path = (root.parent / source).resolve()
                if path.is_relative_to(root) and path.is_file():
                    pending.append(path)
        forbidden = {"scene/scene.h", "scene/game_object.h", "scene/component.h",
                     "scene/transform.h", "scene/scene_traversal_snapshot.h", "ui/ui.h",
                     "ui/canvas.h", "scene/presentation/scene_resource_bindings.h"}
        visited = set()
        while pending:
            path = pending.pop()
            if path in visited:
                continue
            visited.add(path)
            for include in re.findall(r'^\s*#\s*include\s*[<"]([^>"\n]+)[>"]',
                                      path.read_text(encoding="utf-8-sig"), re.MULTILINE):
                for base in (path.parent, root):
                    candidate = (base / include).resolve()
                    if candidate.is_relative_to(root) and candidate.is_file():
                        self.assertFalse(candidate.relative_to(root).as_posix().startswith("scene/"), str(path))
                        self.assertNotIn(candidate.relative_to(root).as_posix(), forbidden, str(path))
                        pending.append(candidate)
                        break
        self.assertGreater(len(visited), 500)
        self.assertIn(root / "ui/ui_atlas_metadata_resource.cpp", visited)
        self.assertIn(root / "ui/detail/ui_resource_fingerprint.h", visited)

    def test_renderer_guard_rejects_indirect_scene_and_ui_runtime_dependencies(self):
        for forbidden in RENDERER_FORBIDDEN_TARGETS:
            graph = {"arp_renderer": {"resources"}, "resources": {"utility"},
                     "utility": {forbidden}, forbidden: set()}
            self.assertEqual(renderer_dependency_violations(graph), {forbidden})
            graph["utility"].clear()
            self.assertFalse(renderer_dependency_violations(graph))

    def test_contracts_and_semantics_do_not_reach_runtime_or_backends(self):
        for target in ("arp_rhi_contracts", "arp_rhi_semantics"):
            self.assertIn(target, self.links)
            dependencies = reachable(self.links, target) - {target}
            forbidden = {name for name in dependencies
                         if name == "arp_rhi" or name.startswith(("arp_rhi_vulkan", "arp_rhi_metal",
                                                                "arp_rhi_webgpu", "arp_rhi_null",
                                                                "arp_rhi_webgl", "arp_rhi_conformance"))}
            self.assertFalse(forbidden, (target, forbidden))
        self.assertIn("arp_rhi_contracts", reachable(self.links, "arp_rhi_semantics"))
        self.assertIn("arp_rhi_semantics", reachable(self.links, "arp_rhi"))

    def test_semantics_source_ownership_excludes_runtime_implementations(self):
        for source in self.sources["arp_rhi_semantics"]:
            if Path(source).suffix in {".cpp", ".mm", ".c"}:
                self.assertTrue(source.replace("\\", "/").startswith("src/rhi/semantics/"), source)
        self.assertIn("src/rhi/frontend/device/fallback_planner.cpp", self.sources["arp_rhi"])
        self.assertIn("src/rhi/frontend/bindless/bindless_lowering.cpp", self.sources["arp_rhi"])
        self.assertIn("src/rhi/semantics/bindless_lowering.cpp", self.sources["arp_rhi_semantics"])

    def test_runtime_does_not_own_or_reach_validator_or_conformance(self):
        self.assertTrue({"arp_rhi_null", "arp_rhi_conformance"} <= self.links.keys())
        forbidden = {"arp_rhi_null", "arp_rhi_conformance"}
        self.assertFalse(reachable(self.links, "arp_rhi") & forbidden)
        for source in self.sources["arp_rhi"]:
            self.assertFalse(source.startswith(("src/rhi/backends/", "src/rhi/conformance/")), source)
        for target, directory in (("arp_rhi_null", "src/rhi/backends/null/"),
                                  ("arp_rhi_conformance", "src/rhi/conformance/")):
            self.assertIn("arp_rhi", reachable(self.links, target))
            implementations = [source for source in self.sources[target] if source.endswith((".cpp", ".mm"))]
            self.assertTrue(implementations)
            self.assertTrue(all(source.startswith(directory) for source in implementations))

    def test_configured_backends_depend_on_shared_runtime(self):
        for target in ("arp_rhi_vulkan", "arp_rhi_metal", "arp_rhi_webgpu", "arp_rhi_webgl"):
            if target in self.links:
                self.assertIn("arp_rhi", reachable(self.links, target), target)
                self.assertFalse(reachable(self.links, target)
                                 & {"arp_render_graph", "arp_ordered_graphics", "arp_renderer", "arp_platform"}, target)

    def test_production_backends_and_graph_do_not_reach_conformance_or_implicit_null(self):
        for target in ("arp_rhi_vulkan", "arp_rhi_metal", "arp_rhi_webgpu", "arp_rhi_webgl",
                       "arp_render_graph", "arp_ordered_graphics", "arp_platform", "arp_renderer"):
            if target not in self.links:
                continue
            dependencies = reachable(self.links, target) - {target}
            self.assertFalse(dependencies & {"arp_rhi_conformance", "arp_rhi_conformance_graph_fixture"}, target)
            # Platform composition roots may explicitly select the Null backend.
            if target != "arp_platform":
                self.assertNotIn("arp_rhi_null", dependencies, target)

    def test_graph_conformance_recording_is_owned_only_by_the_test_fixture(self):
        fixture = "tests/fixtures/conformance_graph_recorder.cpp"
        owners = {target for target, sources in self.sources.items() if fixture in sources}
        if "arp_rhi_conformance_graph_fixture" in self.links:
            self.assertEqual(owners, {"arp_rhi_conformance_graph_fixture"})
            self.assertIn("arp_rhi_conformance", self.links["arp_rhi_conformance_graph_fixture"])
            self.assertTrue({"arp_render_graph", "arp_ordered_graphics"}
                            & self.links["arp_rhi_conformance_graph_fixture"])
        for target in ("arp_render_graph", "arp_ordered_graphics"):
            if target in self.sources:
                self.assertFalse(any(source.startswith("tests/") for source in self.sources[target]))

    def test_null_hidden_frame_driver_is_owned_only_by_its_test_fixture(self):
        owner = "arp_test_null_hidden_frame"
        fixture = "tests/fixtures/null_hidden_frame_fixture.cpp"
        self.assertIn(owner, self.links)
        self.assertEqual({target for target, sources in self.sources.items() if fixture in sources},
                         {owner})
        self.assertIn("arp_rhi", reachable(self.links, owner))
        for target in ("arp_rhi", "arp_rhi_null", "arp_rhi_semantics", "arp_rhi_vulkan",
                       "arp_rhi_metal", "arp_rhi_webgpu", "arp_rhi_webgl", "arp_renderer",
                       "arp_render_graph"):
            if target in self.links:
                self.assertNotIn(owner, reachable(self.links, target), target)
        root = Path(__file__).resolve().parents[2]
        self.assertFalse((root / "src/rhi/backends/null/null_hidden_frame_smoke.h").exists())
        for target, sources in self.sources.items():
            if target == owner:
                continue
            for source in sources:
                path = root / source
                if path.suffix not in {".cpp", ".mm"} or not path.is_file():
                    continue
                lexical = {token for token, _, _ in tokens(path.read_text(encoding="utf-8-sig"))
                           if not token.startswith(("//", "/*"))}
                if "NullHiddenFrameFixture" in lexical:
                    self.assertIn(owner, reachable(self.links, target), (target, source))

    def test_host_workload_parsers_link_conformance_directly(self):
        for workload in ("clear", "sampled", "storage_mrt"):
            target = f"arp_rhi_conformance_{workload}_workload_tests"
            if target in self.links:
                self.assertIn("arp_rhi_conformance", self.links[target], target)

    def test_legacy_graph_driver_is_test_owned(self):
        owner = "arp_test_frame_graph_execution"
        fixture = "tests/fixtures/frame_graph_rhi_execution_fixture.cpp"
        self.assertIn(owner, self.links)
        self.assertEqual({target for target, sources in self.sources.items() if fixture in sources},
                         {owner})
        self.assertIn(owner, reachable(self.links, "arp_render_graph_rhi_execution_tests"))
        for target in ("arp_render_graph", "arp_renderer", "arp_platform", "arp_rhi"):
            if target in self.links:
                self.assertNotIn(owner, reachable(self.links, target), target)
        root = Path(__file__).resolve().parents[2]
        public = (root / "src/renderer/render_graph/rhi_frame_plan.h").read_text(encoding="utf-8")
        lexical = {token for token, _, _ in tokens(public)
                   if not token.startswith(("//", "/*"))}
        self.assertFalse(lexical & {"FrameGraphRhiCommandExecutor", "FrameGraphRhiCommandExecutorDesc",
                                   "FrameGraphRhiCommandExecutionReport", "FrameGraphRhiRecordedPassReport"})

    def test_direct_null_consumers_reach_validator_library(self):
        root = Path(__file__).resolve().parents[2]
        consumers = set()
        for target, sources in self.sources.items():
            if target == "arp_rhi_null":
                continue
            for source in sources:
                path = root / source
                if path.suffix not in {".cpp", ".mm"} or not path.is_file():
                    continue
                text = path.read_text(encoding="utf-8-sig")
                if uses_null_validator(text):
                    consumers.add(target)
                    break
        self.assertIn("arp_rhi_null_hidden_frame_smoke_tests", consumers)
        for target in consumers:
            self.assertIn("arp_rhi_null", reachable(self.links, target), target)

    def test_transitive_guard_detects_an_indirect_reverse_dependency(self):
        graph = {"contracts": {"utility"}, "utility": {"runtime"}, "runtime": set()}
        self.assertIn("runtime", reachable(graph, "contracts"))
        self.assertEqual(reachable(graph, "runtime"), {"runtime"})
        self.assertTrue(uses_null_validator("auto device = rhi::createNullDevice();"))
        self.assertFalse(uses_null_validator('forbid("rhi::createNullDevice()");'))
        self.assertFalse(uses_null_validator("// createNullDevice()\nint main() {}"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--graph", type=Path, required=True)
    arguments, remaining = parser.parse_known_args()
    RhiBuildDependencyTests.graph_path = arguments.graph
    unittest.main(argv=[__file__, *remaining])
