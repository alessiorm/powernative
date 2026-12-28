"""A target frame rate the game steps by, found by its readers and stores (dm/tools/fps_target.py), on synthetic code, no game files: readers through the global itself (adrp + add) and
through its GOT slot (a relative relocation), the conversion into another register, too few readers, no store of 30, a dividend other than 60.0, and two fields that qualify.
FromSoftware's CSFlipper frame-time table (fromsoft_flipper_table): a verified reader, missing guards, tick or interval table, a stray reader, and two tables that qualify."""
import struct
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from nso_asm import ADRP, ADDI, BL, LDRX
import fps_target

RET = 0xd65f03c0
TEXT, RO, DATA, END = 0x8000, 0x8000, 0xa000, 0xc000
MOD0, DYN, RELA, GOT, GLOBAL, GLOBAL2, FIELD = 0x40, 0x9000, 0x9100, 0xa008, 0xa5d8, 0xa600, 0x1dc


def movz(d, v): return 0x52800000 | (1 << 21 if v > 0xffff else 0) | ((v >> 16 if v > 0xffff else v) & 0xffff) << 5 | d
def fmov_s_w(d, n): return 0x1E270000 | n << 5 | d
def scvtf(d, n): return 0x5E21D800 | n << 5 | d
def fdiv(d, n, m): return 0x1E201800 | m << 16 | n << 5 | d
def ldr_s(t, n, off): return 0xBD400000 | (off // 4) << 10 | n << 5 | t
def str_w(t, n, off): return 0xB9000000 | (off // 4) << 10 | n << 5 | t


def obj(at, g, got):
    """x8 = the object: the global's value, its address made by adrp + add, or read from its GOT slot (adrp + ldr)"""
    if got: return [ADRP(8, at, GOT), LDRX(8, 8, (GOT & 0xfff) // 8), LDRX(8, 8)]
    return [ADRP(8, at, g), ADDI(8, 8, g & 0xfff), LDRX(8, 8)]


def reader(at, g=GLOBAL, got=False, sixty=0x42700000, conv_to=0):
    w = obj(at, g, got)
    return w + [ldr_s(0, 8, FIELD), movz(9, sixty), fmov_s_w(1, 9), scvtf(conv_to, 0), fdiv(2, 1, conv_to), RET]


def store(at, value, g=GLOBAL, got=False): return [movz(9, value)] + obj(at + 4, g, got) + [str_w(9, 8, FIELD), RET]


def image(*seqs):
    img = bytearray(END)
    struct.pack_into('<I', img, 4, MOD0); img[MOD0:MOD0 + 4] = b'MOD0'; struct.pack_into('<i', img, MOD0 + 4, DYN - MOD0)
    struct.pack_into('<qQqQqQ', img, DYN, 7, RELA, 8, 24, 0, 0)             # DT_RELA, DT_RELASZ: one relocation
    struct.pack_into('<QQq', img, RELA, GOT, 1027, GLOBAL)                 # R_AARCH64_RELATIVE: the GOT slot holds the global's address
    at = 0x1000
    for s in seqs:
        words = s(at)
        struct.pack_into('<' + 'I' * len(words), img, at, *words)
        at += 4 * len(words) + 0x20
    return img


def find(img): return fps_target.find(bytes(img), TEXT, RO, DATA)


N = fps_target.MIN_READERS


class FindTest(unittest.TestCase):
    def test_readers_and_a_store_of_30(self):
        g, f, why = find(image(*[reader] * N, lambda a: store(a, 60), lambda a: store(a, 30)))
        self.assertEqual((g, f), (GLOBAL, FIELD), why)
        self.assertIn('set to 60 at', why)

    def test_through_the_got_slot(self):
        g, f, why = find(image(*[lambda a: reader(a, got=True)] * N, lambda a: store(a, 30, got=True)))
        self.assertEqual((g, f), (GLOBAL, FIELD), why)

    def test_conversion_into_another_register(self):
        g, f, why = find(image(*[lambda a: reader(a, conv_to=3)] * N, lambda a: store(a, 30)))
        self.assertEqual((g, f), (GLOBAL, FIELD), why)

    def test_too_few_readers(self):
        g, f, why = find(image(*[reader] * (N - 1), lambda a: store(a, 30)))
        self.assertIsNone(g, why)

    def test_no_store_of_30(self):
        g, f, why = find(image(*[reader] * N, lambda a: store(a, 60)))
        self.assertIsNone(g, why)

    def test_another_dividend(self):
        g, f, why = find(image(*[lambda a: reader(a, sixty=0x41f00000)] * N, lambda a: store(a, 30)))   # 30.0 / field
        self.assertIsNone(g, why)

    def test_two_fields_fail_closed(self):
        g, f, why = find(image(*[reader] * N, lambda a: store(a, 30), *[lambda a: reader(a, g=GLOBAL2)] * N, lambda a: store(a, 30, g=GLOBAL2)))
        self.assertIsNone(g)
        self.assertTrue(why.startswith('[RED] '), why)


class REEngineTest(unittest.TestCase):
    LOOP = 0x1000
    ACCESSORS = 0x2000

    def make_image(self, *, other_slot=False, other_fixed_rate=False):
        img = image()
        names = b'via.Application\0get_MaxFps\0set_MaxFps\0'
        img[RO:RO + len(names)] = names
        limit = FIELD + 4
        loop = [ldr_s(13, 19, FIELD), ldr_s(1, 19, limit), fdiv(15, 13, 1),
                0xbd041e60, 0x1e2021e0, ldr_s(0, 19, FIELD if other_fixed_rate else limit), 0xf9000bf9, fdiv(1, 13, 0)]
        struct.pack_into('<8I', img, self.LOOP, *loop)
        for j, field in enumerate((FIELD, FIELD, limit, limit)):
            at = self.ACCESSORS + j * 20
            load = ldr_s(0, 8, field)
            code = obj(at, GLOBAL, got=True) + [load if j % 2 == 0 else load & ~0x00400000, RET]
            if other_slot and j == 3:
                code[1] = LDRX(8, 8, ((GOT + 8) & 0xfff) // 8)
            struct.pack_into('<5I', img, at, *code)
        return img

    def test_re_engine_rate_and_global(self):
        with patch('nso_code.fde_ranges', return_value=[(self.LOOP, self.LOOP + 32)]):
            ptr, field, why = fps_target.find_re_engine(bytes(self.make_image()), TEXT, DATA)
        self.assertEqual((ptr, field), (GLOBAL, FIELD + 4), why)

    def test_rejects_disagreement_between_the_accessors_or_timing_paths(self):
        with patch('nso_code.fde_ranges', return_value=[(self.LOOP, self.LOOP + 32)]):
            for img in (self.make_image(other_slot=True), self.make_image(other_fixed_rate=True)):
                self.assertIsNone(fps_target.find_re_engine(bytes(img), TEXT, DATA)[0])


class FromSoftwareCSFlipperTest(unittest.TestCase):
    FN = 0x1000
    TICK = 0x500
    DT_TBL = RO + 0x200
    ITV_TBL = RO + 0x1d8
    DT_TBL2 = RO + 0x280

    def make_image(self, *, missing_str=False, bad_slot8=False, missing_tick=False,
                   extra_reader=False, two_tables=False, bad_itv=False):
        img = image()
        if not missing_str:
            strs = b'CSFlipper\0' + 'Game.FlipMode\0Game.IsVFRMode\0'.encode('utf-16le')
            img[RO:RO + len(strs)] = strs
        dts = [0x3d088889, 0x3c888889, 0x3ccccccd, 0x3ccccccd, 0x3ccccccd,
               0x3ccccccd, 0x3ccccccd, 0x3ccccccd, 0x3ccccccd if bad_slot8 else 0x3c088889, 0x3ccccccd]
        itvs = [1, 1, 1, 1, 1, 1, 1, 1, 1 if bad_itv else 0, 1]
        struct.pack_into('<10I', img, self.DT_TBL, *dts)
        struct.pack_into('<10I', img, self.ITV_TBL, *itvs)
        if two_tables:
            struct.pack_into('<10I', img, self.DT_TBL2, *dts)

        def emit_reader(at, tbl):
            code = [
                ADRP(10, at, tbl), ADDI(10, 10, tbl & 0xfff),
                ADRP(8, at + 8, self.ITV_TBL), ADDI(8, 8, self.ITV_TBL & 0xfff),
                0xbc695940,  # ldr s0, [x10, w9, uxtw #2]
                0xb8695908,  # ldr w8, [x8, w9, uxtw #2]
                0xbd001e60,  # str s0, [x19, #0x1c]
                0xd503201f if missing_tick else BL(at + 28, self.TICK),
                RET,
            ]
            struct.pack_into(f'<{len(code)}I', img, at, *code)

        emit_reader(self.FN, self.DT_TBL)
        if two_tables:
            emit_reader(self.FN + 0x40, self.DT_TBL2)
        if extra_reader:
            # Stray non-flipper reference to DT_TBL
            at = self.FN + 0x80
            struct.pack_into('<3I', img, at, ADRP(10, at, self.DT_TBL), ADDI(10, 10, self.DT_TBL & 0xfff), RET)
        return img

    def test_finds_verified_csflipper_table(self):
        img = self.make_image()
        with patch('nso_code.fde_ranges', return_value=[(self.FN, self.FN + 0x40)]), \
             patch('nso_match.Image._plt_import', side_effect=lambda a: '_ZN2nn2os13GetSystemTickEv' if a == self.TICK else None):
            tbl, cnt, why = fps_target.fromsoft_flipper_table(bytes(img), TEXT, RO, DATA)
        self.assertEqual((tbl, cnt), (self.DT_TBL, 10), why)

    def test_rejects_missing_guards_or_unverified_sites(self):
        for kw in ({'missing_str': True}, {'bad_slot8': True}, {'missing_tick': True},
                   {'extra_reader': True}, {'bad_itv': True}):
            img = self.make_image(**kw)
            with patch('nso_code.fde_ranges', return_value=[(self.FN, self.FN + 0x40)]), \
                 patch('nso_match.Image._plt_import', side_effect=lambda a: '_ZN2nn2os13GetSystemTickEv' if a == self.TICK else None):
                tbl, cnt, _ = fps_target.fromsoft_flipper_table(bytes(img), TEXT, RO, DATA)
            self.assertIsNone(tbl, f'should reject {kw}')
            self.assertEqual(cnt, 0)

    def test_two_tables_fail_closed_with_red(self):
        img = self.make_image(two_tables=True)
        with patch('nso_code.fde_ranges', return_value=[(self.FN, self.FN + 0x40), (self.FN + 0x40, self.FN + 0x80)]), \
             patch('nso_match.Image._plt_import', side_effect=lambda a: '_ZN2nn2os13GetSystemTickEv' if a == self.TICK else None):
            tbl, cnt, why = fps_target.fromsoft_flipper_table(bytes(img), TEXT, RO, DATA)
        self.assertIsNone(tbl)
        self.assertEqual(cnt, 0)
        self.assertTrue(why.startswith('[RED] '), why)


if __name__ == '__main__':
    unittest.main()
