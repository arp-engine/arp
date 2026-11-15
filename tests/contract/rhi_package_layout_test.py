"""RHI packages express architectural boundaries, not tiny domain folders."""
from pathlib import Path
import re
import unittest
from graphlib import TopologicalSorter
from tempfile import TemporaryDirectory


def has_files(directory):
    return any(path.is_file() for path in directory.rglob("*"))


COMPATIBILITY_HEADERS = {
    "fallback_plan.h": "rhi/frontend/device/fallback_planner.h",
    "push_constant_validation.h": "rhi/frontend/model/command_recording_state.h",
    "webgl_execution_telemetry.h": "rhi/frontend/diagnostics/webgl_execution_telemetry.h",
    "webgpu_runtime_telemetry.h": "rhi/frontend/diagnostics/webgpu_runtime_telemetry.h",
}


def frontend_dispatch(source):
    return re.search(r"case\s+(?:rhi::)?Backend::|\bbackend(?:\(\))?\s*[!=]=\s*(?:rhi::)?Backend::", source)


def quoted_header_closure(source_root, entry):
    pending, seen = [entry], set()
    while pending:
        path = pending.pop().resolve()
        if path in seen:
            continue
        seen.add(path)
        source = path.read_text(encoding="utf-8-sig")
        clean = re.sub(r"//[^\n]*|/\*.*?\*/", "", source, flags=re.S)
        yield path, clean
        for name in re.findall(r'^\s*#\s*include\s+"([^"\n]+)"', clean, re.M):
            dependency = source_root / name
            if not dependency.is_file():
                dependency = path.parent / name
            if dependency.is_file() and dependency.suffix in (".h", ".hpp", ".inl", ".cpp"):
                pending.append(dependency)


