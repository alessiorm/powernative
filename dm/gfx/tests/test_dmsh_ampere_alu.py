#!/usr/bin/env python3
"""Ampere ALU instructions through the offline translator (dmsh_xlate, arch sm86), on registers the translator cannot fold, their result stored to shared memory so
that it is kept: BREV, and HADD2 / HMUL2 with an immediate (test_dmsh_ampere_mem.py's Pokopia class has those two on constants, a negative immediate's sign, F2FP.MERGE_C,
F2I from a half, UP2UR, MEMBAR and ERRBAR). Needs DMSH_TEST_XLATE (the translator) like the other translator tests."""
import re, sys, unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_dmsh_ampere_mem import EXIT, Translated, inst

STORE = (0x000fe8000000c800, 0x0000080609008388)   # STS.U32 [R9 * 16 + 8], R6 (Mario Kart World f94552a2a2bff505): the sink, R9 the thread index


# The 64-bit address of storage buffer 0 in R8:R9, as agl's analysis shaders and Bananza's muck normal pass take theirs
ULDC_SB0 = (0x000fe20000000a00, 0x0000040000047ab9)   # ULDC.64 UR4, c[0][0x10]: storage entry 0 of an NVN2 compute c0 with one storage slot
MOV_R8_UR4, MOV_R9_UR5 = (0x000fe20008000000, 0x0000000400087c02), (0x000fe20008000000, 0x0000000500097c02)


def waiting(i): return (i[0] | 0x3f << 52, i[1])   # the instruction waits on every scoreboard (control bits 116..121): it reads what an S2R before it wrote
def s2r_tid(rd): return (0x000e260000002100, 0x0000000000007919 | rd << 16)   # S2R Rd, SR_TID.X (Mario Kart World's encoding, write barrier 0)


class Alu(Translated):
    def kept(self, *code, srcs=()):
        """code between S2R R9 (and each register of srcs) = the thread index and the store of R6"""
        pre = b''.join(inst(*s2r_tid(r)) for r in (9, *srcs))
        body = b''.join(inst(*waiting(i)) for i in code)
        return self.translate(pre + body + inst(*waiting(STORE)) + inst(*EXIT), shared=0x1000)


class Brev(Alu):
    BREV = (0x001e240000000000, 0x0000001300067301)   # BREV R6, R19 (Pokémon Pokopia 6e8db04c25a53d8c, whose destination is R3)

    def test_reverses_the_bits(self):
        self.assertIn('reverse_bits', self.kept(self.BREV, srcs=(19,)))


class HalfImmediate(Alu):
    """HADD2 / HMUL2 Rd, Ra, imm (form 2): the second source is the immediate at bits 32..63, not the register field at 64 that HFMA2's B uses in that form. Pokopia's
    blur 85446a6753300fc8 steps its loop with HADD2 R6, R6, 2.0h; reading R0 there, the loop never ended and the GPU hung"""
    HADD2 = (0x000fe20000000800, 0x4000400006067430)   # HADD2 R6, R6, 2, 2 (field 64 = R0)
    HMUL2 = (HADD2[0], HADD2[1] & ~0xfff | 0x432)      # HMUL2 R6, R6, 2, 2: the same fields (no game encoding met)

    def test_hadd2_adds_the_immediate(self):
        msl = self.kept(self.HADD2, srcs=(6,))
        self.assertIn('spvFAdd', msl)
        self.assertRegex(msl, r'\b2\.0\b')   # read from R0 (never written) it was 0, and the add folded away

    def test_hmul2_multiplies_by_the_immediate(self):
        msl = self.kept(self.HMUL2, srcs=(6,))
        self.assertIn('spvFMul', msl)
        self.assertRegex(msl, r'\b2\.0\b')


