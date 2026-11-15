"""Keep RHI abstraction entries separate from domain implementations."""
from pathlib import Path
import unittest
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tooling"))
from cpp_source_evidence import CppSource


class RhiAbstractRootInventoryTest(unittest.TestCase):
    ROOT = Path(__file__).resolve().parents[2]
    HEADERS = {
        "gpu_common.h", "gpu_resource_types.h", "gpu_resources.h",
        "gpu_descriptors.h", "gpu_pipeline.h", "gpu_commands.h",
        "gpu_device.h", "gpu_swapchain.h", "gpu_subpass.h", "gpu_bindless.h",
        "gpu_capabilities.h", "gpu_extensions.h", "gpu_execution_status.h", "gpu_texture_format.h",
        "gpu_frame_capture.h", "gpu_lifetime.h",
        "gpu_command_sources.h", "gpu_result.h", "gpu_diagnostics.h", "gpu_completion.h",
    }

    def test_root_contains_only_public_abstraction_headers(self):
        root = self.ROOT / "src/rhi"
        self.assertEqual({p.name for p in root.iterdir() if p.is_file() and p.name != ".clang-format"}, self.HEADERS)
        for name in self.HEADERS:
            source = (root / name).read_text(encoding="utf-8-sig")
            self.assertNotRegex(source, r'#include\s+"rhi/backends/')
            self.assertNotRegex(source, r'\bclass\s+(?:BufferReadbackRangeContract|PrototypeCommandBatchContract)\b')

    def test_domain_implementations_are_colocated_with_domain_headers(self):
        public={"bindless_authorization":"gpu_bindless.h",
                "pipeline_cache":"gpu_pipeline.h", "pipeline_package_reflection":"gpu_pipeline.h",
                "descriptor_cache":"gpu_descriptors.h", "frame_validation":"gpu_swapchain.h"}
        for domain, stems in {
            "bindless": ["snapshot", "shader_package", "indirect_packet", "authorization",
                         "binding_preparation", "compute_binding", "graphics_binding", "fault_domain"],
            "pipeline": ["cache", "single_entry_input", "graphics_input", "package_reflection"],
            "descriptor": ["cache"], "frame": ["validation"],
        }.items():
            for stem in stems:
                prefix="" if domain=="semantics" else domain+"_"
                name=prefix+stem
                directory="semantics" if domain=="semantics" else "frontend/"+domain
                self.assertTrue((self.ROOT / "src/rhi" / directory / (name+".cpp")).is_file())
                header=public.get(name)
                self.assertTrue((self.ROOT / "src/rhi" / header if header else
                                 self.ROOT / "src/rhi" / directory / (name+".h")).is_file())
        # Counter/boolean validators belong to the independent conformance target.
        for name in ("frame_resource_accounting", "memory_lifetime_validation"):
            for suffix in (".h", ".cpp"):
                self.assertTrue((self.ROOT / "src/rhi/conformance" / (name+suffix)).is_file())
        for implementation, header in [("device/fallback_planner.cpp", "device/fallback_planner.h"),
                                       ("device/webgpu_runtime_profile.cpp", "../semantics/webgpu_runtime_profile.h")]:
            self.assertTrue((self.ROOT / "src/rhi/frontend" / implementation).is_file())
            self.assertTrue((self.ROOT / "src/rhi/frontend" / header).is_file())
        cmake=(self.ROOT / "CMakeLists.txt").read_text(encoding="utf-8-sig")
        self.assertNotRegex(cmake, r'(?m)^\s+src/rhi/[^/\s]+\.cpp\s*$')

    def test_device_abstraction_excludes_factory_and_lifetime_algorithm_bodies(self):
        header = (self.ROOT / "src/rhi/gpu_device.h").read_text(encoding="utf-8-sig")
        implementation = CppSource((self.ROOT / "src/rhi/frontend/device/gpu_device.cpp").read_text(encoding="utf-8-sig"))
        for token in ["core::makeShared", "CpuMemoryQuotaScope", "catch(const std::bad_alloc&)"]:
            self.assertNotIn(token, header)
            self.assertIn(token, implementation)
        # Placement guard only. Factory publication/failure behavior is tested
        # by rhi_operation_result_tests and rhi_device_runtime_tests.
        for name in ("createOrdinaryObject", "createOrdinaryResource"):
            self.assertNotIn("GpuDevice::" + name, header)
            self.assertIn("GpuDevice::" + name, implementation)
        self.assertNotIn('\n#include "rhi/frontend/device/gpu_device.cpp"', header)

    def test_pipeline_abstraction_declares_validation_but_does_not_define_algorithms(self):
        header = (self.ROOT / "src/rhi/gpu_pipeline.h").read_text(encoding="utf-8-sig")
        implementation = (self.ROOT / "src/rhi/frontend/pipeline/pipeline_validation.cpp").read_text(encoding="utf-8-sig")
        for name in ["stableShaderPackageHash", "validateShaderPackageInterface",
                     "stableRenderPipelineStateKey", "validateRenderPipelineState"]:
            self.assertRegex(header, r'ARP_API\s+[^;{}]+\b' + name + r'\s*\([^;{}]*\)\s*;')
            self.assertRegex(implementation, r'[^;{}]+\b' + name + r'\s*\([^;{}]*\)\s*\{')
        for directory in ["src/renderer", "src/platform", "src/shader", "games", "samples"]:
            for path in (self.ROOT / directory).rglob("*"):
                if path.suffix in {".h", ".cpp", ".mm", ".inl"}:
                    self.assertNotRegex(path.read_text(encoding="utf-8-sig"), r'#include\s+"rhi/frontend/(?:device/device_operations_impl\.h|pipeline/pipeline_validation\.cpp)"')


if __name__ == "__main__":
    unittest.main()
