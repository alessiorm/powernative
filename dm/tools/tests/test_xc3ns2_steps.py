"""Xenoblade Chronicles 3 - Nintendo Switch 2 Edition's frame-time steps (its patches.py MATCH_STUBS), without game files: the words the stub checks and writes in each
function, and which parts it leaves out when a function is not found."""
import importlib.util
from pathlib import Path
import sys
import types
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from nso_match import validate_stub

spec = importlib.util.spec_from_file_location('xc3ns2_patches', Path(__file__).resolve().parents[2] / 'games/040074F013262001/patches.py')
assert spec is not None and spec.loader is not None
patch = importlib.util.module_from_spec(spec); spec.loader.exec_module(patch)

BASE = 0x1000000
AT = {'environment player': 0x2000000, 'tick countdown': 0x3000000, 'tick frame time clamp': 0x4000000}
# (function, offset in it, original word, new word): main d93b70bc's frame step at +0x1149600, environment player +0x4d19b0, tick countdown +0x143d540 and its caller +0x148d400
WRITES = [
    (None, 0x8c, 0x1e212000, 0x1e216841), (None, 0x90, 0x54000084, 0xbd40b260), (None, 0x94, 0x1e221900, 0x1e210800), (None, 0x98, 0x1e2e1001, 0x2d118261),
    (None, 0x9c, 0x1e201821, 0xd503201f), (None, 0xa0, 0xbd40b260, 0xd503201f), (None, 0xa4, 0x1e210800, 0xd503201f),
    ('environment player', 0x110, 0x1e200900, 0x1e290900), ('environment player', 0x1d4, 0x1e200901, 0x1e290901),
    ('tick countdown', 0x70, 0x5400024a, 0xd503201f), ('tick countdown', 0xb0, 0x54ffff89, 0x1e236821),
    ('tick frame time clamp', 0x40, 0x72a7a108, 0x72a7b108),
]


def run(missing=()):
    sites, puts = {}, {}
    def site(off, orig):
        assert off not in sites or sites[off] == orig
        sites[off] = orig
    def put(off, words, why):
        assert off not in puts and len(words) == 1 and why
        puts[off] = words[0]
    ctx = types.SimpleNamespace(base=BASE, others={k: None if k in missing else v for k, v in AT.items()}, site=site, put=put, fps_ready=False)
    patch.frame_time_steps(ctx)
    return sites, puts, ctx.fps_ready


def where(fn, off): return (BASE if fn is None else AT[fn]) + off


class Steps(unittest.TestCase):
    def test_rule(self):
        rule, = patch.MATCH_STUBS['main']
        self.assertIs(rule['fps_required'], True)
        validate_stub({k: v for k, v in rule.items() if k != 'fps_required'})
        self.assertEqual(set(rule['others']), set(AT))

    def test_every_part(self):
        sites, puts, ready = run()
        self.assertEqual(puts, {where(fn, off): new for fn, off, _, new in WRITES})
        for fn, off, old, _ in WRITES:   # each written word is checked against the game's own first
            self.assertEqual(sites[where(fn, off)], old.to_bytes(4, 'little').hex())
        self.assertTrue(ready)

    def test_checks_stay_inside_their_functions(self):
        sites, _, _ = run()
        sizes = {None: patch.MATCH_STUBS['main'][0]['size'], **{k: v['size'] for k, v in patch.MATCH_STUBS['main'][0]['others'].items()}}
        for off in sites:
            fn = next(k for k in sizes if where(k, 0) <= off < where(k, 0) + 0x1000000)
            self.assertLess(off - where(fn, 0), sizes[fn])

    def test_no_environment_player_no_native_target(self):
        _, puts, ready = run(missing=('environment player',))
        self.assertFalse(any(AT['environment player'] <= off < AT['environment player'] + 0x1000000 for off in puts))
        self.assertEqual(len(puts), 10)
        self.assertFalse(ready)

    def test_tick_countdown_whole_or_left_out(self):
        for gone in ('tick countdown', 'tick frame time clamp'):
            _, puts, ready = run(missing=(gone,))
            self.assertEqual(len(puts), 9, gone)   # the frame step and the environment player only
            self.assertTrue(ready, gone)   # the game's own 30 fps interval keeps the countdown's time

    def test_nothing_else_found(self):
        _, puts, ready = run(missing=tuple(AT))
        self.assertEqual(sorted(puts), [BASE + off for fn, off, _, _ in WRITES if fn is None])
        self.assertFalse(ready)


if __name__ == '__main__':
    unittest.main()