class HalfFmaAlias(Alu):
    """HFMA2.MMA (0x035) shares decoding and result modifiers with ordinary HFMA2 (0x031): upstream seedds/nxnative 391c68f9 (PR #2049).
    These are synthetic translation checks, including forms absent from the Orin recording."""
    R2UR = (0x000fe200000e0000, 0x00000000130473c2)   # R2UR UR4, R19

    def test_all_operand_forms_and_result_modifiers(self):
        for form in range(1, 8):
            slot32 = (21 << 32 if form == 1 else 0x3c003c00 << 32 if form in (2, 4) else
                      (3 << 54 | 0x10 << 38) if form in (3, 5) else 4 << 32)
            lo = 0x031 | form << 9 | 7 << 12 | 6 << 16 | 19 << 24 | slot32
            for modifier in (0, 1 << (77 - 64), 1 << (78 - 64), 1 << (79 - 64), 1 << (80 - 64)):
                with self.subTest(form=form, modifier=modifier):
                    hi = 0x000fe20000000014 | modifier   # the register in the 64-bit slot is R20
                    normal = self.kept(self.R2UR, (hi, lo), srcs=(19, 20, 21))
                    if modifier == 1 << (78 - 64):   # .F32 result: the f32 FMA (upstream be4c103c)
                        self.assertNotIn('fma(half(', normal)
                    else:   # packed halves: one FMA rounded straight to half
                        self.assertIn('fma(half(', normal)
                    mma = self.kept(self.R2UR, (hi, lo | 4), srcs=(19, 20, 21))
                    self.assertEqual(mma, normal)

    def test_f32_source_in_each_slot_uses_float_fma(self):
        lo = 0x0000001513067231
        hi = 0x000fe20000000014
        for source, words in (('A', (hi | 1 << (74 - 64), lo)),
                              ('B', (hi, lo | 1 << 60)),
                              ('C', (hi | 1 << (81 - 64), lo))):
            with self.subTest(source=source):
                msl = self.kept(words, srcs=(19, 20, 21))
                self.assertIn('fma(', msl)
                self.assertNotIn('fma(half(', msl)


class HalfRed(Translated):
    """RED.E.ADD.F16x2.FTZ.RN (0x98e, type 4 at bits 73..75): Donkey Kong Bananza's muck normal pass (be71d8f78b52e62f, e5f7ed151822e560) adds each face normal into its vertices'
    half4 normal, two halves per word. Dropped with a log line, the normals stayed the zeros the mesh pass writes, and normalizing them made NaN: black blots in the scene.
    A compare-and-swap loop on the word (InstEmitMemory.cs EmitAtomicAddF16x2). Upstream's GPU checks of the sums (metal_kernel.py) need its Mac compile flags, which this
    tree's dmsh_chain.py does not have, so they are not taken"""
    RED = (0x000fe20000000000 | 4 << 9, 0x0000000608ff098e)   # RED.F16x2.FTZ.RN [R8], R6: (control and type, opcode and registers)
    RED_E_PT = (RED[0] | 1 << 8, RED[1] | 7 << 12)   # RED.E.F16x2.FTZ.RN [R8.64], R6, unpredicated (PT)
    LDG_R6 = (0x000fe2200c1e1900, 0x0000043f08067981)   # LDG.E R6, [R8.64 + 4]: the value from the word after the sum, so it is not folded

    def test_adds_in_a_loop(self):
        msl = self.translate(b''.join(inst(*waiting(i)) for i in (s2r_tid(6), s2r_tid(8), s2r_tid(9), self.RED)) + inst(*EXIT))
        self.assertIn('atomic_compare_exchange_weak_explicit', msl)

    def test_storage_add_is_a_swap_loop(self):   # on storage buffer 0 through its 64-bit address, as the game adds
        code = b''.join(inst(*i) for i in (ULDC_SB0, MOV_R8_UR4, MOV_R9_UR5, self.LDG_R6)) + inst(*waiting(self.RED_E_PT)) + inst(*EXIT)
        msl = self.translate(code, nvn2_cs=[0, 1, 0, 0x20, 0])
        self.assertIn('atomic_compare_exchange_weak_explicit', msl)
        self.assertNotIn('if (false)', msl)


