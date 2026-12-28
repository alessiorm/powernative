"""Fragment interpolation can narrow FMUL.RZ. Trigonometric products keep it."""

import os
import struct
import unittest

from test_dmsh_ampere_alu import STORE, s2r_tid, waiting
from test_dmsh_ampere_mem import EXIT, inst
from test_dmsh_maxwell_fmz import opcodes, translate


PS_HEADER = struct.pack('<32I', *([0x000c5482] + [0] * 5 + [0xaa] + [0] * 11 + [0xf] + [0] * 13))
IPA_W = (0x000fe20000000000 | (0x7c >> 2), 0x000000ff000a7326)
IPA_ATTR = (0x000fe20000000000 | (0x80 >> 2), 0x000000ff00007326)
SAMPLE_INDEX = (0x040e0200000ec000, 0x0000000000057925)
IPA_W_OFFSET = (0x000fe20000002000 | (0x7c >> 2), 0x00000005000a7326)
IPA_ATTR_OFFSET = (0x000fe20000002000 | (0x80 >> 2), 0x0000000500007326)
RCP_W = (0x000fe20000001000, 0x0000000a000a7308)
MUL_IPA = (0x000fe2000041c000, 0x0000000a00007220)
MUL_IPA_SWAPPED = (MUL_IPA[0], 0x000000000a007220)
ADD_ATTR = (0x000fe20000010000, 0x3f80000000007821)
MUL_TRIG = (0x000fe2000041c000, 0x3e22f98307067820)
SIN = (0x000fe20000000400, 0x0000000600067308)
DEAD_COPY = (0x000fe20000000f00, 0x00000006000a7202)


def keeps_directed_rounding(spv):
    # The general F32 expansion tests a computed error against FLT_MAX's integer bits.
    words = struct.unpack(f'<{len(spv) // 4}I', spv)
    offset = 5
    while offset < len(words):
        count, opcode = words[offset] >> 16, words[offset] & 0xffff
        if opcode == 43 and count == 4 and words[offset + 3] == 0x7f7fffff:
            return True
        offset += count
    return False


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class InterpolationRounding(unittest.TestCase):
    def fragment(self, *ops):
        instructions = b''.join(inst(*waiting(op)) for op in ops)
        return translate(self, PS_HEADER + instructions + inst(*EXIT), stage='ps', arch='sm86', ssbo_align=64)

    def test_interpolation_divide_narrows_in_both_operand_orders(self):
        for mul in (MUL_IPA, MUL_IPA_SWAPPED):
            with self.subTest(mul=mul):
                self.assertFalse(keeps_directed_rounding(self.fragment(IPA_W, RCP_W, IPA_ATTR, mul)))

    def test_interpolation_offset_requires_offset_on_both_operands(self):
        self.assertFalse(keeps_directed_rounding(self.fragment(SAMPLE_INDEX, IPA_W_OFFSET, RCP_W, IPA_ATTR_OFFSET, MUL_IPA)))
        self.assertTrue(keeps_directed_rounding(self.fragment(SAMPLE_INDEX, IPA_W_OFFSET, RCP_W, IPA_ATTR, MUL_IPA)))

    def test_intervening_arithmetic_keeps_directed_rounding(self):
        self.assertTrue(keeps_directed_rounding(self.fragment(IPA_W, RCP_W, IPA_ATTR, ADD_ATTR, MUL_IPA)))

    def test_trigonometric_reciprocal_keeps_rounding_even_with_a_dead_copy(self):
        for middle in ((), (DEAD_COPY,)):
            ops = (s2r_tid(7), s2r_tid(9), MUL_TRIG, *middle, SIN, STORE)
            instructions = b''.join(inst(*waiting(op)) for op in ops)
            self.assertTrue(keeps_directed_rounding(translate(self, instructions + inst(*EXIT), arch='sm86', ssbo_align=64)))


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class ExactFloatGuards(unittest.TestCase):
    def instructions(self, ops, registers):
        body = (*[s2r_tid(reg) for reg in (9, *registers)], *ops, STORE)
        shader = b''.join(inst(*waiting(op)) for op in body) + inst(*EXIT)
        return list(opcodes(translate(self, shader, arch='sm86', ssbo_align=64)))

    def test_minmax_preserves_the_signed_zero_check_when_needed(self):
        min_one = (0x000fe20003800000, 0x3f80000013067809)
        min_zero = (0x000fe20003800000, 0x000000ff13067209)
        shift_left_logical = 196
        nonzero = self.instructions((min_one,), (19,))
        zero = self.instructions((min_zero,), (19,))
        self.assertEqual(zero.count(shift_left_logical), nonzero.count(shift_left_logical) + 1)

    def test_unordered_ftz_comparison_against_one(self):
        fsetp = (0x000fe20003f1d000, 0x3f8000001300780b)  # FSETP.NEU.FTZ R19, 1
        fsel = (0x000fe20000000000, 0x0000001413067208)  # FSEL R6, R19, R20, P0
        instructions = self.instructions((fsetp, fsel), (19, 20))
        self.assertNotIn(156, instructions)  # OpIsNan
        self.assertIn(180, instructions)  # OpFOrdEqual, inverted to include unordered
