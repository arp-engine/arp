"""An explicit retry policy may repeat only a crashed native compiler command."""
import importlib.util
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
spec = importlib.util.spec_from_file_location("compile_shaders", ROOT / "scripts/compile_shaders.py")
compiler = importlib.util.module_from_spec(spec)
spec.loader.exec_module(compiler)


class CompilerCrashRetryTests(unittest.TestCase):
    def run_compiler(self):
        return compiler.run_slangc("slangc", "source.slang", "spirv", "spirv_1_5",
                                   ["computeMain"], "output.spv")

    def test_default_crash_fails_without_retry(self):
        with patch.dict(compiler.os.environ, {"ARP_SHADER_COMPILER_CRASH_RETRIES": "0"}), \
                patch.object(compiler.subprocess, "run", return_value=subprocess.CompletedProcess(
                    [], 0xC0000005, "", "")) as run:
            with self.assertRaises(SystemExit) as error:
                self.run_compiler()
            self.assertEqual(error.exception.code, 0xC0000005)
            self.assertEqual(run.call_count, 1)

    def test_explicit_crash_retry_keeps_command_and_options(self):
        with patch.dict(compiler.os.environ, {"ARP_SHADER_COMPILER_CRASH_RETRIES": "1"}), \
                patch.object(compiler.subprocess, "run", side_effect=[
                    subprocess.CompletedProcess([], 0xC0000005, "crash output", "native crash"),
                    subprocess.CompletedProcess([], 0, "", "")]) as run:
            self.assertTrue(self.run_compiler())
            self.assertEqual(run.call_count, 2)
            self.assertEqual(run.call_args_list[0], run.call_args_list[1])

    def test_retry_exhaustion_fails_closed(self):
        with patch.dict(compiler.os.environ, {"ARP_SHADER_COMPILER_CRASH_RETRIES": "2"}), \
                patch.object(compiler.subprocess, "run", return_value=subprocess.CompletedProcess(
                    [], -1073741819, "", "")) as run:
            with self.assertRaises(SystemExit):
                self.run_compiler()
            self.assertEqual(run.call_count, 3)

    def test_ordinary_compiler_errors_are_not_retried(self):
        with patch.dict(compiler.os.environ, {"ARP_SHADER_COMPILER_CRASH_RETRIES": "2"}), \
                patch.object(compiler.subprocess, "run", return_value=subprocess.CompletedProcess(
                    [], 1, "", "error[E30000]: invalid source")) as run:
            with self.assertRaises(SystemExit):
                self.run_compiler()
            self.assertEqual(run.call_count, 1)

    def test_invalid_policy_is_rejected_before_invocation(self):
        with patch.dict(compiler.os.environ, {"ARP_SHADER_COMPILER_CRASH_RETRIES": "3"}), \
                patch.object(compiler.subprocess, "run") as run:
            with self.assertRaisesRegex(RuntimeError, "SHADER-COMPILER-CRASH-RETRY-POLICY"):
                self.run_compiler()
            run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