class Vote(Alu):
    """VOTEU (0x886) writes the uniform predicate UPd and leaves the lane predicate of that number alone; VOTE (0x806) writes the lane predicate. nvdisasm reads 0x886 as
    VOTEU.ANY UP0, P0 (CuAssembler's sm_86 records) and NAK encodes it with a uniform destination at 81..84. Yoshi and the Mysterious Book's cbd80cb96ad38a61 votes P0 into
    UP0, guards a handle's bounds mask on !UP0 and its TEX on !P0: written to P0, UP0 stayed undefined and every lane's guard became the subgroup's"""
    VOTEU = (0x000fe20000000100, 0x00000000003f7886)   # VOTEU.ANY UP0, P0 (the game's, destination register URZ)
    VOTE = (0x000fe20000000100, 0x0000000000ff7806)    # VOTE.ANY P0, P0 (destination register RZ)
    FSETP = (0x000fca0003f1d000, 0x800000141300720b)   # FSETP.NEU.FTZ.AND P0, PT, R19, -R20, PT: P0 from R19 and R20, differs across a subgroup
    MOV_P0 = (0x000fe20000000f00, 0x0000001300060202)  # @P0 MOV R6, R19: a lane guard
    UR4_0 = (0x000fe20000000000, 0x0000003f00047c82)   # UMOV UR4, URZ
    UR4_UP0 = (0x000fe20000000000, 0x0000123400040882)   # @UP0 UMOV UR4, 0x1234: a uniform guard
    MOV_UR4 = (0x000fe20000000f00, 0x0000000400067c02)   # MOV R6, UR4

    def test_voteu_writes_the_uniform_predicate(self):
        msl = self.kept(self.FSETP, self.VOTEU, self.UR4_0, self.UR4_UP0, self.MOV_UR4, srcs=(19, 20))
        self.assertIn('simd_any', msl)
        self.assertNotIn('if (false)', msl)   # an unwritten predicate reads false, so the uniform guard never held

    def test_voteu_leaves_the_lane_predicate(self):   # nothing reads UP0: the guards (the store's !P0 too) read the comparison, not the vote
        self.assertNotIn('simd_any', self.kept(self.FSETP, self.VOTEU, self.MOV_P0, srcs=(6, 19, 20)))

    def test_vote_writes_the_lane_predicate(self):
        self.assertIn('simd_any', self.kept(self.FSETP, self.VOTE, self.MOV_P0, srcs=(6, 19, 20)))


