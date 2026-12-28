"""Ampere double ALU, integer source pairs, and deferred writes through Android SPIR-V."""

import os
import struct
import unittest

from test_dmsh_ampere_alu import STORE, s2r_tid, waiting
import test_dmsh_ampere_mem as mem
from test_dmsh_maxwell_fmz import opcodes, translate


def alu(opcode, dst, src, high=0, form=1):
    return 0x000fe20000000000 | high, opcode | form << 9 | 7 << 12 | dst << 16 | src << 32


def f2f(dst, src, source_size, destination_size):
    return alu(0x110, dst, src, source_size << 20 | destination_size << 11)


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class AmpereFloat64(unittest.TestCase):
    def compute(self, operations, inputs=()):
        code = b''.join(mem.inst(*s2r_tid(r)) for r in (9, *inputs))
        code += b''.join(mem.inst(*waiting(op)) for op in (*operations, STORE))
        return translate(self, code + mem.inst(*mem.EXIT), arch='sm86', ssbo_align=64, nvn2_cs=[0, 0, 3, 0x40, 0])

    def assert_mobile_spirv(self, spv):
        words = struct.unpack(f'<{len(spv) // 4}I', spv)
        offset = 5
        while offset < len(words):
            size, opcode = words[offset] >> 16, words[offset] & 0xffff
            if opcode == 22:  # OpTypeFloat
                self.assertNotEqual(words[offset + 2], 64)
            offset += size
        self.assertIn(62, list(opcodes(spv)))  # OpStore

    def test_double_forms_lower_without_shader_float64(self):
        promote = f2f(4, 10, 2, 3)
        promote_b = f2f(6, 11, 2, 3)
        narrow = f2f(6, 4, 3, 2)
        dadd = (0x0040520000000006, 0x0000000004047229)
        dmul = (0x0040520000000000, 0x0000000604047228)
        dfma = (0x000fe20000000006, 0x000000060404722b)
        frnd = alu(0x113, 4, 4, 3 << 11 | 3 << 20)
        dsetp = (0x000fe20000f01000, 0x000000060400722a)  # DSETP.LT.AND P0, PT, R4, R6, PT
        sel_p0 = (0x000fe20000000000, 0x3f80000004067807)  # SEL R6, R4, 1.0, P0
        for op in (dadd, dmul, dfma, frnd):
            with self.subTest(op=op):
                self.assert_mobile_spirv(self.compute((promote, promote_b, op, narrow), inputs=(10, 11)))
        self.assert_mobile_spirv(self.compute((promote, promote_b, dsetp, sel_p0), inputs=(10, 11)))
        self.assert_mobile_spirv(self.compute(((0x000e620000201800, 0x0000001300127310), f2f(6, 18, 3, 2)), inputs=(19,)))

    def test_float_to_signed_integer_and_integer_to_double(self):
        promote = f2f(4, 10, 2, 3)
        convert_to_int = alu(0x111, 6, 4, 1 << 8 | 3 << 11 | 3 << 14 | 3 << 20)
        self.assert_mobile_spirv(self.compute((promote, convert_to_int), inputs=(10,)))
        convert_from_int = alu(0x112, 4, 10, 1 << 10 | 3 << 11 | 3 << 20)
        self.assert_mobile_spirv(self.compute((convert_from_int, f2f(6, 4, 3, 2)), inputs=(10, 11)))

    def test_i2f_reads_constant_buffer_and_uniform_pairs(self):
        cbuf = (0x000e300000309000, 0x0040000000067b12)
        uniform_load = (0x000fe20000000a00, 0x0040000000047ab9)
        uniform = (0x000e300000301000, 0x0000000400067d12)
        for ops in ((cbuf,), (uniform_load, uniform)):
            with self.subTest(ops=ops):
                self.assert_mobile_spirv(self.compute(ops))

    def test_many_deferred_writes(self):
        registers = [r for r in range(160) if r not in (5, 9)][:150]
        ops = [(hi, lo & ~(7 << 12)) for hi, lo in map(s2r_tid, registers)]
        prefix = b''.join(mem.inst(*op) for op in (mem.GuardedWrites.MOV_R5, mem.GuardedWrites.P0, *ops))
        code = prefix + mem.inst(*waiting(STORE)) + mem.inst(*mem.EXIT)
        spv = translate(self, code, arch='sm86', ssbo_align=64, nvn2_cs=[0, 0, 3, 0x40, 0])
        self.assert_mobile_spirv(spv)
