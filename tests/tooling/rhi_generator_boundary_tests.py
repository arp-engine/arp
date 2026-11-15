"""Validate discovered RHI ownership and the CMake graph actually emitted."""
from pathlib import Path
from tempfile import TemporaryDirectory
import importlib.util
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from cmake_gen import CmakeWriter, topo_sort


def reachable(modules, start):
    pending, visited = [start], set()
    while pending:
        name = pending.pop()
        if name in visited:
            continue
        visited.add(name)
        if name in modules:
            pending.extend(modules[name].deps)
            pending.extend(getattr(modules[name], "private_deps", []))
    return visited


class RhiGeneratorBoundaryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        spec = importlib.util.spec_from_file_location("arp_rhi_generator_build", ROOT / "build.py")
        cls.build = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.build)
        cls.modules = cls.build._auto_discover_modules()

    def test_renderer_resource_and_audio_source_ownership_is_independent(self):
        owners = {
            'src/audio/audio_components.cpp': 'arp_audio',
            **{f'src/audio/{name}.cpp': 'arp_audio_runtime' for name in (
                'audio_cue_presenter', 'audio_importer', 'audio_system', 'miniaudio_backend')},
            'src/2d/sprite_resources.cpp': 'arp_sprite_resources',
            **{f'src/ui/{name}.cpp': 'arp_ui_render_resources' for name in (
                'ui_atlas_metadata_resource', 'ui_atlas_image_resource',
                'ui_font_set_resource', 'ui_bitmap_font_resource')},
            'src/ui/ui_theme_resource.cpp': 'arp_ui_runtime',
        }
        for source, owner in owners.items():
            self.assertEqual([name for name, module in self.modules.items()
                              if source in module.srcs], [owner], source)
        self.assertFalse(reachable(self.modules, 'arp_renderer') & {
            'arp_3d', 'arp_2d', 'arp_scene', 'arp_ui_runtime', 'arp_audio', 'arp_input',
            'arp_terrain_scene_runtime', 'arp_ui_presentation_resources'})
        # The late contract helper owns these shared implementations once.
        for source in ('src/3d/bvh.cpp', 'src/3d/dynamic_aabb_tree.cpp',
                       'src/renderer/scene/render_scene.cpp'):
            self.assertFalse([name for name, module in self.modules.items() if source in module.srcs])
        writer = CmakeWriter(self.modules, 'unused', 'release', 'win', 'vulkan',
                             'gcc', 'g++', 'ninja', '', '')
        writer._emit_engine_assembly()
        assembly = '\n'.join(writer.lines)
        for name in ('arp_audio_runtime', 'arp_ui_render_resources', 'arp_sprite_resources'):
            self.assertIn(f'    {name}\n', assembly)

    def test_emitted_renderer_resources_configure_without_logic_links(self):
        names = {'arp_renderer', 'arp_resource', 'arp_sprite_resources', 'arp_ui_font',
                 'arp_ui_render_resources', 'arp_ui_runtime', 'arp_audio_runtime', 'arp_audio',
                 'arp_3d', 'arp_2d'}
        modules = {name: self.modules[name] for name in names}
        writer = CmakeWriter(modules, 'unused', 'release', 'win', 'vulkan',
                             'gcc', 'g++', 'ninja', '', '')
        writer._emit_engine_modules()
        with TemporaryDirectory(prefix='arp-renderer-generator-') as directory:
            source = Path(directory)
            text = 'cmake_minimum_required(VERSION 3.24)\nproject(RendererGenerator LANGUAGES CXX)\n'
            text += 'set(CMAKE_CXX_STANDARD 17)\n'
            external = set().union(*(set(m.deps) | set(getattr(m, 'private_deps', ()))
                                     for m in modules.values())) - names
            external -= {'arp_render_world_contracts', 'arp_render_spatial',
                         'arp_cloud_value_contracts', 'arp_fog_value_contracts'}
            for name in sorted(external | {'arp_core'}):
                text += f'add_library({name} INTERFACE)\n'
            text += '\n'.join(writer.lines).replace('src/', (ROOT / 'src').as_posix() + '/')
            text += f'\ninclude("{ROOT.as_posix()}/cmake/ArpRenderWorldContracts.cmake")\n'
            text += 'arp_add_render_world_contracts()\n'
            for name in sorted(names):
                text += f'get_target_property(links {name} LINK_LIBRARIES)\n'
                text += f'file(APPEND "${{CMAKE_BINARY_DIR}}/graph.txt" "{name}\t${{links}}\n")\n'
            (source / 'CMakeLists.txt').write_text(text, encoding='utf-8')
            command = ['cmake', '-S', str(source), '-B', str(source / 'build'), '-G', 'Ninja']
            if sys.platform == 'win32':
                command += ['-DCMAKE_CXX_COMPILER=C:/mingw64/bin/g++.exe',
                            '-DCMAKE_MAKE_PROGRAM=C:/mingw64/bin/ninja.exe']
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            rows = {line.split('\t')[0]: set(line.split('\t')[1].split(';'))
                    for line in (source / 'build/graph.txt').read_text().splitlines()}
            from rhi_build_dependency_tests import renderer_dependency_violations, reachable as graph_reachable
            self.assertFalse(renderer_dependency_violations(rows))
            self.assertIn('arp_audio_runtime', graph_reachable(rows, 'arp_resource'))
            self.assertIn('arp_ui_render_resources', rows['arp_renderer'])

    def test_presentation_source_adapters_do_not_enter_gpu_or_lower_domains(self):
        owners = {
            'src/ui/presentation/ui_startup_bundle_resource.cpp': 'arp_ui_presentation_resources',
            'src/3d/terrain/integration/terrain_scene_binding.cpp': 'arp_terrain_scene_runtime',
            'src/3d/terrain/integration/scene_terrain_preparation.cpp': 'arp_terrain_scene_runtime',
            'src/3d/terrain/integration/terrain_scene_session.cpp': 'arp_terrain_scene_runtime',
        }
        for source, owner in owners.items():
            self.assertEqual([name for name, module in self.modules.items()
                              if source in module.srcs], [owner], source)
        for lower in ('arp_renderer', 'arp_3d', 'arp_ui_runtime'):
            self.assertFalse(reachable(self.modules, lower) & set(owners.values()), lower)
        cmake = (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')
        for source, owner in owners.items():
            declaration = cmake.split(f'add_library({owner}', 1)[1].split(')', 1)[0]
            self.assertIn(source, declaration)
            self.assertEqual(cmake.count(source), 1)
        writer = CmakeWriter(self.modules, 'unused', 'release', 'win', 'vulkan',
                             'gcc', 'g++', 'ninja', '', '')
        writer._emit_engine_assembly()
        self.assertIn('    arp_ui_presentation_resources\n', '\n'.join(writer.lines))

    def test_one_way_contracts_semantics_runtime_graph(self):
        for name in ("arp_rhi_contracts", "arp_rhi_semantics"):
            closure = reachable(self.modules, name) - {name}
            self.assertFalse(closure & {"arp_rhi", "arp_rhi_null", "arp_rhi_conformance",
                "arp_rhi_vulkan", "arp_rhi_metal", "arp_rhi_webgpu"})
        self.assertIn("arp_rhi_contracts", reachable(self.modules, "arp_rhi_semantics"))
        self.assertIn("arp_rhi_semantics", reachable(self.modules, "arp_rhi"))
        self.assertFalse(reachable(self.modules, "arp_rhi") & {"arp_rhi_null", "arp_rhi_conformance"})
        self.assertNotIn("arp_shader", self.modules["arp_rhi"].deps)
        self.assertNotIn("arp_reflection", self.modules["arp_rhi"].deps)
        self.assertEqual(self.modules["arp_rhi"].private_deps, ["arp_shader"])

    def test_exact_source_owners_include_new_query_runtime(self):
        for name, directory in (("arp_rhi", "src/rhi/frontend"),
                ("arp_rhi_semantics", "src/rhi/semantics"),
                ("arp_rhi_null", "src/rhi/backends/null"),
                ("arp_rhi_conformance", "src/rhi/conformance")):
            expected = set(self.build._find_srcs(directory))
            self.assertTrue(expected)
            self.assertEqual(set(self.modules[name].srcs), expected)
        self.assertIn("src/rhi/frontend/query/query_observation.cpp", self.modules["arp_rhi"].srcs)
        sources = [source for name, module in self.modules.items()
                   if name.startswith("arp_rhi") and module.type in ("library", "interface") for source in module.srcs]
        self.assertEqual(len(sources), len(set(sources)))

    def test_production_dependencies_exclude_conformance_and_implicit_null(self):
        for name in ("arp_rhi_null", "arp_rhi_vulkan", "arp_rhi_metal", "arp_rhi_webgpu"):
            self.assertIn("arp_rhi", reachable(self.modules, name))
            self.assertNotIn("arp_rhi_conformance", reachable(self.modules, name))
            self.assertFalse(reachable(self.modules, name)
                             & {"arp_render_graph", "arp_renderer", "arp_platform"})
        self.assertFalse(reachable(self.modules, "arp_render_graph")
                         & {"arp_rhi_null", "arp_rhi_conformance"})
        self.assertFalse(reachable(self.modules, "arp_renderer")
                         & {"arp_rhi_null", "arp_rhi_conformance"})
        order = topo_sort(self.modules, set(self.modules))
        for name in ("arp_rhi_vulkan", "arp_rhi_metal", "arp_rhi_webgpu"):
            self.assertLess(order.index("arp_rhi"), order.index(name))

    def test_null_hidden_frame_fixture_has_test_only_source_and_links(self):
        fixture = "arp_test_null_hidden_frame"
        self.assertEqual(self.modules[fixture].srcs,
                         ["tests/fixtures/null_hidden_frame_fixture.cpp"])
        self.assertEqual(self.modules[fixture].deps, ["arp_rhi"])
        for name in ("arp_rhi", "arp_rhi_null", "arp_renderer", "arp_render_graph", "arp_platform"):
            self.assertNotIn(fixture, reachable(self.modules, name), name)
        for name, module in self.modules.items():
            if module.type != "executable":
                continue
            if any("null_hidden_frame_fixture.h" in (ROOT / source).read_text(encoding="utf-8-sig")
                   for source in module.srcs if (ROOT / source).is_file()):
                self.assertIn(fixture, reachable(self.modules, name), name)

    def test_graph_recording_fixture_is_not_an_engine_module(self):
        fixture = "arp_test_frame_graph_execution"
        self.assertEqual(self.modules[fixture].srcs,
                         ["tests/fixtures/frame_graph_rhi_execution_fixture.cpp"])
        self.assertEqual(self.modules[fixture].deps, ["arp_render_graph"])
        self.assertIn(fixture, reachable(self.modules, "arp_render_graph_rhi_execution_tests"))
        for name in ("arp_render_graph", "arp_renderer", "arp_platform"):
            self.assertNotIn(fixture, reachable(self.modules, name), name)

    def test_emitted_interface_and_target_graph_configure(self):
        names = {name for name in self.modules if name in {"arp_rhi_contracts",
            "arp_rhi_semantics", "arp_rhi", "arp_rhi_null", "arp_rhi_conformance",
            "arp_rhi_vulkan", "arp_rhi_metal", "arp_rhi_webgpu"}}
        modules = {name: self.modules[name] for name in names}
        writer = CmakeWriter(modules, "unused", "debug", "win", "vulkan", "gcc", "g++", "ninja", "", "")
        writer._emit_engine_modules()
        emitted = "\n".join(writer.lines)
        self.assertIn("add_library(arp_rhi_contracts INTERFACE)", emitted)
        self.assertIn("target_link_libraries(arp_rhi_contracts INTERFACE arp_core arp_fkyaml_headers)", emitted)
        # Actual declarations are configured in isolation; no GPU or source build.
        with TemporaryDirectory(prefix="arp-rhi-generator-") as directory:
            source = Path(directory)
            text = "cmake_minimum_required(VERSION 3.24)\nproject(RhiGenerator LANGUAGES CXX)\n"
            text += "set(CMAKE_CXX_STANDARD 17)\n"
            for external in ("arp_core", "arp_shader", "arp_fkyaml_headers"):
                text += f"add_library({external} INTERFACE)\n"
            for relative in self.build._find_srcs("src/rhi"):
                emitted = emitted.replace(relative, (ROOT / relative).as_posix())
            text += emitted
            for name in sorted(names):
                text += f'\nget_target_property(kind {name} TYPE)\n'
                text += f'get_target_property(links {name} LINK_LIBRARIES)\n'
                text += f'get_target_property(interface_links {name} INTERFACE_LINK_LIBRARIES)\n'
                text += f'file(APPEND "${{CMAKE_BINARY_DIR}}/graph.txt" "{name}\t${{kind}}\t${{links}}\t${{interface_links}}\n")\n'
            (source / "CMakeLists.txt").write_text(text, encoding="utf-8")
            command = ["cmake", "-S", str(source), "-B", str(source / "build"), "-G", "Ninja"]
            if sys.platform == "win32":
                command += ["-DCMAKE_CXX_COMPILER=C:/mingw64/bin/g++.exe", "-DCMAKE_MAKE_PROGRAM=C:/mingw64/bin/ninja.exe"]
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            rows = dict((line.split("\t", 1)[0], line.split("\t")[1:])
                for line in (source / "build/graph.txt").read_text().splitlines())
            self.assertEqual(rows["arp_rhi_contracts"][0], "INTERFACE_LIBRARY")
            self.assertIn("arp_rhi_semantics", rows["arp_rhi"][1])
            self.assertNotIn("arp_rhi_null", rows["arp_rhi"][1])
            self.assertNotIn("arp_rhi;", rows["arp_rhi_semantics"][1])
            # Private archive dependencies remain linkable without propagating
            # shader compile usage or the reflection runtime to consumers.
            runtime_interface = rows["arp_rhi"][2].split(";")
            self.assertIn("$<LINK_ONLY:arp_shader>", runtime_interface)
            self.assertNotIn("arp_shader", runtime_interface)
            self.assertNotIn("arp_reflection", runtime_interface)

    def test_gui_browser_validation_is_registered_in_generated_projects(self):
        writer = CmakeWriter(self.modules, "unused", "debug", "web", "webgpu",
                             "emcc", "em++", "ninja", "", "")
        with TemporaryDirectory(prefix="arp-gui-generator-") as directory:
            output = Path(directory) / "CMakeLists.txt"
            writer.generate(str(output))
            emitted = output.read_text(encoding="utf-8")
        self.assertIn("include(cmake/ArpNativeGuiShaderSourceValidation.cmake)", emitted)


if __name__ == "__main__":
    unittest.main()