class ImadWideCarry(Alu):
    """The carry out of IMAD.WIDE's 64-bit addition (Pd at 81..84): UIMAD.WIDE (0x0a5) writes the uniform predicate UPd, as it reads its carry in from one, and leaves the lane
    predicate of that number alone; IMAD.WIDE (0x025) writes the lane predicate. Like VOTEU (class Vote), the uniform form wrote the lane predicate: UPd stayed unwritten and
    read false. No game met so far uses the uniform form's carry (Hyrule Warriors: Age of Imprisonment and Ocarina of Time have UIMAD.WIDE only with PT there), so the encodings
    are built from the fields the translator decodes: form 1 (0x2a5 / 0x225), a 24, b 32, c 64 (the pair c, c + 1), carry in off (bit 74 clear, !PT at 87..90). Upstream
    seedds/nxnative 48c1154d9 (PR #1548)"""
    R2UR_4 = (0x000fe200000e0000, 0x00000000130473c2)    # R2UR UR4, R19: uniform sources the translator cannot fold
    R2UR_5 = (0x000fe200000e0000, 0x00000000140573c2)    # R2UR UR5, R20
    UIMAD = (0x000fe20007800004, 0x00000005040672a5)     # UIMAD.WIDE.U32 UR6, UP0, UR4, UR5, UR4 (c = UR5:UR4)
    IMAD = (0x000fe20007800013, 0x00000014130a7225)      # IMAD.WIDE.U32 R10, P0, R19, R20, R19 (c = R20:R19)
    FSETP = Vote.FSETP                                   # P0 from R19 and R20
    MOV_P0 = Vote.MOV_P0                                 # @P0 MOV R6, R19: a lane guard
    UR8_0 = (0x000fe20000000000, 0x0000003f00087c82)     # UMOV UR8, URZ
    UR8_UP0 = (0x000fe20000000000, 0x0000123400080882)   # @UP0 UMOV UR8, 0x1234: a uniform guard
    MOV_UR8 = (0x000fe20000000f00, 0x0000000800067c02)   # MOV R6, UR8
    HIGH = 'mulhi('                                      # the high word of the multiply, which only the carry needs here

    def test_uimad_wide_writes_the_uniform_predicate(self):
        msl = self.kept(self.R2UR_4, self.R2UR_5, self.UIMAD, self.UR8_0, self.UR8_UP0, self.MOV_UR8, srcs=(19, 20))
        self.assertIn(self.HIGH, msl)
        self.assertNotIn('if (false)', msl)   # an unwritten predicate reads false, so the uniform guard never held

    def test_uimad_wide_leaves_the_lane_predicate(self):   # nothing reads UP0: the guard reads the comparison, and the multiply is dead
        self.assertNotIn(self.HIGH, self.kept(self.FSETP, self.R2UR_4, self.R2UR_5, self.UIMAD, self.MOV_P0, srcs=(6, 19, 20)))

    def test_imad_wide_writes_the_lane_predicate(self):
        self.assertIn(self.HIGH, self.kept(self.FSETP, self.IMAD, self.MOV_P0, srcs=(6, 19, 20)))


class Plop3Sign(Alu):
    """PLOP3.LUT on register sign bits (0x21f): rejects non-register forms and unverified modifier, Pd1, and lut1 fields."""
    # PLOP3.LUT P0, PT, R19.SIGN, R20.SIGN, R21.SIGN, 0x2, 0x0
    BASE_HI = 0x000fe20000700215
    BASE_LO = 0x000000141300721f
    SEL_P0 = (0x000fc200040000ff, 0x00000001ff067807)

    def test_unverified_fields_are_rejected(self):
        cases = (
            ('bits_16_23', (self.BASE_HI, self.BASE_LO | (0x40 << 16))),
            ('bit_40', (self.BASE_HI, self.BASE_LO | (1 << 40))),
            ('bit_63', (self.BASE_HI, self.BASE_LO | (1 << 63))),
            ('bit_80', (self.BASE_HI | (1 << 16), self.BASE_LO)),
            ('pd1_p1', ((self.BASE_HI & ~(7 << 20)) | (1 << 20), self.BASE_LO)),
            ('bits_87_90', (self.BASE_HI | (1 << 23), self.BASE_LO)),
            ('pd0_pt_with_lut1', (self.BASE_HI | (7 << 17), self.BASE_LO | (0x02 << 16))),
        )
        for name, op in cases:
            with self.subTest(case=name):
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, self.SEL_P0, srcs=(19, 20, 21))
                self.assertIn('PLOP3.SIGN with fields', str(ctx.exception))

    def test_non_register_forms_are_rejected(self):
        for form in (0, 2, 3, 4, 5, 6, 7):
            with self.subTest(form=form):
                lo = (self.BASE_LO & ~(7 << 9)) | (form << 9)
                with self.assertRaises(AssertionError) as ctx:
                    self.kept((self.BASE_HI, lo), self.SEL_P0, srcs=(19, 20, 21))
                self.assertIn('is not implemented', str(ctx.exception))

