"""Domain c0 storage slots, Vulkan descriptor ranges and the host's driver table.

Synthetic reflection only; no game files or translator binaries required.
"""
import ast
import re
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
TOOLS = REPO / 'dm/gfx/tools'
sys.path.insert(0, str(TOOLS))
import dmsh_abi as abi
import vk_android_delta as delta


def helpers():
    # The build is a script; execute its actual slot resolver and placement rules.
    path = TOOLS / 'vk_android_build.py'
    tree = ast.parse(path.read_text(encoding='utf-8'))
    tables = {'STAGE', 'BIND_RANGE', 'SSBO', 'SLOT_KINDS', 'KIND_TBUF_UBO'}
    functions = {'storage_slots', 'place', 'm_atomic', 'm_writes'}
    nodes = [n for n in tree.body if
             (isinstance(n, ast.Assign) and any(getattr(t, 'id', None) in tables for t in n.targets)) or
             (isinstance(n, ast.FunctionDef) and n.name in functions)]
    ns = {'abi': abi, 'VK': delta.vk_values(), 're': re}
    exec(compile(ast.Module(body=nodes, type_ignores=[]), str(path), 'exec'), ns)
    return ns


def resolve(stage, offsets, bank=0):
    h = helpers()
    binds = [dict(kind=abi.KIND_SBUF, index=i, tbind=i + 8, id=i + 1,
                  flags=0, reg=None) for i in range(len(offsets))]
    res = {'sbufs': [dict(binding=i + 8, cb_slot=bank, cb_offset=off // 4, flags=0)
                     for i, off in enumerate(offsets)]}
    h['storage_slots'](stage, binds, res)
    placed = {}
    class Module:
        def set_binding(self, vid, desc_set, binding): placed[vid] = (desc_set, binding)
    h['place'](stage, binds, Module())
    return binds, placed, h['VK']


class TessStorage(unittest.TestCase):
    def test_domain_slots_and_descriptor_range(self):
        self.assertEqual(abi.C0_SSBO_DS, 0x310)
        binds, placed, vk = resolve('ds', [0x310, 0x320, 0x330, 0x340])
        self.assertEqual([b['reg'] for b in binds], [0, 1, 2, 3])
        self.assertFalse(any(b['flags'] & vk['BF_NOSLOT'] for b in binds))
        self.assertEqual(list(placed.values()), [(vk['SET_DRAW'], vk['STAGE_TES'] * vk['STAGE_BINDINGS'] + i) for i in range(4)])

    def test_slot_boundaries(self):
        base = abi.C0_SSBO_DS
        binds, _, vk = resolve('ds', [base - 4, base + 4, base + 15 * abi.C0_ROW, base + 16 * abi.C0_ROW])
        self.assertEqual([b['reg'] for b in binds], [None, None, 15, None])
        self.assertEqual([bool(b['flags'] & vk['BF_NOSLOT']) for b in binds], [True, True, False, True])

    def test_hull_base_is_unmeasured(self):
        binds, _, vk = resolve('hs', [abi.C0_SSBO_DS])
        self.assertIsNone(binds[0]['reg'])
        self.assertTrue(binds[0]['flags'] & vk['BF_NOSLOT'])

    def test_other_stages_keep_their_tables(self):
        h = helpers()
        for stage in ('vs', 'cs', 'gs', 'ps', 'ts', 'ms'):
            with self.subTest(stage=stage):
                binds, placed, vk = resolve(stage, [getattr(abi, 'C0_SSBO_' + stage.upper())])
                self.assertEqual(binds[0]['reg'], 0)
                self.assertFalse(binds[0]['flags'] & vk['BF_NOSLOT'])
                self.assertEqual(placed[1][1], h['BIND_RANGE'][stage] * vk['STAGE_BINDINGS'])
        self.assertEqual((h['STAGE']['ts'], h['STAGE']['ms']), (6, 7))

    def test_domain_uniform_pointer_is_not_a_compute_driver_slot(self):
        binds, _, vk = resolve('ds', [0x20], bank=3)
        self.assertEqual((binds[0]['kind'], binds[0]['reg'], binds[0]['off']), (abi.KIND_SBUF_UBO, 0, 0x20))
        self.assertFalse(binds[0]['flags'] & vk['BF_NOSLOT'])
        binds, _, _ = resolve('ds', [abi.C0_CS_UBO])
        self.assertIsNone(binds[0]['reg'])
        binds, _, _ = resolve('cs', [abi.C0_CS_UBO])
        self.assertEqual((binds[0]['kind'], binds[0]['reg']), (abi.KIND_UBO_PTR, 0))


if __name__ == '__main__':
    unittest.main()
