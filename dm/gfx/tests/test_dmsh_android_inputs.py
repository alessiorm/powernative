"""Exercise Maxwell pixel inputs and Ampere address and reduction instructions in Android SPIR-V."""
import os
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_dmsh_maxwell_fmz import code, EXIT, PT, RZ, translate
from test_dmsh_ampere_mem import inst, EXIT as AEXIT, SURED, SUATOM


def physical_vertex_pair():
    """AL2P produces 0x8c + c4[0]. ALD and AST transfer two words across a vec4 boundary at c4[0] = 0."""
    sph = bytearray(0x80)
    struct.pack_into('<I', sph, 0, 1 | 4 << 5 | 1 << 10)
    sph[0x35] = 0xf0
    body = [(0x000fe20000000f00, 0x0100000000077a02), (0x000e300000000000, 0x00008c0007107920),
            (0x001fe20000002400, 0x000000ff10047321), (0x000fe200000024ff, 0x0000000410007322),
            (0x000fe200000004ff, 0x00007004ff007322), AEXIT]
    return bytes(sph) + b''.join(inst(*x) for x in body)


def instructions(spv):
    words = struct.unpack(f'<{len(spv) // 4}I', spv)
    at = 5
    while at < len(words):
        count = words[at] >> 16
        if not count or at + count > len(words): raise ValueError('bad SPIR-V instruction')
        yield words[at] & 65535, words[at + 1:at + count]
        at += count


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class AndroidInputs(unittest.TestCase):
    def shader(self, binary, **job):
        return list(instructions(translate(self, binary, subgroup_size=64, ssbo_align=64, gs_passthrough=False, **job)))

    def test_pixel_inputs(self):
        header = struct.pack('<20I', 5 << 10 | 2, *([0] * 17), 1, 0)
        for mode, builtin in [(1, 20), (5, 18)]:  # SampleMask, SampleId
            with self.subTest(mode=mode):
                pixld = 0xefe8000000000000 | PT << 45 | mode << 31 | PT << 16 | RZ << 8
                ops = self.shader(header + code(pixld, EXIT), stage='ps', fout={'0': 'float'})
                inputs = {args[1] for op, args in ops if op == 59 and args[2] == 1}
                self.assertTrue(any(op == 71 and args[0] in inputs and args[1:] == (11, builtin) for op, args in ops))

    def compute(self, *ops):
        return self.shader(b''.join(inst(*x) for x in (*ops, AEXIT)), arch='sm86', nvn2_cs=[0, 0, 3, 0x40, 0])

    def test_sured_order_and_eviction(self):
        for hi in (0x000fe20000100000, 0x000fe2000010a000, 0x000fe2000030e000):
            self.assertIn(234, dict(self.compute((hi, SURED[1]))))  # OpAtomicIAdd
        self.assertIn(239, dict(self.compute((0x004fe20001114000, 0x60804a000600759f))))  # OpAtomicUMax

    def test_sured_invalid_fields(self):
        for hi in (0x000fe200001ee000, 0x000fe2000010e100, 0x000fe2000410e000):
            with self.assertRaisesRegex(AssertionError, 'SURED form'):
                self.compute((hi, SURED[1]))

    def test_attribute_address(self):
        mov = (0x000fe20000000f00, 0x0100000000077a02)
        use = (SUATOM[0] | 1 << 52, 0x00000c10030c7593)
        for reg in (7, RZ):
            al2p = (0x000e300000000000, 0x0000bc0000107920 | reg << 24)
            ops = self.compute(mov, al2p, use)
            constants = {args[1] for op, args in ops if op == 43 and args[2:] == (188,)}
            self.assertTrue(any(op == (234 if reg == RZ else 128) and args[-1] in constants for op, args in ops))

    def test_physical_pair_address(self):
        ops = self.shader(physical_vertex_pair(), stage='vs', arch='sm86')
        constants = {a[1]: a[2] for op, a in ops if op == 43}
        # Both ALD and AST must address the second word four bytes past the first.
        self.assertEqual([constants.get(a[-1]) for op, a in ops if op == 130], [128, 124, 128, 124])

    def test_physical_vertex_attribute(self):
        sph = bytearray(0x80)
        struct.pack_into('<I', sph, 0, 1 | 4 << 5 | 1 << 10)
        sph[0x35] = 0xf0
        body = [(0x000fe20000000f00, 0x0100000000077a02), (0x000e300000000000, 0x0000bc0007107920),
                (0x001fe20000002000, 0x000000ff10047321), (0x000fe200000000ff, 0x00007004ff007322), AEXIT]
        ops = self.shader(bytes(sph) + b''.join(inst(*x) for x in body), stage='vs', arch='sm86')
        self.assertIn(128, dict(ops))  # OpIAdd
        self.assertTrue(any(op == 71 and args[1:] == (30, 0) for op, args in ops))  # Location 0


if __name__ == '__main__': unittest.main()