class Hmnmx2Modifiers(Alu):
    """HMNMX2.NAN / .BF16_V2 modifier guards: unsupported .F32 / .XORSIGN, bf16 .FTZ, bf16 .F32 source swizzles,
    and HFMA2.BF16_V2 stay refused while form-4 bf16 immediates with bits 60..61 == 1 and plain f16 HMNMX2 translate."""
    # HMNMX2 R6, R19, R20, PT
    BASE_HI = 0x000fe20003800000
    BASE_LO = 0x0000001413067240
    BF16 = 1 << 21  # bit 85

    def test_unsupported_hmnmx2_modifiers_are_rejected(self):
        cases = (
            ('f16_f32_dst', (self.BASE_HI | (1 << 14), self.BASE_LO), 'HMNMX2 .F32 / .XORSIGN'),
            ('f16_xorsign', (self.BASE_HI | (1 << 18), self.BASE_LO), 'HMNMX2 .F32 / .XORSIGN'),
            ('bf16_f32_dst', (self.BASE_HI | self.BF16 | (1 << 14), self.BASE_LO), 'HMNMX2 .F32 / .XORSIGN'),
            ('bf16_xorsign', (self.BASE_HI | self.BF16 | (1 << 18), self.BASE_LO), 'HMNMX2 .F32 / .XORSIGN'),
            ('bf16_ftz', (self.BASE_HI | self.BF16 | (1 << 16), self.BASE_LO), 'HMNMX2 .BF16 .FTZ'),
            ('bf16_swizzle_a_f32', (self.BASE_HI | self.BF16 | (1 << 10), self.BASE_LO), 'BF16 .F32 source swizzle'),
            ('bf16_swizzle_b_f32', (self.BASE_HI | self.BF16, self.BASE_LO | (1 << 60)), 'BF16 .F32 source swizzle'),
        )
        for name, op, expected in cases:
            with self.subTest(case=name):
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, srcs=(19, 20))
                self.assertIn(expected, str(ctx.exception))

    def test_bf16_immediate_bits_60_61_are_not_rejected(self):
        # Form 4 immediate 0x1f800001 has bits 60..61 == 1 and must translate as a bf16 pair (0x00010000 / 0x1f800000), not .F32 swizzle.
        lo = (self.BASE_LO & ~(7 << 9) & ~(0xffffffff << 32)) | (4 << 9) | (0x1f800001 << 32)
        msl = self.kept((self.BASE_HI | self.BF16, lo), srcs=(19,))
        self.assertIn('65536', msl)
        self.assertIn('528482304', msl)

    def test_hfma2_bf16_stays_rejected(self):
        op = (0x000fe20000200006, 0x0000001413067231)  # HFMA2.BF16_V2 R6, R19, R20, R6
        with self.assertRaises(AssertionError) as ctx:
            self.kept(op, srcs=(19, 20, 6))
        self.assertIn('BF16 half pair', str(ctx.exception))

    def test_plain_f16_hmnmx2_emits_no_nan_override(self):
        msl = self.kept((self.BASE_HI, self.BASE_LO), srcs=(19, 20))
        self.assertNotIn('isnan(', msl)
        self.assertNotIn('32767', msl)

