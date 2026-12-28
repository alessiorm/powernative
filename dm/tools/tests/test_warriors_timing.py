"""Execute the 1.0.1 UI timing stubs with synthetic state and no game files."""
from importlib import import_module
from importlib.util import find_spec
from pathlib import Path
from runpy import run_path
import struct
import sys
from types import SimpleNamespace
import unittest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))


@unittest.skipUnless(find_spec('unicorn'), 'optional ARM64 execution dependency: unicorn')
class MenuTiming(unittest.TestCase):
    code, state, obj, stack = 0x2000000, 0x1ffc000, 0x2100000, 0x2201000

    def setUp(self):
        uc = import_module('unicorn')
        self.reg = import_module('unicorn.arm64_const')
        self.cpu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
        self.cpu.mem_map(self.code, 4096)
        self.cpu.mem_map(self.state, 4096)
        self.cpu.mem_map(self.obj, 0x4000)
        self.cpu.mem_map(self.stack - 4096, 8192)
        words, starts = [], {}
        ctx = SimpleNamespace(here=lambda: self.code + 4 * len(words), emit=words.append,
                              state=self.state, site=lambda off, original: starts.update({off: len(words)}),
                              put=lambda off, block, why: None)
        hooks = run_path(str(TOOLS.parent / 'games/0100AE00096EA000/patches.py'))['FRAME_STEP']
        hooks['815a2c19d176789688ff33ea875c26c5'](ctx)
        self.assertTrue(ctx.limit_only)
        self.starts = starts
        self.cpu.mem_write(self.code, struct.pack(f'<{len(words)}I', *words))
        self.cpu.reg_write(self.reg.UC_ARM64_REG_X19, self.obj)
        self.cpu.reg_write(self.reg.UC_ARM64_REG_SP, self.stack)

    def word(self, address, value):
        self.cpu.mem_write(address, struct.pack('<I', value))

    def execute(self, site, end):
        self.cpu.emu_start(self.code + 4 * self.starts[site], end, count=128)
        self.assertEqual(self.cpu.reg_read(self.reg.UC_ARM64_REG_PC), end)

    def test_cursor_and_layout_live_caps(self):
        r, cpu = self.reg, self.cpu
        for cap in (60, 30, 20, 40, 45, 60, 0):
            self.word(self.state, cap)
            cpu.reg_write(r.UC_ARM64_REG_W8, 6)
            cpu.reg_write(r.UC_ARM64_REG_W9, 10)
            self.execute(0x2a0dd8, 0x2a0ddc)
            self.assertEqual(cpu.reg_read(r.UC_ARM64_REG_W8), 6 + 360 // (cap or 60))
            self.assertEqual(cpu.reg_read(r.UC_ARM64_REG_W9), 60)
            for site in (0x2a3b0c, 0x2a3f90):
                self.word(self.obj + 0x2c8, 10)
                self.execute(site, site + 4)
                self.assertEqual(cpu.reg_read(r.UC_ARM64_REG_S4), 60)
            for delta in (1., 0.5):
                cpu.reg_write(r.UC_ARM64_REG_SP, self.stack)
                cpu.reg_write(r.UC_ARM64_REG_S0, struct.unpack('<I', struct.pack('<f', delta))[0])
                self.execute(0x5d5b30, 0x5d5b34)
                got = struct.unpack('<f', struct.pack('<I', cpu.reg_read(r.UC_ARM64_REG_S0)))[0]
                self.assertAlmostEqual(got, 60 / (cap or 60) if delta == 1 else delta)

    def test_pause_dispatches_both_events_in_order(self):
        r, cpu = self.reg, self.cpu
        self.word(self.state, 20)
        self.word(self.obj + 0x28cc, 1)
        self.word(self.obj + 0x28d4, 10)
        cpu.reg_write(r.UC_ARM64_REG_X0, self.obj)
        self.execute(0x33e680, 0x33e684)
        self.word(self.obj, (24 << 16) | 2)
        cpu.reg_write(r.UC_ARM64_REG_X8, 0)
        self.execute(0x33e70c, 0x33e710)
        self.assertEqual(cpu.reg_read(r.UC_ARM64_REG_W8), 2)
        self.execute(0x33ee3c, 0x33e710)
        self.assertEqual(cpu.reg_read(r.UC_ARM64_REG_W8), 4)
        self.execute(0x33ee3c, 0x33ecd0)
        cpu.reg_write(r.UC_ARM64_REG_X8, self.obj)
        self.execute(0x33ed0c, 0x33ed24)
        self.assertEqual(cpu.reg_read(r.UC_ARM64_REG_W9), (18 << 16) | 6)
