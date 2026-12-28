#!/usr/bin/env python3
"""Mario Kart World's environment constants cut (dm/games/0400C3F00006E000/patches.py, CUTS): the original words and the replacement, run for every state of the two ready masks.

The reader picks a view's constants by a bit in the mask at +0x4ac (views filled this frame); the last frame's mask is at +0x4a8. The original takes the zero path while the bit is clear, the
cut only for a view ready in neither. On the other path both must leave the same registers for the code behind the site."""
import pathlib, struct, sys, unittest

REPO = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools'))
import importlib.util   # noqa: E402

spec = importlib.util.spec_from_file_location('mkw_patches', REPO / 'dm/games/0400C3F00006E000/patches.py')
P = importlib.util.module_from_spec(spec); spec.loader.exec_module(P)

MGR, GOT, ARRAY = 0x41236038c0, 0x6e85000000, 0x42713ec108
SITES = {'d00e4f399e411d0613aa8d26b1c02fef': (0x13a480, 0x13c7c8, 0x250), 'f5d2aabbe31e639e38132f8d23aa5e3d': (0x16f2e0, 0x171634, 0x248)}   # the site, the zero path, the GOT slot's offset


def run(words, base, view, now, last, count, slot):
    """The six words at base: (where they go, {x8, x9, w10, x21}); only the forms the site uses"""
    mem = {MGR + 0x4a8: last, MGR + 0x4ac: now, MGR + 0x70: count, MGR + 0x74: 0xdeadbeef, MGR + 0x78: ARRAY & 0xffffffff, MGR + 0x7c: ARRAY >> 32, GOT + slot: 0x1234, GOT + slot + 4: 0x6e}
    r = {8: view, 9: MGR, 10: 0, 21: GOT}; zero = False
    q = lambda a: mem[a] | mem[a + 4] << 32
    for i, w in enumerate(words):
        pc, d, n = base + 4 * i, w & 31, w >> 5 & 31
        if w >> 22 == 0x2e5: r[d] = mem[r[n] + (w >> 10 & 0xfff) * 4]                                # ldr w
        elif w >> 22 == 0x3e5: r[d] = q(r[n] + (w >> 10 & 0xfff) * 8)                                # ldr x
        elif w >> 22 == 0x2a5: a = r[n] + (w >> 15 & 0x7f) * 8; r[d], r[w >> 10 & 31] = q(a), q(a + 8)   # ldp x (offset not negative)
        elif w & 0xffe0fc00 == 0x1ac02400: r[d] = (r[n] & 0xffffffff) >> (r[w >> 16 & 31] & 31)      # lsr w
        elif w & 0xffe0fc00 == 0x9ac02400: r[d] = r[n] >> (r[w >> 16 & 31] & 63)                     # lsr x
        elif w & 0xfffffc1f == 0xf200001f: zero = not r[n] & 0x100000001                             # tst x, #0x100000001
        elif w >> 24 == 0x36:                                                                        # tbz w, #0 (forward)
            if not r[d] >> (w >> 19 & 31) & 1: return pc + (w >> 5 & 0x3fff) * 4, None
        elif w & 0xff00001f == 0x54000000:                                                           # b.eq (forward)
            if zero: return pc + (w >> 5 & 0x7ffff) * 4, None
        else: raise AssertionError(f'{w:08x} at {pc:#x} is not a form this test runs')
    return base + 4 * len(words), {8: r[8], 9: r[9], 10: r[10] & 0xffffffff, 21: r[21]}


class EnvironmentReady(unittest.TestCase):
    def test_paths(self):
        self.assertEqual(set(P.CUTS), set(SITES))
        for build, (site, zeros, slot) in SITES.items():
            (off, old, new, _), = P.CUTS[build]
            old, new = (struct.unpack('<6I', bytes.fromhex(x)) for x in (old, new))
            self.assertEqual(off, site)
            for view in range(4):
                for now in range(16):
                    for last in range(16):
                        with self.subTest(build=build[:8], view=view, now=now, last=last):
                            a, b = (run(x, site, view, now, last, 2, slot) for x in (old, new))
                            self.assertEqual(a[0], site + 24 if now >> view & 1 else zeros)
                            self.assertEqual(b[0], site + 24 if (now | last) >> view & 1 else zeros)
                            if a[1]: self.assertEqual(a, b)
                            if b[1]: self.assertEqual(b[1], {8: view, 9: ARRAY, 10: 2, 21: 0x6e00001234})


if __name__ == '__main__':
    unittest.main()