class Imma(Alu):
    """IMMA (0x237): rejects unsupported shapes, 4-bit sources, sparse/layout/reserved fields (even with Rd = RZ), and non-register forms."""
    # IMMA.16832.S8.S8 R6, R8.ROW, R12.COL, R16
    BASE_HI = 0x000fe20000405c10
    BASE_LO = 0x0000000c08067237

    def test_unsupported_shapes_and_4bit_sources_are_rejected(self):
        cases = []
        for size in (1, 2, 3, 6, 7):
            hi = (self.BASE_HI & ~((1 << (75 - 64)) | (3 << (85 - 64)))) | ((size & 1) << (75 - 64)) | ((size >> 1) << (85 - 64))
            cases.append((f'size_{size}', (hi, self.BASE_LO)))
        cases.append(('a_4bit', (self.BASE_HI | (1 << (83 - 64)), self.BASE_LO)))
        cases.append(('b_4bit', (self.BASE_HI | (1 << (84 - 64)), self.BASE_LO)))
        for name, op in cases:
            with self.subTest(case=name):
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, srcs=(8, 9, 10, 11, 12, 13, 16, 17, 18, 19))
                self.assertIn('IMMA size', str(ctx.exception))

    def test_unverified_fields_are_rejected(self):
        cases = (
            ('bits_40_63', (self.BASE_HI, self.BASE_LO | (0x08 << 40))),
            ('sparse_bit_72', (self.BASE_HI | (1 << (72 - 64)), self.BASE_LO)),
            ('a_col_bit_73', (self.BASE_HI | (1 << (73 - 64)), self.BASE_LO)),
            ('b_row_bit_74_clear', (self.BASE_HI & ~(1 << (74 - 64)), self.BASE_LO)),
            ('bit_77', (self.BASE_HI | (1 << (77 - 64)), self.BASE_LO)),
            ('bit_79', (self.BASE_HI | (1 << (79 - 64)), self.BASE_LO)),
            ('bit_80', (self.BASE_HI | (1 << (80 - 64)), self.BASE_LO)),
            ('bit_81', (self.BASE_HI | (1 << (81 - 64)), self.BASE_LO)),
            ('bit_87', (self.BASE_HI | (1 << (87 - 64)), self.BASE_LO)),
            ('bit_91', (self.BASE_HI | (1 << (91 - 64)), self.BASE_LO)),
            ('rd_rz_with_sparse', (self.BASE_HI | (1 << (72 - 64)), (self.BASE_LO & ~(0xff << 16)) | (255 << 16))),
        )
        for name, op in cases:
            with self.subTest(case=name):
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, srcs=(8, 9, 10, 11, 12, 13, 16, 17, 18, 19))
                self.assertIn('IMMA with fields', str(ctx.exception))

    def test_non_register_forms_are_rejected(self):
        for form in (0, 2, 3, 4, 5, 6, 7):
            with self.subTest(form=form):
                lo = (self.BASE_LO & ~(7 << 9)) | (form << 9)
                with self.assertRaises(AssertionError) as ctx:
                    self.kept((self.BASE_HI, lo), srcs=(8, 9, 10, 11, 12, 13, 16, 17, 18, 19))
                self.assertIn('is not implemented', str(ctx.exception))


class I2iSat(Alu):
    """I2I.<dst>.S32.SAT (0x038): rejects non-B-slot forms and unrecognized modifier fields; allows form-4 negative immediates."""
    CTRL = 0x000fe20000000000

    def test_unsupported_forms_are_rejected(self):
        for form in (0, 2, 3, 7):
            with self.subTest(form=form):
                op = (self.CTRL | (1 << 12), 0x0000001300067038 | (form << 9))
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, srcs=(19,))
                self.assertIn(f'I2I form {form}', str(ctx.exception))

    def test_nonzero_modifier_fields_are_rejected(self):
        cases = (
            ('bits_72_75', (self.CTRL | (1 << 8) | (1 << 12), 0x0000001300067238)),
            ('bits_78_90', (self.CTRL | (1 << 14) | (1 << 12), 0x0000001300067238)),
            ('reg_bit_62', (self.CTRL | (1 << 12), 0x4000001300067238)),
            ('reg_bit_63', (self.CTRL | (1 << 12), 0x8000001300067238)),
            ('cbuf_bit_63', (self.CTRL | (1 << 12), 0x8000000000067a38 | (3 << 54) | (20 << 38))),
            ('ureg_bit_60', (self.CTRL | (1 << 12), 0x1000000400067c38)),
        )
        for name, op in cases:
            with self.subTest(case=name):
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, srcs=(19,))
                self.assertIn('I2I with fields', str(ctx.exception))

    def test_negative_immediate_top_bits_are_not_rejected(self):
        # I2I.S8.S32.SAT R6, -1000 (0xfffffc18): bits 60..63 are 0xf and must clamp to -128 (0xffffff80 = 4294967168u).
        op = (self.CTRL | (1 << 12), 0xfffffc1800067838)
        m = re.findall(r'\] = (\w+);', self.kept(op))
        self.assertEqual(m[-1] if m else None, '4294967168u')


if __name__ == '__main__':
    unittest.main()
