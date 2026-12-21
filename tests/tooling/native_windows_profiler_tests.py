"""Address attribution must not silently confuse ASLR or another module."""
import importlib.util
from pathlib import Path
import unittest
from unittest.mock import Mock

spec = importlib.util.spec_from_file_location('native_profiler', Path(__file__).resolve().parents[2] /
                                              'skills/arp-performance/scripts/profile_native_windows.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class SymbolAttributionTests(unittest.TestCase):
    def test_partial_copy_requires_confirmed_exit_to_retain_last_map(self):
        sampler = module.WindowsProcessSampler
        child = Mock()
        self.assertFalse(sampler.exited_during_snapshot(child, 5, 1))
        child.wait.assert_not_called()
        self.assertTrue(sampler.exited_during_snapshot(child, 299, 1))
        child.wait.assert_called_once_with(timeout=sampler.MODULE_SCAN_SECONDS)
        child.wait.side_effect = module.subprocess.TimeoutExpired('host', 0.01)
        self.assertFalse(sampler.exited_during_snapshot(child, 299, 0.01))
        child.wait.assert_called_with(timeout=0.01)

    def test_module_loader_retry_boundary(self):
        sampler = module.WindowsProcessSampler
        self.assertTrue(sampler.retry_module_snapshot(299, image_known=False))
        self.assertFalse(sampler.retry_module_snapshot(299, image_known=True))
        for image_known in (False, True):
            self.assertTrue(sampler.retry_module_snapshot(24, image_known))
            self.assertFalse(sampler.retry_module_snapshot(5, image_known))
            self.assertFalse(sampler.retry_module_snapshot(87, image_known))

    def test_aslr_and_interior_address(self):
        symbols = module.PeSymbolTable(0x140000000, 0x10000,
                                      [(0x140002000, 'second'), (0x140001000, 'first')], 'a' * 64)
        self.assertEqual(symbols.resolve(0x7FF000001100, 0x7FF000000000), 'first')
        self.assertEqual(symbols.resolve(0x7FF000002000, 0x7FF000000000), 'second')

    def test_foreign_module_and_boundaries(self):
        symbols = module.PeSymbolTable(0x140000000, 0x10000, [(0x140001000, 'first')], 'a' * 64)
        self.assertIsNone(symbols.resolve(0x7FEFFFFFFFFF, 0x7FF000000000))
        self.assertIsNone(symbols.resolve(0x7FF000010000, 0x7FF000000000))
        self.assertEqual(symbols.resolve(0x7FF000000000, 0x7FF000000000), '<before first text symbol>')

    def test_invalid_input_never_invokes_symbol_tool(self):
        with self.assertRaisesRegex(ValueError, 'ARP-PERF-PE'):
            module.PeSymbolTable.from_executable(Path(__file__), 'missing-nm')


if __name__ == '__main__':
    unittest.main()