class RhiPackageLayoutTest(unittest.TestCase):
    ROOT = Path(__file__).resolve().parents[2]

    def test_resource_headers_do_not_include_allocation_accounting_implementation(self):
        source_root = self.ROOT / "src"
        entry = source_root / "rhi/gpu_resources.h"
        closure = {path.relative_to(source_root).as_posix()
                   for path, _ in quoted_header_closure(source_root, entry)}
        self.assertNotIn("rhi/frontend/memory/allocation_lifetime.h", closure)

    def test_prototype_capability_probe_belongs_to_device_publication(self):
        backend = self.ROOT / "src/rhi/backends/webgpu"
        for name in ("webgpu_backend_commands.cpp", "webgpu_native_commands.cpp"):
            source = (backend / name).read_text(encoding="utf-8-sig")
            self.assertNotIn("webGpuNativePrototypeBatchCapabilities(", source, name)
            self.assertNotIn("webGpuNativeOwnedGraphicsBatchCapabilities(", source, name)

    def test_packages_have_explicit_responsibility_and_backend_roots(self):
        rhi = self.ROOT / "src/rhi"
        self.assertEqual({p.name for p in rhi.iterdir() if p.is_dir() and has_files(p)},
                         {"frontend", "semantics", "backends", "conformance"})
        packages = {
            "frontend": {"model", "device", "resource", "memory", "descriptor", "pipeline",
                         "command", "transfer", "submission", "frame", "bindless", "query", "diagnostics"},
            "semantics": {"device", "resource", "memory", "descriptor", "pipeline", "command",
                          "transfer", "submission", "frame", "bindless", "query"},
            "conformance": {"fixtures", "workloads"},
        }
        for name, allowed in packages.items():
            actual = {p.name for p in (rhi / name).iterdir() if p.is_dir()}
            self.assertLessEqual(actual, allowed, name)
        self.assertEqual({p.name for p in (rhi / "backends").iterdir() if p.is_dir()},
                         {"null", "vulkan", "metal", "webgpu", "webgl"})
        for backend in (rhi / "backends").iterdir():
            self.assertFalse(any(p.is_dir() for p in backend.iterdir()), backend.name)

    def test_semantics_does_not_own_runtime_objects_or_include_native_headers(self):
        for path in (self.ROOT / "src/rhi/semantics").rglob("*"):
            if path.suffix not in (".h", ".cpp", ".inl"):
                continue
            source = path.read_text(encoding="utf-8-sig")
            source = re.sub(r"//[^\n]*|/\*.*?\*/", "", source, flags=re.S)
            self.assertIsNone(re.search(r"core::(?:makeUnique|makeShared)|std::shared_ptr|QuotaBoundSharedObjectIdentity", source), str(path))
            self.assertIsNone(re.search(r'#include\s+[<"](?:rhi/backends/|renderer/|platform/|vulkan/|Metal/|webgpu/)', source), str(path))
            self.assertIsNone(re.search(r'\b(?:class|struct)\s+(?:EngineFallbackPlanner|PushConstantConsumptionState|WebGlExecutionTelemetry|WebGpuRuntimeTelemetryCollector)\s*(?:final\s*)?\{', source), str(path))
            for legacy in COMPATIBILITY_HEADERS:
                self.assertNotIn('"rhi/semantics/' + legacy + '"', source, str(path))

    def test_semantics_transitive_closure_excludes_runtime_ownership(self):
        rhi = self.ROOT / "src/rhi"
        for old in COMPATIBILITY_HEADERS:
            self.assertFalse((rhi / "semantics" / old).exists(), old)
        for root in (rhi / "semantics").rglob("*.h"):
            pending, seen = [root], set()
            while pending:
                path = pending.pop().resolve()
                if path in seen:
                    continue
                seen.add(path)
                source = path.read_text(encoding="utf-8-sig")
                clean = re.sub(r"//[^\n]*|/\*.*?\*/", "", source, flags=re.S)
                self.assertIsNone(re.search(r"std::(?:shared_ptr|weak_ptr)|QuotaBoundSharedObjectIdentity|core::(?:makeShared|makeUnique)", clean), f"{root} reaches {path}")
                for name in re.findall(r'^#include\s+"(rhi/[^"\n]+)"', source, re.M):
                    self.assertFalse(name.startswith(("rhi/backends/", "rhi/conformance/")), f"{root} reaches {name}")
                    pending.append(self.ROOT / "src" / name)

    def test_internal_imports_resolve_and_rhi_headers_are_acyclic(self):
        graph={}
        for path in (self.ROOT / "src/rhi").rglob("*"):
            if path.suffix not in (".h", ".inl", ".cpp", ".mm"):
                continue
            source=path.read_text(encoding="utf-8-sig")
            dependencies=[]
            for name in re.findall(r'^#include\s+"([^"\n]+)"',source,re.M):
                if name == "bindless_zero_base_identity.h":
                    cmake=(self.ROOT / "CMakeLists.txt").read_text(encoding="utf-8-sig")
                    self.assertIn("generated/rhi/bindless_zero_base_identity.h",cmake)
                    continue
                if name == "vulkan_dispatch_entries.inc":
                    self.assertEqual(path.relative_to(self.ROOT).as_posix(),
                                     "src/rhi/backends/vulkan/vulkan_runtime.cpp")
                    cmake = (self.ROOT / "CMakeLists.txt").read_text(encoding="utf-8-sig")
                    self.assertIn('generated/volk/vulkan_dispatch_entries.inc', cmake)
                    self.assertIn('scripts/generate_volk_dispatch.py', cmake)
                    self.assertIn('COMMAND_ERROR_IS_FATAL ANY', cmake)
                    self.assertIn('PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/volk"', cmake)
                    generator = self.ROOT / "scripts/generate_volk_dispatch.py"
                    self.assertTrue(generator.is_file())
                    continue
                if name == "metal_dispatch_probe_pin.h":
                    cmake = (self.ROOT / "cmake/ArpMetalDispatchProbe.cmake").read_text(encoding="utf-8-sig")
                    self.assertIn("generated/metal-dispatch/metal_dispatch_probe_pin.h", cmake)
                    self.assertIn("add_dependencies(arp_rhi_metal arp_compute_dispatch_probe_pin)", cmake)
                    continue
                if name.startswith("rhi/"):
                    dependency=self.ROOT / "src" / name
                elif (self.ROOT / "src" / name).is_file():
                    dependency=self.ROOT / "src" / name
                else:
                    dependency=path.parent / name
                if "rhi" not in dependency.parts:
                    continue
                self.assertTrue(dependency.is_file(), f"{path}: {name}")
                if dependency.suffix in (".h", ".inl"):
                    dependencies.append(dependency.resolve())
            if path.suffix in (".h", ".inl"):
                graph[path.resolve()]=dependencies
        # Core/Shader value headers do not import RHI; direct RHI cycles are forbidden.
        list(TopologicalSorter(graph).static_order())

    def test_frontend_does_not_define_backend_dispatch_tables(self):
        for path in (self.ROOT / "src/rhi/frontend").rglob("*"):
            if path.suffix not in (".h", ".cpp", ".inl"):
                continue
            source = path.read_text(encoding="utf-8-sig")
            self.assertIsNone(frontend_dispatch(source), str(path))
            self.assertIsNone(re.search(r'#include\s+"rhi/backends/', source), str(path))

    def test_boundary_guards_reject_counterexamples(self):
        self.assertIsNotNone(frontend_dispatch("switch (backend) { case Backend::Null: break; }"))
        self.assertIsNotNone(frontend_dispatch("if (backend() != Backend::WebGPU) return;"))
        self.assertIsNone(frontend_dispatch("return lowering(backend);"))

    def test_accounting_and_reuse_do_not_depend_on_renderer_privilege(self):
        for path in (self.ROOT / "src/rhi").rglob("*.h"):
            source = path.read_text(encoding="utf-8-sig")
            self.assertIsNone(re.search(r"friend\s+class\s+(?:arp::)?render_graph::", source), str(path))
            self.assertNotIn("namespace arp::render_graph", source, str(path))
        graph = self.ROOT / "src/renderer/render_graph"
        for name in ("frame_graph_resource_pool.cpp", "frame_graph_ordered_execution.cpp",
                     "frame_graph_uniform_ring_buffer.cpp"):
            source = (graph / name).read_text(encoding="utf-8-sig")
            self.assertNotIn("payload_->reuseDiagnostic", source, name)
        source = (graph / "frame_graph_resource_pool.cpp").read_text(encoding="utf-8-sig")
        self.assertNotIn("receipt->pool_", source)

    def test_public_pipeline_has_no_concrete_backend_authority(self):
        source = (self.ROOT / "src/rhi/gpu_pipeline.h").read_text(encoding="utf-8-sig")
        self.assertIsNone(re.search(r"\brhi_(?:metal|vulkan|webgpu|webgl)::", source))
        self.assertNotIn("pipeline_issuers.h", source)
        issuer = (self.ROOT / "src/rhi/frontend/pipeline/pipeline_issuers.h").read_text(encoding="utf-8-sig")
        for forbidden in ("public:", "originalRegistry_", "originalLifetime_", "nativePayload", "reinterpret_cast"):
            self.assertNotIn(forbidden, issuer)

    def test_device_does_not_define_workload_specific_factories(self):
        source = (self.ROOT / "src/rhi/gpu_device.h").read_text(encoding="utf-8-sig")
        self.assertNotRegex(source, r"\bcreateConformance\w*\s*\(")
        self.assertNotRegex(source, r"\b(?:ConformanceClearWorkload|ConformanceSampledWorkload|ConformanceStorageMrtWorkload)\b")

    def test_production_graph_and_backend_sources_do_not_own_conformance(self):
        for directory in ("src/renderer/render_graph", "src/rhi/backends"):
            for path in (self.ROOT / directory).rglob("*"):
                if path.suffix not in (".h", ".cpp", ".mm", ".inl"):
                    continue
                source = path.read_text(encoding="utf-8-sig")
                self.assertNotRegex(source, r'#include\s+"rhi/conformance/', str(path))
                self.assertNotRegex(source, r"\b(?:executeConformance|beginConformance|conformanceRun)\s*\(", str(path))

    def test_conformance_has_no_test_only_execution_or_sealed_output_protocol(self):
        root = self.ROOT / "src/rhi"
        for name in ("clear_execution.h", "sampled_execution.h", "storage_mrt_execution.h",
                     "original_output.h"):
            self.assertFalse((root / "conformance" / name).exists(), name)
        for path in root.rglob("*"):
            if path.suffix not in (".h", ".cpp", ".mm", ".inl"):
                continue
            source = path.read_text(encoding="utf-8-sig")
            clean = re.sub(r"//[^\n]*|/\*.*?\*/", "", source, flags=re.S)
            self.assertNotRegex(clean, r"\b(?:OriginalConformanceRun|OriginalConformanceAudit|"
                                r"createConformance(?:Clear|Sampled|StorageMrt)Execution)\b", str(path))

    def test_negative_probe_definitions_belong_to_the_test_companion(self):
        production = (self.ROOT / "src/rhi/backends/webgpu/webgpu_native_command_preparation.cpp").read_text(encoding="utf-8-sig")
        companion = (self.ROOT / "tests/integration/webgpu_post_suppression_command_preparation.cpp").read_text(encoding="utf-8-sig")
        self.assertNotRegex(production, r"namespace\s+arp::test\s*\{")
        self.assertNotRegex(production, r"WebGpuPostSuppressionFailureProbeFixture::(?:arm|inspect)\s*\(")
        self.assertIn("namespace arp::test {", companion)
        self.assertIn("WebGpuPostSuppressionFailureProbeFixture::arm(", companion)
        self.assertIn("WebGpuPostSuppressionFailureProbeFixture::inspect(", companion)
        self.assertIn('#error "Instrumented command preparation must never be a default build input"', companion)

    def test_custody_lifetime_observers_belong_to_existing_test_fixtures(self):
        for header, fixture, removed in (
            ("webgpu_canonical_callback_custody.h", "webgpu_canonical_readback_joins_fixture.h", "originalStateForInspection"),
            ("webgpu_original_typed_callback_custody.h", "original_typed_callback_custody_fixture.h", "stateForInspection"),
        ):
            production = (self.ROOT / "src/rhi/backends/webgpu" / header).read_text(encoding="utf-8-sig")
            test = (self.ROOT / "tests/fixtures" / fixture).read_text(encoding="utf-8-sig")
            self.assertNotIn(removed, production)
            self.assertNotIn(removed, test)
            self.assertIn("std::weak_ptr<const void>", test)
            self.assertIn("->state_", test)

    def test_public_header_closure_excludes_backend_conformance_and_private_implementations(self):
        source_root = self.ROOT / "src"
        roots = sorted((source_root / "rhi").glob("gpu_*.h"))
        self.assertTrue(roots)
        roots.append(source_root / "rhi/frontend/command/ordered_graphics_execution.h")
        private = {"gpu_device.cpp", "device_runtime.h", "pipeline_issuers.h",
                   "pipeline_creation_authority.h", "shader_compiler.h", "resource_leases.h",
                   "completed_depth_texture_source.h",
                   "compute_dispatch_domain_issuer.h", "compute_dispatch_validation_domain.h",
                   "compute_dispatch_validation_session.h",
                   "pipeline_synchronous_compute_creation.h", "pipeline_synchronous_graphics_creation.h",
                   "pipeline_creation_validation.h", "pipeline_shader_interface_validation.h",
                   "descriptor_buffer_write_validation.h", "descriptor_buffer_declaration_validation.h",
                   "descriptor_general_write_validation.h", "descriptor_set_validation.h"}
        backend_type = r"\b(?:rhi_metal|rhi_vulkan|rhi_webgpu|webgl)::|namespace\s+arp::rhi_(?:metal|vulkan|webgpu)|namespace\s+arp::rhi::webgl"
        for root in roots:
            for path, source in quoted_header_closure(source_root, root):
                relative = path.relative_to(source_root).as_posix()
                self.assertFalse(relative.startswith(("rhi/backends/", "rhi/conformance/")),
                                 f"{root.name} reaches {relative}")
                self.assertNotIn(path.name, private, f"{root.name} reaches {relative}")
                self.assertNotIn(path.suffix, (".inl", ".cpp"), f"{root.name} reaches {relative}")
                self.assertNotRegex(source, backend_type, f"{root.name} exposes a backend type in {relative}")

    def test_public_closure_guard_follows_indirect_and_relative_includes(self):
        with TemporaryDirectory(prefix="arp-rhi-include-") as directory:
            root = Path(directory).resolve()
            (root / "nested").mkdir()
            (root / "gpu.h").write_text('#include "nested/bridge.h"\n', encoding="utf-8")
            (root / "nested/bridge.h").write_text('#include "payload.h"\n', encoding="utf-8")
            (root / "nested/payload.h").write_text('// #include "missing.h"\n', encoding="utf-8")
            closure = {path.relative_to(root).as_posix()
                       for path, _ in quoted_header_closure(root, root / "gpu.h")}
            self.assertEqual(closure, {"gpu.h", "nested/bridge.h", "nested/payload.h"})

    def test_public_facades_do_not_include_private_device_or_pipeline_implementations(self):
        forbidden = {"gpu_device.cpp", "device_runtime.h", "resource_factory.h",
                     "pipeline_issuers.h", "pipeline_creation_authority.h", "shader_compiler.h", "resource_leases.h", "completed_depth_texture_source.h", "pipeline_definition_identity.h",
                     "pipeline_state_copy.h", "pipeline_graphics_input.h",
                     "pipeline_single_entry_input.h", "compute_dispatch_validation_preparation.h",
                     "compute_dispatch_validation_domain.h", "compute_dispatch_validation_session.h",
                   "pipeline_synchronous_compute_creation.h", "pipeline_synchronous_graphics_creation.h",
                   "pipeline_creation_validation.h", "pipeline_shader_interface_validation.h",
                   "descriptor_buffer_write_validation.h", "descriptor_buffer_declaration_validation.h",
                   "descriptor_general_write_validation.h", "descriptor_set_validation.h"}
        for root in (self.ROOT / "src/rhi/gpu_device.h", self.ROOT / "src/rhi/gpu_pipeline.h"):
            pending, seen = [root], set()
            while pending:
                path = pending.pop().resolve()
                if path in seen:
                    continue
                seen.add(path)
                self.assertNotIn(path.name, forbidden, f"{root} reaches {path}")
                self.assertNotEqual(path.suffix, ".inl", f"{root} reaches {path}")
                source = path.read_text(encoding="utf-8-sig")
                for name in re.findall(r'^#include\s+"(rhi/[^"\n]+)"', source, re.M):
                    pending.append(self.ROOT / "src" / name)

    def test_semantics_leaf_dependencies(self):
        semantics = self.ROOT / "src/rhi/semantics"
        graph = {}
        for path in (self.ROOT / "src/rhi").rglob("*.h"):
            source = path.read_text(encoding="utf-8-sig")
            graph[path.resolve()] = [(self.ROOT / "src" / name).resolve()
                                     for name in re.findall(r'#include\s+"(rhi/[^"]+)"', source)]
        for name, forbidden in {
            "subpass_input_lowering.h": {"gpu_pipeline.h", "gpu_commands.h", "gpu_device.h"},
            "bindless_scene_raster.h": {"gpu_pipeline.h", "gpu_commands.h", "gpu_device.h"},
            "opaque_depth_graphics.h": {"gpu_pipeline.h", "gpu_commands.h", "gpu_device.h"},
            "attachment_content.h": {"gpu_commands.h", "gpu_device.h"},
            "compute_dispatch_recording.h": {"gpu_commands.h", "gpu_device.h"},
            "metal_vertex_stream_lowering.h": {"gpu_pipeline.h", "gpu_device.h"},
            "bindless_workload_resources.h": {"gpu_descriptors.h", "gpu_resources.h", "gpu_device.h"},
            "bindless_completed_image_lowering.h": {"gpu_bindless.h", "gpu_commands.h", "gpu_device.h"},
            "bindless_storage_image_lowering.h": {"gpu_bindless.h", "gpu_descriptors.h", "gpu_device.h"},
            "native_pipeline_state_lowering.h": {"gpu_pipeline.h", "gpu_descriptors.h", "gpu_resources.h", "gpu_device.h"},
            "bindless_original_execution_lowering.h": {"gpu_bindless.h", "gpu_commands.h", "gpu_device.h"},
            "bindless_pipeline_interface.h": {"gpu_bindless.h", "gpu_descriptors.h", "gpu_commands.h", "gpu_device.h"},
            "native_command_lowering.h": {"gpu_descriptors.h", "gpu_resources.h", "gpu_device.h"},
            "viewport_scissor_validation.h": {"gpu_pipeline.h", "gpu_descriptors.h", "gpu_resources.h", "gpu_device.h"},
            "webgl_pipeline_creation.h": {"command_draw_validation.h", "gpu_pipeline.h", "gpu_commands.h", "gpu_device.h"},
            "frame_graph_retirement_budget.h": {"resource_cache_accounting.h"},
            "command_lowering.h": {"descriptor_buffer_write_validation.h", "descriptor_validation.h",
                                   "gpu_commands.h", "gpu_pipeline.h", "gpu_resources.h"},
            "push_constant_validation_values.h": {"gpu_descriptors.h", "gpu_pipeline.h", "gpu_resources.h",
                                                  "command_push_constant_binding.h"},
        }.items():
            pending = [semantics / name]
            seen = set()
            while pending:
                path = pending.pop().resolve()
                if path in seen:
                    continue
                seen.add(path)
                self.assertNotIn(path.name, forbidden, f"{name} reaches {path}")
                pending.extend(graph.get(path, []))

    def test_value_models_do_not_transitively_include_runtime_or_backend_headers(self):
        rhi = self.ROOT / "src/rhi"
        forbidden = {"gpu_device.h", "gpu_resources.h", "gpu_descriptors.h", "gpu_pipeline.h",
                     "gpu_commands.h", "gpu_swapchain.h", "gpu_bindless.h",
                     "page_slice_allocator.h", "completion_page_slice_allocator.h",
                     "recorded_staging_upload.h"}
        for root in (rhi / "frontend/model").glob("*.h"):
            pending, seen = [root], set()
            while pending:
                path = pending.pop().resolve()
                if path in seen:
                    continue
                seen.add(path)
                self.assertNotIn(path.name, forbidden, f"{root} reaches {path}")
                source = path.read_text(encoding="utf-8-sig")
                for name in re.findall(r'^#include\s+"(rhi/[^"\n]+)"', source, re.M):
                    self.assertFalse(name.startswith(("rhi/backends/", "rhi/conformance/")),
                                     f"{root} reaches {name}")
                    pending.append(self.ROOT / "src" / name)


if __name__ == "__main__":
    unittest.main()
