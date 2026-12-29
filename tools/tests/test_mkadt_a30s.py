#!/usr/bin/env python3
"""Verify the A30s stage-3 CPU and RAM handoff layout."""
import importlib.util
import pathlib
import struct
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    'mkadt_a30s', ROOT / 'tools/mkadt-a30s.py')
mkadt_a30s = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mkadt_a30s)


def props(node):
    return {name: value for name, flags, value in node.props}


def child(parent, name):
    return next(node for node in parent.children if node.name == name)


class A30sStage3AdtTests(unittest.TestCase):
    def setUp(self):
        with mock.patch.object(mkadt_a30s, 'd22ap_product', return_value=None):
            self.root = mkadt_a30s.build()

    def test_xnu_memory_and_panic_log_stop_before_reserved_band(self):
        chosen = props(child(self.root, 'chosen'))
        base = struct.unpack('<Q', chosen['dram-base'])[0]
        size = struct.unpack('<Q', chosen['dram-size'])[0]
        pram = props(child(self.root, 'pram'))
        panic_base, panic_size = struct.unpack('<QQ', pram['reg'])

        self.assertEqual(base, 0xC4000000)
        self.assertEqual(size, 0x1BF00000)
        self.assertEqual(base + size, panic_base)
        self.assertEqual(panic_base + panic_size, 0xE0000000)
        self.assertFalse(any(node.name == 'reserved-memory'
                             for node in self.root.children))

    def test_xnu_boot_cpu_is_cluster_zero_a73_and_gicv2(self):
        cpu = child(child(self.root, 'cpus'), 'cpu0')
        cpu_props = props(cpu)
        self.assertIn(b'arm,cortex-a73\0', cpu_props['compatible'])
        self.assertEqual(struct.unpack('<I', cpu_props['reg'])[0], 0)
        self.assertEqual(struct.unpack('<I', cpu_props['cluster-id'])[0], 0)
        self.assertEqual(struct.unpack('<I', cpu_props['cluster-core-id'])[0], 0)

        gic = child(child(self.root, 'arm-io'), 'gic')
        gic_props = props(gic)
        self.assertIn(b'arm,gic-v2\0', gic_props['compatible'])
        self.assertEqual(struct.unpack('<4Q', gic_props['reg']),
                         (0x11302000, 0x1000, 0x11301000, 0x1000))


if __name__ == '__main__':
    unittest.main()
